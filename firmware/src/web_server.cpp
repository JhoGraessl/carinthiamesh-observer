#include "web_server.h"
#include "event_log.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <time.h>

namespace {
constexpr size_t MAX_CONFIG_BODY_BYTES = 16384;
}

ObserverWebServer::ObserverWebServer(ConfigManager& configManager,
                                     LoraHandler& loraHandler,
                                     uint16_t port)
    : _configManager(configManager),
      _loraHandler(loraHandler),
      _server(port) {}

void ObserverWebServer::begin(const SystemStatusProvider& statusProvider) {
    _statusProvider = statusProvider;

    _server.on("/api/status", HTTP_GET, [this](AsyncWebServerRequest* request) {
        handleGetStatus(request);
    });

    _server.on("/api/logs", HTTP_GET, [this](AsyncWebServerRequest* request) {
        handleGetLogs(request);
    });

    _server.on("/api/config/export", HTTP_GET, [this](AsyncWebServerRequest* request) {
        handleExportConfig(request);
    });

    _server.on(
        "/api/config/import",
        HTTP_POST,
        [](AsyncWebServerRequest* request) {
            if (request->contentLength() == 0) {
                request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Leerer Import-Body\"}");
            }
        },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
            handlePostConfigBody(request, data, len, index, total, true);
        }
    );

    _server.on("/api/config", HTTP_GET, [this](AsyncWebServerRequest* request) {
        handleGetConfig(request);
    });

    _server.on(
        "/api/config",
        HTTP_POST,
        [](AsyncWebServerRequest* request) {
            // Antwort wird nach vollstaendigem Empfang im Body-Handler gesendet.
            if (request->contentLength() == 0) {
                request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Leerer Request-Body\"}");
            }
        },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
            handlePostConfigBody(request, data, len, index, total, false);
        }
    );

    _server.on("/api/keygen", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostKeygen(request);
    });

    _server.on("/api/health/trigger", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostHealthTrigger(request);
    });

    _server.on("/api/health/trigger_all", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostHealthTriggerAll(request);
    });

    _server.on("/api/reboot", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostReboot(request);
    });

    _server.on("/api/shutdown", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostShutdown(request);
    });

    // Statische Dateien aus LittleFS ausliefern
    _server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

    _server.onNotFound([](AsyncWebServerRequest* request) {
        if (request->url().startsWith("/api/")) {
            request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"Endpoint nicht gefunden\"}");
            return;
        }
        if (LittleFS.exists("/index.html")) {
            request->send(LittleFS, "/index.html", "text/html");
        } else {
            request->send(404, "text/plain", "index.html nicht im LittleFS gefunden. Bitte LittleFS flashen.");
        }
    });

    _server.begin();
    Serial.println("[WEB] AsyncWebServer gestartet auf Port 80.");
}

