#include "lora_handler.h"
#include "event_log.h"

#include <ArduinoJson.h>
#include <WiFi.h>
#include <cmath>
#include <cstring>
#include <driver/rtc_io.h>
#include <esp_idf_version.h>
#include <esp_system.h>
#include <time.h>

namespace {
constexpr size_t MAX_LORA_PACKET_BYTES = 256;
constexpr unsigned long INTER_REPEATER_DELAY_MS = 2000UL;
constexpr unsigned long RETURN_PATH_PRE_TX_DELAY_MS = 1500UL;
constexpr unsigned long RETURN_PATH_PROPAGATION_DIRECT_MS = 800UL;
constexpr unsigned long RETURN_PATH_PROPAGATION_HOP_MS = 2200UL;
constexpr unsigned long NOISE_SAMPLE_INTERVAL_MS = 10000UL;
constexpr unsigned long BATT_SAMPLE_INTERVAL_MS = 30000UL;
}

#ifndef MOCK_LORA
volatile bool LoraHandler::_rxInterruptFlag = false;

void IRAM_ATTR LoraHandler::onDio1Interrupt() {
    _rxInterruptFlag = true;
}
#endif

LoraHandler::LoraHandler(ConfigManager& configManager)
    : _configManager(configManager) {}

LoraHandler::~LoraHandler() {
#ifndef MOCK_LORA
    delete _radio;
    delete _module;
#endif
}

bool LoraHandler::begin() {
    ledInit();
    sampleObserverBattery(millis());
#ifdef MOCK_LORA
    Serial.println("[LORA] MOCK_LORA aktiv - Funkhardware wird simuliert.");
    Serial.printf("[LORA] Simulierte Frequenz: %.3f MHz (BW %.1f kHz, SF %u, CR %u)\n",
                  LORA_FREQ_MHZ, LORA_BW_KHZ, LORA_SF, LORA_CR);
    _radioReady = true;
    return true;
#else
    Serial.printf("[LORA] Initialisiere SX1262 (%s)...\n", HARDWARE_MODEL);

    const auto& cfg = _configManager.getConfig();
    _txPowerDbm = cfg.loraTxPowerDbm;
    if (_txPowerDbm < LORA_MIN_TX_POWER_DBM) _txPowerDbm = LORA_MIN_TX_POWER_DBM;
    if (_txPowerDbm > LORA_MAX_TX_POWER_DBM) _txPowerDbm = LORA_MAX_TX_POWER_DBM;
    _lnaEnabled = cfg.loraLnaEnabled;

    femInit();

    SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_CS);

    _module = new Module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY, SPI);
    _radio = new SX1262(_module);

    int state = _radio->begin(
        LORA_FREQ_MHZ,
        LORA_BW_KHZ,
        LORA_SF,
        LORA_CR,
        RADIOLIB_SX126X_SYNC_WORD_PRIVATE,
        _txPowerDbm,
        LORA_PREAMBLE_LEN,
        LORA_TCXO_VOLTAGE,
        false
    );

    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[LORA] FEHLER: SX1262 begin() fehlgeschlagen, Code: %d\n", state);
        _radioReady = false;
        return false;
    }

    state = _radio->setDio2AsRfSwitch(true);
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[LORA] WARNUNG: setDio2AsRfSwitch() Code: %d\n", state);
    }

#if LORA_HAS_RF_SW_PIN
    _radio->setRfSwitchPins(LORA_RF_SW, RADIOLIB_NC);
#endif
    _radio->setCRC(true);
    _radio->setPacketReceivedAction(onDio1Interrupt);
    femSetRxMode();

    // Starte passiven Empfang fuer CoreScope/MeshCore Observer-Betrieb
    _rxInterruptFlag = false;
    state = _radio->startReceive();
    if (state != RADIOLIB_ERR_NONE) {
        Serial.printf("[LORA] WARNUNG: startReceive() Code: %d\n", state);
    }

    _radioReady = true;
    Serial.printf("[LORA] SX1262 bereit auf %.3f MHz (BW %.1f kHz, SF %u, CR %u, TX %d dBm, FEM=%s, TCXO %.1fV).\n",
                  LORA_FREQ_MHZ, LORA_BW_KHZ, LORA_SF, LORA_CR,
                  static_cast<int>(_txPowerDbm), getFemTypeName(), LORA_TCXO_VOLTAGE);
    EventLog::instance().logf("SYS", "ok", "SX1262 bereit auf %.3f MHz (TX %d dBm, FEM %s)",
                              LORA_FREQ_MHZ, static_cast<int>(_txPowerDbm), getFemTypeName());
    return true;
#endif
}

const char* LoraHandler::getFemTypeName() const {
    switch (_femType) {
        case LoraFemType::GC1109:   return "GC1109";
        case LoraFemType::KCT8103L: return "KCT8103L";
        default:                    return "none";
    }
}

void LoraHandler::femInit() {
#if HAS_LORA_FEM
    pinMode(LORA_PA_POWER_PIN, OUTPUT);
    digitalWrite(LORA_PA_POWER_PIN, HIGH);
    rtc_gpio_hold_dis(static_cast<gpio_num_t>(LORA_PA_POWER_PIN));
    delay(2);

    // Automatische FEM-Erkennung ueber den internen Pull-Widerstand an GPIO 2 (CSD):
    // GC1109 (Heltec V4.2): interner Pull-Down -> LOW  (LNA nicht per SW schaltbar)
    // KCT8103L (Heltec V4.3): interner Pull-Up -> HIGH (LNA per CTX schaltbar)
    rtc_gpio_hold_dis(static_cast<gpio_num_t>(LORA_KCT8103L_PA_CSD_PIN));
    pinMode(LORA_KCT8103L_PA_CSD_PIN, INPUT);
    delay(1);

    if (digitalRead(LORA_KCT8103L_PA_CSD_PIN) == HIGH) {
        _femType = LoraFemType::KCT8103L;
        _lnaCanControl = true;
        pinMode(LORA_KCT8103L_PA_CSD_PIN, OUTPUT);
        digitalWrite(LORA_KCT8103L_PA_CSD_PIN, HIGH);
        rtc_gpio_hold_dis(static_cast<gpio_num_t>(LORA_KCT8103L_PA_CTX_PIN));
        pinMode(LORA_KCT8103L_PA_CTX_PIN, OUTPUT);
        digitalWrite(LORA_KCT8103L_PA_CTX_PIN, _lnaEnabled ? LOW : HIGH);
        Serial.printf("[LORA] FEM erkannt: KCT8103L (V4.3, LNA steuerbar, LNA=%s)\n",
                      _lnaEnabled ? "EIN" : "AUS/Bypass");
        EventLog::instance().logf("SYS", "info", "FEM erkannt: KCT8103L (V4.3, LNA=%s)",
                                  _lnaEnabled ? "EIN" : "AUS");
    } else {
        _femType = LoraFemType::GC1109;
        _lnaCanControl = false;
        pinMode(LORA_GC1109_PA_EN_PIN, OUTPUT);
        digitalWrite(LORA_GC1109_PA_EN_PIN, HIGH);
        pinMode(LORA_GC1109_PA_TX_EN_PIN, OUTPUT);
        digitalWrite(LORA_GC1109_PA_TX_EN_PIN, LOW);
        Serial.println("[LORA] FEM erkannt: GC1109 (V4.2, LNA fix aktiv)");
        EventLog::instance().log("SYS", "info", "FEM erkannt: GC1109 (V4.2, LNA fix)");
    }
#else
    _femType = LoraFemType::NONE;
    _lnaCanControl = false;
#endif
}

void LoraHandler::femSetTxMode() {
#if HAS_LORA_FEM
    if (_femType == LoraFemType::GC1109) {
        digitalWrite(LORA_GC1109_PA_EN_PIN, HIGH);
        digitalWrite(LORA_GC1109_PA_TX_EN_PIN, HIGH);
    } else if (_femType == LoraFemType::KCT8103L) {
        digitalWrite(LORA_KCT8103L_PA_CSD_PIN, HIGH);
        digitalWrite(LORA_KCT8103L_PA_CTX_PIN, HIGH);
    }
#endif
}

void LoraHandler::femSetRxMode() {
#if HAS_LORA_FEM
    if (_femType == LoraFemType::GC1109) {
        digitalWrite(LORA_GC1109_PA_EN_PIN, HIGH);
        digitalWrite(LORA_GC1109_PA_TX_EN_PIN, LOW);
    } else if (_femType == LoraFemType::KCT8103L) {
        digitalWrite(LORA_KCT8103L_PA_CSD_PIN, HIGH);
        digitalWrite(LORA_KCT8103L_PA_CTX_PIN, _lnaEnabled ? LOW : HIGH);
    }
#endif
}

void LoraHandler::femSetSleepMode() {
#if HAS_LORA_FEM
    if (_femType == LoraFemType::GC1109) {
        digitalWrite(LORA_GC1109_PA_EN_PIN, LOW);
        digitalWrite(LORA_GC1109_PA_TX_EN_PIN, LOW);
    } else if (_femType == LoraFemType::KCT8103L) {
        digitalWrite(LORA_KCT8103L_PA_CSD_PIN, LOW);
    }
#endif
}

void LoraHandler::applyRadioConfig() {
    _radioConfigDirty = true;
}

void LoraHandler::applyPendingRadioConfig() {
    if (!_radioConfigDirty) {
        return;
    }
    _radioConfigDirty = false;

    const auto& cfg = _configManager.getConfig();
    int8_t newPwr = cfg.loraTxPowerDbm;
    if (newPwr < LORA_MIN_TX_POWER_DBM) newPwr = LORA_MIN_TX_POWER_DBM;
    if (newPwr > LORA_MAX_TX_POWER_DBM) newPwr = LORA_MAX_TX_POWER_DBM;
    const bool newLna = cfg.loraLnaEnabled;

    const bool pwrChanged = (newPwr != _txPowerDbm);
    const bool lnaChanged = (newLna != _lnaEnabled);
    _txPowerDbm = newPwr;
    _lnaEnabled = newLna;

#ifndef MOCK_LORA
    if (_radioReady && _radio && pwrChanged) {
        int st = _radio->setOutputPower(_txPowerDbm);
        if (st == RADIOLIB_ERR_NONE) {
            Serial.printf("[LORA] TX-Leistung geaendert auf %d dBm.\n", static_cast<int>(_txPowerDbm));
            EventLog::instance().logf("SYS", "ok", "LoRa TX-Leistung: %d dBm", static_cast<int>(_txPowerDbm));
        } else {
            Serial.printf("[LORA] WARNUNG: setOutputPower(%d) fehlgeschlagen, Code: %d\n",
                          static_cast<int>(_txPowerDbm), st);
        }
    }
#endif
    if (lnaChanged && _lnaCanControl) {
        femSetRxMode();
        Serial.printf("[LORA] FEM LNA umgeschaltet: %s\n", _lnaEnabled ? "EIN" : "AUS/Bypass");
        EventLog::instance().logf("SYS", "ok", "FEM LNA: %s", _lnaEnabled ? "EIN" : "AUS/Bypass");
    }
}

void LoraHandler::sleep() {
    _ledActive = false;
    ledSetPwm(0);
    femSetSleepMode();
#ifndef MOCK_LORA
    if (_radioReady && _radio) {
        _radio->sleep(false);
    }
#endif
}

void LoraHandler::setMqttCallbacks(MqttPublishFn publishFn, MqttConnectedFn connectedFn) {
    _publishFn = std::move(publishFn);
    _connectedFn = std::move(connectedFn);
}

