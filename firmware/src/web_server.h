#pragma once

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <functional>

#include "config_manager.h"
#include "lora_handler.h"
#include "ota_manager.h"

struct BrokerStatusInfo {
    String name;
    String host;
    uint16_t port = 1883;
    String transport;
    bool enabled = false;
    bool connected = false;
};

struct SystemStatusProvider {
    std::function<bool()> isApMode;
    std::function<bool()> isMqttConnected;
    std::function<std::vector<BrokerStatusInfo>()> getBrokerStatuses;
    std::function<bool()> isNtpSynced;
    std::function<void()> requestReboot;
    std::function<void()> requestShutdown;
    std::function<void()> onConfigSaved;
};

class ObserverWebServer {
public:
    ObserverWebServer(ConfigManager& configManager,
                      LoraHandler& loraHandler,
                      OtaManager& otaManager,
                      uint16_t port = 80);

    void begin(const SystemStatusProvider& statusProvider);

private:
    void handleGetStatus(AsyncWebServerRequest* request);
    void handleGetLogs(AsyncWebServerRequest* request);
    void handleGetConfig(AsyncWebServerRequest* request);
    void handleExportConfig(AsyncWebServerRequest* request);
    void handlePostConfigBody(AsyncWebServerRequest* request,
                              uint8_t* data,
                              size_t len,
                              size_t index,
                              size_t total,
                              bool rebootAfterSave);
    void handlePostKeygen(AsyncWebServerRequest* request);
    void handlePostHealthTrigger(AsyncWebServerRequest* request);
    void handlePostHealthTriggerAll(AsyncWebServerRequest* request);
    void handlePostRepeaterTrace(AsyncWebServerRequest* request);
    void handleGetRepeaterTrace(AsyncWebServerRequest* request);
    void handlePostReboot(AsyncWebServerRequest* request);
    void handlePostShutdown(AsyncWebServerRequest* request);
    void handleWebUi(AsyncWebServerRequest* request);

    // OTA
    bool authorizeOta(AsyncWebServerRequest* request, String& outMsg, int& outCode);
    void handleGetOtaStatus(AsyncWebServerRequest* request);
    void handlePostOtaCheck(AsyncWebServerRequest* request);
    void handlePostOtaInstall(AsyncWebServerRequest* request);
    void handleOtaUploadBody(AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total);
    void handleOtaUploadDone(AsyncWebServerRequest* request);
    void handleOtaSettingsBody(AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total);

    ConfigManager& _configManager;
    LoraHandler& _loraHandler;
    OtaManager& _otaManager;
    AsyncWebServer _server;
    SystemStatusProvider _statusProvider;

    // Laufender OTA-Upload (immer nur einer gleichzeitig)
    AsyncWebServerRequest* _uploadRequest = nullptr;
    int _uploadCode = 0;
    String _uploadMsg;

    // Brute-Force-Bremse fuer das OTA-Passwort
    uint8_t _otaAuthFailures = 0;
    unsigned long _otaAuthBlockedUntilMs = 0;

    String _settingsBody;
    AsyncWebServerRequest* _settingsRequest = nullptr;
};