void ObserverWebServer::handleGetStatus(AsyncWebServerRequest* request) {
    const auto& cfg = _configManager.getConfig();
    const bool apMode = _statusProvider.isApMode ? _statusProvider.isApMode() : false;
    const bool mqttConnected = _statusProvider.isMqttConnected ? _statusProvider.isMqttConnected() : false;
    const bool ntpSynced = _statusProvider.isNtpSynced ? _statusProvider.isNtpSynced() : false;

    size_t enabledRepeaters = 0;
    for (const auto& r : cfg.repeaters) {
        if (r.enabled) {
            enabledRepeaters++;
        }
    }

    JsonDocument doc;
    doc["node_name"] = cfg.nodeName;
    doc["board_name"] = BOARD_NAME;
    doc["board_slug"] = BOARD_SLUG;
    doc["firmware_version"] = FIRMWARE_VERSION;
    doc["has_display"] = (HAS_DISPLAY != 0);
    doc["iata"] = cfg.iata;
    doc["public_key"] = cfg.publicKey;
    doc["uptime_s"] = static_cast<uint32_t>(millis() / 1000UL);
    doc["free_heap"] = ESP.getFreeHeap();
    doc["wifi_mode"] = apMode ? "AP" : "STA";
    doc["wifi_ssid"] = apMode ? "CarinthiaMesh-Setup" : WiFi.SSID();
    doc["wifi_ip"] = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
    doc["wifi_rssi"] = apMode ? 0 : WiFi.RSSI();
    doc["mqtt_connected"] = mqttConnected;
    JsonArray brokersArr = doc["mqtt_brokers"].to<JsonArray>();
    size_t brokersEnabled = 0;
    size_t brokersConnected = 0;
    if (_statusProvider.getBrokerStatuses) {
        const auto statuses = _statusProvider.getBrokerStatuses();
        for (const auto& bs : statuses) {
            if (bs.enabled) brokersEnabled++;
            if (bs.enabled && bs.connected) brokersConnected++;
            JsonObject bo = brokersArr.add<JsonObject>();
            bo["name"] = bs.name;
            bo["host"] = bs.host;
            bo["port"] = bs.port;
            bo["transport"] = bs.transport;
            bo["enabled"] = bs.enabled;
            bo["connected"] = bs.connected;
        }
    }
    doc["mqtt_enabled_count"] = brokersEnabled;
    doc["mqtt_connected_count"] = brokersConnected;
    doc["status_topic"] = _configManager.getResolvedStatusTopic();
    doc["packets_topic"] = _configManager.getResolvedPacketsTopic();
    doc["health_topic"] = _configManager.getResolvedHealthTopic();
    doc["lora_ready"] = _loraHandler.isReady();
    doc["lora_mock"] = _loraHandler.isMock();
    doc["packets_received"] = _loraHandler.getPacketsReceived();
    if (_loraHandler.hasNoiseFloor()) {
        doc["noise_floor"] = roundf(_loraHandler.getNoiseFloorDbm() * 10.0f) / 10.0f;
    } else {
        doc["noise_floor"] = nullptr;
    }
    doc["battery_mv"] = _loraHandler.getObserverBatteryMv();
    int8_t obsBattPct = _loraHandler.getObserverBatteryPct();
    if (obsBattPct >= 0) {
        doc["battery_pct"] = obsBattPct;
    } else {
        doc["battery_pct"] = nullptr;
    }
    doc["ntp_synced"] = ntpSynced;
    doc["current_epoch"] = static_cast<int64_t>(time(nullptr));
    doc["last_health_check_epoch"] = static_cast<int64_t>(_loraHandler.getLastHealthCheckEpoch());
    doc["last_health_check_summary"] = _loraHandler.getLastHealthCheckSummary();
    doc["health_checks_completed"] = _loraHandler.getHealthChecksCompleted();
    doc["check_in_progress"] = _loraHandler.isCheckInProgress();
    doc["repeaters_total"] = cfg.repeaters.size();
    doc["repeaters_enabled"] = enabledRepeaters;

    JsonArray repArr = doc["repeaters"].to<JsonArray>();
    for (const auto& r : cfg.repeaters) {
        JsonObject ro = repArr.add<JsonObject>();
        ro["name"] = r.name;
        ro["pubkey"] = r.pubkey;
        ro["enabled"] = r.enabled;
        ro["guest_mode"] = r.adminPass.isEmpty();

        String pathStr;
        for (size_t i = 0; i < r.path.size(); ++i) {
            if (i > 0) pathStr += ", ";
            pathStr += r.path[i];
        }
        ro["path"] = pathStr;

        const RepeaterCacheEntry* cache = _loraHandler.getRepeaterCache(r.pubkey);
        if (cache && cache->hasResult) {
            ro["has_result"] = true;
            ro["online"] = cache->online;
            ro["rtt_ms"] = cache->rttMs;
            ro["rssi"] = cache->rssi;
            ro["snr"] = cache->snr;
            ro["last_check_epoch"] = static_cast<int64_t>(cache->lastCheckEpoch);
            ro["owner_info"] = cache->lastOwnerInfo;

            if (cache->status.valid) {
                JsonObject st = ro["status"].to<JsonObject>();
                st["batt_mv"] = cache->status.battMv;
                if (cache->status.battPct >= 0) {
                    st["batt_pct"] = cache->status.battPct;
                } else {
                    st["batt_pct"] = nullptr;
                }
                st["tx_queue_len"] = cache->status.txQueueLen;
                st["noise_floor"] = cache->status.noiseFloor;
                st["last_rssi"] = cache->status.lastRssi;
                st["packets_recv"] = cache->status.packetsRecv;
                st["packets_sent"] = cache->status.packetsSent;
                st["air_time_s"] = cache->status.airTimeS;
                st["uptime_s"] = cache->status.uptimeS;
                st["sent_flood"] = cache->status.sentFlood;
                st["sent_direct"] = cache->status.sentDirect;
                st["recv_flood"] = cache->status.recvFlood;
                st["recv_direct"] = cache->status.recvDirect;
                st["err_events"] = cache->status.errEvents;
                st["last_snr"] = cache->status.lastSnr;
                st["direct_dups"] = cache->status.directDups;
                st["flood_dups"] = cache->status.floodDups;
                if (cache->status.hasRxAirTime) {
                    st["rx_air_time_s"] = cache->status.rxAirTimeS;
                }
                st["tx_duty_cycle_pct"] = cache->status.txDutyCyclePct;
                st["rx_duty_cycle_pct"] = cache->status.rxDutyCyclePct;
            }

            if (!cache->telemetryRaw.empty()) {
                JsonObject tel = ro["telemetry"].to<JsonObject>();
                MeshCoreProto::decodeCayenneLpp(
                    cache->telemetryRaw.data(),
                    cache->telemetryRaw.size(),
                    tel
                );
            }
        } else {
            ro["has_result"] = false;
            ro["online"] = false;
        }
    }

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
}

