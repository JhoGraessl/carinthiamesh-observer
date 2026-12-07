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

String ConfigManager::normalizeScreensaver(const String& raw) {
    String s = raw;
    s.trim();
    s.toLowerCase();
    if (s == "dotwave" || s == "terrain" || s == "torus" || s == "plasma" ||
        s == "eyes" || s == "matrix" || s == "life" ||
        s == "stars" || s == "radar" || s == "bounce" || s == "off") {
        return s;
    }
    return "dotwave";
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
    doc["display_autorotate"] = _config.displayAutorotate;
    doc["display_idle_timeout_s"] = _config.displayIdleTimeoutS;
    doc["display_screensaver"] = _config.displayScreensaver;
    doc["display_brightness"] = _config.displayBrightness;
    doc["display_flip"] = _config.displayFlip;
    doc["led_enabled"] = _config.ledEnabled;

    doc["status_topic"] = _config.statusTopic;
    doc["packets_topic"] = _config.packetsTopic;
    doc["health_topic"] = _config.healthTopic;

    if (includePrivateKey) {
        doc["private_key"] = _config.privateKey;
    }

    JsonObject wifi = doc["wifi"].to<JsonObject>();
    wifi["ssid"] = _config.wifiSsid;
    wifi["password"] = _config.wifiPass;

    JsonArray brokers = doc["mqtt_brokers"].to<JsonArray>();
    for (const auto& b : _config.mqttBrokers) {
        JsonObject bo = brokers.add<JsonObject>();
        bo["enabled"] = b.enabled;
        bo["name"] = b.name;
        bo["host"] = b.host;
        bo["port"] = b.port;
        bo["transport"] = b.transport;
        bo["ws_path"] = b.wsPath;
        bo["keepalive"] = b.keepalive;
        bo["skip_cert_verify"] = b.skipCertVerify;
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

    parsed.displayAutorotate = doc["display_autorotate"] | _config.displayAutorotate;
    parsed.displayIdleTimeoutS = doc["display_idle_timeout_s"] | _config.displayIdleTimeoutS;
    if (!doc["display_screensaver"].isNull()) {
        parsed.displayScreensaver = normalizeScreensaver(doc["display_screensaver"] | "dotwave");
    } else {
        parsed.displayScreensaver = _config.displayScreensaver;
    }
    int rawBright = doc["display_brightness"] | static_cast<int>(_config.displayBrightness);
    if (rawBright < 1) rawBright = 1;
    if (rawBright > 255) rawBright = 255;
    parsed.displayBrightness = static_cast<uint8_t>(rawBright);
    parsed.displayFlip = doc["display_flip"] | _config.displayFlip;
    parsed.ledEnabled = doc["led_enabled"] | _config.ledEnabled;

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
            b.host = bo["host"] | "";
            b.host.trim();
            b.port = bo["port"] | 1883;
            b.transport = normalizeTransport(bo["transport"] | "tcp");
            b.wsPath = normalizeWsPath(bo["ws_path"] | "/");
            b.keepalive = bo["keepalive"] | 60;
            if (b.keepalive < 5) b.keepalive = 60;
            b.skipCertVerify = bo["skip_cert_verify"] | true;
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
            migrated.name = "CoreScope";
            migrated.host = legacyHost;
            migrated.port = !legacyMqtt.isNull() ? (legacyMqtt["port"] | 1883) : (doc["mqtt_port"] | 1883);
            migrated.transport = normalizeTransport(!legacyMqtt.isNull() ? (legacyMqtt["transport"] | "tcp") : (doc["mqtt_transport"] | "tcp"));
            migrated.wsPath = normalizeWsPath(!legacyMqtt.isNull() ? (legacyMqtt["ws_path"] | "/") : (doc["mqtt_ws_path"] | "/"));
            migrated.keepalive = !legacyMqtt.isNull() ? (legacyMqtt["keepalive"] | 60) : (doc["mqtt_keepalive"] | 60);
            if (migrated.keepalive < 5) migrated.keepalive = 60;
            migrated.skipCertVerify = !legacyMqtt.isNull() ? (legacyMqtt["skip_cert_verify"] | true) : true;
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
