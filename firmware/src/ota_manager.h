#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <atomic>
#include <esp_ota_ops.h>
#include <functional>
#include <mutex>

#include "config_manager.h"

// OTA-Updates ueber WLAN (ohne USB):
//  - Upload eines firmware.bin ueber die Web-UI / ota_upload.py (gestreamt, kein RAM-Puffer)
//  - Online-Update: neuestes Release vom konfigurierten Endpoint (Default: GitHub Releases) per HTTPS
//  - Rollback: neue Firmware startet im Zustand PENDING_VERIFY und wird erst nach erfolgreichem
//    Start (WLAN verbunden, 60 s stabil) bestaetigt; sonst bootet der Bootloader die vorherige Version.
// Die Konfiguration (/config.json in LittleFS) wird von OTA-Updates nicht beruehrt.
class OtaManager {
public:
    enum class State : uint8_t { IDLE, CHECKING, DOWNLOADING, UPLOADING, SUCCESS, ERROR };

    explicit OtaManager(ConfigManager& configManager);

    void begin();
    // Muss regelmaessig aus loop() aufgerufen werden (Rollback-Bestaetigung).
    void loop(bool wifiStaConnected, bool wifiConfigured);
    void setRebootCallback(std::function<void()> cb) { _requestReboot = std::move(cb); }

    bool isSupported() const { return _supported; }
    bool isBusy() const;

    // Online-Update (laeuft in eigenem FreeRTOS-Task)
    bool startCheck(String& err);
    bool startInstall(String& err);

    // Upload-Pfad (vom Webserver-Body-Handler aufgerufen). force = Board-Pruefung ueberspringen.
    bool uploadBegin(size_t total, bool force, String& err);
    bool uploadWrite(const uint8_t* data, size_t len, String& err);
    bool uploadEnd(String& err);
    void uploadAbort(const String& reason);

    void toJson(JsonObject out) const;

    static int compareVersions(const String& a, const String& b);  // <0, 0, >0; 0 auch bei unparsebar

private:
    struct ReleaseInfo {
        bool valid = false;
        String tag;
        String name;
        String notes;
        String htmlUrl;
        String assetName;
        String assetUrl;
        uint32_t assetSize = 0;
        time_t checkedEpoch = 0;
    };

    // Gemeinsamer Flash-Writer fuer Upload und Download
    bool writerBegin(size_t expectedSize, bool force, String& err);
    bool writerWrite(const uint8_t* data, size_t len, String& err);
    bool writerEnd(String& err);
    void writerAbort();
    void scanBoardMarker(const uint8_t* data, size_t len);

    static void checkTaskEntry(void* arg);
    static void installTaskEntry(void* arg);
    void runCheck();
    void runInstall();
    bool fetchRelease(ReleaseInfo& out, String& err);
    bool downloadAndFlash(const String& url, uint32_t expectedSize, String& err);

    void setState(State s, const String& msg);
    void finishSuccess(const String& msg);
    void fail(const String& msg);

    ConfigManager& _configManager;
    std::function<void()> _requestReboot;

    bool _supported = false;
    bool _pendingVerify = false;
    bool _verifyHandled = false;
    bool _wifiSeenSinceBoot = false;
    bool _rolledBack = false;
    String _runningPartition;
    String _rolledBackVersion;

    mutable std::mutex _mutex;  // schuetzt Strings/ReleaseInfo (Webserver-Task vs. OTA-Task)
    std::atomic<State> _state{State::IDLE};
    String _message;
    ReleaseInfo _release;

    // Writer-Zustand
    esp_ota_handle_t _otaHandle = 0;
    const esp_partition_t* _targetPartition = nullptr;
    std::atomic<uint32_t> _bytesWritten{0};
    std::atomic<uint32_t> _bytesTotal{0};
    bool _force = false;
    bool _headerChecked = false;
    bool _markerFound = false;
    bool _markerMismatch = false;
    String _markerEnv;
    String _markerVersion;
    String _scanTail;  // Ueberlappung zwischen Chunks fuer Marker-Suche
};
