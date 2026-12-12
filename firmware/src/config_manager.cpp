#include "config_manager.h"

#include <ArduinoJson.h>
#include <Ed25519.h>
#include <LittleFS.h>
#include <esp_idf_version.h>
#include <esp_random.h>
#include <esp_system.h>
#include <mbedtls/sha256.h>

String ConfigManager::defaultNodeName() {
    const uint64_t mac = ESP.getEfuseMac();
    const uint8_t b4 = static_cast<uint8_t>((mac >> 32) & 0xFF);
    const uint8_t b5 = static_cast<uint8_t>((mac >> 40) & 0xFF);
    char buf[24];
    snprintf(buf, sizeof(buf), "CM-Observer-%02X%02X", b4, b5);
    return String(buf);
}

void ConfigManager::applyFactoryDefaults() {
    _config = ObserverConfig{};
    _config.nodeName = defaultNodeName();
    _config.iata = "KLU";
    _config.ownerPublicKey = "";
    _config.corescopeUrl = "https://map.carinthiamesh.com";

    MqttBrokerConfig cm;
    cm.enabled = true;
    cm.name = "CarinthiaMesh";
    cm.iata = "";
    cm.host = "mqtt.carinthiamesh.com";
    cm.port = 443;
    cm.transport = "websockets";
    cm.wsPath = "/";
    cm.keepalive = 60;
    cm.useTls = true;
    cm.verifyTls = true;  // Zertifikatspruefung aktiviert (ESP-IDF Root-CA-Bundle)
    cm.user = "klu-user";
    cm.pass = "816c]EF0\"ly?";
    cm.pubPackets = true;
    cm.pubStatus = true;
    cm.pubHealth = true;

    _config.mqttBrokers.clear();
    _config.mqttBrokers.push_back(std::move(cm));
}

bool ConfigManager::begin() {
    if (!LittleFS.begin(true)) {
        Serial.println("[CONFIG] FEHLER: LittleFS konnte nicht gemountet werden.");
        _fsMounted = false;
        applyFactoryDefaults();
        return false;
    }
    _fsMounted = true;
    Serial.println("[CONFIG] LittleFS gemountet.");

    bool needsSave = false;
    if (LittleFS.exists(CONFIG_PATH)) {
        if (!load()) {
            Serial.println("[CONFIG] /config.json ungueltig - verwende Factory-Defaults.");
            applyFactoryDefaults();
            needsSave = true;
        }
    } else {
        Serial.println("[CONFIG] Keine /config.json gefunden - initialisiere CarinthiaMesh-Defaults.");
        applyFactoryDefaults();
        needsSave = true;
    }

    if (_config.nodeName.isEmpty()) {
        _config.nodeName = defaultNodeName();
        needsSave = true;
    }

    if (!hasValidKeypair()) {
        Serial.println("[CONFIG] Kein gueltiges Ed25519-Keypair gefunden - generiere neues Keypair...");
        if (generateKeypair()) {
            needsSave = true;
        }
    }

    if (needsSave) {
        save();
    }

    return true;
}

bool ConfigManager::load() {
    if (!_fsMounted) {
        return false;
    }

    File file = LittleFS.open(CONFIG_PATH, "r");
    if (!file) {
        Serial.println("[CONFIG] Konnte /config.json nicht oeffnen.");
        return false;
    }

    String content = file.readString();
    file.close();

    if (content.isEmpty()) {
        Serial.println("[CONFIG] /config.json ist leer.");
        return false;
    }

    bool ok = fromJson(content, true);
    if (ok) {
        Serial.printf("[CONFIG] Konfiguration geladen: Node=%s, IATA=%s, Brokers=%u, Repeaters=%u\n",
                      _config.nodeName.c_str(),
                      _config.iata.c_str(),
                      static_cast<unsigned>(_config.mqttBrokers.size()),
                      static_cast<unsigned>(_config.repeaters.size()));
    }
    return ok;
}

bool ConfigManager::save() const {
    if (!_fsMounted) {
        return false;
    }

    String serialized = toJson(true, true);

    // Atomares Schreiben ueber temporaere Datei
    File tmp = LittleFS.open(CONFIG_TMP_PATH, "w");
    if (!tmp) {
        Serial.println("[CONFIG] FEHLER: Konnte /config.json.tmp nicht oeffnen.");
        return false;
    }

    size_t written = tmp.print(serialized);
    tmp.flush();
    tmp.close();

    if (written != serialized.length()) {
        Serial.println("[CONFIG] FEHLER: Unvollstaendiger Schreibvorgang in /config.json.tmp.");
        LittleFS.remove(CONFIG_TMP_PATH);
        return false;
    }

    if (LittleFS.exists(CONFIG_PATH)) {
        LittleFS.remove(CONFIG_PATH);
    }
    if (!LittleFS.rename(CONFIG_TMP_PATH, CONFIG_PATH)) {
        Serial.println("[CONFIG] FEHLER: Konnte /config.json.tmp nicht nach /config.json umbenennen.");
        return false;
    }

    Serial.printf("[CONFIG] Konfiguration atomar gespeichert (%u Bytes).\n", static_cast<unsigned>(written));
    return true;
}