void LoraHandler::triggerHealthCheckNow() {
    triggerAllRepeatersCheck(false);
}

HealthTriggerResult LoraHandler::triggerAllRepeatersCheck(bool manual) {
    if (_checkInProgress || isTraceInProgress()) {
        return HealthTriggerResult::ALREADY_BUSY;
    }

    _checkQueue.clear();
    for (const auto& rep : _configManager.getConfig().repeaters) {
        if (rep.enabled) {
            _checkQueue.push_back(rep);
        }
    }

    if (_checkQueue.empty()) {
        if (!manual) {
            _lastHealthCheckStartMs = millis();
            _lastHealthCheckSummary = "Keine aktiven Repeater konfiguriert";
        }
        return HealthTriggerResult::NO_TARGETS;
    }

    _checkInProgress = true;
    _singleTargetMode = false;
    _manualTrigger = manual;
    _currentQueueIndex = 0;
    _checkedInCurrentRun = 0;
    _onlineInCurrentRun = 0;
    _lastHealthCheckStartMs = millis();
    _hcState = HealthState::PREPARE_NEXT;
    _stateEnteredMs = 0;

    Serial.printf("[SCHEDULER] Starte Repeater-Health-Check (%u aktive Repeater, %s)...\n",
                  static_cast<unsigned>(_checkQueue.size()),
                  manual ? "manuell" : "planmaessig");
    EventLog::instance().logf("HEALTH", "info", "Health-Check gestartet (%u Repeater, %s)",
                              static_cast<unsigned>(_checkQueue.size()),
                              manual ? "manuell" : "planmaessig");
    return HealthTriggerResult::STARTED;
}

const RepeaterCacheEntry* LoraHandler::getRepeaterCache(const String& pubkey) const {
    String key = pubkey;
    key.trim();
    key.toUpperCase();
    auto it = _repeaterCache.find(key);
    if (it == _repeaterCache.end()) {
        return nullptr;
    }
    return &it->second;
}

size_t LoraHandler::getEnabledRepeaterCount() const {
    size_t count = 0;
    for (const auto& rep : _configManager.getConfig().repeaters) {
        if (rep.enabled) count++;
    }
    return count;
}

size_t LoraHandler::getOnlineRepeaterCount() const {
    size_t count = 0;
    for (const auto& rep : _configManager.getConfig().repeaters) {
        if (!rep.enabled) continue;
        const RepeaterCacheEntry* c = getRepeaterCache(rep.pubkey);
        if (c && c->hasResult && c->online) count++;
    }
    return count;
}

HealthTriggerResult LoraHandler::triggerSingleRepeaterCheck(const String& pubkey) {
    if (_checkInProgress || isTraceInProgress()) {
        return HealthTriggerResult::ALREADY_BUSY;
    }

    String targetKey = pubkey;
    targetKey.trim();
    targetKey.toUpperCase();
    if (targetKey.isEmpty()) {
        return HealthTriggerResult::NOT_FOUND;
    }

    for (const auto& rep : _configManager.getConfig().repeaters) {
        String repKey = rep.pubkey;
        repKey.trim();
        repKey.toUpperCase();
        if (repKey == targetKey) {
            _checkQueue.clear();
            _checkQueue.push_back(rep);
            _checkInProgress = true;
            _singleTargetMode = true;
            _manualTrigger = true;
            _currentQueueIndex = 0;
            _checkedInCurrentRun = 0;
            _onlineInCurrentRun = 0;
            _hcState = HealthState::PREPARE_NEXT;
            _stateEnteredMs = 0;
            Serial.printf("[SCHEDULER] Manueller Health-Check gestartet fuer '%s' (%s).\n",
                          rep.name.c_str(), repKey.c_str());
            EventLog::instance().logf("HEALTH", "info", "Manueller Fetch gestartet: %s (%s)",
                                      rep.name.c_str(),
                                      rep.adminPass.isEmpty() ? "Gastmodus" : "Admin");
            return HealthTriggerResult::STARTED;
        }
    }

    return HealthTriggerResult::NOT_FOUND;
}

HealthTriggerResult LoraHandler::triggerTracePath(const String& pubkey) {
    if (_checkInProgress || isTraceInProgress()) {
        return HealthTriggerResult::ALREADY_BUSY;
    }

    String targetKey = pubkey;
    targetKey.trim();
    targetKey.toUpperCase();
    if (targetKey.length() < 4) {
        return HealthTriggerResult::NOT_FOUND;
    }

    const RepeaterConfig* found = nullptr;
    for (const auto& rep : _configManager.getConfig().repeaters) {
        String repKey = rep.pubkey;
        repKey.trim();
        repKey.toUpperCase();
        if (repKey == targetKey || repKey.startsWith(targetKey)) {
            found = &rep;
            targetKey = repKey;
            break;
        }
    }

    if (!found || targetKey.length() < 4) {
        return HealthTriggerResult::NOT_FOUND;
    }

    // Round-Trip 2-Byte-Hop-Pfad bauen: [Hinweg..., Ziel-Repeater-Prefix, gespiegelter Rueckweg...]
    std::vector<String> roundTripHops;
    roundTripHops.reserve(found->path.size() * 2 + 1);
    for (const auto& hop : found->path) {
        roundTripHops.push_back(hop);
    }
    roundTripHops.push_back(targetKey.substring(0, 4));
    std::vector<String> backPath = mirrorPath(found->path);
    for (const auto& hop : backPath) {
        roundTripHops.push_back(hop);
    }

    const size_t rawHopLen = encodePathToBytes(roundTripHops, _traceRawHopBytes, sizeof(_traceRawHopBytes));
    if (rawHopLen == 0) {
        return HealthTriggerResult::NOT_FOUND;
    }
    _traceRawHopLen = rawHopLen;

    const uint8_t hopCount = static_cast<uint8_t>(roundTripHops.size());
    const uint32_t timeoutMs = calcRepeaterTimeoutMs(hopCount, 0);

    // State sauber vorbereiten, eigentliches TX erfolgt thread-sicher in LoraHandler::loop() (Core 1)
    _traceState = RepeaterTraceState{};
    _traceState.inProgress = false;
    _traceState.waitingRetry = false;
    _traceState.completed = false;
    _traceState.success = false;
    _traceState.repeaterName = found->name;
    _traceState.repeaterPubkey = targetKey;
    _traceState.plannedHops = roundTripHops;
    _traceState.attempt = 1;
    _traceState.maxAttempts = TRACE_MAX_ATTEMPTS;
    _traceState.timeoutMs = timeoutMs;
    _traceState.startedMs = millis();
    _traceState.timestamp = time(nullptr);
    _tracePending = true;

    return HealthTriggerResult::STARTED;
}

void LoraHandler::processPendingTrace(unsigned long now) {
    if (!_tracePending) {
        return;
    }
    _tracePending = false;

    uint32_t tag = static_cast<uint32_t>(esp_random());
    if (tag == 0) tag = 0x54524143UL + _traceState.attempt;
    _traceState.tag = tag;
    _traceState.sentTags.push_back(tag);

    uint8_t packet[MeshCoreProto::MAX_PACKET_SIZE];
    const size_t packetLen = MeshCoreProto::buildTracePacket(
        packet, sizeof(packet), tag, 0, _traceRawHopBytes, _traceRawHopLen, 1);
    if (packetLen == 0) {
        _traceState.inProgress = false;
        _traceState.waitingRetry = false;
        _traceState.completed = true;
        _traceState.success = false;
        _traceState.error = "Trace-Paketbau fehlgeschlagen";
        return;
    }

    const String pathStr = formatPath(_traceState.plannedHops);
    Serial.printf("[TRACE] %s: Trace Path gesendet (Versuch %u/%u, %s, Hops=%u, Timeout=%ums, tag=0x%08lX)\n",
                  _traceState.repeaterName.c_str(),
                  static_cast<unsigned>(_traceState.attempt),
                  static_cast<unsigned>(_traceState.maxAttempts),
                  pathStr.c_str(),
                  static_cast<unsigned>(_traceState.plannedHops.size()),
                  static_cast<unsigned>(_traceState.timeoutMs),
                  static_cast<unsigned long>(tag));
    EventLog::instance().logf("HEALTH", "info", "Trace %s gesendet (Versuch %u/%u, %s)",
                              _traceState.repeaterName.c_str(),
                              static_cast<unsigned>(_traceState.attempt),
                              static_cast<unsigned>(_traceState.maxAttempts),
                              pathStr.c_str());

#ifdef MOCK_LORA
    _traceState.startedMs = now;
    _traceState.inProgress = false;
    _traceState.waitingRetry = false;
    _traceState.completed = true;
    _traceState.success = true;
    _traceState.rttMs = 380;
    _traceState.result.valid = true;
    _traceState.result.tag = tag;
    _traceState.result.hashSize = 2;
    _traceState.result.hops = _traceState.plannedHops;
    for (size_t i = 0; i < _traceState.plannedHops.size(); ++i) {
        _traceState.result.hopSnrs.push_back(7.5f - static_cast<float>(i) * 0.75f);
    }
    _traceState.result.returnSnr = 8.25f;
    _traceState.result.returnRssi = -81.0f;
#else
    if (!transmitRawPacket(packet, packetLen)) {
        _traceState.inProgress = false;
        _traceState.waitingRetry = false;
        _traceState.completed = true;
        _traceState.success = false;
        _traceState.error = "LoRa TX fehlgeschlagen";
        EventLog::instance().logf("HEALTH", "err", "Trace %s TX fehlgeschlagen", _traceState.repeaterName.c_str());
        return;
    }
    _traceState.startedMs = millis();
    _traceState.inProgress = true;
    _traceState.waitingRetry = false;
#endif
}

void LoraHandler::handleTracePacket(const uint8_t* packet, size_t len, float rssi, float snr) {
    if (!_traceState.inProgress && !_traceState.waitingRetry) {
        return;
    }

    MeshCoreProto::TraceResultData parsed;
    bool matched = false;
    for (auto it = _traceState.sentTags.rbegin(); it != _traceState.sentTags.rend(); ++it) {
        if (MeshCoreProto::parseTracePacket(packet, len, *it, rssi, snr, parsed)) {
            matched = true;
            break;
        }
    }
    if (!matched) {
        return;
    }

    const unsigned long now = millis();
    _traceState.inProgress = false;
    _traceState.waitingRetry = false;
    _traceState.completed = true;
    _traceState.success = true;
    _traceState.rttMs = static_cast<uint32_t>(now - _traceState.startedMs);
    _traceState.timestamp = time(nullptr);
    _traceState.result = parsed;

    String chain;
    for (size_t i = 0; i < parsed.hops.size(); ++i) {
        if (i > 0) chain += " -> ";
        chain += parsed.hops[i];
        if (i < parsed.hopSnrs.size()) {
            char buf[20];
            snprintf(buf, sizeof(buf), "(%+.1fdB)", parsed.hopSnrs[i]);
            chain += buf;
        }
    }
    {
        char retBuf[36];
        snprintf(retBuf, sizeof(retBuf), " -> Obs(%+.1fdB / %.0fdBm)", snr, rssi);
        chain += retBuf;
    }

    Serial.printf("[TRACE] %s: Trace OK (RTT=%ums) %s\n",
                  _traceState.repeaterName.c_str(),
                  static_cast<unsigned>(_traceState.rttMs),
                  chain.c_str());
    EventLog::instance().log("HEALTH", "ok",
                             "Trace " + _traceState.repeaterName + " OK (" +
                                 String(_traceState.rttMs) + "ms): " + chain,
                             true, rssi, snr);
}

