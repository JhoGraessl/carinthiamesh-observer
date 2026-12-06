#include "config_manager.h"

#include <ArduinoJson.h>
#include <Ed25519.h>
#include <LittleFS.h>
#include <esp_system.h>

bool ConfigManager::begin() {
    if (!LittleFS.begin(true)) {
        Serial.println("[CONFIG] FEHLER: LittleFS konnte nicht gemountet werden.");
        _fsMounted = false;
        return false;
    }
    _fsMounted = true;
    Serial.println("[CONFIG] LittleFS gemountet.");

    if (LittleFS.exists(CONFIG_PATH)) {
        load();
    } else {
        Serial.println("[CONFIG] Keine /config.json gefunden. Verwende Standardwerte.");
    }

    if (!hasValidKeypair()) {
        Serial.println("[CONFIG] Kein gueltiges Ed25519-Keypair gefunden - generiere neues Keypair...");
        if (generateKeypair()) {
            save();
        }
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

    bool ok = fromJson(content);
    if (ok) {
        Serial.printf("[CONFIG] Konfiguration geladen: Node=%s, IATA=%s, Transport=%s, Repeaters=%u\n",
                      _config.nodeName.c_str(),
                      _config.iata.c_str(),
                      _config.mqttTransport.c_str(),
                      static_cast<unsigned>(_config.repeaters.size()));
    }
    return ok;
}

bool ConfigManager::save() const {
    if (!_fsMounted) {
        return false;
    }

    File file = LittleFS.open(CONFIG_PATH, "w");
    if (!file) {
        Serial.println("[CONFIG] FEHLER: Konnte /config.json nicht zum Schreiben oeffnen.");
        return false;
    }

    String serialized = toJson(true);
    size_t written = file.print(serialized);
    file.close();

    if (written == 0) {
        Serial.println("[CONFIG] FEHLER: 0 Bytes in /config.json geschrieben.");
        return false;
    }

    Serial.printf("[CONFIG] Konfiguration gespeichert (%u Bytes).\n", static_cast<unsigned>(written));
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
    return !_config.mqttHost.isEmpty() && _config.mqttPort > 0;
}

ObserverConfig& ConfigManager::getConfig() {
    return _config;
}

const ObserverConfig& ConfigManager::getConfig() const {
    return _config;
}

String ConfigManager::resolveTopic(const String& topicTemplate) const {
    String resolved = topicTemplate;
    const String iataVal = _config.iata.isEmpty() ? String("KLU") : _config.iata;
    const String pubKeyVal = _config.publicKey.isEmpty() ? _config.nodeName : _config.publicKey;

    resolved.replace("{IATA}", iataVal);
    resolved.replace("{PUBLIC_KEY}", pubKeyVal);

    while (resolved.endsWith("/") && resolved.length() > 1) {
        resolved.remove(resolved.length() - 1);
    }
    return resolved;
}

String ConfigManager::getResolvedStatusTopic() const {
    return resolveTopic(_config.statusTopic);
}

String ConfigManager::getResolvedPacketsTopic() const {
    return resolveTopic(_config.packetsTopic);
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

String ConfigManager::normalizeTransport(const String& raw) {
    String t = raw;
    t.trim();
    t.toLowerCase();
    if (t == "tcp" || t == "tls" || t == "ws" || t == "wss") {
        return t;
    }
    return "tcp";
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

String ConfigManager::toJson(bool includePrivateKey) const {
    JsonDocument doc;

    doc["node_name"] = _config.nodeName;
    doc["iata"] = _config.iata;
    doc["public_key"] = _config.publicKey;
    doc["corescope_url"] = _config.corescopeUrl;
    if (includePrivateKey) {
        doc["private_key"] = _config.privateKey;
    }

    JsonObject wifi = doc["wifi"].to<JsonObject>();
    wifi["ssid"] = _config.wifiSsid;
    wifi["password"] = _config.wifiPass;

    JsonObject mqtt = doc["mqtt"].to<JsonObject>();
    mqtt["host"] = _config.mqttHost;
    mqtt["port"] = _config.mqttPort;
    mqtt["transport"] = _config.mqttTransport;
    mqtt["ws_path"] = _config.mqttWsPath;
    mqtt["keepalive"] = _config.mqttKeepalive;
    mqtt["skip_cert_verify"] = _config.mqttSkipCertVerify;
    mqtt["user"] = _config.mqttUser;
    mqtt["password"] = _config.mqttPass;
    mqtt["status_topic"] = _config.statusTopic;
    mqtt["packets_topic"] = _config.packetsTopic;
    mqtt["health_topic"] = _config.healthTopic;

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

bool ConfigManager::fromJson(const String& jsonStr) {
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, jsonStr);
    if (err) {
        Serial.printf("[CONFIG] JSON-Parse-Fehler: %s\n", err.c_str());
        return false;
    }

    ObserverConfig parsed;

    parsed.nodeName = doc["node_name"] | "cm-observer-01";
    parsed.nodeName.trim();
    if (parsed.nodeName.isEmpty()) {
        parsed.nodeName = "cm-observer-01";
    }

    parsed.iata = doc["iata"] | "KLU";
    parsed.iata.trim();
    parsed.iata.toUpperCase();
    if (parsed.iata.isEmpty()) {
        parsed.iata = "KLU";
    }

    parsed.corescopeUrl = doc["corescope_url"] | "https://map.carinthiamesh.com";
    parsed.corescopeUrl.trim();
    while (parsed.corescopeUrl.endsWith("/")) {
        parsed.corescopeUrl.remove(parsed.corescopeUrl.length() - 1);
    }
    if (parsed.corescopeUrl.isEmpty()) {
        parsed.corescopeUrl = "https://map.carinthiamesh.com";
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
    }

    JsonObjectConst mqtt = doc["mqtt"];
    if (!mqtt.isNull()) {
        parsed.mqttHost = mqtt["host"] | "";
        parsed.mqttHost.trim();
        parsed.mqttPort = mqtt["port"] | 1883;
        parsed.mqttTransport = normalizeTransport(mqtt["transport"] | "tcp");
        parsed.mqttWsPath = normalizeWsPath(mqtt["ws_path"] | "/");
        parsed.mqttKeepalive = mqtt["keepalive"] | 60;
        if (parsed.mqttKeepalive < 5) {
            parsed.mqttKeepalive = 60;
        }
        parsed.mqttSkipCertVerify = mqtt["skip_cert_verify"] | true;
        parsed.mqttUser = mqtt["user"] | "";
        parsed.mqttPass = mqtt["password"] | "";

        parsed.statusTopic = mqtt["status_topic"] | "meshcore/{IATA}/{PUBLIC_KEY}/status";
        parsed.statusTopic.trim();
        if (parsed.statusTopic.isEmpty()) {
            parsed.statusTopic = "meshcore/{IATA}/{PUBLIC_KEY}/status";
        }

        parsed.packetsTopic = mqtt["packets_topic"] | "meshcore/{IATA}/{PUBLIC_KEY}/packets";
        parsed.packetsTopic.trim();
        if (parsed.packetsTopic.isEmpty()) {
            parsed.packetsTopic = "meshcore/{IATA}/{PUBLIC_KEY}/packets";
        }

        parsed.healthTopic = mqtt["health_topic"] | "carinthiamesh/health";
        parsed.healthTopic.trim();
        while (parsed.healthTopic.endsWith("/") && parsed.healthTopic.length() > 1) {
            parsed.healthTopic.remove(parsed.healthTopic.length() - 1);
        }
        if (parsed.healthTopic.isEmpty()) {
            parsed.healthTopic = "carinthiamesh/health";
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