bool ConfigManager::generateKeypair() {
    uint8_t privBytes[32];
    uint8_t pubBytes[32];

    esp_fill_random(privBytes, sizeof(privBytes));
    Ed25519::derivePublicKey(pubBytes, privBytes);

    _config.privateKey = bytesToHex(privBytes, sizeof(privBytes));
    _config.publicKey = bytesToHex(pubBytes, sizeof(pubBytes));

    memset(privBytes, 0, sizeof(privBytes));

    Serial.printf("[CRYPTO] Neues Ed25519-Keypair generiert. Public Key: %s\n",
                  _config.publicKey.c_str());
    return true;
}

bool ConfigManager::hasValidKeypair() const {
    return isValidHex(_config.privateKey, 64) && isValidHex(_config.publicKey, 64);
}

bool ConfigManager::hasValidWifi() const {
    return !_config.wifiSsid.isEmpty();
}

bool ConfigManager::hasValidMqtt() const {
    for (const auto& b : _config.mqttBrokers) {
        if (b.enabled && !b.host.isEmpty() && b.port > 0) {
            return true;
        }
    }
    return false;
}

ObserverConfig& ConfigManager::getConfig() {
    return _config;
}

const ObserverConfig& ConfigManager::getConfig() const {
    return _config;
}

String ConfigManager::resolveTopic(const String& topicTemplate, const String& iataOverride) const {
    String resolved = topicTemplate;
    String effIata = normalizeIata(iataOverride);
    if (effIata.isEmpty()) {
        effIata = _config.iata.isEmpty() ? String("KLU") : _config.iata;
    }
    const String pubKeyVal = _config.publicKey.isEmpty() ? _config.nodeName : _config.publicKey;

    resolved.replace("{IATA}", effIata);
    resolved.replace("{PUBLIC_KEY}", pubKeyVal);

    while (resolved.endsWith("/") && resolved.length() > 1) {
        resolved.remove(resolved.length() - 1);
    }
    return resolved;
}

String ConfigManager::getResolvedStatusTopic(const String& iataOverride) const {
    return resolveTopic(_config.statusTopic, iataOverride);
}

String ConfigManager::getResolvedPacketsTopic(const String& iataOverride) const {
    return resolveTopic(_config.packetsTopic, iataOverride);
}

String ConfigManager::getResolvedHealthTopic() const {
    return resolveTopic(_config.healthTopic);
}

bool ConfigManager::isValidHex(const String& str, size_t expectedLen) {
    if (str.length() != expectedLen) {
        return false;
    }
    for (size_t i = 0; i < expectedLen; ++i) {
        if (!isxdigit(static_cast<unsigned char>(str.charAt(i)))) {
            return false;
        }
    }
    return true;
}

bool ConfigManager::isValidHop2Byte(const String& hop) {
    return isValidHex(hop, 4);
}

void ConfigManager::parseTransportAndTls(const String& rawTransport, String& outTransport, bool& outDefaultTls) {
    String t = rawTransport;
    t.trim();
    t.toLowerCase();
    if (t == "wss") {
        outTransport = "websockets";
        outDefaultTls = true;
    } else if (t == "ws" || t == "websockets" || t == "websocket") {
        outTransport = "websockets";
        outDefaultTls = false;
    } else if (t == "tls" || t == "mqtts" || t == "ssl") {
        outTransport = "tcp";
        outDefaultTls = true;
    } else {
        outTransport = "tcp";
        outDefaultTls = false;
    }
}

String ConfigManager::normalizeIata(const String& raw) {
    String s = raw;
    s.trim();
    s.toUpperCase();
    if (s.length() > 8) {
        s = s.substring(0, 8);
    }
    return s;
}

String ConfigManager::normalizeWsPath(const String& raw) {
    String p = raw;
    p.trim();
    if (p.isEmpty()) {
        return "/";
    }
    if (!p.startsWith("/")) {
        p = "/" + p;
    }
    return p;
}

String ConfigManager::normalizeScreensaver(const String& raw) {
    String s = raw;
    s.trim();
    s.toLowerCase();
    if (s == "dotwave" || s == "terrain" || s == "torus" || s == "plasma" ||
        s == "eyes" || s == "matrix" || s == "life" ||
        s == "stars" || s == "warp" || s == "radar" || s == "bounce" || s == "off") {
        return s;
    }
    return "dotwave";
}

