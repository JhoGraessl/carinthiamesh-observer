#include <Arduino.h>
#include <WiFi.h>
#include <atomic>
#include <cstring>
#include <esp_log.h>
#include <mqtt_client.h>
#include <time.h>

#include "config_manager.h"
#include "event_log.h"
#include "lora_handler.h"
#include "web_server.h"

namespace {
constexpr const char* AP_SSID = "CarinthiaMesh-Setup";
const IPAddress AP_IP(192, 168, 4, 1);
const IPAddress AP_GATEWAY(192, 168, 4, 1);
const IPAddress AP_SUBNET(255, 255, 255, 0);

constexpr unsigned long WIFI_CONNECT_TIMEOUT_MS = 30000UL;
constexpr unsigned long REBOOT_DELAY_MS = 600UL;
constexpr const char* NTP_SERVER = "pool.ntp.org";

ConfigManager configManager;
LoraHandler loraHandler(configManager);
ObserverWebServer webServer(configManager, loraHandler, 80);

esp_mqtt_client_handle_t mqttClient = nullptr;
std::atomic<bool> mqttConnected{false};
std::atomic<bool> needsStatusPublish{false};
bool lastLoggedMqttConnected = false;

bool isApMode = false;
bool rebootScheduled = false;
unsigned long rebootRequestedAtMs = 0;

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
    while (WiFi.status() != WL_CONNECTED && (millis() - startMs) < WIFI_CONNECT_TIMEOUT_MS) {
        delay(250);
        Serial.print(".");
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
        delay(200);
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

void mqttEventHandler(void* /*handlerArgs*/,
                      esp_event_base_t /*base*/,
                      int32_t eventId,
                      void* /*eventData*/) {
    switch (static_cast<esp_mqtt_event_id_t>(eventId)) {
        case MQTT_EVENT_CONNECTED:
            mqttConnected.store(true);
            needsStatusPublish.store(true);
            break;
        case MQTT_EVENT_DISCONNECTED:
            mqttConnected.store(false);
            break;
        case MQTT_EVENT_ERROR:
            mqttConnected.store(false);
            break;
        default:
            break;
    }
}

esp_mqtt_transport_t resolveTransportEnum(const String& transport) {
    if (transport == "tls") {
        return MQTT_TRANSPORT_OVER_SSL;
    }
    if (transport == "ws") {
        return MQTT_TRANSPORT_OVER_WS;
    }
    if (transport == "wss") {
        return MQTT_TRANSPORT_OVER_WSS;
    }
    return MQTT_TRANSPORT_OVER_TCP;
}

void startMqttClient() {
    if (isApMode || !configManager.hasValidMqtt()) {
        Serial.println("[MQTT] Nicht gestartet (AP-Modus oder kein Host konfiguriert).");
        return;
    }

    const auto& cfg = configManager.getConfig();
    const String clientId =
        cfg.nodeName + "-" + String(static_cast<uint32_t>(ESP.getEfuseMac() & 0xFFFFFF), HEX);
    const String wsPath = cfg.mqttWsPath.isEmpty() ? String("/") : cfg.mqttWsPath;
    const bool isWs = (cfg.mqttTransport == "ws" || cfg.mqttTransport == "wss");
    const bool isTls = (cfg.mqttTransport == "tls" || cfg.mqttTransport == "wss");

    esp_mqtt_client_config_t mqtt_cfg = {};
    memset(&mqtt_cfg, 0, sizeof(mqtt_cfg));

    mqtt_cfg.host = cfg.mqttHost.c_str();
    mqtt_cfg.port = cfg.mqttPort;
    mqtt_cfg.transport = resolveTransportEnum(cfg.mqttTransport);
    mqtt_cfg.keepalive = cfg.mqttKeepalive;
    mqtt_cfg.client_id = clientId.isEmpty() ? nullptr : clientId.c_str();
    mqtt_cfg.username = cfg.mqttUser.isEmpty() ? nullptr : cfg.mqttUser.c_str();
    mqtt_cfg.password = cfg.mqttPass.isEmpty() ? nullptr : cfg.mqttPass.c_str();
    mqtt_cfg.disable_auto_reconnect = false;

    if (isWs) {
        mqtt_cfg.path = wsPath.c_str();
    }

    if (isTls) {
        // Zertifikatspruefung optional/skipbar fuer selbstsignierte oder wechselnde LetsEncrypt-Certs
        mqtt_cfg.cert_pem = nullptr;
        mqtt_cfg.use_global_ca_store = false;
        mqtt_cfg.crt_bundle_attach = nullptr;
        mqtt_cfg.skip_cert_common_name_check = cfg.mqttSkipCertVerify;
    }

    Serial.printf("[MQTT] Starte esp_mqtt_client -> %s://%s:%u%s (client_id=%s, keepalive=%us, skip_cert=%s)\n",
                  cfg.mqttTransport.c_str(),
                  cfg.mqttHost.c_str(),
                  cfg.mqttPort,
                  isWs ? wsPath.c_str() : "",
                  clientId.c_str(),
                  cfg.mqttKeepalive,
                  cfg.mqttSkipCertVerify ? "true" : "false");

    esp_log_level_set("MQTT_CLIENT", ESP_LOG_VERBOSE);

    mqttClient = esp_mqtt_client_init(&mqtt_cfg);
    if (!mqttClient) {
        Serial.println("[MQTT] FEHLER: esp_mqtt_client_init() fehlgeschlagen.");
        return;
    }

    esp_mqtt_client_register_event(
        mqttClient,
        static_cast<esp_mqtt_event_id_t>(ESP_EVENT_ANY_ID),
        mqttEventHandler,
        nullptr
    );

    esp_err_t err = esp_mqtt_client_start(mqttClient);
    if (err != ESP_OK) {
        Serial.printf("[MQTT] FEHLER: esp_mqtt_client_start() Code: 0x%x\n", err);
    }
}

bool publishMqtt(const String& topic, const String& payload, bool retain = false) {
    if (!mqttClient || !mqttConnected.load()) {
        return false;
    }
    int msgId = esp_mqtt_client_publish(
        mqttClient,
        topic.c_str(),
        payload.c_str(),
        static_cast<int>(payload.length()),
        0,
        retain ? 1 : 0
    );
    return msgId >= 0;
}
}  // namespace

void setup() {
    Serial.begin(115200);
    delay(500);
    Serial.println();
    Serial.println("==========================================");
    Serial.println("  CarinthiaMesh Observer (ESP32-S3 MVP)   ");
    Serial.println("==========================================");

    // 1. Konfiguration aus LittleFS laden
    configManager.begin();
    EventLog::instance().log("SYS", "info", "Observer gestartet (" + String(FIRMWARE_VERSION) + ")");

    // 2. Wio-SX1262 (LoRa & Scheduler) komplett initialisieren, bevor Netzwerk/MQTT startet
    loraHandler.setMqttCallbacks(
        [](const String& topic, const String& payload, bool retain) -> bool {
            return publishMqtt(topic, payload, retain);
        },
        []() -> bool {
            return mqttConnected.load();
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
    statusProvider.isMqttConnected = []() { return mqttConnected.load(); };
    statusProvider.isNtpSynced = []() { return isNtpSynced(); };
    statusProvider.requestReboot = []() {
        rebootScheduled = true;
        rebootRequestedAtMs = millis();
    };
    webServer.begin(statusProvider);

    // 5. MQTT erst starten, wenn LoRa, WLAN und Webserver bereit sind
    if (wifiConnected) {
        startMqttClient();
    }

    Serial.println("[SYS] Setup abgeschlossen.");
}

void loop() {
    if (rebootScheduled && (millis() - rebootRequestedAtMs) >= REBOOT_DELAY_MS) {
        Serial.println("[SYS] Neustart wird ausgefuehrt...");
        if (mqttClient) {
            esp_mqtt_client_stop(mqttClient);
        }
        delay(50);
        ESP.restart();
    }

    const bool mqttNow = mqttConnected.load();
    if (mqttNow != lastLoggedMqttConnected) {
        lastLoggedMqttConnected = mqttNow;
        if (mqttNow) {
            EventLog::instance().log("MQTT", "ok", "Mit Broker verbunden (" + configManager.getConfig().mqttHost + ")");
        } else {
            EventLog::instance().log("MQTT", "warn", "Verbindung zum Broker getrennt");
        }
    }

    if (needsStatusPublish.exchange(false) && mqttNow) {
        Serial.println("[MQTT] Verbunden (esp_mqtt_client) - sende initialen Status.");
        loraHandler.publishHeartbeatNow();
    }

    loraHandler.loop();
    delay(10);
}
