#include <Arduino.h>
#include <WiFi.h>
#include <atomic>
#include <cstring>
#include <esp_crt_bundle.h>
#include <esp_idf_version.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <mbedtls/ssl.h>
#include <mqtt_client.h>
#include <time.h>

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 0, 0)
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);
#endif

#include "board_config.h"
#include "config_manager.h"
#include "display_manager.h"
#include "event_log.h"
#include "lora_handler.h"
#include "ota_manager.h"
#include "web_server.h"

namespace {
constexpr const char* AP_SSID = "CarinthiaMesh-Setup";
const IPAddress AP_IP(192, 168, 4, 1);
const IPAddress AP_GATEWAY(192, 168, 4, 1);
const IPAddress AP_SUBNET(255, 255, 255, 0);

constexpr unsigned long WIFI_CONNECT_TIMEOUT_MS = 30000UL;
constexpr unsigned long REBOOT_DELAY_MS = 600UL;
constexpr int MQTT_RECONNECT_BACKOFF_MS = 5000;
constexpr const char* NTP_SERVER = "pool.ntp.org";

struct MqttBrokerSlot {
    size_t index = 0;
    esp_mqtt_client_handle_t client = nullptr;
    MqttBrokerConfig cfg;
    std::atomic<bool> connected{false};
    std::atomic<bool> needsStatusPublish{false};
    std::atomic<bool> hasPendingError{false};
    char pendingErrorBuf[128] = {};
    unsigned long lastErrorLogMs = 0;
    bool lastLoggedConnected = false;
    bool active = false;
};

ConfigManager configManager;
LoraHandler loraHandler(configManager);
OtaManager otaManager(configManager);
ObserverWebServer webServer(configManager, loraHandler, otaManager, 80);
DisplayManager displayManager;

MqttBrokerSlot mqttSlots[ConfigManager::MAX_MQTT_BROKERS];
size_t mqttSlotCount = 0;

bool isApMode = false;
bool rebootScheduled = false;
unsigned long rebootRequestedAtMs = 0;
bool shutdownScheduled = false;
unsigned long shutdownRequestedAtMs = 0;

constexpr size_t MAX_SERIAL_LINE_BYTES = 16384;
String serialLineBuf;

bool isNtpSynced() {
    return time(nullptr) > 1700000000L;
}

void startAccessPoint() {
    isApMode = true;
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_AP);
    WiFi.softAPConfig(AP_IP, AP_GATEWAY, AP_SUBNET);
    WiFi.softAP(AP_SSID);

    Serial.printf("[WIFI] Fallback-AP aktiv: SSID='%s', IP=%s\n",
                  AP_SSID,
                  WiFi.softAPIP().toString().c_str());
}

bool connectWifiStation() {
    const auto& cfg = configManager.getConfig();
    if (!configManager.hasValidWifi()) {
        Serial.println("[WIFI] Keine WLAN-Zugangsdaten konfiguriert.");
        return false;
    }

    Serial.printf("[WIFI] Verbinde mit SSID '%s' (Timeout 30s)...\n", cfg.wifiSsid.c_str());
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(true, false);
    delay(100);
    WiFi.setHostname(cfg.nodeName.c_str());
    WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());

    const unsigned long startMs = millis();
    unsigned long lastDotMs = startMs;
    while (WiFi.status() != WL_CONNECTED && (millis() - startMs) < WIFI_CONNECT_TIMEOUT_MS) {
        displayManager.stepBootBreath();
        delay(25);
        if (millis() - lastDotMs >= 250UL) {
            lastDotMs = millis();
            Serial.print(".");
        }
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
        isApMode = false;
        Serial.printf("[WIFI] Verbunden! IP=%s, RSSI=%d dBm\n",
                      WiFi.localIP().toString().c_str(),
                      WiFi.RSSI());
        return true;
    }

    Serial.println("[WIFI] Zeitueberschreitung beim Verbinden.");
    return false;
}