String ConfigManager::normalizeLedMode(const String& raw) {
    String m = raw;
    m.trim();
    m.toLowerCase();
    if (m == "fade" || m == "blink" || m == "off") {
        return m;
    }
    return "fade";
}

float ConfigManager::normalizeScreensaverSpeed(float raw) {
    if (isnan(raw) || isinf(raw) || raw <= 0.0f) {
        return 0.5f;
    }
    if (raw < 0.2f) return 0.2f;
    if (raw > 2.0f) return 2.0f;
    return raw;
}

String ConfigManager::bytesToHex(const uint8_t* data, size_t len) {
    static constexpr char HEX_CHARS[] = "0123456789ABCDEF";
    String out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out += HEX_CHARS[(data[i] >> 4) & 0x0F];
        out += HEX_CHARS[data[i] & 0x0F];
    }
    return out;
}

String ConfigManager::toJson(bool includePrivateKey, bool forStorage) const {
    JsonDocument doc;

    doc["node_name"] = _config.nodeName;
    doc["iata"] = _config.iata;
    doc["owner_public_key"] = _config.ownerPublicKey;
    doc["public_key"] = _config.publicKey;
    doc["corescope_url"] = _config.corescopeUrl;
    doc["display_autorotate"] = _config.displayAutorotate;
    doc["display_idle_timeout_s"] = _config.displayIdleTimeoutS;
    doc["display_screensaver"] = _config.displayScreensaver;
    doc["screensaver_speed"] = _config.screensaverSpeed;
    doc["display_brightness"] = _config.displayBrightness;
    doc["display_flip"] = _config.displayFlip;
    doc["led_enabled"] = _config.ledEnabled;
    doc["led_mode"] = _config.ledMode;
    doc["led_brightness"] = _config.ledBrightness;

    doc["status_topic"] = _config.statusTopic;
    doc["packets_topic"] = _config.packetsTopic;
    doc["health_topic"] = _config.healthTopic;

    if (includePrivateKey) {
        doc["private_key"] = _config.privateKey;
    }

    doc["ota_url"] = _config.otaUrl;
    doc["ota_password_set"] = !_config.otaPasswordHash.isEmpty();
    doc["lora_tx_power"] = _config.loraTxPowerDbm;
    doc["lora_lna_enabled"] = _config.loraLnaEnabled;
    if (forStorage) {
        doc["ota_password_hash"] = _config.otaPasswordHash;
    }

    JsonObject wifi = doc["wifi"].to<JsonObject>();
    wifi["ssid"] = _config.wifiSsid;
    wifi["password"] = _config.wifiPass;

    JsonArray brokers = doc["mqtt_brokers"].to<JsonArray>();
    for (const auto& b : _config.mqttBrokers) {
        JsonObject bo = brokers.add<JsonObject>();
        bo["enabled"] = b.enabled;
        bo["name"] = b.name;
        bo["iata"] = b.iata;
        bo["host"] = b.host;
        bo["port"] = b.port;
        bo["transport"] = b.transport;
        bo["ws_path"] = b.wsPath;
        bo["keepalive"] = b.keepalive;
        bo["use_tls"] = b.useTls;
        bo["verify_tls"] = b.verifyTls;
        bo["skip_cert_verify"] = !b.verifyTls;
        bo["user"] = b.user;
        bo["pass"] = b.pass;
        bo["pub_packets"] = b.pubPackets;
        bo["pub_status"] = b.pubStatus;
        bo["pub_health"] = b.pubHealth;
    }

    JsonArray repeaters = doc["repeaters"].to<JsonArray>();
    for (const auto& rep : _config.repeaters) {
        JsonObject r = repeaters.add<JsonObject>();
        r["name"] = rep.name;
        r["pubkey"] = rep.pubkey;
        r["admin_pass"] = rep.adminPass;
        r["enabled"] = rep.enabled;

        JsonArray pathArr = r["path"].to<JsonArray>();
        for (const auto& hop : rep.path) {
            pathArr.add(hop);
        }
    }

    String output;
    serializeJson(doc, output);
    return output;
}