void LoraHandler::loop() {
    const unsigned long now = millis();

    // 0. Nicht-blockierende Status-LED, Radio-Config & Observer-Telemetrie aktualisieren
    ledLoop(now);
    applyPendingRadioConfig();
    sampleNoiseFloor(now);
    sampleObserverBattery(now);

    // 1. Eingehende LoRa-Pakete (Observer RX -> packets_topic + evtl. Health-Response)
    processIncomingPackets();

    // 2. Observer-Heartbeat alle 5 Minuten (und einmalig nach MQTT-Verbindung -> status_topic)
    const bool mqttUp = _connectedFn && _connectedFn();
    if (mqttUp) {
        if (!_initialHeartbeatSent || (now - _lastHeartbeatMs >= HEARTBEAT_INTERVAL_MS)) {
            publishHeartbeatNow();
            _lastHeartbeatMs = now;
            _initialHeartbeatSent = true;
        }
    } else {
        _initialHeartbeatSent = false;
    }

    // 3. Periodischen Repeater-Health-Check anstossen
    if (!_checkInProgress && !isTraceInProgress() &&
        (now - _lastHealthCheckStartMs >= HEALTH_CHECK_INTERVAL_MS)) {
        triggerHealthCheckNow();
    }

    // 4. Nicht-blockierende Health-Check State Machine abarbeiten
    if (_checkInProgress) {
        processHealthStateMachine(now);
    }

    // 5. Pending Trace Path senden, Retry-Backoff & Timeout pruefen (thread-sicher auf Core 1)
    if (_tracePending) {
        processPendingTrace(now);
    } else if (_traceState.waitingRetry) {
        if (static_cast<long>(millis() - _traceState.retryAtMs) >= 0) {
            _traceState.waitingRetry = false;
            _traceState.attempt++;
            _tracePending = true;
        }
    } else if (_traceState.inProgress && (millis() - _traceState.startedMs >= _traceState.timeoutMs)) {
        if (_traceState.attempt < _traceState.maxAttempts) {
            Serial.printf("[TRACE] %s: Trace Timeout nach %ums (Versuch %u/%u) -> Retry in %lus\n",
                          _traceState.repeaterName.c_str(),
                          static_cast<unsigned>(_traceState.timeoutMs),
                          static_cast<unsigned>(_traceState.attempt),
                          static_cast<unsigned>(_traceState.maxAttempts),
                          TRACE_RETRY_DELAY_MS / 1000UL);
            EventLog::instance().logf("HEALTH", "warn", "Trace %s Timeout (Versuch %u/%u) -> Retry in %lus",
                                      _traceState.repeaterName.c_str(),
                                      static_cast<unsigned>(_traceState.attempt),
                                      static_cast<unsigned>(_traceState.maxAttempts),
                                      TRACE_RETRY_DELAY_MS / 1000UL);
            _traceState.inProgress = false;
            _traceState.waitingRetry = true;
            _traceState.retryAtMs = millis() + TRACE_RETRY_DELAY_MS;
        } else {
            _traceState.inProgress = false;
            _traceState.waitingRetry = false;
            _traceState.completed = true;
            _traceState.success = false;
            _traceState.error = "Timeout (keine Antwort nach " + String(_traceState.maxAttempts) + "/" +
                                String(_traceState.maxAttempts) + " Versuchen)";
            _traceState.timestamp = time(nullptr);
            Serial.printf("[TRACE] %s: Trace fehlgeschlagen nach %u/%u Versuchen (%s)\n",
                          _traceState.repeaterName.c_str(),
                          static_cast<unsigned>(_traceState.maxAttempts),
                          static_cast<unsigned>(_traceState.maxAttempts),
                          formatPath(_traceState.plannedHops).c_str());
            EventLog::instance().logf("HEALTH", "warn", "Trace %s Timeout (%u/%u)",
                                      _traceState.repeaterName.c_str(),
                                      static_cast<unsigned>(_traceState.maxAttempts),
                                      static_cast<unsigned>(_traceState.maxAttempts));
        }
    }
}

void LoraHandler::processIncomingPackets() {
#ifndef MOCK_LORA
    if (!_radioReady || !_rxInterruptFlag) {
        return;
    }
    _rxInterruptFlag = false;

    uint8_t buffer[MAX_LORA_PACKET_BYTES];
    size_t len = _radio->getPacketLength();
    if (len == 0 || len > MAX_LORA_PACKET_BYTES) {
        _radio->startReceive();
        return;
    }

    int state = _radio->readData(buffer, len);
    if (state == RADIOLIB_ERR_NONE) {
        ledPulse(50);  // Kurzer 50ms RX-Flash
        float rssi = _radio->getRSSI();
        float snr = _radio->getSNR();
        _packetsReceived++;

        // 1. Immer als passives Observer-Paket an CoreScope weiterleiten
        publishReceivedPacket(buffer, len, rssi, snr);

        // 2. Debug-Log fuer jede empfangene PAYLOAD_TYPE_RESPONSE (alle Route-Types: FLOOD/DIRECT/T_FLOOD/T_DIRECT)
        const MeshCoreProto::ResponseHeaderInfo respInfo = MeshCoreProto::inspectResponseHeader(buffer, len);
        if (respInfo.isResponse) {
            if (respInfo.validFrame) {
                Serial.printf("[LORA][RESP] route=%s len=%uB path=%ux%uB dest=0x%02X src=0x%02X\n",
                              MeshCoreProto::routeTypeName(respInfo.routeType),
                              static_cast<unsigned>(len),
                              static_cast<unsigned>(respInfo.hopCount),
                              static_cast<unsigned>(respInfo.hashSize),
                              respInfo.destHash,
                              respInfo.srcHash);
            } else {
                Serial.printf("[LORA][RESP] ungueltiger Frame: route=%s len=%uB\n",
                              MeshCoreProto::routeTypeName(respInfo.routeType),
                              static_cast<unsigned>(len));
            }
        }

        // 3. Falls ein Health-Check auf eine Antwort wartet, Paket pruefen (unabhaengig vom route_type)
        if (_hcState == HealthState::WAIT_LOGIN ||
            _hcState == HealthState::WAIT_STATUS ||
            _hcState == HealthState::WAIT_TELEMETRY ||
            _hcState == HealthState::WAIT_OWNER_INFO) {
            handleHealthResponsePacket(buffer, len, rssi, snr);
        }

        // 4. Falls ein Trace Path aktiv ist (auch waehrend Retry-Pause), PAYLOAD_TYPE_TRACE pruefen
        if (_traceState.inProgress || _traceState.waitingRetry) {
            handleTracePacket(buffer, len, rssi, snr);
        }
    } else if (state != RADIOLIB_ERR_CRC_MISMATCH) {
        Serial.printf("[LORA] RX-Fehler, Code: %d\n", state);
    }

    _radio->startReceive();
#endif
}