void syncNtpTime() {
    Serial.printf("[NTP] Starte Zeitsynchronisation (%s)...\n", NTP_SERVER);
    configTime(0, 0, NTP_SERVER);

    const unsigned long startMs = millis();
    while (!isNtpSynced() && (millis() - startMs) < 8000UL) {
        displayManager.stepBootBreath();
        delay(25);
    }

    if (isNtpSynced()) {
        time_t now = time(nullptr);
        struct tm timeinfo;
        gmtime_r(&now, &timeinfo);
        char buf[32];
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S UTC", &timeinfo);
        Serial.printf("[NTP] Synchronisiert: %s\n", buf);
    } else {
        Serial.println("[NTP] Noch nicht synchronisiert (laeuft im Hintergrund weiter).");
    }
}

esp_err_t mqttInsecureCrtAttach(void* conf) {
    if (conf) {
        mbedtls_ssl_conf_authmode(static_cast<mbedtls_ssl_config*>(conf), MBEDTLS_SSL_VERIFY_NONE);
    }
    return ESP_OK;
}

const char* resolveTransportScheme(bool isWs, bool isTls) {
    if (isWs) return isTls ? "wss" : "ws";
    return isTls ? "mqtts" : "mqtt";
}

const char* mqttErrorTypeName(esp_mqtt_error_type_t t) {
    switch (t) {
        case MQTT_ERROR_TYPE_NONE: return "NONE";
        case MQTT_ERROR_TYPE_TCP_TRANSPORT: return "TCP_TRANSPORT";
        case MQTT_ERROR_TYPE_CONNECTION_REFUSED: return "CONNECTION_REFUSED";
        default: return "OTHER";
    }
}

void mqttEventHandler(void* handlerArgs,
                      esp_event_base_t /*base*/,
                      int32_t eventId,
                      void* eventData) {
    auto* slot = static_cast<MqttBrokerSlot*>(handlerArgs);
    if (!slot) {
        return;
    }
    const auto* event = static_cast<esp_mqtt_event_handle_t>(eventData);
    switch (static_cast<esp_mqtt_event_id_t>(eventId)) {
        case MQTT_EVENT_CONNECTED: {
            slot->connected.store(true);
            slot->needsStatusPublish.store(true);
            const bool isWs = (slot->cfg.transport == "websockets");
            const String effIata = slot->cfg.iata.isEmpty() ? configManager.getConfig().iata : slot->cfg.iata;
            Serial.printf("[MQTT][%u:%s] Verbunden (%s://%s:%u, IATA=%s)\n",
                          static_cast<unsigned>(slot->index),
                          slot->cfg.name.c_str(),
                          resolveTransportScheme(isWs, slot->cfg.useTls),
                          slot->cfg.host.c_str(),
                          slot->cfg.port,
                          effIata.c_str());
            break;
        }
        case MQTT_EVENT_DISCONNECTED:
            slot->connected.store(false);
            Serial.printf("[MQTT][%u:%s] Verbindung getrennt.\n",
                          static_cast<unsigned>(slot->index),
                          slot->cfg.name.c_str());
            break;
        case MQTT_EVENT_ERROR:
            slot->connected.store(false);
            if (event && event->error_handle) {
                const auto* e = event->error_handle;
                Serial.printf("[MQTT][%u:%s] FEHLER: type=%s tls_esp_err=0x%x tls_stack=0x%x cert_flags=0x%x sock_errno=%d(%s) conn_rc=%d\n",
                              static_cast<unsigned>(slot->index),
                              slot->cfg.name.c_str(),
                              mqttErrorTypeName(e->error_type),
                              static_cast<unsigned>(e->esp_tls_last_esp_err),
                              static_cast<unsigned>(e->esp_tls_stack_err),
                              static_cast<unsigned>(e->esp_tls_cert_verify_flags),
                              e->esp_transport_sock_errno,
                              strerror(e->esp_transport_sock_errno),
                              static_cast<int>(e->connect_return_code));
                if (!slot->hasPendingError.load()) {
                    snprintf(slot->pendingErrorBuf, sizeof(slot->pendingErrorBuf),
                             "%s: %s (tls=0x%x, stack=0x%x, sock=%d, rc=%d)",
                             slot->cfg.name.c_str(),
                             mqttErrorTypeName(e->error_type),
                             static_cast<unsigned>(e->esp_tls_last_esp_err),
                             static_cast<unsigned>(e->esp_tls_stack_err),
                             e->esp_transport_sock_errno,
                             static_cast<int>(e->connect_return_code));
                    slot->hasPendingError.store(true);
                }
            } else {
                Serial.printf("[MQTT][%u:%s] FEHLER: Unbekannter MQTT-Fehler.\n",
                              static_cast<unsigned>(slot->index),
                              slot->cfg.name.c_str());
                if (!slot->hasPendingError.load()) {
                    snprintf(slot->pendingErrorBuf, sizeof(slot->pendingErrorBuf),
                             "%s: Unbekannter MQTT-Fehler",
                             slot->cfg.name.c_str());
                    slot->hasPendingError.store(true);
                }
            }
            break;
        default:
            break;
    }
}