bool ConfigManager::fromJson(const String& jsonStr, bool fromStorage) {
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, jsonStr);
    if (err || !doc.is<JsonObject>()) {
        Serial.printf("[CONFIG] JSON-Parse-Fehler: %s\n", err ? err.c_str() : "Kein JSON-Objekt");
        return false;
    }

    ObserverConfig parsed;

    String rawName = !doc["node_name"].isNull() ? String(doc["node_name"] | "") : String(doc["observer_name"] | "");
    rawName.trim();
    parsed.nodeName = rawName.isEmpty() ? defaultNodeName() : rawName;

    String rawIata = !doc["iata"].isNull() ? String(doc["iata"] | "KLU") : String(doc["iata_code"] | "KLU");
    rawIata.trim();
    rawIata.toUpperCase();
    parsed.iata = rawIata.isEmpty() ? String("KLU") : rawIata;

    parsed.ownerPublicKey = doc["owner_public_key"] | "";
    parsed.ownerPublicKey.trim();
    parsed.ownerPublicKey.toUpperCase();

    parsed.corescopeUrl = doc["corescope_url"] | "https://map.carinthiamesh.com";
    parsed.corescopeUrl.trim();
    while (parsed.corescopeUrl.endsWith("/")) {
        parsed.corescopeUrl.remove(parsed.corescopeUrl.length() - 1);
    }
    if (parsed.corescopeUrl.isEmpty()) {
        parsed.corescopeUrl = "https://map.carinthiamesh.com";
    }

    parsed.displayAutorotate = doc["display_autorotate"] | _config.displayAutorotate;
    parsed.displayIdleTimeoutS = doc["display_idle_timeout_s"] | _config.displayIdleTimeoutS;
    if (!doc["display_screensaver"].isNull()) {
        parsed.displayScreensaver = normalizeScreensaver(doc["display_screensaver"] | "dotwave");
    } else {
        parsed.displayScreensaver = _config.displayScreensaver;
    }
    if (!doc["screensaver_speed"].isNull()) {
        parsed.screensaverSpeed = normalizeScreensaverSpeed(doc["screensaver_speed"] | 0.5f);
    } else {
        parsed.screensaverSpeed = _config.screensaverSpeed;
    }
    int rawBright = doc["display_brightness"] | static_cast<int>(_config.displayBrightness);
    if (rawBright < 1) rawBright = 1;
    if (rawBright > 255) rawBright = 255;
    parsed.displayBrightness = static_cast<uint8_t>(rawBright);
    parsed.displayFlip = doc["display_flip"] | _config.displayFlip;
    parsed.ledEnabled = doc["led_enabled"] | _config.ledEnabled;
    if (!doc["led_mode"].isNull()) {
        parsed.ledMode = normalizeLedMode(doc["led_mode"] | "fade");
    } else {
        parsed.ledMode = parsed.ledEnabled ? _config.ledMode : String("off");
    }
    int rawLedBright = doc["led_brightness"] | static_cast<int>(_config.ledBrightness);
    if (rawLedBright < 10) rawLedBright = 10;
    if (rawLedBright > 255) rawLedBright = 255;
    parsed.ledBrightness = static_cast<uint8_t>(rawLedBright);

    int rawTxPwr = doc["lora_tx_power"] | static_cast<int>(_config.loraTxPowerDbm);
    if (rawTxPwr < LORA_MIN_TX_POWER_DBM) rawTxPwr = LORA_MIN_TX_POWER_DBM;
    if (rawTxPwr > LORA_MAX_TX_POWER_DBM) rawTxPwr = LORA_MAX_TX_POWER_DBM;
    parsed.loraTxPowerDbm = static_cast<int8_t>(rawTxPwr);
    parsed.loraLnaEnabled = doc["lora_lna_enabled"] | _config.loraLnaEnabled;

    // OTA-Einstellungen: aus /config.json laden, bei Web-API-Payloads (POST/Import) immer beibehalten
    if (fromStorage) {
        parsed.otaPasswordHash = doc["ota_password_hash"] | "";
        String url = doc["ota_url"] | DEFAULT_OTA_URL;
        url.trim();
        parsed.otaUrl = isValidOtaUrl(url) ? url : String(DEFAULT_OTA_URL);
    } else {
        parsed.otaPasswordHash = _config.otaPasswordHash;
        parsed.otaUrl = _config.otaUrl;
    }

    // Bestehendes Keypair beibehalten, wenn im API-Payload kein private_key mitgesendet wurde
    String incomingPriv = doc["private_key"] | "";
    incomingPriv.trim();
    incomingPriv.toUpperCase();
    String incomingPub = doc["public_key"] | "";
    incomingPub.trim();
    incomingPub.toUpperCase();

    if (isValidHex(incomingPriv, 64)) {
        parsed.privateKey = incomingPriv;
    } else {
        parsed.privateKey = _config.privateKey;
    }

    if (isValidHex(incomingPub, 64)) {
        parsed.publicKey = incomingPub;
    } else {
        parsed.publicKey = _config.publicKey;
    }

    JsonObjectConst wifi = doc["wifi"];
    if (!wifi.isNull()) {
        parsed.wifiSsid = wifi["ssid"] | "";
        parsed.wifiPass = wifi["password"] | "";
    } else {
        parsed.wifiSsid = doc["wifi_ssid"] | "";
        parsed.wifiPass = doc["wifi_pass"] | "";
    }

    // Topic-Templates (Top-Level oder Fallback aus altem mqtt-Objekt)
    JsonObjectConst legacyMqtt = doc["mqtt"];
    parsed.statusTopic = doc["status_topic"] | (legacyMqtt["status_topic"] | "meshcore/{IATA}/{PUBLIC_KEY}/status");
    parsed.statusTopic.trim();
    if (parsed.statusTopic.isEmpty()) {
        parsed.statusTopic = "meshcore/{IATA}/{PUBLIC_KEY}/status";
    }

    parsed.packetsTopic = doc["packets_topic"] | (legacyMqtt["packets_topic"] | "meshcore/{IATA}/{PUBLIC_KEY}/packets");
    parsed.packetsTopic.trim();
    if (parsed.packetsTopic.isEmpty()) {
        parsed.packetsTopic = "meshcore/{IATA}/{PUBLIC_KEY}/packets";
    }

    parsed.healthTopic = doc["health_topic"] | (legacyMqtt["health_topic"] | "carinthiamesh/health");
    parsed.healthTopic.trim();
    while (parsed.healthTopic.endsWith("/") && parsed.healthTopic.length() > 1) {
        parsed.healthTopic.remove(parsed.healthTopic.length() - 1);
    }
    if (parsed.healthTopic.isEmpty()) {
        parsed.healthTopic = "carinthiamesh/health";
    }

    // Multi-MQTT Broker Array (max. MAX_MQTT_BROKERS)
    JsonArrayConst brokersArr = doc["mqtt_brokers"];
    if (!brokersArr.isNull()) {
        for (JsonObjectConst bo : brokersArr) {
            if (parsed.mqttBrokers.size() >= MAX_MQTT_BROKERS) {
                break;
            }
            MqttBrokerConfig b;
            b.enabled = bo["enabled"] | true;
            b.name = bo["name"] | "";
            b.name.trim();
            if (b.name.isEmpty()) {
                b.name = "Broker-" + String(parsed.mqttBrokers.size() + 1);
            }
            b.iata = normalizeIata(bo["iata"] | "");
            b.host = bo["host"] | "";
            b.host.trim();
            b.port = bo["port"] | 1883;
            String rawProto = !bo["transport"].isNull() ? String(bo["transport"] | "tcp") : String(bo["protocol"] | "tcp");
            bool defaultTls = false;
            parseTransportAndTls(rawProto, b.transport, defaultTls);
            b.useTls = !bo["use_tls"].isNull() ? (bo["use_tls"] | false) : defaultTls;
            b.wsPath = normalizeWsPath(bo["ws_path"] | "/");
            b.keepalive = bo["keepalive"] | 60;
            if (b.keepalive < 5) b.keepalive = 60;
            if (!bo["verify_tls"].isNull()) {
                b.verifyTls = bo["verify_tls"] | true;
            } else if (!bo["skip_cert_verify"].isNull()) {
                b.verifyTls = !(bo["skip_cert_verify"] | false);
            } else if (!bo["verify_cert"].isNull()) {
                b.verifyTls = bo["verify_cert"] | true;
            } else {
                b.verifyTls = true;
            }
            b.user = bo["user"] | "";
            b.pass = bo["pass"] | (bo["password"] | "");
            b.pubPackets = bo["pub_packets"] | true;
            b.pubStatus = bo["pub_status"] | true;
            b.pubHealth = bo["pub_health"] | true;

            if (!b.host.isEmpty()) {
                parsed.mqttBrokers.push_back(std::move(b));
            }
        }
    } else {
        // Automatische Migration aus altem Single-Broker-Format (mqtt.* oder mqtt_host)
        String legacyHost = !legacyMqtt.isNull() ? String(legacyMqtt["host"] | "") : String(doc["mqtt_host"] | "");
        legacyHost.trim();
        if (!legacyHost.isEmpty()) {
            MqttBrokerConfig migrated;
            migrated.enabled = true;
            migrated.name = "CarinthiaMesh";
            migrated.host = legacyHost;
            migrated.port = !legacyMqtt.isNull() ? (legacyMqtt["port"] | 1883) : (doc["mqtt_port"] | 1883);
            bool migratedTls = false;
            parseTransportAndTls(!legacyMqtt.isNull() ? (legacyMqtt["transport"] | "tcp") : (doc["mqtt_transport"] | "tcp"),
                                 migrated.transport, migratedTls);
            migrated.useTls = (!legacyMqtt.isNull() && !legacyMqtt["use_tls"].isNull())
                                  ? (legacyMqtt["use_tls"] | false)
                                  : migratedTls;
            migrated.wsPath = normalizeWsPath(!legacyMqtt.isNull() ? (legacyMqtt["ws_path"] | "/") : (doc["mqtt_ws_path"] | "/"));
            migrated.keepalive = !legacyMqtt.isNull() ? (legacyMqtt["keepalive"] | 60) : (doc["mqtt_keepalive"] | 60);
            if (migrated.keepalive < 5) migrated.keepalive = 60;
            migrated.verifyTls = !legacyMqtt.isNull() ? !(legacyMqtt["skip_cert_verify"] | false) : true;
            migrated.user = !legacyMqtt.isNull() ? (legacyMqtt["user"] | "") : (doc["mqtt_user"] | "");
            migrated.pass = !legacyMqtt.isNull() ? (legacyMqtt["password"] | "") : (doc["mqtt_pass"] | "");
            migrated.pubPackets = true;
            migrated.pubStatus = true;
            migrated.pubHealth = true;
            parsed.mqttBrokers.push_back(std::move(migrated));
            Serial.printf("[CONFIG] Single-MQTT automatisch nach mqtt_brokers[0] migriert (%s:%u).\n",
                          legacyHost.c_str(), parsed.mqttBrokers[0].port);
        }
    }

    JsonArrayConst repeaters = doc["repeaters"];
    if (!repeaters.isNull()) {
        for (JsonObjectConst r : repeaters) {
            RepeaterConfig rep;
            rep.name = r["name"] | "";
            rep.name.trim();
            if (rep.name.isEmpty()) {
                continue;
            }
            rep.pubkey = r["pubkey"] | "";
            rep.pubkey.trim();
            rep.adminPass = r["admin_pass"] | "";
            rep.enabled = r["enabled"] | true;

            JsonArrayConst pathArr = r["path"];
            if (!pathArr.isNull()) {
                for (JsonVariantConst hop : pathArr) {
                    String h = hop.as<String>();
                    h.trim();
                    h.toUpperCase();
                    if (h.isEmpty()) {
                        continue;
                    }
                    if (!isValidHop2Byte(h)) {
                        Serial.printf("[CONFIG] Ungueltiger 2-Byte-Hop '%s' bei Repeater '%s' (exakt 4 Hex-Zeichen erforderlich).\n",
                                      h.c_str(), rep.name.c_str());
                        return false;
                    }
                    rep.path.push_back(h);
                }
            }
            parsed.repeaters.push_back(std::move(rep));
        }
    }

    _config = std::move(parsed);
    return true;
}