void LoraHandler::handleHealthResponsePacket(const uint8_t* packet, size_t len, float rssi, float snr) {
    const MeshCoreProto::ResponseHeaderInfo info = MeshCoreProto::inspectResponseHeader(packet, len);
    if (!info.isResponse || !info.validFrame) {
        return;
    }

    const unsigned long now = millis();
    const bool hashMatch = (info.destHash == _ownPubBytes[0] && info.srcHash == _remotePubBytes[0]);

    if (_hcState == HealthState::WAIT_LOGIN) {
        bool isAdmin = false;
        uint8_t respCode = 0xFF;
        bool macOk = false;
        bool loginOk = MeshCoreProto::parseLoginResponsePacket(
            packet, len, _ownPubBytes, _remotePubBytes, _sharedSecret, isAdmin, &respCode, &macOk);

        Serial.printf("[HEALTH][RESP] Login-Check: route=%s len=%uB dest=0x%02X(exp 0x%02X) src=0x%02X(exp 0x%02X) mac=%s code=0x%02X\n",
                      MeshCoreProto::routeTypeName(info.routeType),
                      static_cast<unsigned>(len),
                      info.destHash, _ownPubBytes[0],
                      info.srcHash, _remotePubBytes[0],
                      macOk ? "OK" : "FAIL",
                      respCode);

        if (!loginOk) {
            if (hashMatch) {
                EventLog::instance().logf("HEALTH", "warn",
                                          "RESP %s (%uB, %02X->%02X) Login abgelehnt (MAC=%s, code=0x%02X)",
                                          MeshCoreProto::routeTypeName(info.routeType),
                                          static_cast<unsigned>(len),
                                          info.srcHash, info.destHash,
                                          macOk ? "OK" : "FAIL",
                                          respCode);
            }
            return;
        }

        const uint32_t rttMs = static_cast<uint32_t>(now - _reqSentMs);
        auto& session = _repeaterCache[_activeResult.repeaterPubkey];
        session.is_logged_in = true;
        session.last_login_ms = now;
        session.last_activity_ms = now;
        session.returnPathSynced = false;
        updateRepeaterRtt(session, rttMs);
        commitWorkingPathOnSuccess(info, packet);

        const char* modeLabel = (isAdmin || !_activeRepeater.adminPass.isEmpty()) ? "Admin" : "Guest";
        Serial.printf("[HEALTH] Login OK (%s) fuer '%s' (route=%s, RTT=%ums, Hin=%s, Rueck=%s)\n",
                      modeLabel, _activeRepeater.name.c_str(),
                      MeshCoreProto::routeTypeName(info.routeType), rttMs,
                      formatPath(_activeOutboundPath).c_str(),
                      formatPath(_activeReturnPath).c_str());
        EventLog::instance().log("HEALTH", "ok",
                                 _activeRepeater.name + " Login OK (" + String(modeLabel) + ", " +
                                     String(MeshCoreProto::routeTypeName(info.routeType)) + ", " +
                                     String(rttMs) + "ms)",
                                 true, rssi, snr);

        _loginAttempt = 1;
        // Symmetrischen Rueckweg per PAYLOAD_TYPE_PATH (0x08) beim Repeater setzen,
        // damit nachfolgende Antworten DIRECT statt FLOOD zurueckkommen.
        _hcState = HealthState::SEND_RETURN_PATH;
        _stateEnteredMs = now;
        return;
    }

    uint8_t body[200];
    bool macOk = false;
    size_t bodyLen = 0;
    // Alle Tags der aktuellen Request-Retries pruefen, damit verspaetete Antworten ueber andere Wege / FLOOD akzeptiert werden
    for (auto it = _pendingReqTags.rbegin(); it != _pendingReqTags.rend(); ++it) {
        bool tryMac = false;
        size_t tryLen = MeshCoreProto::parseResponsePacket(
            packet,
            len,
            _ownPubBytes,
            _remotePubBytes,
            _sharedSecret,
            *it,
            body,
            sizeof(body),
            &tryMac
        );
        if (tryMac) macOk = true;
        if (tryLen > 0) {
            bodyLen = tryLen;
            break;
        }
    }

    Serial.printf("[HEALTH][RESP] REQ-Check: route=%s len=%uB dest=0x%02X(exp 0x%02X) src=0x%02X(exp 0x%02X) mac=%s body=%uB\n",
                  MeshCoreProto::routeTypeName(info.routeType),
                  static_cast<unsigned>(len),
                  info.destHash, _ownPubBytes[0],
                  info.srcHash, _remotePubBytes[0],
                  macOk ? "OK" : "FAIL",
                  static_cast<unsigned>(bodyLen));

    if (bodyLen == 0) {
        if (hashMatch) {
            EventLog::instance().logf("HEALTH", "warn",
                                      "RESP %s (%uB, %02X->%02X) ignoriert (MAC=%s / Tag-Mismatch)",
                                      MeshCoreProto::routeTypeName(info.routeType),
                                      static_cast<unsigned>(len),
                                      info.srcHash, info.destHash,
                                      macOk ? "OK" : "FAIL");
        }
        return;
    }

    const uint32_t rttMs = static_cast<uint32_t>(now - _reqSentMs);
    auto& session = _repeaterCache[_activeResult.repeaterPubkey];

    if (_hcState == HealthState::WAIT_STATUS) {
        if (!MeshCoreProto::parseRepeaterStats(body, bodyLen, _activeResult.status)) {
            // Explizite Kurzantwort/Fehlercode trotz gueltigem MAC & Tag -> Auth-/Session-Fehler annehmen
            Serial.printf("[HEALTH] Unerwartete Status-Antwort (%uB) von '%s' -> Auth-/Session-Fehler.\n",
                          static_cast<unsigned>(bodyLen), _activeRepeater.name.c_str());
            if (!_reloginAttemptedForReq) {
                session.is_logged_in = false;
                _reloginAttemptedForReq = true;
                _loginAttempt = 1;
                _postLoginState = HealthState::SEND_STATUS;
                _retryTargetState = HealthState::SEND_LOGIN;
                _hcState = HealthState::RETRY_BACKOFF;
                _stateEnteredMs = now;
                EventLog::instance().logf("HEALTH", "warn", "%s Auth-/Session-Fehler (%uB) -> Neu-Login",
                                          _activeRepeater.name.c_str(), static_cast<unsigned>(bodyLen));
            }
            return;
        }

        session.last_activity_ms = now;
        updateRepeaterRtt(session, rttMs);
        commitWorkingPathOnSuccess(info, packet);
        _activeResult.online = true;
        _activeResult.rttMs = rttMs;
        _activeResult.rssi = rssi;
        _activeResult.snr = snr;

        Serial.printf("[HEALTH] Status-Antwort von '%s' (RTT=%ums, batt=%umV, up=%us, nf=%d)\n",
                      _activeRepeater.name.c_str(),
                      rttMs,
                      _activeResult.status.battMv,
                      _activeResult.status.uptimeS,
                      _activeResult.status.noiseFloor);
        EventLog::instance().log("HEALTH", "ok",
                                 _activeRepeater.name + " Status OK (" + String(rttMs) + "ms, " +
                                     String(_activeResult.status.battMv) + "mV)",
                                 true, rssi, snr);

        _reqAttempt = 1;
        _reloginAttemptedForReq = false;
        const bool statusWasFlood =
            (info.routeType == MeshCoreProto::ROUTE_TYPE_FLOOD ||
             info.routeType == MeshCoreProto::ROUTE_TYPE_TRANSPORT_FLOOD);
        if (statusWasFlood && !_returnPathResyncedInRun) {
            _returnPathResyncedInRun = true;
            session.returnPathSynced = false;
            _postLoginState = HealthState::SEND_TELEMETRY;
            _hcState = HealthState::SEND_RETURN_PATH;
            Serial.printf("[HEALTH] '%s' antwortete per FLOOD -> Return-Path wird erneut synchronisiert (%s).\n",
                          _activeRepeater.name.c_str(), formatPath(_activeReturnPath).c_str());
            EventLog::instance().logf("HEALTH", "info", "%s Antwort per FLOOD -> Return-Path Re-Sync",
                                      _activeRepeater.name.c_str());
        } else {
            _hcState = HealthState::SEND_TELEMETRY;
        }
        _stateEnteredMs = now;
    } else if (_hcState == HealthState::WAIT_TELEMETRY) {
        session.last_activity_ms = now;
        updateRepeaterRtt(session, rttMs);
        commitWorkingPathOnSuccess(info, packet);
        _activeResult.telemetryRaw.assign(body, body + bodyLen);
        Serial.printf("[HEALTH] Telemetrie-Antwort von '%s' (%u Bytes, RTT=%ums)\n",
                      _activeRepeater.name.c_str(),
                      static_cast<unsigned>(bodyLen),
                      rttMs);
        EventLog::instance().log("HEALTH", "ok",
                                 _activeRepeater.name + " Telemetrie OK (" + String(bodyLen) + "B, " +
                                     String(rttMs) + "ms)",
                                 true, rssi, snr);

        _reqAttempt = 1;
        _reloginAttemptedForReq = false;
        String key = _activeRepeater.pubkey;
        key.toUpperCase();
        if (isOwnerInfoDue(key)) {
            _hcState = HealthState::SEND_OWNER_INFO;
        } else {
            _hcState = HealthState::FINISH_REPEATER;
        }
        _stateEnteredMs = now;
    } else if (_hcState == HealthState::WAIT_OWNER_INFO) {
        session.last_activity_ms = now;
        updateRepeaterRtt(session, rttMs);
        commitWorkingPathOnSuccess(info, packet);
        String ownerInfo = MeshCoreProto::parseOwnerInfo(body, bodyLen);
        String key = _activeRepeater.pubkey;
        key.toUpperCase();
        if (!ownerInfo.isEmpty()) {
            _activeResult.ownerInfo = ownerInfo;
            _repeaterCache[key].lastOwnerInfo = ownerInfo;
            _repeaterCache[key].lastOwnerInfoEpoch = time(nullptr);
        }
        Serial.printf("[HEALTH] Owner-Info von '%s': '%s'\n",
                      _activeRepeater.name.c_str(),
                      _activeResult.ownerInfo.c_str());
        EventLog::instance().log("HEALTH", "ok",
                                 _activeRepeater.name + " Owner-Info: " + _activeResult.ownerInfo,
                                 true, rssi, snr);

        _reqAttempt = 1;
        _reloginAttemptedForReq = false;
        _hcState = HealthState::FINISH_REPEATER;
        _stateEnteredMs = now;
    }
}