esp_mqtt_transport_t resolveTransportEnum(bool isWs, bool isTls) {
    if (isWs) return isTls ? MQTT_TRANSPORT_OVER_WSS : MQTT_TRANSPORT_OVER_WS;
    return isTls ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP;
}

bool isAnyMqttConnected() {
    for (size_t i = 0; i < mqttSlotCount; ++i) {
        if (mqttSlots[i].active && mqttSlots[i].connected.load()) {
            return true;
        }
    }
    return false;
}

std::vector<BrokerStatusInfo> getBrokerStatuses() {
    std::vector<BrokerStatusInfo> out;
    const auto& brokers = configManager.getConfig().mqttBrokers;
    for (size_t i = 0; i < brokers.size() && i < ConfigManager::MAX_MQTT_BROKERS; ++i) {
        BrokerStatusInfo info;
        info.name = brokers[i].name;
        info.host = brokers[i].host;
        info.port = brokers[i].port;
        info.transport = resolveTransportScheme(brokers[i].transport == "websockets", brokers[i].useTls);
        info.enabled = brokers[i].enabled;
        info.connected = (i < mqttSlotCount && mqttSlots[i].active) ? mqttSlots[i].connected.load() : false;
        out.push_back(std::move(info));
    }
    return out;
}

void startMqttClients() {
    if (isApMode || !configManager.hasValidMqtt()) {
        Serial.println("[MQTT] Keine aktiven Broker konfiguriert oder AP-Modus.");
        return;
    }

    esp_log_level_set("MQTT_CLIENT", ESP_LOG_WARN);

    const auto& cfg = configManager.getConfig();
    const uint32_t macLow = static_cast<uint32_t>(ESP.getEfuseMac() & 0xFFFFFF);
    mqttSlotCount = min(cfg.mqttBrokers.size(), ConfigManager::MAX_MQTT_BROKERS);

    for (size_t i = 0; i < mqttSlotCount; ++i) {
        auto& slot = mqttSlots[i];
        slot.index = i;
        slot.cfg = cfg.mqttBrokers[i];
        slot.connected.store(false);
        slot.needsStatusPublish.store(false);
        slot.lastLoggedConnected = false;
        slot.active = false;
        slot.client = nullptr;

        if (!slot.cfg.enabled || slot.cfg.host.isEmpty() || slot.cfg.port == 0) {
            continue;
        }

        const String clientId = cfg.nodeName + "-" + String(macLow, HEX) + "-" + String(i);
        const String wsPath = slot.cfg.wsPath.isEmpty() ? String("/") : slot.cfg.wsPath;
        const bool isWs = (slot.cfg.transport == "websockets");
        const bool isTls = slot.cfg.useTls;
        const bool verifyTls = slot.cfg.verifyTls;

        esp_mqtt_client_config_t mqtt_cfg = {};
        memset(&mqtt_cfg, 0, sizeof(mqtt_cfg));

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
        mqtt_cfg.broker.address.hostname = slot.cfg.host.c_str();
        mqtt_cfg.broker.address.port = slot.cfg.port;
        mqtt_cfg.broker.address.transport = resolveTransportEnum(isWs, isTls);
        if (isWs) {
            mqtt_cfg.broker.address.path = wsPath.c_str();
        }
        mqtt_cfg.session.keepalive = slot.cfg.keepalive;
        mqtt_cfg.credentials.client_id = clientId.isEmpty() ? nullptr : clientId.c_str();
        mqtt_cfg.credentials.username = slot.cfg.user.isEmpty() ? nullptr : slot.cfg.user.c_str();
        mqtt_cfg.credentials.authentication.password = slot.cfg.pass.isEmpty() ? nullptr : slot.cfg.pass.c_str();
        mqtt_cfg.network.disable_auto_reconnect = false;
        mqtt_cfg.network.reconnect_timeout_ms = MQTT_RECONNECT_BACKOFF_MS;
        if (isTls) {
            mqtt_cfg.broker.verification.certificate = nullptr;
            mqtt_cfg.broker.verification.use_global_ca_store = false;
            mqtt_cfg.broker.verification.crt_bundle_attach = verifyTls ? esp_crt_bundle_attach : mqttInsecureCrtAttach;
            mqtt_cfg.broker.verification.skip_cert_common_name_check = !verifyTls;
        }
#else
        mqtt_cfg.host = slot.cfg.host.c_str();
        mqtt_cfg.port = slot.cfg.port;
        mqtt_cfg.transport = resolveTransportEnum(isWs, isTls);
        mqtt_cfg.keepalive = slot.cfg.keepalive;
        mqtt_cfg.client_id = clientId.isEmpty() ? nullptr : clientId.c_str();
        mqtt_cfg.username = slot.cfg.user.isEmpty() ? nullptr : slot.cfg.user.c_str();
        mqtt_cfg.password = slot.cfg.pass.isEmpty() ? nullptr : slot.cfg.pass.c_str();
        mqtt_cfg.disable_auto_reconnect = false;
        mqtt_cfg.reconnect_timeout_ms = MQTT_RECONNECT_BACKOFF_MS;

        if (isWs) {
            mqtt_cfg.path = wsPath.c_str();
        }
        if (isTls) {
            mqtt_cfg.cert_pem = nullptr;
            mqtt_cfg.use_global_ca_store = false;
            mqtt_cfg.crt_bundle_attach = verifyTls ? esp_crt_bundle_attach : mqttInsecureCrtAttach;
            mqtt_cfg.skip_cert_common_name_check = !verifyTls;
        }
#endif

        const String effIata = slot.cfg.iata.isEmpty() ? cfg.iata : slot.cfg.iata;
        Serial.printf("[MQTT][%u:%s] Starte -> %s://%s:%u%s (tls=%d verify=%d ka=%us iata=%s pkt=%d st=%d hlth=%d)\n",
                      static_cast<unsigned>(i),
                      slot.cfg.name.c_str(),
                      resolveTransportScheme(isWs, isTls),
                      slot.cfg.host.c_str(),
                      slot.cfg.port,
                      isWs ? wsPath.c_str() : "",
                      isTls ? 1 : 0,
                      verifyTls ? 1 : 0,
                      static_cast<unsigned>(slot.cfg.keepalive),
                      effIata.c_str(),
                      slot.cfg.pubPackets ? 1 : 0,
                      slot.cfg.pubStatus ? 1 : 0,
                      slot.cfg.pubHealth ? 1 : 0);

        slot.client = esp_mqtt_client_init(&mqtt_cfg);
        if (!slot.client) {
            Serial.printf("[MQTT][%u:%s] FEHLER: esp_mqtt_client_init() fehlgeschlagen.\n",
                          static_cast<unsigned>(i), slot.cfg.name.c_str());
            continue;
        }

        esp_mqtt_client_register_event(
            slot.client,
            static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
            mqttEventHandler,
            &slot
        );

        esp_err_t err = esp_mqtt_client_start(slot.client);
        if (err != ESP_OK) {
            Serial.printf("[MQTT][%u:%s] FEHLER: esp_mqtt_client_start() Code: 0x%x\n",
                          static_cast<unsigned>(i), slot.cfg.name.c_str(), err);
            continue;
        }
        slot.active = true;
    }
}

