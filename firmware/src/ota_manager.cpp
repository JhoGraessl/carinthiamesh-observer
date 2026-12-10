#include "ota_manager.h"

#include <Preferences.h>
#include <esp_app_format.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_idf_version.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <time.h>

#include "board_config.h"
#include "event_log.h"

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 0, 0)
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);
#endif

#ifndef OTA_ENV_NAME
#define OTA_ENV_NAME "unknown"
#endif

// Board-Kennung + Firmware-Version im App-Image: Uploads fuer ein anderes Board werden abgelehnt,
// die Version wird beim Installieren gemerkt (Anzeige nach Rollback). Siehe scanBoardMarker.
// Hinweis: esp_app_desc_t.version enthaelt bei Arduino-Builds die ESP-IDF-Version, nicht FW_VERSION.
extern "C" const char CM_OTA_BOARD_MARKER[] __attribute__((used)) = "CMOBS-ENV:" OTA_ENV_NAME "#VER:" FW_VERSION "#";

// Arduino-Core: Rollback-Bestaetigung nicht automatisch beim Start, sondern durch OtaManager::loop().
extern "C" bool verifyRollbackLater() {
    return true;
}

namespace {
constexpr uint32_t VERIFY_AFTER_MS = 60000UL;    // fruehestens nach 60 s stabilem Lauf bestaetigen
constexpr uint32_t VERIFY_TIMEOUT_MS = 180000UL; // ohne WLAN-Verbindung bis dahin -> Rollback
constexpr size_t MAX_NOTES_CHARS = 4000;
constexpr size_t HTTP_RX_BUFFER = 4096;  // GitHub-Redirect-Location-Header ist sehr lang
constexpr size_t HTTP_TX_BUFFER = 2048;
constexpr int HTTP_TIMEOUT_MS = 20000;
constexpr int MAX_REDIRECTS = 5;
constexpr uint16_t CHIP_ID_ESP32S3 = 9;
constexpr const char* NVS_NAMESPACE = "cm_ota";
constexpr const char* NVS_KEY_PENDING_VERSION = "pend_ver";

const char* stateName(OtaManager::State s) {
    switch (s) {
        case OtaManager::State::IDLE: return "idle";
        case OtaManager::State::CHECKING: return "checking";
        case OtaManager::State::DOWNLOADING: return "downloading";
        case OtaManager::State::UPLOADING: return "uploading";
        case OtaManager::State::SUCCESS: return "success";
        case OtaManager::State::ERROR: return "error";
    }
    return "unknown";
}

bool parseVersion(const String& raw, int out[3]) {
    String v = raw;
    v.trim();
    if (v.startsWith("v") || v.startsWith("V")) v.remove(0, 1);
    int part = 0;
    int value = -1;
    for (size_t i = 0; i <= v.length(); ++i) {
        const char c = i < v.length() ? v.charAt(i) : '\0';
        if (c >= '0' && c <= '9') {
            value = (value < 0 ? 0 : value * 10) + (c - '0');
            continue;
        }
        if (value < 0) return false;
        out[part++] = value;
        value = -1;
        if (c != '.' || part == 3) break;  // Suffix (z. B. "-heltec-v3" oder "-rc1") ignorieren
    }
    while (part < 3) out[part++] = 0;
    return true;
}

// ArduinoJson-Reader direkt auf dem HTTP-Stream (kein Puffern der kompletten Release-JSON im RAM).
class HttpStreamReader {
public:
    explicit HttpStreamReader(esp_http_client_handle_t client) : _client(client) {}
    int read() {
        if (_pos >= _len && !fill()) return -1;
        return static_cast<uint8_t>(_buf[_pos++]);
    }
    size_t readBytes(char* buffer, size_t length) {
        size_t n = 0;
        while (n < length) {
            if (_pos >= _len && !fill()) break;
            const size_t chunk = std::min(length - n, _len - _pos);
            memcpy(buffer + n, _buf + _pos, chunk);
            _pos += chunk;
            n += chunk;
        }
        return n;
    }

private:
    bool fill() {
        const int r = esp_http_client_read(_client, _buf, sizeof(_buf));
        if (r <= 0) return false;
        _len = static_cast<size_t>(r);
        _pos = 0;
        return true;
    }
    esp_http_client_handle_t _client;
    char _buf[512];
    size_t _len = 0;
    size_t _pos = 0;
};

// Oeffnet eine GET-Verbindung und folgt Redirects (GitHub-Assets -> objects.githubusercontent.com).
// Bei Erfolg ist der Client offen und die Header sind gelesen; Rueckgabe = Content-Length (oder -1).
bool openWithRedirects(esp_http_client_handle_t client, int64_t& contentLength, String& err) {
    for (int attempt = 0; attempt <= MAX_REDIRECTS; ++attempt) {
        esp_err_t e = esp_http_client_open(client, 0);
        if (e != ESP_OK) {
            err = String("Verbindung fehlgeschlagen: ") + esp_err_to_name(e);
            return false;
        }
        contentLength = esp_http_client_fetch_headers(client);
        const int status = esp_http_client_get_status_code(client);
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            int flushed = 0;
            esp_http_client_flush_response(client, &flushed);
            esp_http_client_set_redirection(client);
            esp_http_client_close(client);
            continue;
        }
        if (status != 200) {
            err = "HTTP " + String(status);
            if (status == 403 || status == 429) err += " (API-Rate-Limit? spaeter erneut versuchen)";
            if (status == 404) err += " (kein Release gefunden)";
            esp_http_client_close(client);
            return false;
        }
        return true;
    }
    err = "Zu viele Weiterleitungen";
    esp_http_client_close(client);
    return false;
}