void LoraHandler::processHealthStateMachine(unsigned long now) {
    switch (_hcState) {
        case HealthState::IDLE:
            _checkInProgress = false;
            return;

        case HealthState::PREPARE_NEXT: {
            if (_stateEnteredMs != 0 && (now - _stateEnteredMs) < INTER_REPEATER_DELAY_MS) {
                return;
            }
            if (_currentQueueIndex >= _checkQueue.size()) {
                finishCheckRun(now);
                return;
            }

            _activeRepeater = _checkQueue[_currentQueueIndex];
            _activeResult = RepeaterHealthResult{};
            _activeResult.repeaterName = _activeRepeater.name;
            _activeResult.repeaterPubkey = _activeRepeater.pubkey;
            _activeResult.repeaterPubkey.toUpperCase();
            _activeResult.timestamp = time(nullptr);

            // Letzte bekannte Owner-Info aus Cache uebernehmen
            auto it = _repeaterCache.find(_activeResult.repeaterPubkey);
            if (it != _repeaterCache.end()) {
                _activeResult.ownerInfo = it->second.lastOwnerInfo;
            }

#ifdef MOCK_LORA
            runMockRepeaterCheck(_activeRepeater);
            _hcState = HealthState::FINISH_REPEATER;
            _stateEnteredMs = now;
            return;
#else
            if (!_radioReady || !prepareCryptoForActiveRepeater()) {
                Serial.printf("[HEALTH] Ueberspringe '%s' (Radio nicht bereit oder ungueltiger PubKey).\n",
                              _activeRepeater.name.c_str());
                _activeResult.online = false;
                _hcState = HealthState::FINISH_REPEATER;
                _stateEnteredMs = now;
                return;
            }

            _loginAttempt = 1;
            _loginMaxAttempts = HEALTH_LOGIN_MAX_ATTEMPTS;
            _reqAttempt = 1;
            _reloginAttemptedForReq = false;
            _returnPathResyncedInRun = false;
            auto& session = _repeaterCache[_activeResult.repeaterPubkey];
            if (session.is_logged_in && !isSessionValid(session, now)) {
                Serial.printf("[HEALTH] Session-Inaktivitaet (>24h) fuer '%s' -> Neu-Login erforderlich.\n",
                              _activeRepeater.name.c_str());
                EventLog::instance().logf("HEALTH", "info", "%s Session abgelaufen -> Neu-Login",
                                          _activeRepeater.name.c_str());
                session.is_logged_in = false;
            }

            if (!session.is_logged_in) {
                _usedCachedSession = false;
                _postLoginState = HealthState::SEND_STATUS;
                _hcState = HealthState::SEND_LOGIN;
            } else if (!session.returnPathSynced) {
                _usedCachedSession = true;
                _postLoginState = HealthState::SEND_STATUS;
                _hcState = HealthState::SEND_RETURN_PATH;
            } else {
                _usedCachedSession = true;
                Serial.printf("[HEALTH] Aktive Session fuer '%s' weiterverwenden (Hin=%s, Rueck=%s).\n",
                              _activeRepeater.name.c_str(),
                              formatPath(_activeOutboundPath).c_str(),
                              formatPath(_activeReturnPath).c_str());
                _hcState = HealthState::SEND_STATUS;
            }
            _stateEnteredMs = now;
            return;
#endif
        }

        case HealthState::SEND_LOGIN: {
            if (sendLoginReq(_activeRepeater)) {
                _hcState = HealthState::WAIT_LOGIN;
                _stateEnteredMs = now;
            } else {
                _repeaterCache[_activeResult.repeaterPubkey].is_logged_in = false;
                if (_postLoginState == HealthState::SEND_STATUS) {
                    _activeResult.online = false;
                }
                _hcState = HealthState::FINISH_REPEATER;
                _stateEnteredMs = now;
            }
            return;
        }

        case HealthState::WAIT_LOGIN: {
            if (now - _stateEnteredMs >= _activeReqTimeoutMs) {
                _repeaterCache[_activeResult.repeaterPubkey].is_logged_in = false;
                if (_loginAttempt < _loginMaxAttempts) {
                    Serial.printf("[HEALTH] Login Timeout bei '%s' nach %lums (Versuch %u/%u) -> Retry in %lus.\n",
                                  _activeRepeater.name.c_str(),
                                  static_cast<unsigned long>(_activeReqTimeoutMs),
                                  _loginAttempt, _loginMaxAttempts,
                                  HEALTH_RETRY_DELAY_MS / 1000UL);
                    EventLog::instance().logf("HEALTH", "warn", "%s Login Timeout (Versuch %u/%u) -> Retry in %lus",
                                              _activeRepeater.name.c_str(),
                                              _loginAttempt, _loginMaxAttempts,
                                              HEALTH_RETRY_DELAY_MS / 1000UL);
                    _loginAttempt++;
                    _retryTargetState = HealthState::SEND_LOGIN;
                    _hcState = HealthState::RETRY_BACKOFF;
                    _stateEnteredMs = now;
                } else {
                    Serial.printf("[HEALTH] Login fehlgeschlagen fuer '%s' nach %u/%u Versuchen.\n",
                                  _activeRepeater.name.c_str(), _loginMaxAttempts, _loginMaxAttempts);
                    EventLog::instance().logf("HEALTH", "error", "%s Login fehlgeschlagen (%u/%u)",
                                              _activeRepeater.name.c_str(), _loginMaxAttempts, _loginMaxAttempts);
                    _loginAttempt = 1;
                    if (_postLoginState == HealthState::SEND_STATUS) {
                        _activeResult.online = false;
                        _hcState = HealthState::FINISH_REPEATER;
                    } else if (_postLoginState == HealthState::SEND_TELEMETRY) {
                        _reqAttempt = 1;
                        String key = _activeResult.repeaterPubkey;
                        _hcState = isOwnerInfoDue(key) ? HealthState::SEND_OWNER_INFO : HealthState::FINISH_REPEATER;
                    } else {
                        _hcState = HealthState::FINISH_REPEATER;
                    }
                    _stateEnteredMs = now;
                }
            }
            return;
        }

        case HealthState::SEND_RETURN_PATH: {
            if (now - _stateEnteredMs < RETURN_PATH_PRE_TX_DELAY_MS) {
                return;
            }
            if (sendReturnPathPacket()) {
                _repeaterCache[_activeResult.repeaterPubkey].returnPathSynced = true;
                _hcState = HealthState::WAIT_RETURN_PATH;
            } else {
                _hcState = _postLoginState;
            }
            _stateEnteredMs = now;
            return;
        }

        case HealthState::WAIT_RETURN_PATH: {
            const unsigned long waitMs = (_activePathLen > 0)
                                             ? RETURN_PATH_PROPAGATION_HOP_MS
                                             : RETURN_PATH_PROPAGATION_DIRECT_MS;
            if (now - _stateEnteredMs >= waitMs) {
                _hcState = _postLoginState;
                _stateEnteredMs = now;
            }
            return;
        }

        case HealthState::SEND_STATUS: {
            if (sendMeshCoreRequest(MeshCoreProto::REQ_TYPE_GET_STATUS)) {
                _hcState = HealthState::WAIT_STATUS;
                _stateEnteredMs = now;
            } else {
                _activeResult.online = false;
                _hcState = HealthState::FINISH_REPEATER;
                _stateEnteredMs = now;
            }
            return;
        }

        case HealthState::WAIT_STATUS: {
            if (now - _stateEnteredMs >= _activeReqTimeoutMs) {
                handleReqTimeout(now, HealthState::SEND_STATUS, "Status");
            }
            return;
        }

        case HealthState::SEND_TELEMETRY: {
            const uint8_t permMask[4] = {0x00, 0x00, 0x00, 0x00};
            if (sendMeshCoreRequest(MeshCoreProto::REQ_TYPE_GET_TELEMETRY_DATA, permMask, sizeof(permMask))) {
                _hcState = HealthState::WAIT_TELEMETRY;
                _stateEnteredMs = now;
            } else {
                _reqAttempt = 1;
                _reloginAttemptedForReq = false;
                String key = _activeResult.repeaterPubkey;
                _hcState = isOwnerInfoDue(key) ? HealthState::SEND_OWNER_INFO : HealthState::FINISH_REPEATER;
                _stateEnteredMs = now;
            }
            return;
        }

        case HealthState::WAIT_TELEMETRY: {
            if (now - _stateEnteredMs >= _activeReqTimeoutMs) {
                handleReqTimeout(now, HealthState::SEND_TELEMETRY, "Telemetrie");
            }
            return;
        }

        case HealthState::SEND_OWNER_INFO: {
            if (sendMeshCoreRequest(MeshCoreProto::REQ_TYPE_GET_OWNER_INFO)) {
                _hcState = HealthState::WAIT_OWNER_INFO;
                _stateEnteredMs = now;
            } else {
                _reqAttempt = 1;
                _reloginAttemptedForReq = false;
                _hcState = HealthState::FINISH_REPEATER;
                _stateEnteredMs = now;
            }
            return;
        }

        case HealthState::WAIT_OWNER_INFO: {
            if (now - _stateEnteredMs >= _activeReqTimeoutMs) {
                handleReqTimeout(now, HealthState::SEND_OWNER_INFO, "Owner-Info");
            }
            return;
        }

        case HealthState::RETRY_BACKOFF: {
            if (now - _stateEnteredMs >= HEALTH_RETRY_DELAY_MS) {
                _hcState = _retryTargetState;
                _stateEnteredMs = now;
            }
            return;
        }

        case HealthState::FINISH_REPEATER: {
            _activeResult.timestamp = time(nullptr);
            _checkedInCurrentRun++;
            if (_activeResult.online) {
                _onlineInCurrentRun++;
            }

            // Cache fuer Status-Tab aktualisieren
            auto& entry = _repeaterCache[_activeResult.repeaterPubkey];
            entry.hasResult = true;
            entry.online = _activeResult.online;
            entry.rttMs = _activeResult.rttMs;
            entry.rssi = _activeResult.rssi;
            entry.snr = _activeResult.snr;
            entry.lastCheckEpoch = _activeResult.timestamp;
            if (_activeResult.online && _activeResult.status.valid) {
                entry.status = _activeResult.status;
            }
            if (!_activeResult.telemetryRaw.empty()) {
                entry.telemetryRaw = _activeResult.telemetryRaw;
            }
            if (!_activeResult.ownerInfo.isEmpty()) {
                entry.lastOwnerInfo = _activeResult.ownerInfo;
            }

            _lastCompletedResult = _activeResult;
            _hasLastCompletedResult = true;

            publishRepeaterHealth(_activeResult);

            _currentQueueIndex++;
            _hcState = HealthState::PREPARE_NEXT;
            _stateEnteredMs = now;
            return;
        }
    }
}

void LoraHandler::finishCheckRun(unsigned long now) {
    _checkInProgress = false;
    _hcState = HealthState::IDLE;
    _lastHealthCheckMillis = now;
    _lastHealthCheckEpoch = time(nullptr);
    _healthChecksCompleted++;

    if (_checkedInCurrentRun == 0) {
        _lastHealthCheckSummary = "Keine aktiven Repeater konfiguriert";
    } else {
        _lastHealthCheckSummary = String(_onlineInCurrentRun) + "/" +
                                  String(_checkedInCurrentRun) + " online" +
                                  (_singleTargetMode ? " (manuell)" : "");
    }
    Serial.printf("[SCHEDULER] Health-Check abgeschlossen: %s\n", _lastHealthCheckSummary.c_str());
}

bool LoraHandler::prepareCryptoForActiveRepeater() {
    const auto& cfg = _configManager.getConfig();
    uint8_t ownPrivBytes[32];

    if (!MeshCoreProto::hexToBytes(cfg.privateKey, ownPrivBytes, 32) ||
        !MeshCoreProto::hexToBytes(cfg.publicKey, _ownPubBytes, 32) ||
        !MeshCoreProto::hexToBytes(_activeRepeater.pubkey, _remotePubBytes, 32)) {
        memset(ownPrivBytes, 0, sizeof(ownPrivBytes));
        return false;
    }

    bool ok = MeshCoreProto::calcSharedSecret(_sharedSecret, ownPrivBytes, _remotePubBytes);
    memset(ownPrivBytes, 0, sizeof(ownPrivBytes));

    // Symmetrischer Pfad: funktionierenden Session-Pfad beibehalten, solange die Config nicht geaendert wurde
    auto& session = _repeaterCache[_activeResult.repeaterPubkey];
    if (session.is_logged_in && session.hasWorkingPath && session.configuredPath == _activeRepeater.path) {
        updateActivePathBuffers(session.activePath);
    } else {
        if (session.configuredPath != _activeRepeater.path) {
            session.returnPathSynced = false;
        }
        updateActivePathBuffers(_activeRepeater.path);
    }
    return ok;
}

bool LoraHandler::isSessionValid(const RepeaterCacheEntry& entry, unsigned long now) const {
    if (!entry.is_logged_in) {
        return false;
    }
    const unsigned long refMs = (entry.last_activity_ms != 0) ? entry.last_activity_ms : entry.last_login_ms;
    return (now - refMs) < REPEATER_SESSION_TIMEOUT_MS;
}

uint32_t LoraHandler::calcRepeaterTimeoutMs(uint8_t hopCount, uint32_t lastRttMs) {
    uint32_t timeoutMs = (hopCount == HOP_COUNT_UNKNOWN)
                             ? HEALTH_REQ_TIMEOUT_UNKNOWN_PATH_MS
                             : (HEALTH_REQ_TIMEOUT_BASE_MS +
                                static_cast<uint32_t>(hopCount) * HEALTH_REQ_TIMEOUT_PER_HOP_MS);
    if (lastRttMs > 0) {
        const uint32_t rttTimeoutMs = static_cast<uint32_t>(lastRttMs * 2.2f) + 2000UL;
        if (rttTimeoutMs > timeoutMs) {
            timeoutMs = rttTimeoutMs;
        }
    }
    if (timeoutMs < HEALTH_REQ_TIMEOUT_MIN_MS) {
        timeoutMs = HEALTH_REQ_TIMEOUT_MIN_MS;
    }
    if (timeoutMs > HEALTH_REQ_TIMEOUT_MAX_MS) {
        timeoutMs = HEALTH_REQ_TIMEOUT_MAX_MS;
    }
    return timeoutMs;
}

uint8_t LoraHandler::getActiveHopCountForTimeout(const RepeaterCacheEntry& session) const {
    if (!_activeOutboundPath.empty()) {
        return static_cast<uint8_t>(min<size_t>(_activeOutboundPath.size(), 254));
    }
    if (session.hasWorkingPath) {
        return 0;
    }
    return HOP_COUNT_UNKNOWN;
}

void LoraHandler::updateRepeaterRtt(RepeaterCacheEntry& session, uint32_t measuredRttMs) {
    if (measuredRttMs == 0) {
        measuredRttMs = 1;
    }
    if (session.lastRttMs == 0) {
        session.lastRttMs = measuredRttMs;
    } else {
        // Geglaetteter EMA-Wert (70% Bestand, 30% neue Messung)
        session.lastRttMs = static_cast<uint32_t>(
            lroundf(session.lastRttMs * 0.7f + measuredRttMs * 0.3f)
        );
    }
}

std::vector<String> LoraHandler::mirrorPath(const std::vector<String>& path) {
    std::vector<String> mirrored;
    mirrored.reserve(path.size());
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        mirrored.push_back(*it);
    }
    return mirrored;
}

String LoraHandler::formatPath(const std::vector<String>& path) {
    if (path.empty()) {
        return "direkt";
    }
    String out;
    for (size_t i = 0; i < path.size(); ++i) {
        if (i > 0) out += "->";
        out += path[i];
    }
    return out;
}

void LoraHandler::updateActivePathBuffers(const std::vector<String>& outboundPath) {
    _activeOutboundPath = outboundPath;
    _activeReturnPath = mirrorPath(outboundPath);
    _activePathLen = encodePathToBytes(_activeOutboundPath, _activePathBytes, sizeof(_activePathBytes));
    _activeReturnPathLen = encodePathToBytes(_activeReturnPath, _activeReturnPathBytes, sizeof(_activeReturnPathBytes));
}