bool ConfigManager::mergeFromJson(const String& jsonStr, String& outError) {
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, jsonStr);
    if (err) {
        outError = String("JSON parse error: ") + err.c_str();
        return false;
    }
    if (!doc.is<JsonObject>()) {
        outError = "JSON root must be an object";
        return false;
    }

    // Teil- oder Voll-Merge auf Kopie anwenden (erst bei Erfolg uebernehmen)
    ObserverConfig merged = _config;

    if (!doc["node_name"].isNull() || !doc["observer_name"].isNull()) {
        String n = !doc["node_name"].isNull() ? String(doc["node_name"] | "") : String(doc["observer_name"] | "");
        n.trim();
        merged.nodeName = n.isEmpty() ? defaultNodeName() : n;
    }

    if (!doc["iata"].isNull() || !doc["iata_code"].isNull()) {
        String i = !doc["iata"].isNull() ? String(doc["iata"] | "") : String(doc["iata_code"] | "");
        i.trim();
        i.toUpperCase();
        if (!i.isEmpty()) merged.iata = i;
    }

    if (!doc["owner_public_key"].isNull()) {
        merged.ownerPublicKey = doc["owner_public_key"] | "";
        merged.ownerPublicKey.trim();
        merged.ownerPublicKey.toUpperCase();
    }

    if (!doc["corescope_url"].isNull()) {
        String u = doc["corescope_url"] | "";
        u.trim();
        while (u.endsWith("/")) u.remove(u.length() - 1);
        if (!u.isEmpty()) merged.corescopeUrl = u;
    }

    if (!doc["private_key"].isNull()) {
        String pk = doc["private_key"] | "";
        pk.trim();
        pk.toUpperCase();
        if (isValidHex(pk, 64)) merged.privateKey = pk;
    }

    if (!doc["public_key"].isNull()) {
        String pub = doc["public_key"] | "";
        pub.trim();
        pub.toUpperCase();
        if (isValidHex(pub, 64)) merged.publicKey = pub;
    }

    JsonObjectConst wifi = doc["wifi"];
    if (!wifi.isNull()) {
        if (!wifi["ssid"].isNull()) merged.wifiSsid = wifi["ssid"] | "";
        if (!wifi["password"].isNull()) merged.wifiPass = wifi["password"] | "";
    }
    if (!doc["wifi_ssid"].isNull()) merged.wifiSsid = doc["wifi_ssid"] | "";
    if (!doc["wifi_pass"].isNull()) merged.wifiPass = doc["wifi_pass"] | "";

    // USB-Serial (physischer Zugriff): OTA-Passwort setzen/zuruecksetzen ("" = entfernen) und Update-URL
    if (!doc["ota_url"].isNull()) {
        String url = doc["ota_url"] | "";
        url.trim();
        if (url.isEmpty()) url = DEFAULT_OTA_URL;
        if (!isValidOtaUrl(url)) {
            outError = "ota_url must start with https://";
            return false;
        }
        merged.otaUrl = url;
    }

    if (!doc["display_autorotate"].isNull()) merged.displayAutorotate = doc["display_autorotate"] | false;
    if (!doc["display_idle_timeout_s"].isNull()) merged.displayIdleTimeoutS = doc["display_idle_timeout_s"] | 60;
    if (!doc["display_screensaver"].isNull()) merged.displayScreensaver = normalizeScreensaver(doc["display_screensaver"] | "dotwave");
    if (!doc["screensaver_speed"].isNull()) merged.screensaverSpeed = normalizeScreensaverSpeed(doc["screensaver_speed"] | 0.5f);
    if (!doc["display_brightness"].isNull()) {
        int b = doc["display_brightness"] | 200;
        if (b < 1) b = 1;
        if (b > 255) b = 255;
        merged.displayBrightness = static_cast<uint8_t>(b);
    }
    if (!doc["display_flip"].isNull()) merged.displayFlip = doc["display_flip"] | false;
    if (!doc["led_enabled"].isNull()) merged.ledEnabled = doc["led_enabled"] | true;
    if (!doc["led_mode"].isNull()) merged.ledMode = normalizeLedMode(doc["led_mode"] | "fade");
    if (!doc["led_brightness"].isNull()) {
        int lb = doc["led_brightness"] | 140;
        if (lb < 10) lb = 10;
        if (lb > 255) lb = 255;
        merged.ledBrightness = static_cast<uint8_t>(lb);
    }
    if (!doc["lora_tx_power"].isNull()) {
        int pwr = doc["lora_tx_power"] | LORA_DEFAULT_TX_POWER_DBM;
        if (pwr < LORA_MIN_TX_POWER_DBM) pwr = LORA_MIN_TX_POWER_DBM;
        if (pwr > LORA_MAX_TX_POWER_DBM) pwr = LORA_MAX_TX_POWER_DBM;
        merged.loraTxPowerDbm = static_cast<int8_t>(pwr);
    }
    if (!doc["lora_lna_enabled"].isNull()) {
        merged.loraLnaEnabled = doc["lora_lna_enabled"] | false;
    }

    if (!doc["status_topic"].isNull()) {
        String t = doc["status_topic"] | "";
        t.trim();
        if (!t.isEmpty()) merged.statusTopic = t;
    }
    if (!doc["packets_topic"].isNull()) {
        String t = doc["packets_topic"] | "";
        t.trim();
        if (!t.isEmpty()) merged.packetsTopic = t;
    }
    if (!doc["health_topic"].isNull()) {
        String t = doc["health_topic"] | "";
        t.trim();
        while (t.endsWith("/") && t.length() > 1) t.remove(t.length() - 1);
        if (!t.isEmpty()) merged.healthTopic = t;
    }

    if (!doc["mqtt_brokers"].isNull()) {
        JsonArrayConst brokersArr = doc["mqtt_brokers"];
        if (!brokersArr.isNull()) {
            merged.mqttBrokers.clear();
            for (JsonObjectConst bo : brokersArr) {
                if (merged.mqttBrokers.size() >= MAX_MQTT_BROKERS) break;
                MqttBrokerConfig b;
                b.enabled = bo["enabled"] | true;
                b.name = bo["name"] | "";
                b.name.trim();
                if (b.name.isEmpty()) b.name = "Broker-" + String(merged.mqttBrokers.size() + 1);
                b.iata = normalizeIata(bo["iata"] | "");
                b.host = bo["host"] | "";
                b.host.trim();
                b.port = bo["port"] | 1883;
                String rawProto = !bo["transport"].isNull() ? String(bo["transport"] | "tcp") : String(bo["protocol"] | "tcp");
                bool defaultTls = false;
                parseTransportAndTls(rawProto, b.transport, defaultTls);
                b.useTls = !bo["use_tls"].isNull() ? (bo["use_tls"] | false) : defaultTls;
                b.wsPath = normalizeWsPath(bo["ws_path"] | "/");
                b.keepalive = bo["keepalive"] | 60;
                if (b.keepalive < 5) b.keepalive = 60;
                if (!bo["verify_tls"].isNull()) {
                    b.verifyTls = bo["verify_tls"] | true;
                } else if (!bo["skip_cert_verify"].isNull()) {
                    b.verifyTls = !(bo["skip_cert_verify"] | false);
                } else if (!bo["verify_cert"].isNull()) {
                    b.verifyTls = bo["verify_cert"] | true;
                } else {
                    b.verifyTls = true;
                }
                b.user = bo["user"] | "";
                b.pass = bo["pass"] | (bo["password"] | "");
                b.pubPackets = bo["pub_packets"] | true;
                b.pubStatus = bo["pub_status"] | true;
                b.pubHealth = bo["pub_health"] | true;
                if (!b.host.isEmpty()) {
                    merged.mqttBrokers.push_back(std::move(b));
                }
            }
        }
    }

    if (!doc["repeaters"].isNull()) {
        JsonArrayConst repeaters = doc["repeaters"];
        if (!repeaters.isNull()) {
            merged.repeaters.clear();
            for (JsonObjectConst r : repeaters) {
                RepeaterConfig rep;
                rep.name = r["name"] | "";
                rep.name.trim();
                if (rep.name.isEmpty()) continue;
                rep.pubkey = r["pubkey"] | "";
                rep.pubkey.trim();
                rep.adminPass = r["admin_pass"] | "";
                rep.enabled = r["enabled"] | true;
                JsonArrayConst pathArr = r["path"];
                if (!pathArr.isNull()) {
                    for (JsonVariantConst hop : pathArr) {
                        String h = hop.as<String>();
                        h.trim();
                        h.toUpperCase();
                        if (h.isEmpty()) continue;
                        if (!isValidHop2Byte(h)) {
                            outError = "Invalid 2-byte hop: " + h;
                            return false;
                        }
                        rep.path.push_back(h);
                    }
                }
                merged.repeaters.push_back(std::move(rep));
            }
        }
    }

    const bool otaPassGiven = !doc["ota_password"].isNull();
    const String otaPass = doc["ota_password"] | "";

    _config = std::move(merged);
    if (otaPassGiven) {
        setOtaPassword(otaPass);
    }
    return true;
}

