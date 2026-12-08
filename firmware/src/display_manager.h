#pragma once

#include <Arduino.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <time.h>

#include "board_config.h"
#include "config_manager.h"

struct DisplaySnapshot {
    bool apMode = false;
    String apSsid;
    String ipAddress;
    bool wifiConnected = false;
    int wifiRssi = 0;
    bool mqttConnected = false;
    time_t nowEpoch = 0;
    uint32_t uptimeS = 0;
    uint32_t freeHeapKb = 0;
    uint32_t totalHeapKb = 0;
    uint8_t cpuUsagePct = 0;
    float chipTempC = 0.0f;
    uint32_t rxPackets = 0;
    String nodeName;
    String iata;
    String publicKey;
    bool hasNoiseFloor = false;
    float noiseFloorDbm = 0.0f;
    uint16_t observerBattMv = 0;
    int8_t observerBattPct = -1;

    size_t repeatersOnline = 0;
    size_t repeatersEnabled = 0;
    time_t lastCheckEpoch = 0;
    bool checkInProgress = false;
    String activeRepeaterName;

    bool hasLastRepeater = false;
    String lastRepeaterName;
    bool lastRepeaterOnline = false;
    uint16_t lastRepeaterBattMv = 0;
    int8_t lastRepeaterBattPct = -1;
    float lastRepeaterRssi = 0.0f;
    float lastRepeaterSnr = 0.0f;
};

struct DisplayCallbacks {
    std::function<void()> onFetchAll;
    std::function<void()> onReboot;
    std::function<void()> onShutdown;
};

#if HAS_DISPLAY

#include <U8g2lib.h>

class DisplayManager {
public:
    void begin(ConfigManager* configManager = nullptr);
    void setCallbacks(const DisplayCallbacks& callbacks);
    void applyConfig(const ObserverConfig& cfg);
    void showBootStatus(const char* line1, const char* line2 = nullptr);
    void shutdownDisplay();
    void stepBootBreath();
    void loop(const DisplaySnapshot& data);
    bool isScreensaverActive() const { return _mode == Mode::SCREENSAVER; }
    uint32_t getLastFrameUs() const { return _lastFrameUs; }

private:
    enum class Mode {
        NORMAL,
        SCREENSAVER,
        MENU
    };

    enum class FadePhase {
        NONE,
        FADE_OUT,
        HOLD_BLACK,
        FADE_IN
    };

    struct Star {
        float x;
        float y;
        float z;
    };

    struct RadarPing {
        float angle;
        float radius;
        float intensity;
    };

    struct MatrixCol {
        float y;
        float speed;
        uint8_t len;
    };

    void handleButton(unsigned long now, const DisplaySnapshot& data);
    void onShortPress(unsigned long now, const DisplaySnapshot& data);
    void onLongPress(unsigned long now, const DisplaySnapshot& data);
    void executeMenuAction(unsigned long now);

    void enterScreensaver(unsigned long now);
    void wakeFromScreensaver(unsigned long now);
    void applyBrightness(uint8_t brightness);
    void applyContrastSmooth(uint8_t contrast);
    uint8_t targetContrastForBrightness(uint8_t brightness) const;
    void startTransition(unsigned long now, Mode targetMode, uint8_t targetPage);
    void stepFade(unsigned long now, const DisplaySnapshot& data);
    void drawMeshLogo(int x, int y) const;

    void renderNormal(const DisplaySnapshot& data);
    void renderMenu();
    void renderScreensaver(unsigned long now, unsigned long elapsedMs);
    float getScreensaverSpeed() const;
    void renderSaverDotwave(float speed);
    void renderSaverTerrain(float speed);
    void renderSaverTorus(float speed);
    void renderSaverPlasma(float speed);
    void renderSaverStars(float speed);
    void renderSaverWarp(float speed);
    void renderSaverRadar(float speed);
    void renderSaverBounce(float speed);
    void renderSaverEyes(unsigned long now, float frameScale, float speed);
    void renderSaverMatrix(float speed);
    void renderSaverLife(float speed);

    void drawHeader(const char* title, uint8_t pageIdx, time_t nowEpoch);
    void drawApScreen(const DisplaySnapshot& data);
    void drawPageSystem(const DisplaySnapshot& data);
    void drawPageHealth(const DisplaySnapshot& data);
    void drawPageLastRepeater(const DisplaySnapshot& data);
    void drawPageRadio(const DisplaySnapshot& data);
    void drawPageHardware(const DisplaySnapshot& data);
    void drawPageObserver(const DisplaySnapshot& data);
    void drawProgressBar(int x, int y, int w, int h, uint8_t pct) const;
    void renderBootScreenFrame();