void LoraHandler::commitWorkingPathOnSuccess(const MeshCoreProto::ResponseHeaderInfo& info, const uint8_t* packet) {
    auto& session = _repeaterCache[_activeResult.repeaterPubkey];

    // Falls kein fixer Pfad konfiguriert war und eine FLOOD-Antwort einen 2-Byte-Rueckweg enthaelt,
    // spiegeln wir diesen einmalig als symmetrischen Hinweg fuer die laufende Session.
    if (_activeOutboundPath.empty() &&
        !session.hasWorkingPath &&
        (info.routeType == MeshCoreProto::ROUTE_TYPE_FLOOD ||
         info.routeType == MeshCoreProto::ROUTE_TYPE_TRANSPORT_FLOOD) &&
        info.hashSize == 2 && info.hopCount > 0 && info.pathByteLen == info.hopCount * 2) {
        std::vector<String> rxReturnPath;
        rxReturnPath.reserve(info.hopCount);
        for (size_t i = 0; i < info.hopCount; ++i) {
            rxReturnPath.push_back(bytesToHex(packet + info.pathOffset + i * 2, 2));
        }
        updateActivePathBuffers(mirrorPath(rxReturnPath));
    }

    session.configuredPath = _activeRepeater.path;
    session.activePath = _activeOutboundPath;
    session.returnPath = _activeReturnPath;
    session.hasWorkingPath = true;
}

void LoraHandler::handleReqTimeout(unsigned long now, HealthState sendState, const char* reqLabel) {
    auto& session = _repeaterCache[_activeResult.repeaterPubkey];

    if (_reqAttempt < HEALTH_MAX_ATTEMPTS) {
        const uint8_t failedAttempt = _reqAttempt;
        _reqAttempt++;
        _retryTargetState = sendState;
        _hcState = HealthState::RETRY_BACKOFF;
        _stateEnteredMs = now;
        Serial.printf("[HEALTH] %s Timeout bei '%s' nach %lums (Versuch %u/%u, Session bleibt aktiv) -> Retry in %lus.\n",
                      reqLabel, _activeRepeater.name.c_str(),
                      static_cast<unsigned long>(_activeReqTimeoutMs),
                      failedAttempt, HEALTH_MAX_ATTEMPTS,
                      HEALTH_RETRY_DELAY_MS / 1000UL);
        EventLog::instance().logf("HEALTH", "warn", "%s %s Timeout (Versuch %u/%u) -> Retry",
                                  _activeRepeater.name.c_str(), reqLabel, failedAttempt, HEALTH_MAX_ATTEMPTS);
        return;
    }

    // Nur bei Status-Abfrage mit gecachter Session (z. B. nach Repeater-Reboot) einen kurzen Fallback-Relogin versuchen.
    // Bei Telemetrie/Owner-Info war Status gerade eben erfolgreich -> Session ist sicher aktiv, kein Neu-Login!
    if (sendState == HealthState::SEND_STATUS &&
        _usedCachedSession &&
        session.is_logged_in &&
        !_reloginAttemptedForReq) {
        session.is_logged_in = false;
        session.returnPathSynced = false;
        _reloginAttemptedForReq = true;
        _reqAttempt = 1;
        _loginAttempt = 1;
        _loginMaxAttempts = HEALTH_RELOGIN_MAX_ATTEMPTS;
        _postLoginState = HealthState::SEND_STATUS;
        _retryTargetState = HealthState::SEND_LOGIN;
        _hcState = HealthState::RETRY_BACKOFF;
        _stateEnteredMs = now;
        Serial.printf("[HEALTH] Status Timeout bei '%s' (%u/%u mit gecachter Session) -> Fallback Neu-Login (max %u Versuche).\n",
                      _activeRepeater.name.c_str(), HEALTH_MAX_ATTEMPTS, HEALTH_MAX_ATTEMPTS,
                      static_cast<unsigned>(_loginMaxAttempts));
        EventLog::instance().logf("HEALTH", "warn", "%s Status Timeout (%u/%u) -> Fallback Neu-Login (max %u)",
                                  _activeRepeater.name.c_str(), HEALTH_MAX_ATTEMPTS, HEALTH_MAX_ATTEMPTS,
                                  static_cast<unsigned>(_loginMaxAttempts));
        return;
    }

    // Alle Versuche ausgeschoepft
    _reqAttempt = 1;
    _reloginAttemptedForReq = false;
    if (sendState == HealthState::SEND_STATUS) {
        Serial.printf("[HEALTH] Repeater '%s' offline (Status nach %u/%u Versuchen).\n",
                      _activeRepeater.name.c_str(), HEALTH_MAX_ATTEMPTS, HEALTH_MAX_ATTEMPTS);
        EventLog::instance().logf("HEALTH", "error", "%s OFFLINE (Status %u/%u fehlgeschlagen)",
                                  _activeRepeater.name.c_str(), HEALTH_MAX_ATTEMPTS, HEALTH_MAX_ATTEMPTS);
        _activeResult.online = false;
        _hcState = HealthState::FINISH_REPEATER;
    } else if (sendState == HealthState::SEND_TELEMETRY) {
        Serial.printf("[HEALTH] Keine Telemetrie von '%s' nach %u/%u Versuchen.\n",
                      _activeRepeater.name.c_str(), HEALTH_MAX_ATTEMPTS, HEALTH_MAX_ATTEMPTS);
        EventLog::instance().logf("HEALTH", "warn", "%s keine Telemetrie (%u/%u)",
                                  _activeRepeater.name.c_str(), HEALTH_MAX_ATTEMPTS, HEALTH_MAX_ATTEMPTS);
        String key = _activeResult.repeaterPubkey;
        _hcState = isOwnerInfoDue(key) ? HealthState::SEND_OWNER_INFO : HealthState::FINISH_REPEATER;
    } else {
        Serial.printf("[HEALTH] Keine Owner-Info von '%s' nach %u/%u Versuchen.\n",
                      _activeRepeater.name.c_str(), HEALTH_MAX_ATTEMPTS, HEALTH_MAX_ATTEMPTS);
        EventLog::instance().logf("HEALTH", "warn", "%s keine Owner-Info (%u/%u)",
                                  _activeRepeater.name.c_str(), HEALTH_MAX_ATTEMPTS, HEALTH_MAX_ATTEMPTS);
        _hcState = HealthState::FINISH_REPEATER;
    }
    _stateEnteredMs = now;
}

bool LoraHandler::sendLoginReq(const RepeaterConfig& repeater) {
    uint32_t ts = static_cast<uint32_t>(time(nullptr));
    if (ts < 1700000000UL) {
        ts = static_cast<uint32_t>(millis() / 1000UL);
    }

    uint8_t packet[MeshCoreProto::MAX_PACKET_SIZE];
    size_t packetLen = MeshCoreProto::buildDirectLoginPacket(
        packet,
        sizeof(packet),
        _ownPubBytes,
        _remotePubBytes,
        _sharedSecret,
        _activePathBytes,
        _activePathLen,
        ts,
        repeater.adminPass
    );

    if (packetLen == 0) {
        Serial.printf("[HEALTH] FEHLER beim ANON_REQ Login-Paketbau fuer '%s'.\n", repeater.name.c_str());
        EventLog::instance().logf("HEALTH", "error", "%s Login-Paketbau fehlgeschlagen", repeater.name.c_str());
        return false;
    }

    const auto& session = _repeaterCache[_activeResult.repeaterPubkey];
    const uint8_t hopCount = getActiveHopCountForTimeout(session);
    _activeReqTimeoutMs = calcRepeaterTimeoutMs(hopCount, session.lastRttMs);

    const char* modeLabel = repeater.adminPass.isEmpty() ? "Guest" : "Admin";
    if (hopCount == HOP_COUNT_UNKNOWN) {
        Serial.printf("[REPEATER] %s: Login-Request gesendet (Hops=unbekannt, RTT=%lums, Timeout=%lums)\n",
                      repeater.name.c_str(),
                      static_cast<unsigned long>(session.lastRttMs),
                      static_cast<unsigned long>(_activeReqTimeoutMs));
    } else {
        Serial.printf("[REPEATER] %s: Login-Request gesendet (Hops=%u, RTT=%lums, Timeout=%lums)\n",
                      repeater.name.c_str(),
                      static_cast<unsigned>(hopCount),
                      static_cast<unsigned long>(session.lastRttMs),
                      static_cast<unsigned long>(_activeReqTimeoutMs));
    }
    Serial.printf("[HEALTH] Sende ANON_REQ Login (%s) an '%s' (Versuch %u/%u, %uB, hdr=0x%02X, path_len=0x%02X)\n",
                  modeLabel,
                  repeater.name.c_str(),
                  _loginAttempt,
                  _loginMaxAttempts,
                  static_cast<unsigned>(packetLen),
                  packet[0],
                  packet[1]);
    EventLog::instance().logf("HEALTH", "info", "%s Login (%s, Versuch %u/%u)",
                              repeater.name.c_str(),
                              modeLabel,
                              _loginAttempt,
                              _loginMaxAttempts);

    _reqSentMs = millis();
    return transmitRawPacket(packet, packetLen);
}

bool LoraHandler::sendReturnPathPacket() {
    uint8_t randomBlob[4];
    esp_fill_random(randomBlob, sizeof(randomBlob));

    uint8_t packet[MeshCoreProto::MAX_PACKET_SIZE];
    const size_t packetLen = MeshCoreProto::buildDirectPathPacket(
        packet,
        sizeof(packet),
        _ownPubBytes,
        _remotePubBytes,
        _sharedSecret,
        _activePathBytes,
        _activePathLen,
        _activeReturnPathBytes,
        _activeReturnPathLen,
        randomBlob
    );

    if (packetLen == 0) {
        Serial.printf("[HEALTH] FEHLER beim PAYLOAD_TYPE_PATH Paketbau fuer '%s'.\n",
                      _activeRepeater.name.c_str());
        return false;
    }

    Serial.printf("[HEALTH] Sende PAYLOAD_TYPE_PATH (0x08) an '%s' (%uB, Hin=%s -> Rueck=%s)\n",
                  _activeRepeater.name.c_str(),
                  static_cast<unsigned>(packetLen),
                  formatPath(_activeOutboundPath).c_str(),
                  formatPath(_activeReturnPath).c_str());
    EventLog::instance().logf("HEALTH", "info", "%s Rueckweg gesetzt (PATH: %s)",
                              _activeRepeater.name.c_str(),
                              formatPath(_activeReturnPath).c_str());

    return transmitRawPacket(packet, packetLen);
}