void stopAllMqttClients() {
    for (size_t i = 0; i < mqttSlotCount; ++i) {
        if (mqttSlots[i].client) {
            esp_mqtt_client_stop(mqttSlots[i].client);
        }
    }
}

bool mqttPublishPacket(const String& /*fallbackTopic*/, const String& payload) {
    bool anyOk = false;
    for (size_t i = 0; i < mqttSlotCount; ++i) {
        auto& s = mqttSlots[i];
        if (!s.active || !s.client || !s.connected.load() || !s.cfg.pubPackets) continue;
        const String brokerTopic = configManager.getResolvedPacketsTopic(s.cfg.iata);
        if (esp_mqtt_client_publish(s.client, brokerTopic.c_str(), payload.c_str(),
                                    static_cast<int>(payload.length()), 0, 0) >= 0) {
            anyOk = true;
            if (!s.cfg.iata.isEmpty()) {
                Serial.printf("[MQTT][%u:%s] Packet -> %s\n",
                              static_cast<unsigned>(i), s.cfg.name.c_str(), brokerTopic.c_str());
            }
        }
    }
    return anyOk;
}

bool mqttPublishStatus(const String& /*fallbackTopic*/, const String& payload) {
    bool anyOk = false;
    for (size_t i = 0; i < mqttSlotCount; ++i) {
        auto& s = mqttSlots[i];
        if (!s.active || !s.client || !s.connected.load() || !s.cfg.pubStatus) continue;
        const String brokerTopic = configManager.getResolvedStatusTopic(s.cfg.iata);
        if (esp_mqtt_client_publish(s.client, brokerTopic.c_str(), payload.c_str(),
                                    static_cast<int>(payload.length()), 0, 1) >= 0) {
            anyOk = true;
            Serial.printf("[MQTT][%u:%s] Status (retain=1) -> %s\n",
                          static_cast<unsigned>(i), s.cfg.name.c_str(), brokerTopic.c_str());
        }
    }
    return anyOk;
}