esp_http_client_handle_t createClient(const String& url) {
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.timeout_ms = HTTP_TIMEOUT_MS;
    cfg.buffer_size = HTTP_RX_BUFFER;
    cfg.buffer_size_tx = HTTP_TX_BUFFER;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;  // Redirects selbst behandeln (Streaming)
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client) {
        esp_http_client_set_header(client, "User-Agent", CLIENT_VERSION);
    }
    return client;
}
}  // namespace

OtaManager::OtaManager(ConfigManager& configManager) : _configManager(configManager) {}

void OtaManager::begin() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    _runningPartition = running ? String(running->label) : String("?");
    _supported = esp_ota_get_next_update_partition(nullptr) != nullptr;

    esp_ota_img_states_t st;
    if (running && esp_ota_get_state_partition(running, &st) == ESP_OK) {
        _pendingVerify = (st == ESP_OTA_IMG_PENDING_VERIFY);
    }

    const esp_partition_t* invalid = esp_ota_get_last_invalid_partition();
    if (invalid) {
        _rolledBack = true;
        Preferences prefs;
        if (prefs.begin(NVS_NAMESPACE, true)) {
            _rolledBackVersion = prefs.getString(NVS_KEY_PENDING_VERSION, "");
            prefs.end();
        }
        if (_rolledBackVersion.isEmpty()) {
            _rolledBackVersion = "unbekannt";
        }
        EventLog::instance().log("SYS", "warn", "OTA: Letztes Update wurde verworfen (Rollback auf " + _runningPartition + ")");
    }

    Serial.printf("[OTA] Partition=%s, OTA %s, Board-Env=%s%s\n",
                  _runningPartition.c_str(),
                  _supported ? "verfuegbar" : "NICHT verfuegbar (keine 2. App-Partition)",
                  CM_OTA_BOARD_MARKER,
                  _pendingVerify ? ", neue Firmware wartet auf Bestaetigung" : "");
    if (_pendingVerify) {
        EventLog::instance().log("SYS", "info", "OTA: Neue Firmware gestartet, Bestaetigung nach stabilem Start (60 s)");
    }
}

