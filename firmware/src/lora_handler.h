#pragma once

#include <Arduino.h>
#include <functional>
#include <map>
#include <vector>

#include "board_config.h"
#include "config_manager.h"
#include "meshcore_proto.h"

#ifndef HEALTH_CHECK_INTERVAL_MS
#define HEALTH_CHECK_INTERVAL_MS 3600000UL
#endif

#ifndef HEARTBEAT_INTERVAL_MS
#define HEARTBEAT_INTERVAL_MS 300000UL
#endif

#ifndef HEALTH_MAX_ATTEMPTS
#define HEALTH_MAX_ATTEMPTS 5
#endif

#ifndef HEALTH_LOGIN_MAX_ATTEMPTS
#define HEALTH_LOGIN_MAX_ATTEMPTS 5
#endif

#ifndef HEALTH_RELOGIN_MAX_ATTEMPTS
#define HEALTH_RELOGIN_MAX_ATTEMPTS 2
#endif

#ifndef TRACE_MAX_ATTEMPTS
#define TRACE_MAX_ATTEMPTS 3
#endif

#ifndef TRACE_RETRY_DELAY_MS
#define TRACE_RETRY_DELAY_MS 4000UL
#endif

#ifndef HEALTH_REQ_RETRIES_BEFORE_RELOGIN
#define HEALTH_REQ_RETRIES_BEFORE_RELOGIN 5
#endif

#ifndef REPEATER_SESSION_TIMEOUT_MS
#define REPEATER_SESSION_TIMEOUT_MS 86400000UL  // 24 Stunden Inaktivitaet (MeshCore-Repeater kennen kein fixes Zeit-Timeout)
#endif

#ifndef HEALTH_REQ_TIMEOUT_MIN_MS
#define HEALTH_REQ_TIMEOUT_MIN_MS 4500UL
#endif

#ifndef HEALTH_REQ_TIMEOUT_MAX_MS
#define HEALTH_REQ_TIMEOUT_MAX_MS 30000UL
#endif

#ifndef HEALTH_REQ_TIMEOUT_BASE_MS
#define HEALTH_REQ_TIMEOUT_BASE_MS 4500UL
#endif

#ifndef HEALTH_REQ_TIMEOUT_PER_HOP_MS
#define HEALTH_REQ_TIMEOUT_PER_HOP_MS 3000UL
#endif

#ifndef HEALTH_REQ_TIMEOUT_UNKNOWN_PATH_MS
#define HEALTH_REQ_TIMEOUT_UNKNOWN_PATH_MS 12000UL
#endif

#ifndef HEALTH_RETRY_DELAY_MS
#define HEALTH_RETRY_DELAY_MS 6000UL
#endif

#ifndef OWNER_INFO_INTERVAL_S
#define OWNER_INFO_INTERVAL_S 86400L
#endif

#ifndef LORA_FREQ_MHZ
#define LORA_FREQ_MHZ 869.618f
#endif

#ifndef LORA_BW_KHZ
#define LORA_BW_KHZ 62.5f
#endif

#ifndef LORA_SF
#define LORA_SF 8
#endif

#ifndef LORA_CR
#define LORA_CR 8
#endif

#ifndef LORA_TX_POWER_DBM
#define LORA_TX_POWER_DBM 22
#endif

#ifndef LORA_PREAMBLE_LEN
#define LORA_PREAMBLE_LEN 16
#endif

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "v0.1.0-esp32s3"
#endif

#ifndef CLIENT_VERSION
#define CLIENT_VERSION "carinthiamesh-observer/0.1.0"
#endif

#ifndef MOCK_LORA
#include <RadioLib.h>
#include <SPI.h>
#endif

struct RepeaterHealthResult {
    String repeaterName;
    String repeaterPubkey;
    bool online = false;
    uint32_t rttMs = 0;
    float rssi = 0.0f;
    float snr = 0.0f;
    time_t timestamp = 0;
    MeshCoreProto::RepeaterStatusData status;
    std::vector<uint8_t> telemetryRaw;
    String ownerInfo;
};

