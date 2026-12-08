#pragma once

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <functional>

#include "config_manager.h"
#include "lora_handler.h"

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
    void handlePostReboot(AsyncWebServerRequest* request);
    void handlePostShutdown(AsyncWebServerRequest* request);

    ConfigManager& _configManager;
    LoraHandler& _loraHandler;
    AsyncWebServer _server;
    SystemStatusProvider _statusProvider;
};