bool mqttPublishHealth(const String& topic, const String& payload) {
    bool anyOk = false;
    for (size_t i = 0; i < mqttSlotCount; ++i) {
        auto& s = mqttSlots[i];
        if (!s.active || !s.client || !s.connected.load() || !s.cfg.pubHealth) continue;
        if (esp_mqtt_client_publish(s.client, topic.c_str(), payload.c_str(),
                                    static_cast<int>(payload.length()), 0, 1) >= 0) {
            anyOk = true;
        }
    }
    return anyOk;
}

bool dispatchMqttPublish(MqttMsgKind kind, const String& topic, const String& payload, bool /*retain*/) {
    switch (kind) {
        case MqttMsgKind::PACKET: return mqttPublishPacket(topic, payload);
        case MqttMsgKind::STATUS: return mqttPublishStatus(topic, payload);
        case MqttMsgKind::HEALTH: return mqttPublishHealth(topic, payload);
    }
    return false;
}

uint8_t lastCpuUsagePct = 0;
float lastChipTempC = 0.0f;

void executeShutdown() {
    Serial.println("[SYS] Fahre Observer herunter (Deep-Sleep)...");
    Serial.flush();

    stopAllMqttClients();
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_OFF);
    loraHandler.sleep();
    displayManager.shutdownDisplay();

#if HAS_USER_BTN
    // Falls ueber OLED-Menue (Long-Press auf PRG) ausgeloest: warten bis Taste losgelassen wurde,
    // damit ext0 Wakeup nicht sofort wieder ausloest.
    const unsigned long waitStart = millis();
    while (digitalRead(BTN_PIN) == LOW && (millis() - waitStart) < 3000UL) {
        delay(20);
    }
    delay(50);
    esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(BTN_PIN), 0);
#endif

    esp_deep_sleep_start();
}

