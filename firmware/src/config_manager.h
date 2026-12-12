#pragma once

#include <Arduino.h>
#include <vector>
#include "board_config.h"

struct RepeaterConfig {
    String name;
    String pubkey;
    String adminPass;
    std::vector<String> path;  // 2-Byte Hops (je exakt 4 Hex-Zeichen, z. B. "1A2B")
    bool enabled = true;
};

struct MqttBrokerConfig {
    bool enabled = true;
    String name = "CarinthiaMesh";
    String iata;                       // Optionaler Broker-IATA-Code (leer = globaler Observer-IATA)
    String host;
    uint16_t port = 443;
    String transport = "websockets";   // "tcp" oder "websockets"
    String wsPath = "/";
    uint16_t keepalive = 60;
    bool useTls = true;
    bool verifyTls = true;
    String user;
    String pass;
    bool pubPackets = true;
    bool pubStatus = true;
    bool pubHealth = true;
};

// GitHub-Releases-API (oder kompatibler JSON-Endpoint: tag_name, body, assets[].name/browser_download_url)
#define DEFAULT_OTA_URL "https://api.github.com/repos/carinthiamesh/observer-firmware/releases/latest"

struct ObserverConfig {
    String nodeName;
    String iata = "KLU";
    String ownerPublicKey;
    String publicKey;   // 64 Hex-Zeichen (32 Bytes Ed25519 Public Key)
    String privateKey;  // 64 Hex-Zeichen (32 Bytes Ed25519 Private Key / Seed)
    String corescopeUrl = "https://map.carinthiamesh.com";

    String wifiSsid;
    String wifiPass;

    std::vector<MqttBrokerConfig> mqttBrokers;

    String statusTopic = "meshcore/{IATA}/{PUBLIC_KEY}/status";
    String packetsTopic = "meshcore/{IATA}/{PUBLIC_KEY}/packets";
    String healthTopic = "carinthiamesh/health";

    bool displayAutorotate = false;
    uint16_t displayIdleTimeoutS = 60;
    String displayScreensaver = "dotwave";
    float screensaverSpeed = 0.5f;
    uint8_t displayBrightness = 200;
    bool displayFlip = false;
    bool ledEnabled = true;
    String ledMode = "fade";       // fade, blink, off
    uint8_t ledBrightness = 140;   // 10..255 (PWM Max-Helligkeit)

    int8_t loraTxPowerDbm = LORA_DEFAULT_TX_POWER_DBM;
    bool loraLnaEnabled = false;   // Default AUS (Bypass auf kompatiblen V4.3 KCT8103L)

    std::vector<RepeaterConfig> repeaters;

    // OTA-Updates: nur ueber /api/ota/settings (Passwort-geschuetzt) oder USB-Serial aenderbar,
    // nie ueber das offene /api/config.
    String otaPasswordHash;  // "<salt-hex>$<sha256-hex>" oder leer (kein Passwort gesetzt)
    String otaUrl = DEFAULT_OTA_URL;
};

class ConfigManager {
public:
    static constexpr const char* CONFIG_PATH = "/config.json";
    static constexpr const char* CONFIG_TMP_PATH = "/config.json.tmp";
    static constexpr size_t MAX_MQTT_BROKERS = 4;

    bool begin();
    bool load();
    bool save() const;

    void applyFactoryDefaults();
    static String defaultNodeName();

    bool generateKeypair();
    bool hasValidKeypair() const;

    bool hasValidWifi() const;
    bool hasValidMqtt() const;

    ObserverConfig& getConfig();
    const ObserverConfig& getConfig() const;

    String resolveTopic(const String& topicTemplate, const String& iataOverride = "") const;
    String getResolvedStatusTopic(const String& iataOverride = "") const;
    String getResolvedPacketsTopic(const String& iataOverride = "") const;
    String getResolvedHealthTopic() const;

    // forStorage=true: inkl. OTA-Passwort-Hash (nur fuer /config.json auf LittleFS)
    String toJson(bool includePrivateKey = false, bool forStorage = false) const;
    // fromStorage=true: OTA-Felder werden uebernommen (sonst bleiben sie unveraendert)
    bool fromJson(const String& jsonStr, bool fromStorage = false);
    bool mergeFromJson(const String& jsonStr, String& outError);

    bool hasOtaPassword() const;
    bool checkOtaPassword(const String& password) const;
    void setOtaPassword(const String& password);  // leer = Passwort entfernen
    static bool isValidOtaUrl(const String& url);

    static bool isValidHex(const String& str, size_t expectedLen);
    static bool isValidHop2Byte(const String& hop);

private:
    static void parseTransportAndTls(const String& rawTransport, String& outTransport, bool& outDefaultTls);
    static String normalizeIata(const String& raw);
    static String normalizeWsPath(const String& raw);
    static String normalizeScreensaver(const String& raw);
    static String normalizeLedMode(const String& raw);
    static float normalizeScreensaverSpeed(float raw);
    static String bytesToHex(const uint8_t* data, size_t len);

    ObserverConfig _config;
    bool _fsMounted = false;
};