void ObserverWebServer::handleGetLogs(AsyncWebServerRequest* request) {
    request->send(200, "application/json", EventLog::instance().toJson());
}

void ObserverWebServer::handleGetConfig(AsyncWebServerRequest* request) {
    request->send(200, "application/json", _configManager.toJson(false));
}

void ObserverWebServer::handleExportConfig(AsyncWebServerRequest* request) {
    String rawName = _configManager.getConfig().nodeName;
    rawName.trim();
    String cleanName;
    cleanName.reserve(rawName.length());
    bool lastUnderscore = false;
    for (size_t i = 0; i < rawName.length(); ++i) {
        const char c = rawName.charAt(i);
        if (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '.') {
            cleanName += c;
            lastUnderscore = false;
        } else if (!lastUnderscore) {
            cleanName += '_';
            lastUnderscore = true;
        }
    }
    while (cleanName.startsWith("_")) cleanName.remove(0, 1);
    while (cleanName.endsWith("_")) cleanName.remove(cleanName.length() - 1);
    if (cleanName.isEmpty()) {
        cleanName = "observer";
    }

    String filename = cleanName;
    const time_t nowEpoch = time(nullptr);
    if (nowEpoch > 1700000000L) {
        struct tm tmInfo;
        gmtime_r(&nowEpoch, &tmInfo);
        char tsBuf[24];
        strftime(tsBuf, sizeof(tsBuf), "_%Y-%m-%d_%H-%M", &tmInfo);
        filename += tsBuf;
    }
    filename += ".json";

    AsyncWebServerResponse* response =
        request->beginResponse(200, "application/json", _configManager.toJson(true));
    response->addHeader("Content-Disposition", "attachment; filename=\"" + filename + "\"");
    request->send(response);
}