void OtaManager::loop(bool wifiStaConnected, bool wifiConfigured) {
    if (!_pendingVerify || _verifyHandled) {
        return;
    }
    if (wifiStaConnected) {
        _wifiSeenSinceBoot = true;
    }
    const uint32_t now = millis();
    if (now < VERIFY_AFTER_MS) {
        return;
    }
    const bool healthy = _wifiSeenSinceBoot || !wifiConfigured;
    if (!healthy && now < VERIFY_TIMEOUT_MS) {
        return;  // noch auf WLAN warten
    }
    _verifyHandled = true;

    if (healthy) {
        esp_ota_mark_app_valid_cancel_rollback();
        _pendingVerify = false;
        Serial.println("[OTA] Neue Firmware bestaetigt.");
        EventLog::instance().log("SYS", "ok", "OTA: Firmware " + String(FIRMWARE_VERSION) + " bestaetigt");
        return;
    }

    // WLAN war konfiguriert, aber die neue Firmware kommt nicht ins Netz -> vorherige Version booten,
    // damit der Observer remote erreichbar bleibt.
    Serial.println("[OTA] Neue Firmware ohne WLAN-Verbindung -> Rollback auf vorherige Version.");
    Serial.flush();
    esp_ota_mark_app_invalid_rollback_and_reboot();
}

bool OtaManager::isBusy() const {
    const State s = _state.load();
    return s == State::CHECKING || s == State::DOWNLOADING || s == State::UPLOADING || s == State::SUCCESS;
}

void OtaManager::setState(State s, const String& msg) {
    std::lock_guard<std::mutex> lock(_mutex);
    _state = s;
    _message = msg;
}

void OtaManager::fail(const String& msg) {
    Serial.printf("[OTA] Fehler: %s\n", msg.c_str());
    EventLog::instance().log("SYS", "error", "OTA: " + msg);
    setState(State::ERROR, msg);
}

void OtaManager::finishSuccess(const String& msg) {
    Serial.printf("[OTA] %s\n", msg.c_str());
    EventLog::instance().log("SYS", "ok", "OTA: " + msg);
    setState(State::SUCCESS, msg);
    if (_requestReboot) {
        _requestReboot();
    }
}

// ---------------------------------------------------------------------------
// Flash-Writer
// ---------------------------------------------------------------------------

bool OtaManager::writerBegin(size_t expectedSize, bool force, String& err) {
    if (!_supported) {
        err = "OTA auf diesem Board nicht verfuegbar (Partitionstabelle ohne 2. App-Slot, einmalig per USB flashen)";
        return false;
    }
    _targetPartition = esp_ota_get_next_update_partition(nullptr);
    if (!_targetPartition) {
        err = "Keine OTA-Zielpartition gefunden";
        return false;
    }
    if (expectedSize > 0 && expectedSize > _targetPartition->size) {
        err = "Image zu gross (" + String(expectedSize) + " B > " + String(_targetPartition->size) + " B Partition)";
        return false;
    }
    const esp_err_t e = esp_ota_begin(_targetPartition, OTA_WITH_SEQUENTIAL_WRITES, &_otaHandle);
    if (e != ESP_OK) {
        err = String("esp_ota_begin: ") + esp_err_to_name(e);
        _otaHandle = 0;
        return false;
    }
    _bytesWritten = 0;
    _bytesTotal = static_cast<uint32_t>(expectedSize);
    _force = force;
    _headerChecked = false;
    _markerFound = false;
    _markerMismatch = false;
    _markerEnv = "";
    _markerVersion = "";
    _scanTail = "";
    return true;
}