bool LoraHandler::sendMeshCoreRequest(uint8_t reqType, const uint8_t* extraData, size_t extraLen) {
    // Eindeutiger 4-Byte Tag (Unix-Timestamp oder monotonic fallback)
    uint32_t tag = static_cast<uint32_t>(time(nullptr));
    if (tag <= _pendingTag) {
        tag = _pendingTag + 1;
    }
    if (_reqAttempt == 1 || _pendingReqType != reqType) {
        _pendingReqTags.clear();
    }
    _pendingTag = tag;
    _pendingReqTags.push_back(tag);
    _pendingReqType = reqType;

    uint8_t packet[MeshCoreProto::MAX_PACKET_SIZE];
    size_t packetLen = MeshCoreProto::buildDirectRequestPacket(
        packet,
        sizeof(packet),
        _ownPubBytes,
        _remotePubBytes,
        _sharedSecret,
        _activePathBytes,
        _activePathLen,
        tag,
        reqType,
        extraData,
        extraLen
    );

    if (packetLen == 0) {
        Serial.printf("[HEALTH] FEHLER beim Paketbau (reqType=0x%02X).\n", reqType);
        return false;
    }

    const auto& session = _repeaterCache[_activeResult.repeaterPubkey];
    const uint8_t hopCount = getActiveHopCountForTimeout(session);
    _activeReqTimeoutMs = calcRepeaterTimeoutMs(hopCount, session.lastRttMs);

    const char* reqName = (reqType == MeshCoreProto::REQ_TYPE_GET_STATUS)
                              ? "Status"
                              : (reqType == MeshCoreProto::REQ_TYPE_GET_TELEMETRY_DATA ? "Telemetrie" : "Owner-Info");
    if (hopCount == HOP_COUNT_UNKNOWN) {
        Serial.printf("[REPEATER] %s: %s-Request gesendet (Hops=unbekannt, RTT=%lums, Timeout=%lums)\n",
                      _activeRepeater.name.c_str(),
                      reqName,
                      static_cast<unsigned long>(session.lastRttMs),
                      static_cast<unsigned long>(_activeReqTimeoutMs));
    } else {
        Serial.printf("[REPEATER] %s: %s-Request gesendet (Hops=%u, RTT=%lums, Timeout=%lums)\n",
                      _activeRepeater.name.c_str(),
                      reqName,
                      static_cast<unsigned>(hopCount),
                      static_cast<unsigned long>(session.lastRttMs),
                      static_cast<unsigned long>(_activeReqTimeoutMs));
    }
    Serial.printf("[HEALTH] Sende MeshCore %s (0x%02X) an '%s' (Versuch %u/%u, %uB, %u Hops, %s, tag=%lu)\n",
                  reqName,
                  reqType,
                  _activeRepeater.name.c_str(),
                  _reqAttempt,
                  HEALTH_MAX_ATTEMPTS,
                  static_cast<unsigned>(packetLen),
                  static_cast<unsigned>(_activePathLen / 2),
                  _activeRepeater.adminPass.isEmpty() ? "Gastmodus" : "Admin",
                  static_cast<unsigned long>(tag));
    EventLog::instance().logf("HEALTH", "info", "%s %s gesendet (Versuch %u/%u)",
                              _activeRepeater.name.c_str(),
                              reqName,
                              _reqAttempt,
                              HEALTH_MAX_ATTEMPTS);

    _reqSentMs = millis();
    return transmitRawPacket(packet, packetLen);
}

bool LoraHandler::transmitRawPacket(const uint8_t* packet, size_t len) {
    ledPulse(120);  // 120ms TX-Puls zur Unterscheidung von RX
#ifdef MOCK_LORA
    (void)packet;
    (void)len;
    return true;
#else
    if (!_radioReady || !_radio) {
        return false;
    }
    _rxInterruptFlag = false;
    femSetTxMode();
    int txState = _radio->transmit(const_cast<uint8_t*>(packet), len);

    // Sofort nach TX wieder in den RX-Modus schalten, um Antworten <1s nicht zu verpassen
    femSetRxMode();
    _rxInterruptFlag = false;
    int rxState = _radio->startReceive();
    if (rxState != RADIOLIB_ERR_NONE) {
        Serial.printf("[LORA] WARNUNG: startReceive() nach TX fehlgeschlagen, Code: %d\n", rxState);
    }

    if (txState != RADIOLIB_ERR_NONE) {
        Serial.printf("[LORA] TX-Fehler, Code: %d\n", txState);
        return false;
    }
    return true;
#endif
}

bool LoraHandler::isOwnerInfoDue(const String& pubkeyKey) const {
    if (_manualTrigger) {
        return true;
    }
    auto it = _repeaterCache.find(pubkeyKey);
    if (it == _repeaterCache.end() || it->second.lastOwnerInfo.isEmpty()) {
        return true;
    }
    time_t nowEpoch = time(nullptr);
    if (nowEpoch < 1700000000L) {
        return false;
    }
    return (nowEpoch - it->second.lastOwnerInfoEpoch) >= OWNER_INFO_INTERVAL_S;
}

void LoraHandler::runMockRepeaterCheck(const RepeaterConfig& rep) {
    uint8_t rawPathBytes[64];
    const size_t rawPathLen = encodePathToBytes(rep.path, rawPathBytes, sizeof(rawPathBytes));

    String key = _activeResult.repeaterPubkey;
    auto& session = _repeaterCache[key];
    if (!session.is_logged_in) {
        session.is_logged_in = true;
        session.last_login_ms = millis();
        const char* modeLabel = rep.adminPass.isEmpty() ? "Guest" : "Admin";
        EventLog::instance().logf("HEALTH", "ok", "%s Login OK (%s, Mock)", rep.name.c_str(), modeLabel);
    }

    Serial.printf("[LORA][MOCK] MeshCore Health-Check '%s' (%u Path-Bytes)\n",
                  rep.name.c_str(), static_cast<unsigned>(rawPathLen));

    _activeResult.online = true;
    _activeResult.rttMs = 220 + static_cast<uint32_t>(random(0, 280));
    _activeResult.rssi = -78.0f - static_cast<float>(random(0, 150)) / 10.0f;
    _activeResult.snr = 6.5f - static_cast<float>(random(0, 50)) / 10.0f;

    _activeResult.status.valid = true;
    _activeResult.status.battMv = 4080 + static_cast<uint16_t>(random(0, 120));
    _activeResult.status.txQueueLen = 0;
    _activeResult.status.noiseFloor = -114;
    _activeResult.status.lastRssi = -82;
    _activeResult.status.packetsRecv = 1420 + static_cast<uint32_t>(random(0, 50));
    _activeResult.status.packetsSent = 980 + static_cast<uint32_t>(random(0, 40));
    _activeResult.status.airTimeS = 38;
    _activeResult.status.uptimeS = 86400UL * 14UL + 10800UL + static_cast<uint32_t>(millis() / 1000UL);
    _activeResult.status.sentFlood = 610;
    _activeResult.status.sentDirect = 370;
    _activeResult.status.recvFlood = 1020;
    _activeResult.status.recvDirect = 400;
    _activeResult.status.errEvents = 0;
    _activeResult.status.lastSnr = 6.25f;
    _activeResult.status.directDups = 4;
    _activeResult.status.floodDups = 19;
    _activeResult.status.hasRxAirTime = true;
    _activeResult.status.rxAirTimeS = 145;
    MeshCoreProto::computeDerivedStats(_activeResult.status);

    // Beispiel-CayenneLPP: Ch1 Temp 12.4C (01 67 00 7C) + Ch1 Humidity 54.5% (01 68 6D) + Ch2 Voltage 4.12V (02 74 01 9C)
    const uint8_t mockLpp[] = {0x01, 0x67, 0x00, 0x7C, 0x01, 0x68, 0x6D, 0x02, 0x74, 0x01, 0x9C};
    _activeResult.telemetryRaw.assign(mockLpp, mockLpp + sizeof(mockLpp));

    if (isOwnerInfoDue(key)) {
        _activeResult.ownerInfo = "CarinthiaMesh Mock Owner (" + rep.name + ")";
        _repeaterCache[key].lastOwnerInfo = _activeResult.ownerInfo;
        _repeaterCache[key].lastOwnerInfoEpoch = time(nullptr);
    }
}

void LoraHandler::publishReceivedPacket(const uint8_t* data, size_t len, float rssi, float snr) {
    EventLog::instance().log("RX", "info",
                             "LoRa Paket empfangen (" + String(len) + " Bytes)",
                             true, rssi, snr);

    if (!_publishFn || !_connectedFn || !_connectedFn()) {
        Serial.printf("[LORA] Paket empfangen (%u Bytes, RSSI=%.1f, SNR=%.1f) - MQTT getrennt.\n",
                      static_cast<unsigned>(len), rssi, snr);
        return;
    }

    const auto& cfg = _configManager.getConfig();
    const String topic = _configManager.getResolvedPacketsTopic();

    JsonDocument doc;
    doc["origin"] = cfg.nodeName;
    doc["origin_id"] = cfg.publicKey;
    doc["timestamp"] = formatIso8601Utc(time(nullptr));
    doc["type"] = "PACKET";
    doc["direction"] = "rx";
    doc["raw"] = bytesToHex(data, len);
    doc["SNR"] = snr;
    doc["RSSI"] = rssi;

    String payload;
    serializeJson(doc, payload);

    bool ok = _publishFn(MqttMsgKind::PACKET, topic, payload, false);
    Serial.printf("[MQTT] Packet RX %s (%uB, RSSI=%.1f, SNR=%.1f) -> %s\n",
                  topic.c_str(), static_cast<unsigned>(len), rssi, snr, ok ? "OK" : "FEHLER");
}

void LoraHandler::publishRepeaterHealth(const RepeaterHealthResult& result) {
    if (!_publishFn || !_connectedFn || !_connectedFn()) {
        Serial.printf("[MQTT] Getrennt - Health-Payload fuer '%s' nicht gesendet.\n",
                      result.repeaterName.c_str());
        return;
    }

    const auto& cfg = _configManager.getConfig();
    const String keySegment = result.repeaterPubkey.isEmpty()
                                  ? sanitizeTopicSegment(result.repeaterName)
                                  : sanitizeTopicSegment(result.repeaterPubkey);
    const String topic = _configManager.getResolvedHealthTopic() + "/" + keySegment;

    JsonDocument doc;
    doc["pubkey"] = result.repeaterPubkey;
    doc["name"] = result.repeaterName;
    doc["observer_id"] = cfg.publicKey;
    doc["observer_name"] = cfg.nodeName.isEmpty() ? String(BOARD_SLUG) : cfg.nodeName;
    doc["timestamp"] = formatIso8601Utc(result.timestamp);
    doc["online"] = result.online;
    doc["rtt_ms"] = result.rttMs;
    doc["rssi"] = result.rssi;
    doc["snr"] = result.snr;

    JsonObject statusObj = doc["status"].to<JsonObject>();
    if (result.online && result.status.valid) {
        statusObj["batt_mv"] = result.status.battMv;
        if (result.status.battPct >= 0) {
            statusObj["batt_pct"] = result.status.battPct;
        } else {
            statusObj["batt_pct"] = nullptr;
        }
        statusObj["tx_queue_len"] = result.status.txQueueLen;
        statusObj["noise_floor"] = result.status.noiseFloor;
        statusObj["last_rssi"] = result.status.lastRssi;
        statusObj["packets_recv"] = result.status.packetsRecv;
        statusObj["packets_sent"] = result.status.packetsSent;
        statusObj["air_time_s"] = result.status.airTimeS;
        statusObj["uptime_s"] = result.status.uptimeS;
        statusObj["sent_flood"] = result.status.sentFlood;
        statusObj["sent_direct"] = result.status.sentDirect;
        statusObj["recv_flood"] = result.status.recvFlood;
        statusObj["recv_direct"] = result.status.recvDirect;
        statusObj["err_events"] = result.status.errEvents;
        statusObj["last_snr"] = result.status.lastSnr;
        statusObj["direct_dups"] = result.status.directDups;
        statusObj["flood_dups"] = result.status.floodDups;
        if (result.status.hasRxAirTime) {
            statusObj["rx_air_time_s"] = result.status.rxAirTimeS;
        }
        statusObj["tx_duty_cycle_pct"] = result.status.txDutyCyclePct;
        statusObj["rx_duty_cycle_pct"] = result.status.rxDutyCyclePct;
    }

    JsonObject telemetryObj = doc["telemetry"].to<JsonObject>();
    if (!result.telemetryRaw.empty()) {
        MeshCoreProto::decodeCayenneLpp(
            result.telemetryRaw.data(),
            result.telemetryRaw.size(),
            telemetryObj
        );
    }

    doc["owner_info"] = result.ownerInfo;

    String payload;
    serializeJson(doc, payload);

    bool ok = _publishFn(MqttMsgKind::HEALTH, topic, payload, true);
    Serial.printf("[MQTT] Health (retain=1) %s -> %s (%s)\n",
                  topic.c_str(), ok ? "OK" : "FEHLER", payload.c_str());
    EventLog::instance().logf("MQTT", ok ? "ok" : "error", "Health %s (%s) -> %s",
                              result.repeaterName.c_str(),
                              result.online ? "online" : "offline",
                              ok ? "gesendet" : "Fehler");
}