void handleSerialCommandLine(const String& rawLine) {
    String line = rawLine;
    line.trim();
    if (line.isEmpty()) {
        return;
    }

    if (line == "CM_CFG_GET") {
        Serial.println("CM_CFG_BEGIN");
        Serial.println(configManager.toJson(true));
        Serial.println("CM_CFG_END");
        return;
    }

    if (line == "CM_STATS") {
        const auto& cfg = configManager.getConfig();
        Serial.printf("CM_STATS {\"cpu_pct\":%u,\"temp_c\":%.1f,\"free_heap_kb\":%lu,\"total_heap_kb\":%lu,\"ap_mode\":%s,\"saver_active\":%s,\"saver\":\"%s\",\"frame_us\":%lu}\n",
                      static_cast<unsigned>(lastCpuUsagePct),
                      lastChipTempC,
                      static_cast<unsigned long>(ESP.getFreeHeap() / 1024UL),
                      static_cast<unsigned long>(ESP.getHeapSize() / 1024UL),
                      isApMode ? "true" : "false",
                      displayManager.isScreensaverActive() ? "true" : "false",
                      cfg.displayScreensaver.c_str(),
                      static_cast<unsigned long>(displayManager.getLastFrameUs()));
        return;
    }

    if (line == "CM_REBOOT") {
        Serial.println("CM_REBOOT_OK");
        Serial.flush();
        stopAllMqttClients();
        delay(100);
        ESP.restart();
        return;
    }

    if (line == "CM_SHUTDOWN") {
        Serial.println("CM_SHUTDOWN_OK");
        Serial.flush();
        executeShutdown();
        return;
    }

    if (line == "CM_FETCH") {
        const auto res = loraHandler.triggerAllRepeatersCheck(true);
        if (res == HealthTriggerResult::STARTED) {
            Serial.println("CM_FETCH_OK");
        } else if (res == HealthTriggerResult::ALREADY_BUSY) {
            Serial.println("CM_FETCH_BUSY");
        } else {
            Serial.println("CM_FETCH_NO_TARGETS");
        }
        return;
    }

    if (line.startsWith("CM_TRACE ")) {
        String keyPart = line.substring(9);
        keyPart.trim();
        const auto res = loraHandler.triggerTracePath(keyPart);
        if (res == HealthTriggerResult::STARTED) {
            Serial.println("CM_TRACE_OK");
        } else if (res == HealthTriggerResult::ALREADY_BUSY) {
            Serial.println("CM_TRACE_BUSY");
        } else {
            Serial.println("CM_TRACE_NOT_FOUND");
        }
        return;
    }

    if (line.startsWith("CM_CFG_SET ")) {
        String jsonPart = line.substring(11);
        jsonPart.trim();
        if (jsonPart.isEmpty()) {
            Serial.println("CM_CFG_ERR empty payload");
            return;
        }

        String errMsg;
        if (!configManager.mergeFromJson(jsonPart, errMsg)) {
            Serial.printf("CM_CFG_ERR %s\n", errMsg.c_str());
            return;
        }

        if (!configManager.save()) {
            Serial.println("CM_CFG_ERR failed to save config.json");
            return;
        }

        displayManager.applyConfig(configManager.getConfig());
        loraHandler.applyRadioConfig();
        Serial.println("CM_CFG_OK");
        return;
    }
}

void processSerialCommands() {
    while (Serial.available() > 0) {
        char c = static_cast<char>(Serial.read());
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            String cmd = serialLineBuf;
            serialLineBuf = "";
            handleSerialCommandLine(cmd);
        } else if (serialLineBuf.length() < MAX_SERIAL_LINE_BYTES) {
            serialLineBuf += c;
        }
    }
}
}  // namespace