void OtaManager::scanBoardMarker(const uint8_t* data, size_t len) {
    if (_markerFound) return;
    // Nadel zur Laufzeit zusammensetzen, damit sie nicht selbst als Literal im Image steht.
    static String needle;
    if (needle.isEmpty()) {
        needle = "CMOBS";
        needle += "-ENV:";
    }
    // Ende des vorherigen Chunks + aktuellen Chunk durchsuchen (Marker kann Chunkgrenzen ueberspannen)
    String window = _scanTail;
    window.reserve(_scanTail.length() + len);
    for (size_t i = 0; i < len; ++i) {
        window += static_cast<char>(data[i] == 0 ? 0x01 : data[i]);
    }
    int pos = window.indexOf(needle);
    while (pos >= 0) {
        // Format: <needle><env>#VER:<version>#   (aeltere Builds: nur <needle><env>#)
        String env;
        size_t i = pos + needle.length();
        bool terminated = false;
        bool truncated = false;
        for (; i < window.length() && env.length() < 40; ++i) {
            const char c = window.charAt(i);
            if (c == '#') { terminated = true; break; }
            if (!(isalnum(static_cast<unsigned char>(c)) || c == '_')) break;
            env += c;
        }
        if (i >= window.length()) truncated = true;

        String version;
        if (terminated && !env.isEmpty()) {
            static const char VER_TAG[] = "VER:";
            size_t j = i + 1;
            size_t k = 0;
            while (k < 4 && j + k < window.length() && window.charAt(j + k) == VER_TAG[k]) ++k;
            if (k < 4 && j + k >= window.length()) {
                truncated = true;  // "VER:" evtl. im naechsten Chunk
            } else if (k == 4) {
                bool verTerminated = false;
                for (j += 4; j < window.length() && version.length() < 48; ++j) {
                    const char c = window.charAt(j);
                    if (c == '#') { verTerminated = true; break; }
                    if (!(isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_' || c == '+')) break;
                    version += c;
                }
                if (!verTerminated) {
                    if (j >= window.length()) truncated = true;
                    version = "";
                }
            }
            if (!truncated) {
                _markerFound = true;
                _markerEnv = env;
                _markerVersion = version;
                _markerMismatch = (env != OTA_ENV_NAME);
                return;
            }
        }
        if (truncated) break;  // abgeschnitten -> mit naechstem Chunk erneut pruefen
        pos = window.indexOf(needle, pos + 1);
    }
    const size_t keep = needle.length() + 120;
    _scanTail = window.length() > keep ? window.substring(window.length() - keep) : window;
}

bool OtaManager::writerWrite(const uint8_t* data, size_t len, String& err) {
    if (!_otaHandle) {
        err = "Kein OTA-Vorgang aktiv";
        return false;
    }
    if (!_headerChecked) {
        if (len < sizeof(esp_image_header_t)) {
            err = "Erster Datenblock zu klein";
            return false;
        }
        const auto* hdr = reinterpret_cast<const esp_image_header_t*>(data);
        if (hdr->magic != ESP_IMAGE_HEADER_MAGIC) {
            err = "Keine ESP32-Firmware (falsche Datei? Bitte die *.ota-Datei bzw. firmware.bin verwenden, nicht das Merged-Image)";
            return false;
        }
        if (hdr->chip_id != CHIP_ID_ESP32S3) {
            err = "Firmware ist nicht fuer ESP32-S3 gebaut";
            return false;
        }
        _headerChecked = true;
    }
    scanBoardMarker(data, len);
    const esp_err_t e = esp_ota_write(_otaHandle, data, len);
    if (e != ESP_OK) {
        err = String("Flash-Schreibfehler: ") + esp_err_to_name(e);
        return false;
    }
    _bytesWritten += len;
    return true;
}

bool OtaManager::writerEnd(String& err) {
    if (!_otaHandle) {
        err = "Kein OTA-Vorgang aktiv";
        return false;
    }
    if (!_force) {
        if (!_markerFound) {
            writerAbort();
            err = "Keine CarinthiaMesh-Observer-Firmware erkannt (Board-Kennung fehlt). Nur mit 'Board-Pruefung ueberspringen' installierbar.";
            return false;
        }
        if (_markerMismatch) {
            writerAbort();
            err = "Firmware ist fuer Board '" + _markerEnv + "', dieses Geraet ist '" OTA_ENV_NAME "'";
            return false;
        }
    }
    esp_err_t e = esp_ota_end(_otaHandle);  // prueft Image-Struktur + SHA256
    _otaHandle = 0;
    if (e != ESP_OK) {
        err = e == ESP_ERR_OTA_VALIDATE_FAILED ? String("Image-Validierung fehlgeschlagen (unvollstaendig/beschaedigt)")
                                               : String("esp_ota_end: ") + esp_err_to_name(e);
        return false;
    }
    // Version des neuen Images merken, damit sie nach einem evtl. Rollback angezeigt werden kann
    Preferences prefs;
    if (prefs.begin(NVS_NAMESPACE, false)) {
        prefs.putString(NVS_KEY_PENDING_VERSION, _markerVersion);
        prefs.end();
    }
    e = esp_ota_set_boot_partition(_targetPartition);
    if (e != ESP_OK) {
        err = String("Boot-Partition setzen fehlgeschlagen: ") + esp_err_to_name(e);
        return false;
    }
    return true;
}

void OtaManager::writerAbort() {
    if (_otaHandle) {
        esp_ota_abort(_otaHandle);
        _otaHandle = 0;
    }
}

// ---------------------------------------------------------------------------
// Upload
// ---------------------------------------------------------------------------

bool OtaManager::uploadBegin(size_t total, bool force, String& err) {
    if (isBusy()) {
        err = "Es laeuft bereits ein Update";
        return false;
    }
    if (!writerBegin(total, force, err)) {
        fail(err);
        return false;
    }
    setState(State::UPLOADING, "Firmware wird hochgeladen...");
    EventLog::instance().log("SYS", "info", "OTA: Upload gestartet (" + String(total) + " B)");
    return true;
}

bool OtaManager::uploadWrite(const uint8_t* data, size_t len, String& err) {
    if (_state.load() != State::UPLOADING) {
        err = "Kein Upload aktiv";
        return false;
    }
    if (!writerWrite(data, len, err)) {
        writerAbort();
        fail(err);
        return false;
    }
    return true;
}

bool OtaManager::uploadEnd(String& err) {
    if (_state.load() != State::UPLOADING) {
        err = "Kein Upload aktiv";
        return false;
    }
    if (!writerEnd(err)) {
        fail(err);
        return false;
    }
    finishSuccess("Upload erfolgreich (" + String(_bytesWritten.load()) + " B), Neustart...");
    return true;
}

void OtaManager::uploadAbort(const String& reason) {
    if (_state.load() != State::UPLOADING) return;
    writerAbort();
    fail(reason);
}

// ---------------------------------------------------------------------------
// Online-Update (Release-Check + Download)
// ---------------------------------------------------------------------------

bool OtaManager::startCheck(String& err) {
    if (isBusy()) {
        err = "Es laeuft bereits ein Update";
        return false;
    }
    setState(State::CHECKING, "Suche nach Updates...");
    if (xTaskCreatePinnedToCore(checkTaskEntry, "ota_check", 10240, this, 1, nullptr, 1) != pdPASS) {
        err = "Task konnte nicht gestartet werden";
        setState(State::ERROR, err);
        return false;
    }
    return true;
}

bool OtaManager::startInstall(String& err) {
    if (isBusy()) {
        err = "Es laeuft bereits ein Update";
        return false;
    }
    if (!_supported) {
        err = "OTA auf diesem Board nicht verfuegbar";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_release.valid || _release.assetUrl.isEmpty()) {
            err = "Kein installierbares Release bekannt. Bitte zuerst nach Updates suchen.";
            return false;
        }
    }
    setState(State::DOWNLOADING, "Download wird gestartet...");
    if (xTaskCreatePinnedToCore(installTaskEntry, "ota_install", 10240, this, 1, nullptr, 1) != pdPASS) {
        err = "Task konnte nicht gestartet werden";
        setState(State::ERROR, err);
        return false;
    }
    return true;
}

void OtaManager::checkTaskEntry(void* arg) {
    static_cast<OtaManager*>(arg)->runCheck();
    vTaskDelete(nullptr);
}

void OtaManager::installTaskEntry(void* arg) {
    static_cast<OtaManager*>(arg)->runInstall();
    vTaskDelete(nullptr);
}

void OtaManager::runCheck() {
    ReleaseInfo info;
    String err;
    if (!fetchRelease(info, err)) {
        fail("Update-Pruefung fehlgeschlagen: " + err);
        return;
    }
    String msg;
    if (info.assetUrl.isEmpty()) {
        msg = "Release " + info.tag + " enthaelt kein OTA-Image fuer " OTA_ENV_NAME;
    } else if (compareVersions(info.tag, FW_VERSION) > 0) {
        msg = "Update verfuegbar: " + info.tag;
    } else if (info.tag != FW_VERSION && compareVersions(info.tag, FW_VERSION) == 0) {
        msg = "Neuestes Release: " + info.tag + " (installiert: " FW_VERSION ")";
    } else {
        msg = "Firmware ist aktuell (" + info.tag + ")";
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _release = info;
    }
    Serial.printf("[OTA] %s\n", msg.c_str());
    setState(State::IDLE, msg);
}

void OtaManager::runInstall() {
    String url;
    String tag;
    uint32_t size = 0;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        url = _release.assetUrl;
        tag = _release.tag;
        size = _release.assetSize;
    }
    EventLog::instance().log("SYS", "info", "OTA: Download " + tag + " gestartet");
    String err;
    if (!downloadAndFlash(url, size, err)) {
        writerAbort();
        fail("Online-Update fehlgeschlagen: " + err);
        return;
    }
    finishSuccess("Update auf " + tag + " installiert, Neustart...");
}