namespace {
String sha256Hex(const String& salt, const String& password) {
    uint8_t digest[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
#if ESP_IDF_VERSION_MAJOR >= 5
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, reinterpret_cast<const uint8_t*>(salt.c_str()), salt.length());
    mbedtls_sha256_update(&ctx, reinterpret_cast<const uint8_t*>(password.c_str()), password.length());
    mbedtls_sha256_finish(&ctx, digest);
#else
    mbedtls_sha256_starts_ret(&ctx, 0);
    mbedtls_sha256_update_ret(&ctx, reinterpret_cast<const uint8_t*>(salt.c_str()), salt.length());
    mbedtls_sha256_update_ret(&ctx, reinterpret_cast<const uint8_t*>(password.c_str()), password.length());
    mbedtls_sha256_finish_ret(&ctx, digest);
#endif
    mbedtls_sha256_free(&ctx);
    char hex[65];
    for (size_t i = 0; i < 32; ++i) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }
    return String(hex);
}
}  // namespace

bool ConfigManager::hasOtaPassword() const {
    return !_config.otaPasswordHash.isEmpty();
}

bool ConfigManager::checkOtaPassword(const String& password) const {
    const int sep = _config.otaPasswordHash.indexOf('$');
    if (sep <= 0) {
        return false;
    }
    const String salt = _config.otaPasswordHash.substring(0, sep);
    const String expected = _config.otaPasswordHash.substring(sep + 1);
    const String actual = sha256Hex(salt, password);
    if (actual.length() != expected.length()) {
        return false;
    }
    uint8_t diff = 0;  // konstante Laufzeit
    for (size_t i = 0; i < actual.length(); ++i) {
        diff |= static_cast<uint8_t>(actual[i] ^ expected[i]);
    }
    return diff == 0;
}

void ConfigManager::setOtaPassword(const String& password) {
    if (password.isEmpty()) {
        _config.otaPasswordHash = "";
        return;
    }
    uint8_t saltBytes[16];
    esp_fill_random(saltBytes, sizeof(saltBytes));
    const String salt = bytesToHex(saltBytes, sizeof(saltBytes));
    _config.otaPasswordHash = salt + "$" + sha256Hex(salt, password);
}

bool ConfigManager::isValidOtaUrl(const String& url) {
    return url.startsWith("https://") && url.length() > 12 && url.length() < 512;
}