struct RepeaterCacheEntry {
    bool is_logged_in = false;
    unsigned long last_login_ms = 0;
    unsigned long last_activity_ms = 0;
    bool hasWorkingPath = false;
    bool returnPathSynced = false;
    std::vector<String> configuredPath;
    std::vector<String> activePath;   // Hinweg innerhalb der aktiven Session
    std::vector<String> returnPath;   // Symmetrischer Rueckweg (exakt gespiegelt)
    bool hasResult = false;
    bool online = false;
    uint32_t rttMs = 0;
    uint32_t lastRttMs = 0;  // Geglaettete RTT (EMA) fuer dynamische Request-Timeouts
    float rssi = 0.0f;
    float snr = 0.0f;
    MeshCoreProto::RepeaterStatusData status;
    std::vector<uint8_t> telemetryRaw;
    time_t lastCheckEpoch = 0;
    String lastOwnerInfo;
    time_t lastOwnerInfoEpoch = 0;
};

enum class HealthTriggerResult {
    STARTED,
    ALREADY_BUSY,
    NOT_FOUND,
    NO_TARGETS
};

enum class LoraFemType {
    NONE,
    GC1109,
    KCT8103L
};

struct RepeaterTraceState {
    bool inProgress = false;
    bool waitingRetry = false;
    bool completed = false;
    bool success = false;
    String error;
    String repeaterName;
    String repeaterPubkey;
    std::vector<String> plannedHops;
    std::vector<uint32_t> sentTags;
    uint32_t tag = 0;
    uint8_t attempt = 1;
    uint8_t maxAttempts = TRACE_MAX_ATTEMPTS;
    unsigned long startedMs = 0;
    unsigned long retryAtMs = 0;
    uint32_t timeoutMs = 0;
    uint32_t rttMs = 0;
    time_t timestamp = 0;
    MeshCoreProto::TraceResultData result;
};

enum class MqttMsgKind {
    PACKET,
    STATUS,
    HEALTH
};

using MqttPublishFn = std::function<bool(MqttMsgKind kind, const String& topic, const String& payload, bool retain)>;
using MqttConnectedFn = std::function<bool()>;

class LoraHandler {
public:
    explicit LoraHandler(ConfigManager& configManager);
    ~LoraHandler();

    bool begin();
    void sleep();
    void applyRadioConfig();
    void setMqttCallbacks(MqttPublishFn publishFn, MqttConnectedFn connectedFn);
    void loop();

    void triggerHealthCheckNow();
    HealthTriggerResult triggerAllRepeatersCheck(bool manual = true);
    HealthTriggerResult triggerSingleRepeaterCheck(const String& pubkey);
    HealthTriggerResult triggerTracePath(const String& pubkey);
    const RepeaterTraceState& getTraceState() const { return _traceState; }
    bool isTraceInProgress() const { return _traceState.inProgress || _traceState.waitingRetry || _tracePending; }
    void publishHeartbeatNow();
    void ledPulse(uint16_t durationMs);

    const RepeaterCacheEntry* getRepeaterCache(const String& pubkey) const;

    bool isReady() const { return _radioReady; }
    bool hasFem() const { return _femType != LoraFemType::NONE; }
    LoraFemType getFemType() const { return _femType; }
    const char* getFemTypeName() const;
    bool canControlLna() const { return _lnaCanControl; }
    bool isLnaEnabled() const { return _lnaEnabled; }
    int8_t getTxPowerDbm() const { return _txPowerDbm; }
    bool isMock() const {
#ifdef MOCK_LORA
        return true;
#else
        return false;
#endif
    }