void LoraHandler::publishHeartbeatNow() {
    if (!_publishFn || !_connectedFn || !_connectedFn()) {
        return;
    }

    const auto& cfg = _configManager.getConfig();
    const String topic = _configManager.getResolvedStatusTopic();

    char radioBuf[32];
    snprintf(radioBuf, sizeof(radioBuf), "%.3f,%.1f,%u,%u",
             LORA_FREQ_MHZ, LORA_BW_KHZ, LORA_SF, LORA_CR);

    JsonDocument doc;
    doc["status"] = "online";
    doc["origin"] = cfg.nodeName;
    doc["origin_id"] = cfg.publicKey;
    doc["timestamp"] = formatIso8601Utc(time(nullptr));
    doc["model"] = BOARD_NAME;
    doc["firmware_version"] = FIRMWARE_VERSION;
    doc["client_version"] = CLIENT_VERSION;
    doc["radio"] = radioBuf;
    if (_hasNoiseFloor) {
        doc["noise_floor"] = roundf(_noiseFloorDbm * 10.0f) / 10.0f;
    }
    if (_observerBattMv > 0) {
        doc["battery_mv"] = _observerBattMv;
    }

    String payload;
    serializeJson(doc, payload);

    bool ok = _publishFn(MqttMsgKind::STATUS, topic, payload, true);
    if (ok) {
        _lastHeartbeatMs = millis();
        _initialHeartbeatSent = true;
    }
    Serial.printf("[MQTT] Status (retain=1) %s -> %s\n", topic.c_str(), ok ? "OK" : "FEHLER");
    EventLog::instance().logf("MQTT", ok ? "ok" : "error", "Observer Status -> %s",
                              ok ? "gesendet" : "Fehler");
}

size_t LoraHandler::encodePathToBytes(const std::vector<String>& path, uint8_t* outBuf, size_t maxBytes) {
    if (!outBuf || maxBytes < 2) {
        return 0;
    }

    auto hexNibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };

    size_t written = 0;
    for (const auto& hop : path) {
        if (written + 2 > maxBytes) {
            break;
        }
        if (!ConfigManager::isValidHop2Byte(hop)) {
            continue;
        }
        int n0 = hexNibble(hop.charAt(0));
        int n1 = hexNibble(hop.charAt(1));
        int n2 = hexNibble(hop.charAt(2));
        int n3 = hexNibble(hop.charAt(3));
        if (n0 < 0 || n1 < 0 || n2 < 0 || n3 < 0) {
            continue;
        }
        outBuf[written++] = static_cast<uint8_t>((n0 << 4) | n1);
        outBuf[written++] = static_cast<uint8_t>((n2 << 4) | n3);
    }
    return written;
}

String LoraHandler::sanitizeTopicSegment(const String& raw) {
    String out;
    out.reserve(raw.length());
    for (size_t i = 0; i < raw.length(); ++i) {
        char c = raw.charAt(i);
        if (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') {
            out += c;
        } else {
            out += '_';
        }
    }
    if (out.isEmpty()) {
        out = "unnamed";
    }
    return out;
}

String LoraHandler::bytesToHex(const uint8_t* data, size_t len) {
    return MeshCoreProto::bytesToHex(data, len);
}

String LoraHandler::formatIso8601Utc(time_t epoch) {
    struct tm tmUtc;
    gmtime_r(&epoch, &tmUtc);
    char buf[24];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmUtc);
    return String(buf);
}

void LoraHandler::ledInit() {
#ifdef LED_PIN
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    ledcAttach(LED_PIN, 5000, 8);
#else
    ledcSetup(0, 5000, 8);
    ledcAttachPin(LED_PIN, 0);
#endif
    _ledLastDuty = 255;  // Erzwingt initiales Ausschalten
    ledSetPwm(0);
#endif
}

void LoraHandler::ledSetPwm(uint8_t level) {
#ifdef LED_PIN
    // Quadratische Gamma-Korrektur fuer weiche, fuers Auge lineare Helligkeitskurve
    uint8_t gammaDuty = static_cast<uint8_t>((static_cast<uint16_t>(level) * static_cast<uint16_t>(level)) / 255U);
    if (level > 0 && gammaDuty == 0) {
        gammaDuty = 1;
    }
#if LED_ACTIVE_LOW
    const uint8_t hwDuty = static_cast<uint8_t>(255U - gammaDuty);
#else
    const uint8_t hwDuty = gammaDuty;
#endif
    if (hwDuty == _ledLastDuty) {
        return;
    }
    _ledLastDuty = hwDuty;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    ledcWrite(LED_PIN, hwDuty);
#else
    ledcWrite(0, hwDuty);
#endif
#else
    (void)level;
#endif
}

void LoraHandler::ledPulse(uint16_t durationMs) {
#ifdef LED_PIN
    const auto& cfg = _configManager.getConfig();
    if (!cfg.ledEnabled || cfg.ledMode == "off" || durationMs == 0) {
        return;
    }
    const unsigned long now = millis();
    const bool isTx = (durationMs >= 100);
    const uint8_t maxBright = cfg.ledBrightness;

    if (cfg.ledMode == "blink") {
        const unsigned long targetOff = now + durationMs;
        if (!_ledActive || static_cast<long>(targetOff - _ledOffAtMs) > 0) {
            _ledOffAtMs = targetOff;
        }
        _ledActive = true;
        ledSetPwm(maxBright);
        return;
    }

    // "fade": knackiges PWM-Aufblitzen (RX 85%, TX 100%) mit kurzer Hold-Phase + weichem Gamma-Ausfaden
    const uint8_t peak = isTx ? maxBright : static_cast<uint8_t>((static_cast<uint16_t>(maxBright) * 85U) / 100U);
    _ledPulseStartMs = now;
    _ledHoldDurationMs = isTx ? 50UL : 35UL;
    _ledFadeDurationMs = isTx ? 340UL : 260UL;
    if (!_ledActive || peak >= _ledPulsePeak) {
        _ledPulsePeak = max<uint8_t>(20, peak);
    }
    _ledActive = true;
    ledSetPwm(_ledPulsePeak);
#else
    (void)durationMs;
#endif
}

void LoraHandler::ledLoop(unsigned long now) {
#ifdef LED_PIN
    const auto& cfg = _configManager.getConfig();
    if (!cfg.ledEnabled || cfg.ledMode == "off") {
        _ledActive = false;
        ledSetPwm(0);
        return;
    }

    if (cfg.ledMode == "blink") {
        if (_ledActive && static_cast<long>(now - _ledOffAtMs) >= 0) {
            _ledActive = false;
            ledSetPwm(0);
        }
        return;
    }

    uint8_t pulseLevel = 0;
    if (_ledActive) {
        const unsigned long elapsed = now - _ledPulseStartMs;
        if (elapsed < _ledHoldDurationMs) {
            pulseLevel = _ledPulsePeak;
        } else {
            const unsigned long fadeElapsed = elapsed - _ledHoldDurationMs;
            if (fadeElapsed >= _ledFadeDurationMs) {
                _ledActive = false;
            } else {
                // Linearer Abfall auf level; ledSetPwm() wendet bereits quadratische Gamma-Korrektur an
                const float inv = 1.0f - (static_cast<float>(fadeElapsed) / static_cast<float>(_ledFadeDurationMs));
                pulseLevel = static_cast<uint8_t>(lroundf(inv * static_cast<float>(_ledPulsePeak)));
            }
        }
    }

    ledSetPwm(pulseLevel);
#else
    (void)now;
#endif
}

void LoraHandler::sampleNoiseFloor(unsigned long now) {
    if (!_radioReady) {
        return;
    }
    if (_lastNoiseSampleMs != 0 && (now - _lastNoiseSampleMs) < NOISE_SAMPLE_INTERVAL_MS) {
        return;
    }
    if (_checkInProgress) {
        return;
    }
#ifdef MOCK_LORA
    _lastNoiseSampleMs = now;
    const float sample = -114.5f + static_cast<float>(random(-20, 21)) / 10.0f;
    _noiseFloorDbm = _hasNoiseFloor ? (_noiseFloorDbm * 0.7f + sample * 0.3f) : sample;
    _hasNoiseFloor = true;
#else
    if (_rxInterruptFlag || !_radio) {
        return;
    }
    _lastNoiseSampleMs = now;
    const float sample = _radio->getRSSI(false);
    if (sample < -20.0f && sample > -150.0f) {
        _noiseFloorDbm = _hasNoiseFloor ? (_noiseFloorDbm * 0.7f + sample * 0.3f) : sample;
        _hasNoiseFloor = true;
    }
#endif
}

uint16_t LoraHandler::readBatteryAdcAvg(bool ctrlHigh) const {
#if HAS_BATT_ADC
#if defined(BATT_ADC_CTRL) && (BATT_ADC_CTRL >= 0)
    pinMode(BATT_ADC_CTRL, OUTPUT);
    digitalWrite(BATT_ADC_CTRL, ctrlHigh ? HIGH : LOW);
    delay(5);
#else
    (void)ctrlHigh;
#endif

    analogReadResolution(12);
    analogSetPinAttenuation(BATT_ADC_PIN, ADC_11db);

    uint32_t sumMv = 0;
    for (int i = 0; i < 8; ++i) {
        sumMv += analogReadMilliVolts(BATT_ADC_PIN);
    }

#if defined(BATT_ADC_CTRL) && (BATT_ADC_CTRL >= 0)
    // Ctrl wieder abschalten (High-Z), um keinen Ruhestrom ueber den Teiler zu ziehen
    pinMode(BATT_ADC_CTRL, INPUT);
#endif

    const float avgPinMv = static_cast<float>(sumMv) / 8.0f;
    return static_cast<uint16_t>(lroundf(avgPinMv * BATT_DIVIDER));
#else
    (void)ctrlHigh;
    return 0;
#endif
}

void LoraHandler::sampleObserverBattery(unsigned long now) {
#if HAS_BATT_ADC
    if (_lastBattSampleMs != 0 && (now - _lastBattSampleMs) < BATT_SAMPLE_INTERVAL_MS) {
        return;
    }
    _lastBattSampleMs = now;

    if (!_battCtrlPolarKnown) {
        // Heltec V3.0 / V3.1 nutzt LOW zum Aktivieren; Fallback auf HIGH fuer V3.2
        uint16_t mvLow = readBatteryAdcAvg(false);
        if (mvLow >= 500) {
            _observerBattMv = mvLow;
            _battCtrlActiveHigh = false;
            _battCtrlPolarKnown = true;
        } else {
            uint16_t mvHigh = readBatteryAdcAvg(true);
            if (mvHigh >= 500) {
                _observerBattMv = mvHigh;
                _battCtrlActiveHigh = true;
                _battCtrlPolarKnown = true;
            } else {
                _observerBattMv = max(mvLow, mvHigh);
            }
        }
    } else {
        _observerBattMv = readBatteryAdcAvg(_battCtrlActiveHigh);
    }
#else
    (void)now;
    _observerBattMv = 0;
#endif
}