bool OtaManager::fetchRelease(ReleaseInfo& out, String& err) {
    const String url = _configManager.getConfig().otaUrl;
    esp_http_client_handle_t client = createClient(url);
    if (!client) {
        err = "HTTP-Client konnte nicht erstellt werden";
        return false;
    }
    esp_http_client_set_header(client, "Accept", "application/vnd.github+json");

    int64_t contentLength = -1;
    if (!openWithRedirects(client, contentLength, err)) {
        esp_http_client_cleanup(client);
        return false;
    }

    JsonDocument filter;
    filter["tag_name"] = true;
    filter["name"] = true;
    filter["body"] = true;
    filter["html_url"] = true;
    filter["assets"][0]["name"] = true;
    filter["assets"][0]["browser_download_url"] = true;
    filter["assets"][0]["size"] = true;

    JsonDocument doc;
    HttpStreamReader reader(client);
    const DeserializationError jerr = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    if (jerr) {
        err = String("Release-JSON ungueltig: ") + jerr.c_str();
        return false;
    }

    out.tag = doc["tag_name"] | "";
    if (out.tag.isEmpty()) {
        err = "Antwort enthaelt kein 'tag_name'";
        return false;
    }
    out.name = doc["name"] | "";
    out.notes = doc["body"] | "";
    if (out.notes.length() > MAX_NOTES_CHARS) {
        out.notes = out.notes.substring(0, MAX_NOTES_CHARS) + "\n...";
    }
    out.htmlUrl = doc["html_url"] | "";

    // Erwartetes Asset: carinthiamesh-observer-<env>-<tag>.ota
    // Bewusst KEINE .bin-Endung: der Web-Flasher (health-addon) waehlt jedes .bin-Asset, dessen Name
    // den Board-Namen enthaelt, und wuerde sonst ggf. das App-Image statt des Merged-Images an 0x0 flashen.
    const String prefix = String("carinthiamesh-observer-") + OTA_ENV_NAME + "-";
    for (JsonObjectConst a : doc["assets"].as<JsonArrayConst>()) {
        const String name = a["name"] | "";
        if (name.startsWith(prefix) && name.endsWith(".ota")) {
            out.assetName = name;
            out.assetUrl = a["browser_download_url"] | "";
            out.assetSize = a["size"] | 0;
            break;
        }
    }
    if (!out.assetUrl.isEmpty() && !out.assetUrl.startsWith("https://")) {
        out.assetUrl = "";  // nur HTTPS-Downloads zulassen
    }
    out.checkedEpoch = time(nullptr);
    out.valid = true;
    return true;
}