    bool isCheckInProgress() const { return _checkInProgress; }
    String getActiveRepeaterName() const { return _checkInProgress ? _activeRepeater.name : String(""); }
    size_t getEnabledRepeaterCount() const;
    size_t getOnlineRepeaterCount() const;
    bool hasLastPolledResult() const { return _hasLastCompletedResult; }
    const RepeaterHealthResult& getLastPolledResult() const { return _lastCompletedResult; }
    time_t getLastHealthCheckEpoch() const { return _lastHealthCheckEpoch; }
    unsigned long getLastHealthCheckMillis() const { return _lastHealthCheckMillis; }
    uint32_t getHealthChecksCompleted() const { return _healthChecksCompleted; }
    uint32_t getPacketsReceived() const { return _packetsReceived; }
    bool hasNoiseFloor() const { return _hasNoiseFloor; }
    float getNoiseFloorDbm() const { return _noiseFloorDbm; }
    uint16_t getObserverBatteryMv() const { return _observerBattMv; }
    int8_t getObserverBatteryPct() const { return MeshCoreProto::mvToLiIonPercent(_observerBattMv); }
    const String& getLastHealthCheckSummary() const { return _lastHealthCheckSummary; }

    static constexpr uint8_t HOP_COUNT_UNKNOWN = 0xFF;

    // Wandelt ein Array aus 2-Byte-Hex-Hops (z. B. {"1A2B", "3C4D"}) in ein rohes uint8_t-Array um.
    static size_t encodePathToBytes(const std::vector<String>& path, uint8_t* outBuf, size_t maxBytes);
    static std::vector<String> mirrorPath(const std::vector<String>& path);
    static String formatPath(const std::vector<String>& path);
    static uint32_t calcRepeaterTimeoutMs(uint8_t hopCount, uint32_t lastRttMs);

private:
    enum class HealthState {
        IDLE,
        PREPARE_NEXT,
        SEND_LOGIN,
        WAIT_LOGIN,
        SEND_RETURN_PATH,
        WAIT_RETURN_PATH,
        SEND_STATUS,
        WAIT_STATUS,
        SEND_TELEMETRY,
        WAIT_TELEMETRY,
        SEND_OWNER_INFO,
        WAIT_OWNER_INFO,
        RETRY_BACKOFF,
        FINISH_REPEATER
    };

    void publishRepeaterHealth(const RepeaterHealthResult& result);
    void publishReceivedPacket(const uint8_t* data, size_t len, float rssi, float snr);
    void processIncomingPackets();
    void processHealthStateMachine(unsigned long now);
    void handleHealthResponsePacket(const uint8_t* packet, size_t len, float rssi, float snr);
    void handleTracePacket(const uint8_t* packet, size_t len, float rssi, float snr);
    void processPendingTrace(unsigned long now);
    void ledInit();
    void ledSetPwm(uint8_t level);
    void ledLoop(unsigned long now);
    void femInit();
    void femSetTxMode();
    void femSetRxMode();
    void femSetSleepMode();
    void applyPendingRadioConfig();
    void sampleNoiseFloor(unsigned long now);
    void sampleObserverBattery(unsigned long now);
    uint16_t readBatteryAdcAvg(bool ctrlHigh) const;

    bool prepareCryptoForActiveRepeater();
    bool isSessionValid(const RepeaterCacheEntry& entry, unsigned long now) const;
    uint8_t getActiveHopCountForTimeout(const RepeaterCacheEntry& session) const;
    void updateRepeaterRtt(RepeaterCacheEntry& session, uint32_t measuredRttMs);
    void updateActivePathBuffers(const std::vector<String>& outboundPath);
    void commitWorkingPathOnSuccess(const MeshCoreProto::ResponseHeaderInfo& info, const uint8_t* packet);
    void handleReqTimeout(unsigned long now, HealthState sendState, const char* reqLabel);
    bool sendLoginReq(const RepeaterConfig& repeater);
    bool sendReturnPathPacket();
    bool sendMeshCoreRequest(uint8_t reqType, const uint8_t* extraData = nullptr, size_t extraLen = 0);
    bool transmitRawPacket(const uint8_t* packet, size_t len);
    bool isOwnerInfoDue(const String& pubkeyKey) const;
    void finishCheckRun(unsigned long now);
    void runMockRepeaterCheck(const RepeaterConfig& rep);