void ObserverWebServer::handlePostConfigBody(AsyncWebServerRequest* request,
                                             uint8_t* data,
                                             size_t len,
                                             size_t index,
                                             size_t total,
                                             bool rebootAfterSave) {
    if (total == 0 || total > MAX_CONFIG_BODY_BYTES) {
        if (index == 0) {
            request->send(413, "application/json", "{\"status\":\"error\",\"message\":\"Payload zu gross oder leer\"}");
        }
        return;
    }

    if (index == 0) {
        auto* buffer = new String();
        buffer->reserve(total + 1);
        request->_tempObject = buffer;
    }

    auto* buffer = reinterpret_cast<String*>(request->_tempObject);
    if (!buffer) {
        return;
    }

    for (size_t i = 0; i < len; ++i) {
        *buffer += static_cast<char>(data[i]);
    }

    if (index + len == total) {
        String body = *buffer;
        delete buffer;
        request->_tempObject = nullptr;

        if (!_configManager.fromJson(body)) {
            request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Ungueltiges JSON oder ungueltige 2-Byte-Hops (exakt 4 Hex-Zeichen pro Hop)\"}");
            return;
        }

        if (!_configManager.save()) {
            request->send(500, "application/json", "{\"status\":\"error\",\"message\":\"Speichern auf LittleFS fehlgeschlagen\"}");
            return;
        }

        if (_statusProvider.onConfigSaved) {
            _statusProvider.onConfigSaved();
        }

        if (rebootAfterSave) {
            request->send(200, "application/json", "{\"status\":\"ok\",\"message\":\"Konfiguration importiert. Geraet startet neu...\"}");
            if (_statusProvider.requestReboot) {
                _statusProvider.requestReboot();
            }
        } else {
            request->send(200, "application/json", "{\"status\":\"ok\",\"message\":\"Konfiguration gespeichert\"}");
        }
    }
}

void ObserverWebServer::handlePostKeygen(AsyncWebServerRequest* request) {
    if (!_configManager.generateKeypair() || !_configManager.save()) {
        request->send(500, "application/json", "{\"status\":\"error\",\"message\":\"Keypair-Generierung fehlgeschlagen\"}");
        return;
    }

    JsonDocument doc;
    doc["status"] = "ok";
    doc["public_key"] = _configManager.getConfig().publicKey;
    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
}

void ObserverWebServer::handlePostHealthTrigger(AsyncWebServerRequest* request) {
    if (!request->hasParam("pubkey")) {
        request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Parameter 'pubkey' fehlt\"}");
        return;
    }

    String pubkey = request->getParam("pubkey")->value();
    HealthTriggerResult res = _loraHandler.triggerSingleRepeaterCheck(pubkey);

    if (res == HealthTriggerResult::STARTED) {
        request->send(200, "application/json", "{\"status\":\"ok\",\"message\":\"Health-Check gestartet (Status, Telemetrie & Owner-Info)\"}");
    } else if (res == HealthTriggerResult::ALREADY_BUSY) {
        request->send(409, "application/json", "{\"status\":\"busy\",\"message\":\"Es laeuft bereits ein Health-Check. Bitte kurz warten.\"}");
    } else {
        request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"Repeater nicht in gespeicherter Konfiguration gefunden. Bitte zuerst speichern.\"}");
    }
}

void ObserverWebServer::handlePostHealthTriggerAll(AsyncWebServerRequest* request) {
    HealthTriggerResult res = _loraHandler.triggerAllRepeatersCheck(true);

    if (res == HealthTriggerResult::STARTED) {
        request->send(200, "application/json", "{\"status\":\"ok\",\"message\":\"Health-Check fuer alle aktivierten Repeater gestartet\"}");
    } else if (res == HealthTriggerResult::ALREADY_BUSY) {
        request->send(409, "application/json", "{\"status\":\"busy\",\"message\":\"Es laeuft bereits ein Health-Check. Bitte kurz warten.\"}");
    } else {
        request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Keine aktivierten Repeater konfiguriert\"}");
    }
}

void ObserverWebServer::handlePostReboot(AsyncWebServerRequest* request) {
    request->send(200, "application/json", "{\"status\":\"rebooting\",\"message\":\"Geraet startet neu...\"}");
    if (_statusProvider.requestReboot) {
        _statusProvider.requestReboot();
    }
}

void ObserverWebServer::handlePostShutdown(AsyncWebServerRequest* request) {
    request->send(200, "application/json", "{\"status\":\"shutting_down\",\"message\":\"Observer schaltet ab (Deep-Sleep). Zum Aufwecken PRG oder RST druecken.\"}");
    if (_statusProvider.requestShutdown) {
        _statusProvider.requestShutdown();
    }
}
