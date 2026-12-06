#pragma once

#include <Arduino.h>
#include <vector>

struct RepeaterConfig {
    String name;
    String pubkey;
    String adminPass;
    std::vector<String> path;  // 2-Byte Hops (je exakt 4 Hex-Zeichen, z. B. "1A2B")
    bool enabled = true;
};

struct ObserverConfig {
    String nodeName = "cm-observer-01";
    String iata = "KLU";
    String publicKey;   // 64 Hex-Zeichen (32 Bytes Ed25519 Public Key)
    String privateKey;  // 64 Hex-Zeichen (32 Bytes Ed25519 Private Key / Seed)
    String corescopeUrl = "https://map.carinthiamesh.com";

    String wifiSsid;
    String wifiPass;

    String mqttHost;
    uint16_t mqttPort = 1883;
    String mqttTransport = "tcp";  // tcp, tls, ws, wss
    String mqttWsPath = "/";
    uint16_t mqttKeepalive = 60;
    bool mqttSkipCertVerify = true;
    String mqttUser;
    String mqttPass;

    String statusTopic = "meshcore/{IATA}/{PUBLIC_KEY}/status";
    String packetsTopic = "meshcore/{IATA}/{PUBLIC_KEY}/packets";
    String healthTopic = "carinthiamesh/health";

    std::vector<RepeaterConfig> repeaters;
};

class ConfigManager {
public:
    static constexpr const char* CONFIG_PATH = "/config.json";

    bool begin();
    bool load();
    bool save() const;

    bool generateKeypair();
    bool hasValidKeypair() const;

    bool hasValidWifi() const;
    bool hasValidMqtt() const;

    ObserverConfig& getConfig();
    const ObserverConfig& getConfig() const;

    String resolveTopic(const String& topicTemplate) const;
    String getResolvedStatusTopic() const;
    String getResolvedPacketsTopic() const;
    String getResolvedHealthTopic() const;

    String toJson(bool includePrivateKey = false) const;
    bool fromJson(const String& jsonStr);

    static bool isValidHex(const String& str, size_t expectedLen);
    static bool isValidHop2Byte(const String& hop);

private:
    static String normalizeTransport(const String& raw);
    static String normalizeWsPath(const String& raw);
    static String bytesToHex(const uint8_t* data, size_t len);

    ObserverConfig _config;
    bool _fsMounted = false;
};