    static String sanitizeTopicSegment(const String& raw);
    static String bytesToHex(const uint8_t* data, size_t len);
    static String formatIso8601Utc(time_t epoch);

#ifndef MOCK_LORA
    static void IRAM_ATTR onDio1Interrupt();
    static volatile bool _rxInterruptFlag;
    Module* _module = nullptr;
    SX1262* _radio = nullptr;
#endif

    ConfigManager& _configManager;
    MqttPublishFn _publishFn;
    MqttConnectedFn _connectedFn;

    bool _radioReady = false;
    LoraFemType _femType = LoraFemType::NONE;
    bool _lnaCanControl = false;
    bool _lnaEnabled = false;
    int8_t _txPowerDbm = LORA_DEFAULT_TX_POWER_DBM;
    volatile bool _radioConfigDirty = false;
    uint32_t _packetsReceived = 0;

    // Scheduler & State Machine
    unsigned long _lastHealthCheckStartMs = 0;
    unsigned long _lastHealthCheckMillis = 0;
    time_t _lastHealthCheckEpoch = 0;
    uint32_t _healthChecksCompleted = 0;
    String _lastHealthCheckSummary = "Noch kein Check ausgefuehrt";

    bool _checkInProgress = false;
    bool _singleTargetMode = false;
    bool _manualTrigger = false;
    HealthState _hcState = HealthState::IDLE;
    HealthState _postLoginState = HealthState::SEND_STATUS;
    HealthState _retryTargetState = HealthState::IDLE;

    std::vector<RepeaterConfig> _checkQueue;
    size_t _currentQueueIndex = 0;
    size_t _checkedInCurrentRun = 0;
    size_t _onlineInCurrentRun = 0;

    RepeaterConfig _activeRepeater;
    RepeaterHealthResult _activeResult;
    bool _hasLastCompletedResult = false;
    RepeaterHealthResult _lastCompletedResult;
    uint8_t _ownPubBytes[32] = {};
    uint8_t _remotePubBytes[32] = {};
    uint8_t _sharedSecret[32] = {};
    uint8_t _activePathBytes[64] = {};
    size_t _activePathLen = 0;
    uint8_t _activeReturnPathBytes[64] = {};
    size_t _activeReturnPathLen = 0;
    std::vector<String> _activeOutboundPath;
    std::vector<String> _activeReturnPath;

    uint32_t _pendingTag = 0;
    std::vector<uint32_t> _pendingReqTags;
    uint8_t _pendingReqType = 0;
    uint8_t _loginAttempt = 1;
    uint8_t _loginMaxAttempts = HEALTH_LOGIN_MAX_ATTEMPTS;
    uint8_t _reqAttempt = 1;
    bool _reloginAttemptedForReq = false;
    bool _usedCachedSession = false;
    bool _returnPathResyncedInRun = false;
    unsigned long _stateEnteredMs = 0;
    unsigned long _reqSentMs = 0;
    uint32_t _activeReqTimeoutMs = HEALTH_REQ_TIMEOUT_UNKNOWN_PATH_MS;

    std::map<String, RepeaterCacheEntry> _repeaterCache;
    RepeaterTraceState _traceState;
    volatile bool _tracePending = false;
    uint8_t _traceRawHopBytes[64] = {};
    size_t _traceRawHopLen = 0;

    unsigned long _lastHeartbeatMs = 0;
    bool _initialHeartbeatSent = false;

    bool _ledActive = false;
    unsigned long _ledOffAtMs = 0;
    unsigned long _ledPulseStartMs = 0;
    unsigned long _ledHoldDurationMs = 35;
    unsigned long _ledFadeDurationMs = 260;
    uint8_t _ledPulsePeak = 0;
    uint8_t _ledLastDuty = 255;

    // Observer-eigene Telemetrie (Noise Floor & Akku-ADC)
    bool _hasNoiseFloor = false;
    float _noiseFloorDbm = 0.0f;
    unsigned long _lastNoiseSampleMs = 0;

    uint16_t _observerBattMv = 0;
    unsigned long _lastBattSampleMs = 0;
    bool _battCtrlPolarKnown = false;
    bool _battCtrlActiveHigh = false;
};