void setup() {
    Serial.begin(115200);
    delay(500);
    Serial.println();
    Serial.println("==========================================");
    Serial.printf("  CarinthiaMesh Observer (%s)\n", HARDWARE_MODEL);
    Serial.println("==========================================");

    // 0. Konfiguration aus LittleFS laden
    configManager.begin();
    EventLog::instance().log("SYS", "info", "Observer gestartet (" + String(FIRMWARE_VERSION) + ")");
    otaManager.begin();
    otaManager.setRebootCallback([]() {
        rebootRequestedAtMs = millis();
        rebootScheduled = true;
    });

    // 1. Display (falls vorhanden) mit geladener Config & Callbacks starten
    DisplayCallbacks dispCb;
    dispCb.onFetchAll = []() {
        loraHandler.triggerAllRepeatersCheck(true);
    };
    dispCb.onReboot = []() {
        rebootScheduled = true;
        rebootRequestedAtMs = millis();
    };
    dispCb.onShutdown = []() {
        shutdownScheduled = true;
        shutdownRequestedAtMs = millis();
    };
    displayManager.setCallbacks(dispCb);
    displayManager.begin(&configManager);

    // 2. SX1262 (LoRa & Scheduler) komplett initialisieren, bevor Netzwerk/MQTT startet
    loraHandler.setMqttCallbacks(
        [](MqttMsgKind kind, const String& topic, const String& payload, bool retain) -> bool {
            return dispatchMqttPublish(kind, topic, payload, retain);
        },
        []() -> bool {
            return isAnyMqttConnected();
        }
    );
    loraHandler.begin();

    // 3. WLAN verbinden oder Fallback-AP starten
    const bool wifiConnected = connectWifiStation();
    if (wifiConnected) {
        EventLog::instance().log("SYS", "ok", "WLAN verbunden: " + WiFi.localIP().toString());
        syncNtpTime();
    } else {
        startAccessPoint();
        EventLog::instance().log("SYS", "warn", "Fallback-AP aktiv: CarinthiaMesh-Setup");
    }

    // 4. Webserver & REST-API starten
    SystemStatusProvider statusProvider;
    statusProvider.isApMode = []() { return isApMode; };
    statusProvider.isMqttConnected = []() { return isAnyMqttConnected(); };
    statusProvider.getBrokerStatuses = []() { return getBrokerStatuses(); };
    statusProvider.isNtpSynced = []() { return isNtpSynced(); };
    statusProvider.requestReboot = []() {
        rebootScheduled = true;
        rebootRequestedAtMs = millis();
    };
    statusProvider.requestShutdown = []() {
        shutdownScheduled = true;
        shutdownRequestedAtMs = millis();
    };
    statusProvider.onConfigSaved = []() {
        displayManager.applyConfig(configManager.getConfig());
        loraHandler.applyRadioConfig();
    };
    webServer.begin(statusProvider);

    // 5. Alle aktivierten MQTT-Broker erst starten, wenn LoRa, WLAN und Webserver bereit sind
    if (wifiConnected) {
        startMqttClients();
    }

    Serial.println("[SYS] Setup abgeschlossen.");
}