    void initStars();
    void initRadar();
    void initMatrix();
    void seedLife();
    bool lifeGet(const uint8_t* grid, int x, int y) const;
    void lifeSet(uint8_t* grid, int x, int y, bool alive);

    static String formatUptimeShort(uint32_t sec);
    static String formatTimeShort(time_t epoch);
    static String truncateStr(const String& s, size_t maxLen);
    static const char* brightnessLabel(uint8_t b);

    ConfigManager* _configManager = nullptr;
    DisplayCallbacks _callbacks;
    U8G2_SSD1306_128X64_NONAME_F_HW_I2C* _u8g2 = nullptr;

    bool _initialized = false;
    bool _bootScreenActive = false;
    unsigned long _bootLastAnimMs = 0;
    uint8_t _bootAnimStep = 0;
    uint8_t _currentBrightness = 200;
    Mode _mode = Mode::NORMAL;
    bool _powerSaveActive = false;

    uint8_t _currentPage = 0;
    uint8_t _menuIndex = 0;

    // Non-blocking Fade-Out / Fade-In Uebergaenge
    FadePhase _fadePhase = FadePhase::NONE;
    Mode _pendingMode = Mode::NORMAL;
    uint8_t _pendingPage = 0;
    unsigned long _fadeStartMs = 0;
    uint8_t _fadeFromBrightness = 200;
    uint8_t _fadeTargetBrightness = 200;

    unsigned long _lastActivityMs = 0;
    unsigned long _lastPageSwitchMs = 0;
    unsigned long _lastRenderMs = 0;
    unsigned long _lastFrameMs = 0;
    uint32_t _lastFrameUs = 0;

    // Button debounce & short/long press tracking
    bool _lastBtnReading = true;
    bool _btnStableState = true;
    unsigned long _lastDebounceMs = 0;
    unsigned long _pressStartMs = 0;
    bool _longPressHandled = false;

    // Screensaver state
    static constexpr size_t NUM_STARS = 24;
    Star _stars[NUM_STARS] = {};
    float _radarAngle = 0.0f;
    static constexpr size_t NUM_PINGS = 4;
    RadarPing _pings[NUM_PINGS] = {};
    float _bounceX = 12.0f;
    float _bounceY = 20.0f;
    float _bounceVx = 1.6f;
    float _bounceVy = 1.1f;

    // Dotwave / Wave / Terrain / Torus / Plasma state
    float _animTime = 0.0f;
    float _torusA = 0.0f;
    float _torusB = 0.0f;
    uint8_t _zbuf[128 * 64] = {};

    // Eyes state (+ LoRa RX twitch)
    float _eyeLookX = 0.0f;
    float _eyeTargetX = 0.0f;
    uint8_t _eyeBlinkStep = 0;  // 0 = offen, 1..6 = Blinzel-Sequenz
    float _eyeBlinkProgress = 0.0f;
    unsigned long _eyeNextBlinkMs = 0;
    unsigned long _eyeNextLookMs = 0;
    uint32_t _lastSeenRxPackets = 0;
    uint8_t _eyeTwitchFrames = 0;

    // Matrix state
    static constexpr size_t MATRIX_COLS = 16;
    MatrixCol _matrix[MATRIX_COLS] = {};

    // Conway's Game of Life (64x32 bit-packed = 256 Bytes pro Grid)
    static constexpr int LIFE_W = 64;
    static constexpr int LIFE_H = 32;
    uint8_t _lifeGrid[256] = {};
    uint8_t _lifeNext[256] = {};
    uint16_t _lifeGen = 0;
    uint32_t _lifePrevHash1 = 0;
    uint32_t _lifePrevHash2 = 0;
    uint8_t _lifeStallCount = 0;
    float _lifeStepAccum = 0.0f;
};

#else

// Leere Inline-Stubs fuer Boards ohne Display (z. B. XIAO ESP32-S3) -> kein Overhead
class DisplayManager {
public:
    inline void begin(ConfigManager* = nullptr) {}
    inline void setCallbacks(const DisplayCallbacks&) {}
    inline void applyConfig(const ObserverConfig&) {}
    inline void showBootStatus(const char*, const char* = nullptr) {}
    inline void shutdownDisplay() {}
    inline void stepBootBreath() {}
    inline void loop(const DisplaySnapshot&) {}
    inline bool isScreensaverActive() const { return false; }
    inline uint32_t getLastFrameUs() const { return 0; }
};

#endif