bool OtaManager::downloadAndFlash(const String& url, uint32_t expectedSize, String& err) {
    esp_http_client_handle_t client = createClient(url);
    if (!client) {
        err = "HTTP-Client konnte nicht erstellt werden";
        return false;
    }
    esp_http_client_set_header(client, "Accept", "application/octet-stream");

    int64_t contentLength = -1;
    if (!openWithRedirects(client, contentLength, err)) {
        esp_http_client_cleanup(client);
        return false;
    }
    const size_t total = contentLength > 0 ? static_cast<size_t>(contentLength) : expectedSize;

    // Release-Assets sind Board-spezifisch benannt -> Board-Kennung trotzdem pruefen (force=false)
    if (!writerBegin(total, false, err)) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    setState(State::DOWNLOADING, "Firmware wird heruntergeladen...");

    static uint8_t buf[2048];
    bool ok = true;
    while (true) {
        const int r = esp_http_client_read(client, reinterpret_cast<char*>(buf), sizeof(buf));
        if (r < 0) {
            err = "Lesefehler beim Download";
            ok = false;
            break;
        }
        if (r == 0) {
            if (esp_http_client_is_complete_data_received(client)) break;
            if (total > 0 && _bytesWritten.load() >= total) break;
            err = "Verbindung waehrend des Downloads abgebrochen";
            ok = false;
            break;
        }
        if (!writerWrite(buf, static_cast<size_t>(r), err)) {
            ok = false;
            break;
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (!ok) {
        writerAbort();
        return false;
    }
    if (total > 0 && _bytesWritten.load() != total) {
        writerAbort();
        err = "Download unvollstaendig (" + String(_bytesWritten.load()) + "/" + String(total) + " B)";
        return false;
    }
    return writerEnd(err);
}

// ---------------------------------------------------------------------------

int OtaManager::compareVersions(const String& a, const String& b) {
    int va[3];
    int vb[3];
    if (!parseVersion(a, va) || !parseVersion(b, vb)) return 0;
    for (int i = 0; i < 3; ++i) {
        if (va[i] != vb[i]) return va[i] < vb[i] ? -1 : 1;
    }
    return 0;
}

void OtaManager::toJson(JsonObject out) const {
    std::lock_guard<std::mutex> lock(_mutex);
    const State s = _state.load();
    out["supported"] = _supported;
    out["state"] = stateName(s);
    out["message"] = _message;
    out["bytes_written"] = _bytesWritten.load();
    out["bytes_total"] = _bytesTotal.load();
    if (_bytesTotal.load() > 0) {
        out["progress_pct"] = static_cast<uint8_t>(std::min<uint64_t>(100, (uint64_t)_bytesWritten.load() * 100 / _bytesTotal.load()));
    } else {
        out["progress_pct"] = nullptr;
    }
    out["current_version"] = FW_VERSION;
    out["board_env"] = OTA_ENV_NAME;
    out["running_partition"] = _runningPartition;
    out["pending_verify"] = _pendingVerify;
    out["rolled_back"] = _rolledBack;
    if (_rolledBack) out["rolled_back_version"] = _rolledBackVersion;
    out["password_set"] = _configManager.hasOtaPassword();
    out["ota_url"] = _configManager.getConfig().otaUrl;
    out["default_ota_url"] = DEFAULT_OTA_URL;

    if (_release.valid) {
        JsonObject r = out["latest"].to<JsonObject>();
        r["tag"] = _release.tag;
        r["name"] = _release.name;
        r["notes"] = _release.notes;
        r["html_url"] = _release.htmlUrl;
        r["asset_name"] = _release.assetName;
        r["asset_size"] = _release.assetSize;
        r["installable"] = !_release.assetUrl.isEmpty();
        r["newer"] = compareVersions(_release.tag, FW_VERSION) > 0;
        r["checked_epoch"] = static_cast<int64_t>(_release.checkedEpoch);
    } else {
        out["latest"] = nullptr;
    }
}
