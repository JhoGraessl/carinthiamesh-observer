#include "web_server.h"
#include "event_log.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <time.h>

#include "web_ui_gz.h"  // generiert von scripts/embed_web_ui.py ins Build-Verzeichnis

namespace {
constexpr size_t MAX_CONFIG_BODY_BYTES = 16384;
constexpr size_t MAX_OTA_SETTINGS_BYTES = 2048;

void sendJsonStatus(AsyncWebServerRequest* request, int code, const char* status, const String& message) {
    JsonDocument doc;
    doc["status"] = status;
    doc["message"] = message;
    String out;
    serializeJson(doc, out);
    request->send(code, "application/json", out);
}
}

ObserverWebServer::ObserverWebServer(ConfigManager& configManager,
                                     LoraHandler& loraHandler,
                                     OtaManager& otaManager,
                                     uint16_t port)
    : _configManager(configManager),
      _loraHandler(loraHandler),
      _otaManager(otaManager),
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

    _server.on("/api/repeater/trace", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostRepeaterTrace(request);
    });

    _server.on("/api/repeater/trace", HTTP_GET, [this](AsyncWebServerRequest* request) {
        handleGetRepeaterTrace(request);
    });

    _server.on("/api/reboot", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostReboot(request);
    });

    _server.on("/api/shutdown", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostShutdown(request);
    });

    // --- OTA-Updates ---
    _server.on("/api/ota/status", HTTP_GET, [this](AsyncWebServerRequest* request) {
        handleGetOtaStatus(request);
    });

    _server.on("/api/ota/check", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostOtaCheck(request);
    });

    _server.on("/api/ota/install", HTTP_POST, [this](AsyncWebServerRequest* request) {
        handlePostOtaInstall(request);
    });

    _server.on(
        "/api/ota/upload",
        HTTP_POST,
        [this](AsyncWebServerRequest* request) { handleOtaUploadDone(request); },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
            handleOtaUploadBody(request, data, len, index, total);
        }
    );

    _server.on(
        "/api/ota/settings",
        HTTP_POST,
        [](AsyncWebServerRequest* request) {
            if (request->contentLength() == 0) {
                request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Leerer Request-Body\"}");
            }
        },
        nullptr,
        [this](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
            handleOtaSettingsBody(request, data, len, index, total);
        }
    );

    // Web-UI aus der Firmware (eingebettete Kopie von data/index.html), damit OTA-Updates die
    // passende UI mitbringen. Vor serveStatic registriert -> hat Vorrang vor LittleFS/index.html.
    _server.on("/", HTTP_GET, [this](AsyncWebServerRequest* request) { handleWebUi(request); });
    _server.on("/index.html", HTTP_GET, [this](AsyncWebServerRequest* request) { handleWebUi(request); });

    // Statische Dateien aus LittleFS ausliefern
    _server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

    _server.onNotFound([this](AsyncWebServerRequest* request) {
        if (request->url().startsWith("/api/")) {
            request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"Endpoint nicht gefunden\"}");
            return;
        }
        handleWebUi(request);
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
    doc["has_fem"] = _loraHandler.hasFem();
    doc["fem_type"] = _loraHandler.getFemTypeName();
    doc["lna_can_control"] = _loraHandler.canControlLna();
    doc["lora_lna_enabled"] = _loraHandler.isLnaEnabled();
    doc["lora_tx_power"] = _loraHandler.getTxPowerDbm();
    doc["lora_tx_power_min"] = LORA_MIN_TX_POWER_DBM;
    doc["lora_tx_power_max"] = LORA_MAX_TX_POWER_DBM;
    doc["lora_tx_power_default"] = LORA_DEFAULT_TX_POWER_DBM;
    doc["trace_in_progress"] = _loraHandler.isTraceInProgress();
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

void ObserverWebServer::handlePostRepeaterTrace(AsyncWebServerRequest* request) {
    if (!request->hasParam("pubkey")) {
        request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Parameter 'pubkey' fehlt\"}");
        return;
    }

    String pubkey = request->getParam("pubkey")->value();
    HealthTriggerResult res = _loraHandler.triggerTracePath(pubkey);

    if (res == HealthTriggerResult::STARTED) {
        const auto& ts = _loraHandler.getTraceState();
        JsonDocument doc;
        doc["status"] = "ok";
        doc["message"] = "Trace Path gesendet (" + ts.repeaterName + ")";
        doc["repeater_name"] = ts.repeaterName;
        doc["repeater_pubkey"] = ts.repeaterPubkey;
        doc["timeout_ms"] = ts.timeoutMs;
        JsonArray hops = doc["planned_hops"].to<JsonArray>();
        for (const auto& h : ts.plannedHops) {
            hops.add(h);
        }
        String out;
        serializeJson(doc, out);
        request->send(200, "application/json", out);
    } else if (res == HealthTriggerResult::ALREADY_BUSY) {
        request->send(409, "application/json", "{\"status\":\"busy\",\"message\":\"Es laeuft bereits ein Health-Check oder Trace. Bitte kurz warten.\"}");
    } else {
        request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"Repeater nicht in gespeicherter Konfiguration gefunden. Bitte zuerst speichern.\"}");
    }
}