void loop() {
    static uint64_t cpuWindowStartUs = 0;
    static uint64_t cpuBusyAccumUs = 0;
    static unsigned long lastTempSampleMs = 0;

    const uint64_t loopStartUs = esp_timer_get_time();
    if (cpuWindowStartUs == 0) {
        cpuWindowStartUs = loopStartUs;
    }

    processSerialCommands();
    otaManager.loop(!isApMode && WiFi.status() == WL_CONNECTED, configManager.hasValidWifi());

    if (rebootScheduled && (millis() - rebootRequestedAtMs) >= REBOOT_DELAY_MS) {
        Serial.println("[SYS] Neustart wird ausgefuehrt...");
        stopAllMqttClients();
        delay(50);
        ESP.restart();
    }

    if (shutdownScheduled && (millis() - shutdownRequestedAtMs) >= 350UL) {
        executeShutdown();
    }

    bool triggerStatusHeartbeat = false;
    for (size_t i = 0; i < mqttSlotCount; ++i) {
        auto& slot = mqttSlots[i];
        if (!slot.active) continue;

        const bool nowConn = slot.connected.load();
        if (nowConn != slot.lastLoggedConnected) {
            slot.lastLoggedConnected = nowConn;
            if (nowConn) {
                EventLog::instance().log("MQTT", "ok", "Verbunden: " + slot.cfg.name + " (" + slot.cfg.host + ")");
            } else {
                EventLog::instance().log("MQTT", "warn", "Getrennt: " + slot.cfg.name);
            }
        }
        if (slot.hasPendingError.load()) {
            const unsigned long nowErr = millis();
            if (slot.lastErrorLogMs == 0 || (nowErr - slot.lastErrorLogMs) >= 30000UL) {
                slot.lastErrorLogMs = nowErr;
                EventLog::instance().log("MQTT", "error", String(slot.pendingErrorBuf));
            }
            slot.hasPendingError.store(false);
        }
        if (slot.needsStatusPublish.exchange(false) && nowConn && slot.cfg.pubStatus) {
            triggerStatusHeartbeat = true;
        }
    }

    if (triggerStatusHeartbeat) {
        loraHandler.publishHeartbeatNow();
    }

    loraHandler.loop();

#if HAS_DISPLAY
    DisplaySnapshot snap;
    snap.apMode = isApMode;
    snap.apSsid = AP_SSID;
    snap.wifiConnected = (!isApMode && WiFi.status() == WL_CONNECTED);
    snap.ipAddress = isApMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
    snap.wifiRssi = snap.wifiConnected ? WiFi.RSSI() : 0;
    snap.mqttConnected = isAnyMqttConnected();
    snap.nowEpoch = time(nullptr);
    snap.uptimeS = static_cast<uint32_t>(millis() / 1000UL);
    snap.freeHeapKb = ESP.getFreeHeap() / 1024UL;
    snap.totalHeapKb = ESP.getHeapSize() / 1024UL;
    snap.cpuUsagePct = lastCpuUsagePct;
    snap.chipTempC = lastChipTempC;
    snap.rxPackets = loraHandler.getPacketsReceived();
    snap.nodeName = configManager.getConfig().nodeName;
    snap.iata = configManager.getConfig().iata;
    snap.publicKey = configManager.getConfig().publicKey;
    snap.hasNoiseFloor = loraHandler.hasNoiseFloor();
    snap.noiseFloorDbm = loraHandler.getNoiseFloorDbm();
    snap.observerBattMv = loraHandler.getObserverBatteryMv();
    snap.observerBattPct = loraHandler.getObserverBatteryPct();

    snap.repeatersOnline = loraHandler.getOnlineRepeaterCount();
    snap.repeatersEnabled = loraHandler.getEnabledRepeaterCount();
    snap.lastCheckEpoch = loraHandler.getLastHealthCheckEpoch();
    snap.checkInProgress = loraHandler.isCheckInProgress();
    snap.activeRepeaterName = loraHandler.getActiveRepeaterName();

    snap.hasLastRepeater = loraHandler.hasLastPolledResult();
    if (snap.hasLastRepeater) {
        const auto& last = loraHandler.getLastPolledResult();
        snap.lastRepeaterName = last.repeaterName;
        snap.lastRepeaterOnline = last.online;
        snap.lastRepeaterBattMv = last.status.valid ? last.status.battMv : 0;
        snap.lastRepeaterBattPct = last.status.valid ? last.status.battPct : -1;
        snap.lastRepeaterRssi = last.rssi;
        snap.lastRepeaterSnr = last.snr;
    }
    displayManager.loop(snap);
#endif

    // Chip-Temperatur alle 5s aktualisieren
    const unsigned long nowMs = millis();
    if (lastTempSampleMs == 0 || (nowMs - lastTempSampleMs) >= 5000UL) {
        lastTempSampleMs = nowMs;
        lastChipTempC = temperatureRead();
    }

    // Echte Loop-CPU-Auslastung (Busy-Zeit vs. 1s Messfenster)
    const uint64_t loopEndUs = esp_timer_get_time();
    cpuBusyAccumUs += (loopEndUs - loopStartUs);
    const uint64_t windowElapsedUs = loopEndUs - cpuWindowStartUs;
    if (windowElapsedUs >= 1000000ULL) {
        uint64_t pct = (cpuBusyAccumUs * 100ULL) / windowElapsedUs;
        if (pct > 100ULL) pct = 100ULL;
        lastCpuUsagePct = static_cast<uint8_t>(pct);
        cpuBusyAccumUs = 0;
        cpuWindowStartUs = loopEndUs;
    }

    delay(2);
}