void ObserverWebServer::handleGetRepeaterTrace(AsyncWebServerRequest* request) {
    const auto& ts = _loraHandler.getTraceState();
    JsonDocument doc;
    doc["in_progress"] = _loraHandler.isTraceInProgress();
    doc["completed"] = ts.completed;
    doc["success"] = ts.success;
    doc["error"] = ts.error;
    doc["repeater_name"] = ts.repeaterName;
    doc["repeater_pubkey"] = ts.repeaterPubkey;
    doc["rtt_ms"] = ts.rttMs;
    doc["timeout_ms"] = ts.timeoutMs;
    doc["attempt"] = ts.attempt;
    doc["max_attempts"] = ts.maxAttempts;
    doc["timestamp"] = static_cast<int64_t>(ts.timestamp);

    JsonArray planned = doc["planned_hops"].to<JsonArray>();
    for (const auto& h : ts.plannedHops) {
        planned.add(h);
    }

    if (ts.success && ts.result.valid) {
        doc["return_rssi"] = roundf(ts.result.returnRssi * 10.0f) / 10.0f;
        doc["return_snr"] = roundf(ts.result.returnSnr * 100.0f) / 100.0f;
        JsonArray hops = doc["hops"].to<JsonArray>();
        for (size_t i = 0; i < ts.result.hops.size(); ++i) {
            JsonObject ho = hops.add<JsonObject>();
            ho["hash"] = ts.result.hops[i];
            if (i < ts.result.hopSnrs.size()) {
                ho["snr"] = roundf(ts.result.hopSnrs[i] * 100.0f) / 100.0f;
            } else {
                ho["snr"] = nullptr;
            }
        }
    }

    String out;
    serializeJson(doc, out);
    request->send(200, "application/json", out);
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

void ObserverWebServer::handleWebUi(AsyncWebServerRequest* request) {
    AsyncWebServerResponse* response = request->beginResponse(200, "text/html", WEB_UI_GZ, WEB_UI_GZ_LEN);
    response->addHeader("Content-Encoding", "gzip");
    response->addHeader("Cache-Control", "no-cache");
    request->send(response);
}

// ---------------------------------------------------------------------------
// OTA
// ---------------------------------------------------------------------------

bool ObserverWebServer::authorizeOta(AsyncWebServerRequest* request, String& outMsg, int& outCode) {
    const unsigned long now = millis();
    if (_otaAuthBlockedUntilMs != 0 && static_cast<long>(_otaAuthBlockedUntilMs - now) > 0) {
        outCode = 429;
        outMsg = "Zu viele Fehlversuche, bitte kurz warten";
        return false;
    }

    if (!_configManager.hasOtaPassword()) {
        // Ohne Passwort nur im Heimnetz (STA), nie ueber den offenen Setup-AP.
        const bool apMode = _statusProvider.isApMode ? _statusProvider.isApMode() : false;
        if (apMode) {
            outCode = 403;
            outMsg = "OTA ueber den offenen Setup-AP ist nur mit gesetztem OTA-Passwort erlaubt";
            return false;
        }
        return true;
    }

    const String given = request->hasHeader("X-OTA-Password") ? request->header("X-OTA-Password") : String();
    if (given.isEmpty()) {
        outCode = 401;
        outMsg = "OTA-Passwort erforderlich";
        return false;
    }
    if (!_configManager.checkOtaPassword(given)) {
        if (_otaAuthFailures < 30) _otaAuthFailures++;
        _otaAuthBlockedUntilMs = now + 1000UL * _otaAuthFailures;
        if (_otaAuthBlockedUntilMs == 0) _otaAuthBlockedUntilMs = 1;
        EventLog::instance().log("SYS", "warn", "OTA: Falsches Passwort von " + request->client()->remoteIP().toString());
        outCode = 401;
        outMsg = "Falsches OTA-Passwort";
        return false;
    }
    _otaAuthFailures = 0;
    _otaAuthBlockedUntilMs = 0;
    return true;
}

void ObserverWebServer::handleGetOtaStatus(AsyncWebServerRequest* request) {
    JsonDocument doc;
    _otaManager.toJson(doc.to<JsonObject>());
    String out;
    serializeJson(doc, out);
    request->send(200, "application/json", out);
}

void ObserverWebServer::handlePostOtaCheck(AsyncWebServerRequest* request) {
    const bool apMode = _statusProvider.isApMode ? _statusProvider.isApMode() : false;
    if (apMode) {
        sendJsonStatus(request, 409, "error", "Kein Internet im Setup-AP-Modus. Bitte zuerst WLAN konfigurieren oder Datei-Upload nutzen.");
        return;
    }
    String err;
    if (!_otaManager.startCheck(err)) {
        sendJsonStatus(request, 409, "error", err);
        return;
    }
    sendJsonStatus(request, 202, "ok", "Suche nach Updates gestartet");
}

void ObserverWebServer::handlePostOtaInstall(AsyncWebServerRequest* request) {
    String msg;
    int code = 0;
    if (!authorizeOta(request, msg, code)) {
        sendJsonStatus(request, code, "error", msg);
        return;
    }
    String err;
    if (!_otaManager.startInstall(err)) {
        sendJsonStatus(request, 409, "error", err);
        return;
    }
    sendJsonStatus(request, 202, "ok", "Update wird heruntergeladen und installiert");
}

void ObserverWebServer::handleOtaUploadBody(AsyncWebServerRequest* request,
                                            uint8_t* data,
                                            size_t len,
                                            size_t index,
                                            size_t total) {
    if (index == 0) {
        if (_uploadRequest != nullptr) {
            // Anderer Upload laeuft bereits -> diesen Request ignorieren (Antwort im Done-Handler)
            return;
        }
        _uploadRequest = request;
        _uploadCode = 0;
        _uploadMsg = "";
        // Bei Verbindungsabbruch (auch nach Ablehnung) Upload-Slot freigeben und ggf. abbrechen
        request->onDisconnect([this, request]() {
            if (_uploadRequest == request) {
                _otaManager.uploadAbort("Upload abgebrochen (Verbindung getrennt)");
                _uploadRequest = nullptr;
            }
        });

        String msg;
        int code = 0;
        if (!authorizeOta(request, msg, code)) {
            _uploadCode = code;
            _uploadMsg = msg;
            return;
        }
        const bool force = request->hasHeader("X-OTA-Force") && request->header("X-OTA-Force") == "1";
        String err;
        if (!_otaManager.uploadBegin(total, force, err)) {
            _uploadCode = 409;
            _uploadMsg = err;
            return;
        }
    }

    if (_uploadRequest != request || _uploadCode != 0) {
        return;  // abgelehnt oder fremder Request: restliche Daten verwerfen
    }

    String err;
    if (!_otaManager.uploadWrite(data, len, err)) {
        _uploadCode = 400;
        _uploadMsg = err;
        return;
    }

    if (index + len == total) {
        if (!_otaManager.uploadEnd(err)) {
            _uploadCode = 400;
            _uploadMsg = err;
            return;
        }
        _uploadCode = 200;
        _uploadMsg = "Firmware installiert. Observer startet neu...";
    }
}

void ObserverWebServer::handleOtaUploadDone(AsyncWebServerRequest* request) {
    if (_uploadRequest != request) {
        if (request->contentLength() == 0) {
            sendJsonStatus(request, 400, "error", "Leerer Upload");
        } else {
            sendJsonStatus(request, 409, "error", "Es laeuft bereits ein Upload");
        }
        return;
    }
    _uploadRequest = nullptr;
    int code = _uploadCode;
    String msg = _uploadMsg;
    if (code == 0) {
        // Body unvollstaendig (sollte nicht vorkommen) -> Vorgang verwerfen
        _otaManager.uploadAbort("Upload unvollstaendig");
        code = 400;
        msg = "Upload unvollstaendig";
    }
    sendJsonStatus(request, code, code == 200 ? "ok" : "error", msg);
}

void ObserverWebServer::handleOtaSettingsBody(AsyncWebServerRequest* request,
                                              uint8_t* data,
                                              size_t len,
                                              size_t index,
                                              size_t total) {
    if (total == 0 || total > MAX_OTA_SETTINGS_BYTES) {
        if (index == 0) sendJsonStatus(request, 413, "error", "Payload zu gross oder leer");
        return;
    }
    if (index == 0) {
        _settingsRequest = request;
        _settingsBody = "";
        _settingsBody.reserve(total);
    }
    if (_settingsRequest != request) {
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        _settingsBody += static_cast<char>(data[i]);
    }
    if (index + len != total) {
        return;
    }
    _settingsRequest = nullptr;

    // Passwort-Pruefung erfolgt hier ueber das Header-Feld X-OTA-Password (aktuelles Passwort)
    String msg;
    int code = 0;
    if (!authorizeOta(request, msg, code)) {
        sendJsonStatus(request, code, "error", msg);
        return;
    }

    JsonDocument doc;
    if (deserializeJson(doc, _settingsBody) || !doc.is<JsonObject>()) {
        sendJsonStatus(request, 400, "error", "Ungueltiges JSON");
        return;
    }
    _settingsBody = "";

    auto& cfg = _configManager.getConfig();
    const String oldHash = cfg.otaPasswordHash;
    const String oldUrl = cfg.otaUrl;

    if (!doc["ota_url"].isNull()) {
        String url = doc["ota_url"] | "";
        url.trim();
        if (url.isEmpty()) url = DEFAULT_OTA_URL;
        if (!ConfigManager::isValidOtaUrl(url)) {
            sendJsonStatus(request, 400, "error", "Update-URL muss mit https:// beginnen");
            return;
        }
        cfg.otaUrl = url;
    }
    if (!doc["new_password"].isNull()) {
        const String pw = doc["new_password"] | "";
        if (!pw.isEmpty() && pw.length() < 8) {
            sendJsonStatus(request, 400, "error", "OTA-Passwort muss mindestens 8 Zeichen haben");
            return;
        }
        _configManager.setOtaPassword(pw);
    }

    if (!_configManager.save()) {
        cfg.otaPasswordHash = oldHash;
        cfg.otaUrl = oldUrl;
        sendJsonStatus(request, 500, "error", "Speichern auf LittleFS fehlgeschlagen");
        return;
    }
    EventLog::instance().log("SYS", "info", "OTA: Einstellungen geaendert");
    sendJsonStatus(request, 200, "ok", "OTA-Einstellungen gespeichert");
}
