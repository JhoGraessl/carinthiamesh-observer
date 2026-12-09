#include "display_manager.h"

#if HAS_DISPLAY

#include "lora_handler.h"
#include <Wire.h>
#include <cmath>

namespace {
constexpr unsigned long PAGE_ROTATE_INTERVAL_MS = 10000UL;
constexpr unsigned long RENDER_INTERVAL_MS = 1000UL;
constexpr unsigned long SAVER_FRAME_INTERVAL_MS = 33UL;  // ~30 FPS (fluessig bei ~55% Core-1-Last)
constexpr uint32_t OLED_I2C_CLOCK_HZ = 800000UL;         // 800 kHz Fast-Mode Plus fuer fluessige Frames
constexpr unsigned long FADE_DURATION_MS = 200UL;        // Weicher Fade-Out / Fade-In (je 200 ms)
constexpr unsigned long FADE_HOLD_BLACK_MS = 50UL;       // Kurze 50 ms Schwarzpause zwischen den Screens
constexpr unsigned long BOOT_ANIM_STEP_MS = 90UL;        // Schrittzeit fuer das 3x3 Punktequadrat beim Booten
constexpr unsigned long MENU_TIMEOUT_MS = 15000UL;
constexpr unsigned long BTN_DEBOUNCE_MS = 50UL;
constexpr unsigned long SHORT_PRESS_MAX_MS = 700UL;
constexpr unsigned long LONG_PRESS_MIN_MS = 800UL;
constexpr uint8_t TOTAL_PAGES = 6;
constexpr uint8_t MENU_ITEMS = 8;
}  // namespace

void DisplayManager::begin(ConfigManager* configManager) {
    _configManager = configManager;

    // 1. Vext einschalten (falls vorhanden, Active LOW am Heltec V3/V4) + Stabilisierungszeit
#if defined(VEXT_PIN) && (VEXT_PIN >= 0)
    pinMode(VEXT_PIN, OUTPUT);
    digitalWrite(VEXT_PIN, LOW);
    delay(100);
#endif

    // 2. Manueller Hardware-Reset-Puls auf OLED_RST (falls vorhanden)
#if defined(OLED_RST) && (OLED_RST >= 0)
    pinMode(OLED_RST, OUTPUT);
    digitalWrite(OLED_RST, LOW);
    delay(20);
    digitalWrite(OLED_RST, HIGH);
    delay(50);
#endif

    // 3. I2C explizit auf OLED_SDA / OLED_SCL initialisieren
    Wire.begin(OLED_SDA, OLED_SCL);
    Wire.setClock(OLED_I2C_CLOCK_HZ);

    // 4. Kurzer I2C-Diagnose-Scan fuer 0x3C und 0x3D
    uint8_t detectedAddr = OLED_ADDR;
    Wire.beginTransmission(0x3C);
    bool found3C = (Wire.endTransmission() == 0);
    Wire.beginTransmission(0x3D);
    bool found3D = (Wire.endTransmission() == 0);

    if (found3C) {
        detectedAddr = 0x3C;
        Serial.println("[OLED] I2C-Geraet gefunden an Adresse 0x3C.");
    } else if (found3D) {
        detectedAddr = 0x3D;
        Serial.println("[OLED] I2C-Geraet gefunden an Adresse 0x3D.");
    } else {
        Serial.printf("[OLED] WARNUNG: Kein I2C-Geraet an 0x3C/0x3D gefunden (SDA=%d, SCL=%d, VEXT=%d, RST=%d).\n",
                      OLED_SDA, OLED_SCL, VEXT_PIN, OLED_RST);
    }

    // 5. U8g2 mit U8X8_PIN_NONE initialisieren (Reset & Wire.begin bereits manuell erfolgt)
    _u8g2 = new U8G2_SSD1306_128X64_NONAME_F_HW_I2C(U8G2_R0, U8X8_PIN_NONE);
    _u8g2->setI2CAddress(detectedAddr << 1);
    _u8g2->setBusClock(OLED_I2C_CLOCK_HZ);
    _u8g2->begin();
    _u8g2->setPowerSave(0);
    _u8g2->setContrast(200);
    _u8g2->setFontMode(1);
    _u8g2->setDrawColor(1);

#if HAS_USER_BTN
    pinMode(BTN_PIN, INPUT_PULLUP);
    _lastBtnReading = (digitalRead(BTN_PIN) == HIGH);
    _btnStableState = _lastBtnReading;
#endif

    initStars();
    initRadar();
    initMatrix();
    seedLife();

    _initialized = true;
    _mode = Mode::NORMAL;
    _powerSaveActive = false;
    _lastActivityMs = millis();
    _lastPageSwitchMs = _lastActivityMs;
    _lastRenderMs = 0;

    if (_configManager) {
        applyConfig(_configManager->getConfig());
    }

    showBootStatus("CarinthiaMesh", BOARD_NAME);
    Serial.printf("[OLED] SSD1306 128x64 initialisiert (addr=0x%02X).\n", detectedAddr);
}

void DisplayManager::setCallbacks(const DisplayCallbacks& callbacks) {
    _callbacks = callbacks;
}

void DisplayManager::applyConfig(const ObserverConfig& cfg) {
    if (!_initialized || !_u8g2) {
        return;
    }

    _u8g2->setFlipMode(cfg.displayFlip ? 1 : 0);
    applyBrightness(cfg.displayBrightness);

    const unsigned long now = millis();
    if (_mode == Mode::SCREENSAVER && cfg.displayScreensaver == "off") {
        _u8g2->setPowerSave(1);
        _powerSaveActive = true;
    } else if (_powerSaveActive) {
        _u8g2->setPowerSave(0);
        _powerSaveActive = false;
    }

    if (_mode == Mode::SCREENSAVER && cfg.displayIdleTimeoutS == 0) {
        wakeFromScreensaver(now);
    }

    _lastRenderMs = 0;
}

void DisplayManager::drawMeshLogo(int ox, int oy) const {
    // CarinthiaMesh Favicon (carinthiamesh.com/favicon.svg) als 40x40 1-Bit Badge:
    // Abgerundeter Rahmen + fettes "CM" + 3-teiliger Kaernten-Balken darunter
    _u8g2->drawRFrame(ox, oy, 40, 40, 8);

    // Fettes "CM" mittig
    _u8g2->setFont(u8g2_font_helvB14_tr);
    const int tw = _u8g2->getStrWidth("CM");
    _u8g2->drawStr(ox + (40 - tw) / 2, oy + 25, "CM");

    // 3-teiliger Kaernten-Streifen (Gelb / Rot / Weiss -> 3 klar getrennte Segmente)
    const int barY = oy + 31;
    // Segment 1 (Gelb): 50% Muster
    for (int dx = 0; dx < 8; ++dx) {
        for (int dy = 0; dy < 3; ++dy) {
            if (((dx + dy) & 1) == 0) _u8g2->drawPixel(ox + 6 + dx, barY + dy);
        }
    }
    // Segment 2 (Rot): Rahmen / Mittelton
    _u8g2->drawFrame(ox + 16, barY, 8, 3);
    // Segment 3 (Weiss): Voll ausgefuellt
    _u8g2->drawBox(ox + 26, barY, 8, 3);
}

void DisplayManager::renderBootScreenFrame() {
    _u8g2->clearBuffer();
    drawMeshLogo(10, 12);

    _u8g2->setFont(u8g2_font_7x13B_tf);
    _u8g2->drawStr(58, 22, "Carinthia");
    _u8g2->drawStr(58, 35, "Mesh");

    // 3x3 Punktequadrat als ruhige Ladeanimation (8 aeussere Punkte im Uhrzeigersinn)
    static constexpr int8_t RING_X[8] = {0, 1, 2, 2, 2, 1, 0, 0};
    static constexpr int8_t RING_Y[8] = {0, 0, 0, 1, 2, 2, 2, 1};
    const int gridX = 81;
    const int gridY = 42;
    const int pitch = 7;

    // Alle 9 Grundpunkte als dezente 1x1 Pixel
    for (int gy = 0; gy < 3; ++gy) {
        for (int gx = 0; gx < 3; ++gx) {
            _u8g2->drawPixel(gridX + gx * pitch + 1, gridY + gy * pitch + 1);
        }
    }

    // Aktiver Kopf (3x3 Box) + 2 Schweif-Punkte (2x2 Boxen) im Uhrzeigersinn
    const uint8_t head = _bootAnimStep & 7;
    const uint8_t tail1 = (head + 7) & 7;
    const uint8_t tail2 = (head + 6) & 7;

    _u8g2->drawBox(gridX + RING_X[head] * pitch, gridY + RING_Y[head] * pitch, 3, 3);
    _u8g2->drawBox(gridX + RING_X[tail1] * pitch, gridY + RING_Y[tail1] * pitch, 2, 2);
    _u8g2->drawBox(gridX + RING_X[tail2] * pitch + 1, gridY + RING_Y[tail2] * pitch + 1, 2, 2);

    _u8g2->sendBuffer();
}

void DisplayManager::showBootStatus(const char* /*line1*/, const char* /*line2*/) {
    if (!_initialized || !_u8g2) {
        return;
    }

    const bool firstBoot = !_bootScreenActive;
    const uint8_t targetBright = _configManager ? _configManager->getConfig().displayBrightness : 200;
    const uint8_t targetC = targetContrastForBrightness(targetBright);

    if (firstBoot) {
        _u8g2->clearBuffer();
        _u8g2->sendBuffer();
        applyBrightness(targetBright);
        applyContrastSmooth(1);
        delay(FADE_HOLD_BLACK_MS);
        _bootAnimStep = 0;
        _bootLastAnimMs = millis();
        _bootScreenActive = true;
        renderBootScreenFrame();

        // Einmaliges, flackerfreies 200 ms Fade-In auf Zielhelligkeit (kein Pulsen)
        constexpr int STEPS = 12;
        constexpr unsigned long STEP_MS = FADE_DURATION_MS / STEPS;
        for (int i = 1; i <= STEPS; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(STEPS);
            const uint8_t c = static_cast<uint8_t>(lroundf(t * t * static_cast<float>(targetC)));
            applyContrastSmooth(max<uint8_t>(1, c));
            delay(STEP_MS);
        }
        applyContrastSmooth(targetC);
    } else {
        renderBootScreenFrame();
    }
}

void DisplayManager::shutdownDisplay() {
    if (!_initialized || !_u8g2) {
        return;
    }
    _u8g2->clearBuffer();
    _u8g2->setFont(u8g2_font_7x13B_tf);
    _u8g2->drawStr(14, 28, "Shutting down");
    _u8g2->setFont(u8g2_font_6x10_tf);
    _u8g2->drawStr(16, 46, "PRG / RST = Wake");
    _u8g2->sendBuffer();

    delay(550);
    // Weiches Ausblenden vor Deep-Sleep
    const uint8_t startC = _currentBrightness;
    for (int i = 10; i >= 0; --i) {
        applyContrastSmooth(static_cast<uint8_t>((static_cast<uint16_t>(startC) * i) / 10U));
        delay(22);
    }
    _u8g2->clearBuffer();
    _u8g2->sendBuffer();
    _u8g2->setPowerSave(1);
    _powerSaveActive = true;
    // Vext am Heltec V3 abschalten (HIGH = Aus) fuer minimalen Deep-Sleep-Strom
    digitalWrite(VEXT_PIN, HIGH);
}

void DisplayManager::stepBootBreath() {
    if (!_initialized || !_u8g2 || !_bootScreenActive) {
        return;
    }
    const unsigned long now = millis();
    if (now - _bootLastAnimMs >= BOOT_ANIM_STEP_MS) {
        _bootLastAnimMs = now;
        _bootAnimStep = (_bootAnimStep + 1) & 7;
        renderBootScreenFrame();
    }
}

void DisplayManager::loop(const DisplaySnapshot& data) {
    if (!_initialized || !_u8g2) {
        return;
    }

    const unsigned long now = millis();

    // Beim ersten loop()-Aufruf nach setup() weich vom atmenden Boot-Screen auf Status-Seite 1/3 ueberblenden
    if (_bootScreenActive) {
        _bootScreenActive = false;
        _lastActivityMs = now;
        _lastPageSwitchMs = now;
        _lastRenderMs = now;
        _fadeFromBrightness = _currentBrightness;
        const uint8_t cfgBright = _configManager ? _configManager->getConfig().displayBrightness : 200;
        _fadeTargetBrightness = targetContrastForBrightness(cfgBright);
        _pendingMode = Mode::NORMAL;
        _pendingPage = 0;
        _fadePhase = FadePhase::FADE_OUT;
        _fadeStartMs = now;
    }

    // LoRa-RX-Aufzucken fuer Roboter-Augen erkennen
    if (data.rxPackets != _lastSeenRxPackets) {
        if (_lastSeenRxPackets != 0) {
            _eyeTwitchFrames = 6;
        }
        _lastSeenRxPackets = data.rxPackets;
    }

#if HAS_USER_BTN
    handleButton(now, data);
#endif

    // Laufenden Fade-Uebergang nicht-blockierend fortschreiben
    if (_fadePhase != FadePhase::NONE) {
        stepFade(now, data);
        if (_fadePhase == FadePhase::HOLD_BLACK) {
            // Waehrend der 50ms Schwarzpause keine Zwischenframes rendern
            return;
        }
    }

    const ObserverConfig* cfg = _configManager ? &_configManager->getConfig() : nullptr;
    const bool autorotate = cfg ? cfg->displayAutorotate : false;
    const uint16_t idleTimeoutS = cfg ? cfg->displayIdleTimeoutS : 60;

    if (_mode == Mode::MENU) {
        if (now - _lastActivityMs >= MENU_TIMEOUT_MS) {
            _mode = Mode::NORMAL;
            _lastRenderMs = 0;
        } else if (_lastRenderMs == 0 || (now - _lastRenderMs >= RENDER_INTERVAL_MS)) {
            _lastRenderMs = now;
            renderMenu();
        }
        return;
    }

    if (_mode == Mode::SCREENSAVER) {
        if (data.apMode) {
            wakeFromScreensaver(now);
        } else {
            const unsigned long elapsedMs = now - _lastFrameMs;
            if (elapsedMs >= SAVER_FRAME_INTERVAL_MS) {
                _lastFrameMs = now;
                const uint64_t t0 = esp_timer_get_time();
                renderScreensaver(now, elapsedMs);
                _lastFrameUs = static_cast<uint32_t>(esp_timer_get_time() - t0);
            }
            return;
        }
    }

    // Mode::NORMAL
    if (_fadePhase == FadePhase::NONE && !data.apMode && idleTimeoutS > 0 &&
        (now - _lastActivityMs >= static_cast<unsigned long>(idleTimeoutS) * 1000UL)) {
        startTransition(now, Mode::SCREENSAVER, _currentPage);
        return;
    }

    bool forceRedraw = false;
    if (_fadePhase == FadePhase::NONE && !data.apMode && autorotate &&
        (now - _lastPageSwitchMs >= PAGE_ROTATE_INTERVAL_MS)) {
        _lastPageSwitchMs = now;
        startTransition(now, Mode::NORMAL, (_currentPage + 1) % TOTAL_PAGES);
        return;
    }

    if (forceRedraw || _lastRenderMs == 0 || (now - _lastRenderMs >= RENDER_INTERVAL_MS)) {
        _lastRenderMs = now;
        renderNormal(data);
    }
}

void DisplayManager::handleButton(unsigned long now, const DisplaySnapshot& data) {
#if HAS_USER_BTN
    const bool reading = (digitalRead(BTN_PIN) == HIGH);
    if (reading != _lastBtnReading) {
        _lastDebounceMs = now;
        _lastBtnReading = reading;
    }

    if ((now - _lastDebounceMs) >= BTN_DEBOUNCE_MS && reading != _btnStableState) {
        _btnStableState = reading;
        if (!_btnStableState) {
            // Taste gedrueckt (Active LOW)
            _pressStartMs = now;
            _longPressHandled = false;
        } else {
            // Taste losgelassen
            const unsigned long heldMs = now - _pressStartMs;
            if (!_longPressHandled && heldMs < SHORT_PRESS_MAX_MS) {
                onShortPress(now, data);
            }
        }
    }

    // Long Press sofort ausloesen, sobald >= 800 ms gehalten
    if (!_btnStableState && !_longPressHandled && (now - _pressStartMs >= LONG_PRESS_MIN_MS)) {
        _longPressHandled = true;
        onLongPress(now, data);
    }
#else
    (void)now;
    (void)data;
#endif
}

void DisplayManager::onShortPress(unsigned long now, const DisplaySnapshot& /*data*/) {
    _lastActivityMs = now;

    if (_mode == Mode::SCREENSAVER) {
        // Weich aus dem Screensaver aufwecken, NICHT direkt weiterblaettern
        startTransition(now, Mode::NORMAL, _currentPage);
        return;
    }

    if (_mode == Mode::MENU) {
        _menuIndex = (_menuIndex + 1) % MENU_ITEMS;
        _lastRenderMs = 0;
        return;
    }

    // Mode::NORMAL -> weicher Fade zur naechsten Status-Seite
    _lastPageSwitchMs = now;
    const uint8_t nextPage = (_fadePhase == FadePhase::FADE_OUT)
                                 ? ((_pendingPage + 1) % TOTAL_PAGES)
                                 : ((_currentPage + 1) % TOTAL_PAGES);
    startTransition(now, Mode::NORMAL, nextPage);
}

void DisplayManager::onLongPress(unsigned long now, const DisplaySnapshot& /*data*/) {
    _lastActivityMs = now;

    if (_mode == Mode::SCREENSAVER) {
        wakeFromScreensaver(now);
    }

    if (_mode == Mode::NORMAL) {
        _mode = Mode::MENU;
        _menuIndex = 0;
        _lastRenderMs = 0;
        return;
    }

    if (_mode == Mode::MENU) {
        executeMenuAction(now);
    }
}

void DisplayManager::executeMenuAction(unsigned long now) {
    _lastActivityMs = now;

    switch (_menuIndex) {
        case 0:  // Fetch All Now
            if (_callbacks.onFetchAll) {
                _callbacks.onFetchAll();
            }
            _currentPage = 1;  // Direkt zur Health-Seite
            _mode = Mode::NORMAL;
            _lastRenderMs = 0;
            break;

        case 1:  // Screensaver cycle
            if (_configManager) {
                auto& cfg = _configManager->getConfig();
                if (cfg.displayScreensaver == "dotwave") cfg.displayScreensaver = "terrain";
                else if (cfg.displayScreensaver == "terrain") cfg.displayScreensaver = "torus";
                else if (cfg.displayScreensaver == "torus") cfg.displayScreensaver = "plasma";
                else if (cfg.displayScreensaver == "plasma") cfg.displayScreensaver = "eyes";
                else if (cfg.displayScreensaver == "eyes") cfg.displayScreensaver = "matrix";
                else if (cfg.displayScreensaver == "matrix") cfg.displayScreensaver = "life";
                else if (cfg.displayScreensaver == "life") cfg.displayScreensaver = "stars";
                else if (cfg.displayScreensaver == "stars") cfg.displayScreensaver = "warp";
                else if (cfg.displayScreensaver == "warp") cfg.displayScreensaver = "radar";
                else if (cfg.displayScreensaver == "radar") cfg.displayScreensaver = "bounce";
                else if (cfg.displayScreensaver == "bounce") cfg.displayScreensaver = "off";
                else cfg.displayScreensaver = "dotwave";
                _configManager->save();
            }
            _lastRenderMs = 0;
            break;

        case 2:  // Auto-Rotate toggle
            if (_configManager) {
                auto& cfg = _configManager->getConfig();
                cfg.displayAutorotate = !cfg.displayAutorotate;
                _configManager->save();
            }
            _lastRenderMs = 0;
            break;

        case 3:  // Flip 180
            if (_configManager) {
                auto& cfg = _configManager->getConfig();
                cfg.displayFlip = !cfg.displayFlip;
                applyConfig(cfg);
                _configManager->save();
            }
            _lastRenderMs = 0;
            break;

        case 4:  // Brightness Min / Low / Med / High
            if (_configManager) {
                auto& cfg = _configManager->getConfig();
                if (cfg.displayBrightness <= 10) cfg.displayBrightness = 50;
                else if (cfg.displayBrightness < 100) cfg.displayBrightness = 150;
                else if (cfg.displayBrightness < 210) cfg.displayBrightness = 255;
                else cfg.displayBrightness = 1;
                applyConfig(cfg);
                _configManager->save();
            }
            _lastRenderMs = 0;
            break;

        case 5:  // Reboot
            showBootStatus("Rebooting...", "Bitte warten");
            if (_callbacks.onReboot) {
                _callbacks.onReboot();
            }
            _mode = Mode::NORMAL;
            break;

        case 6:  // Shutdown (Deep-Sleep)
            if (_callbacks.onShutdown) {
                _callbacks.onShutdown();
            }
            _mode = Mode::NORMAL;
            break;

        case 7:  // Exit
        default:
            _mode = Mode::NORMAL;
            _lastRenderMs = 0;
            break;
    }
}

void DisplayManager::enterScreensaver(unsigned long now) {
    _mode = Mode::SCREENSAVER;
    _lastFrameMs = now;
    const String saver = _configManager ? _configManager->getConfig().displayScreensaver : String("stars");
    if (saver == "off") {
        _u8g2->setPowerSave(1);
        _powerSaveActive = true;
    } else {
        _u8g2->setPowerSave(0);
        _powerSaveActive = false;
    }
}

void DisplayManager::wakeFromScreensaver(unsigned long now) {
    _mode = Mode::NORMAL;
    _lastActivityMs = now;
    _lastPageSwitchMs = now;
    if (_powerSaveActive) {
        _u8g2->setPowerSave(0);
        _powerSaveActive = false;
    }
    _lastRenderMs = 0;
}

uint8_t DisplayManager::targetContrastForBrightness(uint8_t brightness) const {
    if (brightness == 0) return 0;
    if (brightness < 64) {
        return static_cast<uint8_t>(1 + (static_cast<uint16_t>(brightness) * 119U) / 63U);
    }
    if (brightness < 160) {
        return static_cast<uint8_t>(20 + (static_cast<uint16_t>(brightness - 64) * 200U) / 95U);
    }
    return static_cast<uint8_t>(60 + (static_cast<uint16_t>(brightness - 160) * 195U) / 95U);
}

void DisplayManager::applyContrastSmooth(uint8_t contrast) {
    if (!_u8g2) {
        return;
    }
    _u8g2->setContrast(contrast);
    _currentBrightness = contrast;
}

void DisplayManager::applyBrightness(uint8_t brightness) {
    if (!_u8g2) {
        return;
    }

    uint8_t precharge = 0xF1;
    uint8_t vcomh = 0x40;
    const uint8_t contrast = targetContrastForBrightness(brightness);

    if (brightness == 0 || brightness < 64) {
        // Nachtmodus / Min: minimale VCOMH & Pre-Charge-Phase fuer deutlich tieferes Dimmen
        vcomh = 0x00;
        precharge = 0x11;
    } else if (brightness < 160) {
        // Gedimmter Innenraum-Bereich
        vcomh = 0x20;
        precharge = 0x22;
    } else {
        // Tageslicht / volle Helligkeit
        vcomh = 0x40;
        precharge = 0xF1;
    }

    _u8g2->sendF("ca", 0xD9, precharge);  // Set Pre-Charge Period
    _u8g2->sendF("ca", 0xDB, vcomh);      // Set VCOMH Deselect Level
    _u8g2->setContrast(contrast);         // Set Contrast Control (0x81)
    _currentBrightness = contrast;
}

void DisplayManager::startTransition(unsigned long now, Mode targetMode, uint8_t targetPage) {
    const uint8_t targetBright = _configManager ? _configManager->getConfig().displayBrightness : 200;
    const uint8_t targetContrast = targetContrastForBrightness(targetBright);
    _pendingMode = targetMode;
    _pendingPage = targetPage;
    _fadeTargetBrightness = targetContrast;

    // Wenn Display bereits per PowerSave aus war, direkt bei Min einschalten und weich hochblenden
    if (_powerSaveActive && targetMode == Mode::NORMAL) {
        _powerSaveActive = false;
        _u8g2->setPowerSave(0);
        applyBrightness(targetBright);
        applyContrastSmooth(1);
        _mode = Mode::NORMAL;
        _currentPage = targetPage;
        _lastActivityMs = now;
        _lastPageSwitchMs = now;
        _lastRenderMs = 0;
        _fadePhase = FadePhase::FADE_IN;
        _fadeStartMs = now;
        return;
    }

    _fadeFromBrightness = _currentBrightness;
    _fadePhase = FadePhase::FADE_OUT;
    _fadeStartMs = now;
}

void DisplayManager::stepFade(unsigned long now, const DisplaySnapshot& data) {
    const unsigned long elapsed = now - _fadeStartMs;

    if (_fadePhase == FadePhase::FADE_OUT) {
        const float t = min(1.0f, static_cast<float>(elapsed) / static_cast<float>(FADE_DURATION_MS));
        // Flackerfreies Ausblenden ueber Contrast (0x81)
        const float inv = 1.0f - t;
        const uint8_t level = static_cast<uint8_t>(lroundf(inv * inv * static_cast<float>(_fadeFromBrightness)));
        applyContrastSmooth(max<uint8_t>(1, level));

        if (t >= 1.0f) {
            // Display komplett schwarz schalten fuer FADE_HOLD_BLACK_MS (50 ms)
            _u8g2->clearBuffer();
            _u8g2->sendBuffer();
            applyContrastSmooth(0);
            _fadePhase = FadePhase::HOLD_BLACK;
            _fadeStartMs = now;
        }
    } else if (_fadePhase == FadePhase::HOLD_BLACK) {
        if (elapsed >= FADE_HOLD_BLACK_MS) {
            // Nach 50 ms Schwarzpause neuen Inhalt rendern und 200 ms weich einblenden
            if (_pendingMode == Mode::SCREENSAVER) {
                enterScreensaver(now);
                if (!_powerSaveActive) {
                    renderScreensaver(now, SAVER_FRAME_INTERVAL_MS);
                }
            } else {
                _mode = _pendingMode;
                _currentPage = _pendingPage;
                _lastPageSwitchMs = now;
                _lastRenderMs = now;
                if (_powerSaveActive) {
                    _u8g2->setPowerSave(0);
                    _powerSaveActive = false;
                }
                renderNormal(data);
            }

            if (_powerSaveActive) {
                _fadePhase = FadePhase::NONE;
            } else {
                _fadePhase = FadePhase::FADE_IN;
                _fadeStartMs = now;
            }
        }
    } else if (_fadePhase == FadePhase::FADE_IN) {
        const float t = min(1.0f, static_cast<float>(elapsed) / static_cast<float>(FADE_DURATION_MS));
        const uint8_t level = static_cast<uint8_t>(lroundf(t * t * static_cast<float>(_fadeTargetBrightness)));
        applyContrastSmooth(max<uint8_t>(1, level));

        if (t >= 1.0f) {
            applyContrastSmooth(_fadeTargetBrightness);
            _fadePhase = FadePhase::NONE;
        }
    }
}

void DisplayManager::renderNormal(const DisplaySnapshot& data) {
    _u8g2->clearBuffer();

    if (data.apMode) {
        drawApScreen(data);
    } else {
        switch (_currentPage) {
            case 0: drawPageSystem(data); break;
            case 1: drawPageHealth(data); break;
            case 2: drawPageLastRepeater(data); break;
            case 3: drawPageRadio(data); break;
            case 4: drawPageHardware(data); break;
            case 5:
            default: drawPageObserver(data); break;
        }
    }

    _u8g2->sendBuffer();
}

void DisplayManager::renderMenu() {
    const ObserverConfig* cfg = _configManager ? &_configManager->getConfig() : nullptr;

    String items[MENU_ITEMS];
    items[0] = "Fetch All Now";
    items[1] = "Saver: " + (cfg ? cfg->displayScreensaver : String("stars"));
    items[2] = String("AutoRot: ") + ((cfg && cfg->displayAutorotate) ? "ON" : "OFF");
    items[3] = String("Flip 180: ") + ((cfg && cfg->displayFlip) ? "ON" : "OFF");
    items[4] = String("Bright: ") + brightnessLabel(cfg ? cfg->displayBrightness : 200);
    items[5] = "Reboot";
    items[6] = "Shutdown";
    items[7] = "Exit";

    _u8g2->clearBuffer();
    _u8g2->setFont(u8g2_font_6x10_tf);
    _u8g2->drawStr(0, 10, "MENU (Short:Next L:OK)");
    _u8g2->drawHLine(0, 13, 128);

    // 4 sichtbare Zeilen im Scrolling-Viewport
    constexpr uint8_t VISIBLE = 4;
    uint8_t topIdx = 0;
    if (_menuIndex >= VISIBLE) {
        topIdx = _menuIndex - (VISIBLE - 1);
    }

    for (uint8_t row = 0; row < VISIBLE; ++row) {
        uint8_t idx = topIdx + row;
        if (idx >= MENU_ITEMS) break;
        const int y = 25 + row * 12;
        if (idx == _menuIndex) {
            _u8g2->drawBox(0, y - 9, 128, 11);
            _u8g2->setDrawColor(0);
            _u8g2->drawStr(3, y, ("> " + items[idx]).c_str());
            _u8g2->setDrawColor(1);
        } else {
            _u8g2->drawStr(3, y, ("  " + items[idx]).c_str());
        }
    }

    _u8g2->sendBuffer();
}

float DisplayManager::getScreensaverSpeed() const {
    float sp = _configManager ? _configManager->getConfig().screensaverSpeed : 0.5f;
    if (isnan(sp) || isinf(sp) || sp <= 0.0f) return 0.5f;
    if (sp < 0.2f) return 0.2f;
    if (sp > 2.0f) return 2.0f;
    return sp;
}

void DisplayManager::renderScreensaver(unsigned long now, unsigned long elapsedMs) {
    const String saver = _configManager ? _configManager->getConfig().displayScreensaver : String("dotwave");
    if (saver == "off") {
        if (!_powerSaveActive) {
            _u8g2->setPowerSave(1);
            _powerSaveActive = true;
        }
        return;
    }

    const float speed = getScreensaverSpeed();
    // Zeitbasierte Skalierung (Basis = 50ms/Frame), damit Animationen bei 40-50 FPS
    // exakt gleich ruhig laufen, aber deutlich fluessiger interpolieren.
    const unsigned long clampedElapsed = min(100UL, max(10UL, elapsedMs));
    const float frameScale = (static_cast<float>(clampedElapsed) / 50.0f) * speed;

    _u8g2->clearBuffer();
    if (saver == "terrain") {
        renderSaverTerrain(frameScale);
    } else if (saver == "torus") {
        renderSaverTorus(frameScale);
    } else if (saver == "plasma") {
        renderSaverPlasma(frameScale);
    } else if (saver == "eyes") {
        renderSaverEyes(now, frameScale, speed);
    } else if (saver == "matrix") {
        renderSaverMatrix(frameScale);
    } else if (saver == "life") {
        renderSaverLife(frameScale);
    } else if (saver == "stars") {
        renderSaverStars(frameScale);
    } else if (saver == "warp") {
        renderSaverWarp(frameScale);
    } else if (saver == "radar") {
        renderSaverRadar(frameScale);
    } else if (saver == "bounce") {
        renderSaverBounce(frameScale);
    } else {
        renderSaverDotwave(frameScale);
    }
    _u8g2->sendBuffer();
}

void DisplayManager::initStars() {
    for (size_t i = 0; i < NUM_STARS; ++i) {
        _stars[i].x = static_cast<float>(random(-64, 64));
        _stars[i].y = static_cast<float>(random(-32, 32));
        _stars[i].z = static_cast<float>(random(10, 120));
    }
}

void DisplayManager::renderSaverStars(float speed) {
    for (size_t i = 0; i < NUM_STARS; ++i) {
        _stars[i].z -= 3.2f * speed;
        if (_stars[i].z <= 2.0f) {
            _stars[i].x = static_cast<float>(random(-64, 64));
            _stars[i].y = static_cast<float>(random(-32, 32));
            _stars[i].z = 120.0f;
        }
        int sx = 64 + static_cast<int>((_stars[i].x * 56.0f) / _stars[i].z);
        int sy = 32 + static_cast<int>((_stars[i].y * 56.0f) / _stars[i].z);
        if (sx < 0 || sx >= 128 || sy < 0 || sy >= 64) {
            _stars[i].x = static_cast<float>(random(-64, 64));
            _stars[i].y = static_cast<float>(random(-32, 32));
            _stars[i].z = 120.0f;
            continue;
        }
        if (_stars[i].z < 36.0f) {
            _u8g2->drawBox(sx, sy, 2, 2);
        } else {
            _u8g2->drawPixel(sx, sy);
        }
    }
}

void DisplayManager::renderSaverWarp(float speed) {
    // Hyperraum-Warp: jeder Stern zieht einen radialen Lichtstreifen nach aussen
    const float dz = 3.8f * speed;
    const float trailZ = 14.0f + 8.0f * min(1.5f, speed);

    for (size_t i = 0; i < NUM_STARS; ++i) {
        _stars[i].z -= dz;
        if (_stars[i].z <= 4.0f) {
            // Nicht genau im Zentrum spawnen, damit keine 1px-Punkte in der Mitte huepfen
            float nx = static_cast<float>(random(-64, 65));
            float ny = static_cast<float>(random(-32, 33));
            if (fabsf(nx) < 6.0f && fabsf(ny) < 4.0f) {
                nx = (nx < 0.0f) ? -10.0f : 10.0f;
            }
            _stars[i].x = nx;
            _stars[i].y = ny;
            _stars[i].z = static_cast<float>(random(75, 120));
        }

        const float zHead = _stars[i].z;
        const float zTail = zHead + trailZ;

        const float fx1 = 64.0f + (_stars[i].x * 58.0f) / zHead;
        const float fy1 = 32.0f + (_stars[i].y * 58.0f) / zHead;
        const float fx0 = 64.0f + (_stars[i].x * 58.0f) / zTail;
        const float fy0 = 32.0f + (_stars[i].y * 58.0f) / zTail;

        // Sobald der gesamte Strahl ausserhalb des sichtbaren Displays ist -> neu spawnen
        if (fx0 < 0.0f || fx0 >= 128.0f || fy0 < 0.0f || fy0 >= 64.0f) {
            float nx = static_cast<float>(random(-64, 65));
            float ny = static_cast<float>(random(-32, 33));
            if (fabsf(nx) < 6.0f && fabsf(ny) < 4.0f) {
                nx = (nx < 0.0f) ? -10.0f : 10.0f;
            }
            _stars[i].x = nx;
            _stars[i].y = ny;
            _stars[i].z = static_cast<float>(random(80, 120));
            continue;
        }

        // Kopf sauber entlang der Strahlrichtung auf [0..127] x [0..63] clippen
        // (wichtig: U8g2 drawLine nutzt unsigned Koordinaten — negative Werte wuerden Querstriche erzeugen!)
        float tClip = 1.0f;
        const float dx = fx1 - fx0;
        const float dy = fy1 - fy0;
        if (fx1 < 0.0f && dx < -0.001f)   tClip = min(tClip, (0.0f - fx0) / dx);
        if (fx1 > 127.0f && dx > 0.001f)  tClip = min(tClip, (127.0f - fx0) / dx);
        if (fy1 < 0.0f && dy < -0.001f)   tClip = min(tClip, (0.0f - fy0) / dy);
        if (fy1 > 63.0f && dy > 0.001f)   tClip = min(tClip, (63.0f - fy0) / dy);
        if (tClip <= 0.0f) continue;

        const int x0 = static_cast<int>(lroundf(fx0));
        const int y0 = static_cast<int>(lroundf(fy0));
        const int x1 = max(0, min(127, static_cast<int>(lroundf(fx0 + dx * tClip))));
        const int y1 = max(0, min(63, static_cast<int>(lroundf(fy0 + dy * tClip))));

        // Erst zeichnen, wenn der Strahl mindestens 2px lang ist (kein 1px-Zittern)
        if (abs(x1 - x0) + abs(y1 - y0) >= 2) {
            _u8g2->drawLine(x0, y0, x1, y1);
            if (tClip >= 0.99f && zHead < 32.0f && x1 < 127 && y1 < 63) {
                _u8g2->drawBox(x1, y1, 2, 2);
            }
        }
    }
}

void DisplayManager::initRadar() {
    _radarAngle = 0.0f;
    for (size_t i = 0; i < NUM_PINGS; ++i) {
        _pings[i].angle = static_cast<float>(random(0, 628)) / 100.0f;
        _pings[i].radius = static_cast<float>(random(8, 28));
        _pings[i].intensity = 0;
    }
}

void DisplayManager::renderSaverRadar(float speed) {
    constexpr int cx = 64;
    constexpr int cy = 32;

    _u8g2->drawCircle(cx, cy, 10);
    _u8g2->drawCircle(cx, cy, 20);
    _u8g2->drawCircle(cx, cy, 30);
    _u8g2->drawHLine(cx - 30, cy, 61);
    _u8g2->drawVLine(cx, cy - 30, 61);

    _radarAngle += 0.14f * speed;
    if (_radarAngle >= 6.28318f) {
        _radarAngle -= 6.28318f;
    }

    int ex = cx + static_cast<int>(cosf(_radarAngle) * 30.0f);
    int ey = cy + static_cast<int>(sinf(_radarAngle) * 30.0f);
    _u8g2->drawLine(cx, cy, ex, ey);

    const float hitBand = max(0.10f, 0.18f * speed);
    for (size_t i = 0; i < NUM_PINGS; ++i) {
        float diff = fabsf(_radarAngle - _pings[i].angle);
        if (diff > 3.14159f) diff = 6.28318f - diff;
        if (diff < hitBand) {
            _pings[i].intensity = 18.0f;
        } else if (_pings[i].intensity > 0.0f) {
            _pings[i].intensity -= speed;
            if (_pings[i].intensity <= 0.0f) {
                _pings[i].intensity = 0.0f;
                _pings[i].angle = static_cast<float>(random(0, 628)) / 100.0f;
                _pings[i].radius = static_cast<float>(random(8, 28));
            }
        }
        if (_pings[i].intensity > 0.0f) {
            int px = cx + static_cast<int>(cosf(_pings[i].angle) * _pings[i].radius);
            int py = cy + static_cast<int>(sinf(_pings[i].angle) * _pings[i].radius);
            if (_pings[i].intensity > 8.0f) {
                _u8g2->drawDisc(px, py, 2);
            } else {
                _u8g2->drawPixel(px, py);
            }
        }
    }
}

void DisplayManager::renderSaverBounce(float speed) {
    constexpr float boxW = 78.0f;
    constexpr float boxH = 20.0f;

    _bounceX += _bounceVx * speed;
    _bounceY += _bounceVy * speed;

    if (_bounceX <= 0.0f) { _bounceX = 0.0f; _bounceVx = -_bounceVx; }
    if (_bounceX + boxW >= 127.0f) { _bounceX = 127.0f - boxW; _bounceVx = -_bounceVx; }
    if (_bounceY <= 0.0f) { _bounceY = 0.0f; _bounceVy = -_bounceVy; }
    if (_bounceY + boxH >= 63.0f) { _bounceY = 63.0f - boxH; _bounceVy = -_bounceVy; }

    int x = static_cast<int>(_bounceX);
    int y = static_cast<int>(_bounceY);

    _u8g2->setFont(u8g2_font_6x10_tf);
    _u8g2->drawStr(x, y + 9, "CarinthiaMesh");

    time_t nowEpoch = time(nullptr);
    char tbuf[16];
    if (nowEpoch > 1700000000L) {
        struct tm tmUtc;
        gmtime_r(&nowEpoch, &tmUtc);
        strftime(tbuf, sizeof(tbuf), "%H:%M:%S UTC", &tmUtc);
    } else {
        String up = formatUptimeShort(static_cast<uint32_t>(millis() / 1000UL));
        snprintf(tbuf, sizeof(tbuf), "Up %s", up.c_str());
    }
    _u8g2->drawStr(x, y + 19, tbuf);
}

void DisplayManager::renderSaverDotwave(float speed) {
    // Endlose 3D-Perspektiv-Dot-Wave ohne sichtbare Raender links/rechts/unten
    _animTime += 0.11f * speed;
    constexpr float zStep = 0.58f;
    const float zScroll = fmodf(_animTime * 0.9f, zStep);

    for (int zi = 0; zi < 18; ++zi) {
        const float z = 1.45f + static_cast<float>(zi) * zStep - zScroll;
        if (z < 1.15f) continue;

        const float worldZ = z + _animTime * 0.9f;
        // X-Breite skaliert mit Z, damit der Viewport links & rechts voll ausgefuellt ist
        const float maxX = z * 1.35f + 1.8f;
        const float xStep = 0.44f;
        const int halfCols = static_cast<int>(maxX / xStep) + 1;
        const bool nearDot = (z < 4.2f);

        for (int xi = -halfCols; xi <= halfCols; ++xi) {
            const float x = static_cast<float>(xi) * xStep;
            const float wy = sinf(x * 0.65f + _animTime * 1.15f) * 0.65f +
                             cosf(worldZ * 0.55f - _animTime * 0.75f) * 0.55f +
                             sinf((x + worldZ) * 0.35f + _animTime * 0.5f) * 0.30f;

            const int sx = 64 + static_cast<int>((x * 74.0f) / z);
            const int sy = 14 + static_cast<int>(((2.45f - wy) * 48.0f) / z);

            if (sx < 0 || sx >= 128 || sy < 0 || sy >= 64) continue;
            if (nearDot) {
                _u8g2->drawBox(sx, sy, 2, 2);
            } else {
                _u8g2->drawPixel(sx, sy);
            }
        }
    }
}

void DisplayManager::renderSaverTerrain(float speed) {
    // Endloser 3D-Flug ueber Gebirgslandschaft mit Front-to-Back Hidden-Line-Occlusion
    _animTime += 0.18f * speed;
    int8_t horizon[128];
    for (int i = 0; i < 128; ++i) horizon[i] = 64;

    constexpr int NUM_SLICES = 14;
    constexpr float zStep = 0.60f;
    const float zScroll = fmodf(_animTime, zStep);

    for (int s = 0; s < NUM_SLICES; ++s) {
        const float z = 1.25f + static_cast<float>(s) * zStep - zScroll;
        if (z < 1.0f) continue;
        const float wz = z + _animTime;
        const float invZ = 1.0f / z;

        int prevX = -1;
        int prevY = 64;
        bool prevVisible = false;

        for (int sx = 0; sx < 128; sx += 2) {
            const float wx = (static_cast<float>(sx - 64) * z) * 0.022f;
            const float valley = fabsf(wx) * 0.32f;
            const float ridge =
                sinf(wx * 0.95f + wz * 0.35f) * 0.55f +
                cosf(wx * 0.45f - wz * 0.65f) * 0.65f +
                sinf(wx * 1.9f + wz * 1.1f) * 0.22f +
                valley;

            int sy = 16 + static_cast<int>(((2.4f - ridge) * 34.0f) * invZ);
            if (sy < 0) sy = 0;
            if (sy > 63) sy = 63;

            const bool vis = (sy < horizon[sx]);
            if (vis) {
                if (prevVisible && prevX >= 0) {
                    _u8g2->drawLine(prevX, prevY, sx, sy);
                } else {
                    _u8g2->drawPixel(sx, sy);
                }
                horizon[sx] = static_cast<int8_t>(sy);
                if (sx + 1 < 128 && sy < horizon[sx + 1]) {
                    horizon[sx + 1] = static_cast<int8_t>(sy);
                }
            }
            prevX = sx;
            prevY = sy;
            prevVisible = vis;
        }
    }
}

void DisplayManager::renderSaverTorus(float speed) {
    // Rotierender 3D-Torus (Donut) mit 128x64 Z-Buffer & 4x4 Bayer-Dithering
    static constexpr uint8_t BAYER4[4][4] = {
        { 0,  8,  2, 10},
        {12,  4, 14,  6},
        { 3, 11,  1,  9},
        {15,  7, 13,  5}
    };

    memset(_zbuf, 0, sizeof(_zbuf));
    _torusA += 0.07f * speed;
    _torusB += 0.045f * speed;

    const float sinA = sinf(_torusA), cosA = cosf(_torusA);
    const float sinB = sinf(_torusB), cosB = cosf(_torusB);

    for (float theta = 0.0f; theta < 6.28318f; theta += 0.14f) {
        const float cosT = cosf(theta), sinT = sinf(theta);
        const float h = cosT + 2.0f;  // R2=2.0, R1=1.0

        for (float phi = 0.0f; phi < 6.28318f; phi += 0.065f) {
            const float sinP = sinf(phi), cosP = cosf(phi);
            const float D = 1.0f / (sinP * h * sinA + sinT * cosA + 5.0f);
            const float t = sinP * h * cosA - sinT * sinA;

            const int x = 64 + static_cast<int>(56.0f * D * (cosP * h * cosB - t * sinB));
            const int y = 32 + static_cast<int>(52.0f * D * (cosP * h * sinB + t * cosB));
            if (x < 0 || x >= 128 || y < 0 || y >= 64) continue;

            const uint8_t zVal = static_cast<uint8_t>(min(255.0f, D * 600.0f));
            const size_t idx = static_cast<size_t>(y) * 128U + static_cast<size_t>(x);
            if (zVal > _zbuf[idx]) {
                _zbuf[idx] = zVal;
                // Beleuchtung (Normalen-Dotprodukt mit Lichtvektor) -> 0..16
                const float lum =
                    ((sinT * sinA - sinP * cosT * cosA) * cosB -
                     sinP * cosT * sinA - sinT * cosA - cosP * cosT * sinB);
                int level = static_cast<int>((lum + 0.35f) * 10.5f);
                if (level > static_cast<int>(BAYER4[y & 3][x & 3])) {
                    _u8g2->drawPixel(x, y);
                }
            }
        }
    }
}

void DisplayManager::renderSaverPlasma(float speed) {
    // Gerichteter, ausgeduennter 2D-Plasma-Shader mit 256-Byte-Sinus-LUT & 4x4-Bayer-Dithering
    static int8_t sinLut[256];
    static bool lutInit = false;
    if (!lutInit) {
        for (int i = 0; i < 256; ++i) {
            sinLut[i] = static_cast<int8_t>(lroundf(sinf(static_cast<float>(i) * 6.2831853f / 256.0f) * 127.0f));
        }
        lutInit = true;
    }

    static constexpr uint8_t BAYER4[4][4] = {
        { 0,  8,  2, 10},
        {12,  4, 14,  6},
        { 3, 11,  1,  9},
        {15,  7, 13,  5}
    };

    _animTime += 1.0f * speed;
    // Ruhige, gerichtete Drift quer ueber das Display (X + leichtes Y)
    const uint8_t driftX = static_cast<uint8_t>(static_cast<uint32_t>(_animTime * 2.4f) & 0xFF);
    const uint8_t driftY = static_cast<uint8_t>(static_cast<uint32_t>(_animTime * 0.85f) & 0xFF);
    const uint8_t driftDiag = static_cast<uint8_t>(static_cast<uint32_t>(_animTime * 1.6f) & 0xFF);

    for (int y = 0; y < 64; ++y) {
        const uint8_t py = static_cast<uint8_t>(y * 3 - driftY);
        const int8_t vy = sinLut[py];
        const uint8_t* bRow = BAYER4[y & 3];

        for (int x = 0; x < 128; ++x) {
            const uint8_t px = static_cast<uint8_t>(x * 3 - driftX);
            const uint8_t pd1 = static_cast<uint8_t>((x * 2 + y * 2) - driftDiag);
            const uint8_t pd2 = static_cast<uint8_t>((x * 4 - y * 2) - driftX);

            // Ueberlagerte Wellen (-508..+508); nur obere ~32% der Wellenkaemme hell ditheren
            const int v = static_cast<int>(sinLut[px]) +
                          static_cast<int>(vy) +
                          static_cast<int>(sinLut[pd1]) +
                          static_cast<int>(sinLut[pd2]);
            if (v > 145) {
                const int level = (v - 145) / 22;  // 0..16 fuer 4x4 Bayer-Schwelle
                if (level > static_cast<int>(bRow[x & 3])) {
                    _u8g2->drawPixel(x, y);
                }
            }
        }
    }
}

void DisplayManager::renderSaverEyes(unsigned long now, float frameScale, float speed) {
    const float invSpeed = 1.0f / max(0.2f, speed);
    if (_eyeNextLookMs == 0 || now >= _eyeNextLookMs) {
        static constexpr float LOOK_TARGETS[3] = {-12.0f, 0.0f, 12.0f};
        _eyeTargetX = LOOK_TARGETS[random(0, 3)];
        _eyeNextLookMs = now + static_cast<unsigned long>(static_cast<float>(random(1800, 4200)) * invSpeed);
    }
    const float lerpFactor = min(0.6f, 0.25f * frameScale);
    _eyeLookX += (_eyeTargetX - _eyeLookX) * lerpFactor;

    if (_eyeBlinkStep == 0 && (_eyeNextBlinkMs == 0 || now >= _eyeNextBlinkMs)) {
        _eyeBlinkStep = 1;
        _eyeBlinkProgress = 0.0f;
        _eyeNextBlinkMs = now + static_cast<unsigned long>(static_cast<float>(random(2500, 6000)) * invSpeed);
    }

    int eyeH = 26;
    int twitchY = 0;
    if (_eyeTwitchFrames > 0) {
        // Kurzes Aufzucken bei eingehendem LoRa-RX-Paket
        eyeH = (_eyeTwitchFrames & 1) ? 32 : 28;
        twitchY = -3;
        _eyeTwitchFrames--;
    } else if (_eyeBlinkStep > 0) {
        static constexpr int BLINK_H[6] = {18, 8, 2, 2, 10, 20};
        eyeH = BLINK_H[_eyeBlinkStep - 1];
        _eyeBlinkProgress += frameScale;
        while (_eyeBlinkProgress >= 1.0f) {
            _eyeBlinkProgress -= 1.0f;
            _eyeBlinkStep++;
            if (_eyeBlinkStep > 6) {
                _eyeBlinkStep = 0;
                _eyeBlinkProgress = 0.0f;
                break;
            }
        }
    }

    const int eyeW = 28;
    const int radius = (eyeH >= 10) ? 5 : 1;
    const int leftX = 24 + static_cast<int>(_eyeLookX);
    const int rightX = 76 + static_cast<int>(_eyeLookX);
    const int topY = 32 - (eyeH / 2) + twitchY;

    _u8g2->drawRBox(leftX, topY, eyeW, eyeH, radius);
    _u8g2->drawRBox(rightX, topY, eyeW, eyeH, radius);

    // Dezenter Lichtreflex bei geoeffneten Augen
    if (eyeH >= 16) {
        const int glX = static_cast<int>(_eyeLookX * 0.25f);
        _u8g2->setDrawColor(0);
        _u8g2->drawBox(leftX + 16 + glX, topY + 5, 4, 4);
        _u8g2->drawBox(rightX + 16 + glX, topY + 5, 4, 4);
        _u8g2->setDrawColor(1);
    }
}

void DisplayManager::initMatrix() {
    for (size_t i = 0; i < MATRIX_COLS; ++i) {
        _matrix[i].y = static_cast<float>(random(-64, 64));
        _matrix[i].speed = 1.6f + static_cast<float>(random(0, 24)) / 10.0f;
        _matrix[i].len = static_cast<uint8_t>(random(10, 28));
    }
}

void DisplayManager::renderSaverMatrix(float speed) {
    for (size_t i = 0; i < MATRIX_COLS; ++i) {
        _matrix[i].y += _matrix[i].speed * speed;
        if (_matrix[i].y - _matrix[i].len > 66.0f) {
            _matrix[i].y = static_cast<float>(random(-24, -4));
            _matrix[i].speed = 1.6f + static_cast<float>(random(0, 24)) / 10.0f;
            _matrix[i].len = static_cast<uint8_t>(random(10, 28));
        }

        const int x = static_cast<int>(i) * 8 + 2;
        const int headY = static_cast<int>(_matrix[i].y);

        if (headY >= 0 && headY < 62) {
            _u8g2->drawBox(x, headY, 3, 3);
        }
        for (int dy = 4; dy < _matrix[i].len; dy += 3) {
            int py = headY - dy;
            if (py < 0 || py >= 64) continue;
            if (dy < (_matrix[i].len / 2)) {
                _u8g2->drawBox(x + ((py + i) & 1), py, 2, 2);
            } else if (((py + i) & 1) == 0) {
                _u8g2->drawPixel(x + 1, py);
            }
        }
    }
}

bool DisplayManager::lifeGet(const uint8_t* grid, int x, int y) const {
    x = (x + LIFE_W) % LIFE_W;
    y = (y + LIFE_H) % LIFE_H;
    int bitIdx = y * LIFE_W + x;
    return (grid[bitIdx >> 3] & (1U << (bitIdx & 7))) != 0;
}

void DisplayManager::lifeSet(uint8_t* grid, int x, int y, bool alive) {
    int bitIdx = y * LIFE_W + x;
    if (alive) {
        grid[bitIdx >> 3] |= static_cast<uint8_t>(1U << (bitIdx & 7));
    } else {
        grid[bitIdx >> 3] &= static_cast<uint8_t>(~(1U << (bitIdx & 7)));
    }
}

void DisplayManager::seedLife() {
    memset(_lifeGrid, 0, sizeof(_lifeGrid));
    for (int y = 0; y < LIFE_H; ++y) {
        for (int x = 0; x < LIFE_W; ++x) {
            if (random(0, 100) < 28) {
                lifeSet(_lifeGrid, x, y, true);
            }
        }
    }
    _lifeGen = 0;
    _lifePrevHash1 = 0;
    _lifePrevHash2 = 0;
    _lifeStallCount = 0;
}

void DisplayManager::renderSaverLife(float speed) {
    // Aktuelles Grid zeichnen
    for (int y = 0; y < LIFE_H; ++y) {
        for (int x = 0; x < LIFE_W; ++x) {
            if (lifeGet(_lifeGrid, x, y)) {
                _u8g2->drawBox(x * 2, y * 2, 2, 2);
            }
        }
    }

    // Generationsschritte ueber screensaver_speed skalieren
    _lifeStepAccum += speed;
    if (_lifeStepAccum < 1.0f) {
        return;
    }

    while (_lifeStepAccum >= 1.0f) {
        _lifeStepAccum -= 1.0f;
        memset(_lifeNext, 0, sizeof(_lifeNext));
        uint32_t hash = 2166136261UL;
        uint16_t aliveCount = 0;

        for (int y = 0; y < LIFE_H; ++y) {
            for (int x = 0; x < LIFE_W; ++x) {
                bool cur = lifeGet(_lifeGrid, x, y);
                if (cur) aliveCount++;

                int n = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        if (lifeGet(_lifeGrid, x + dx, y + dy)) n++;
                    }
                }
                bool nextAlive = cur ? (n == 2 || n == 3) : (n == 3);
                if (nextAlive) {
                    lifeSet(_lifeNext, x, y, true);
                    hash ^= static_cast<uint32_t>((y << 6) | x);
                    hash *= 16777619UL;
                }
            }
        }

        memcpy(_lifeGrid, _lifeNext, sizeof(_lifeGrid));
        _lifeGen++;

        if (aliveCount < 6 || hash == _lifePrevHash1 || hash == _lifePrevHash2) {
            _lifeStallCount++;
        } else {
            _lifeStallCount = 0;
        }
        _lifePrevHash2 = _lifePrevHash1;
        _lifePrevHash1 = hash;

        if (_lifeGen >= 250 || _lifeStallCount >= 6) {
            seedLife();
        }
    }
}

void DisplayManager::drawHeader(const char* title, uint8_t pageIdx, time_t nowEpoch) {
    _u8g2->setFont(u8g2_font_6x10_tf);
    _u8g2->drawStr(0, 10, title);

    // UTC-Zeit (HH:MM:SS) mittig im Header
    char timeBuf[12] = "--:--:--";
    if (nowEpoch >= 1700000000L) {
        struct tm tmUtc;
        gmtime_r(&nowEpoch, &tmUtc);
        strftime(timeBuf, sizeof(timeBuf), "%H:%M:%S", &tmUtc);
    }
    _u8g2->drawStr(54, 10, timeBuf);

    char pageBuf[8];
    snprintf(pageBuf, sizeof(pageBuf), "%u/%u", static_cast<unsigned>(pageIdx + 1), TOTAL_PAGES);
    _u8g2->drawStr(109, 10, pageBuf);
    _u8g2->drawHLine(0, 13, 128);
}

void DisplayManager::drawApScreen(const DisplaySnapshot& data) {
    _u8g2->setFont(u8g2_font_7x13B_tf);
    _u8g2->drawStr(0, 14, "SETUP AP MODE");
    _u8g2->drawHLine(0, 18, 128);

    _u8g2->setFont(u8g2_font_6x10_tf);
    _u8g2->drawStr(0, 32, "WLAN SSID:");
    _u8g2->drawStr(0, 44, truncateStr(data.apSsid, 21).c_str());

    _u8g2->setFont(u8g2_font_7x13B_tf);
    _u8g2->drawStr(0, 62, data.ipAddress.c_str());
}

void DisplayManager::drawPageSystem(const DisplaySnapshot& data) {
    drawHeader("SYSTEM", 0, data.nowEpoch);
    _u8g2->setFont(u8g2_font_6x10_tf);

    char line[32];
    if (data.wifiConnected) {
        snprintf(line, sizeof(line), "IP: %s", data.ipAddress.c_str());
    } else {
        snprintf(line, sizeof(line), "WiFi: Offline");
    }
    _u8g2->drawStr(0, 25, line);

    snprintf(line, sizeof(line), "MQTT:%s  RX:%lu",
             data.mqttConnected ? "OK" : "OFF",
             static_cast<unsigned long>(data.rxPackets));
    _u8g2->drawStr(0, 37, line);

    if (data.hasNoiseFloor) {
        snprintf(line, sizeof(line), "NF:%.0fdBm Up:%s",
                 data.noiseFloorDbm,
                 formatUptimeShort(data.uptimeS).c_str());
    } else {
        snprintf(line, sizeof(line), "Up: %s", formatUptimeShort(data.uptimeS).c_str());
    }
    _u8g2->drawStr(0, 49, line);

    if (data.observerBattMv > 0 && data.observerBattPct >= 0) {
        snprintf(line, sizeof(line), "Batt: %umV (%d%%)",
                 static_cast<unsigned>(data.observerBattMv),
                 static_cast<int>(data.observerBattPct));
    } else if (data.observerBattMv > 0) {
        snprintf(line, sizeof(line), "Batt: %umV", static_cast<unsigned>(data.observerBattMv));
    } else {
        snprintf(line, sizeof(line), "USB Power");
    }
    _u8g2->drawStr(0, 62, line);
}

void DisplayManager::drawPageHealth(const DisplaySnapshot& data) {
    drawHeader("HEALTH", 1, data.nowEpoch);
    _u8g2->setFont(u8g2_font_6x10_tf);

    char line[32];
    snprintf(line, sizeof(line), "Online: %u / %u",
             static_cast<unsigned>(data.repeatersOnline),
             static_cast<unsigned>(data.repeatersEnabled));
    _u8g2->drawStr(0, 27, line);

    String lastTime = formatTimeShort(data.lastCheckEpoch);
    snprintf(line, sizeof(line), "Check:  %s", lastTime.c_str());
    _u8g2->drawStr(0, 41, line);

    if (data.checkInProgress) {
        String active = "Poll: " + data.activeRepeaterName;
        _u8g2->drawStr(0, 58, truncateStr(active, 21).c_str());
    } else {
        _u8g2->drawStr(0, 58, "Status: IDLE");
    }
}

void DisplayManager::drawPageLastRepeater(const DisplaySnapshot& data) {
    drawHeader("REPEATER", 2, data.nowEpoch);
    _u8g2->setFont(u8g2_font_6x10_tf);

    if (!data.hasLastRepeater) {
        _u8g2->drawStr(0, 36, "Noch kein Poll");
        _u8g2->drawStr(0, 50, "ausgefuehrt.");
        return;
    }

    _u8g2->drawStr(0, 26, truncateStr(data.lastRepeaterName, 21).c_str());

    char line[32];
    if (!data.lastRepeaterOnline) {
        _u8g2->drawStr(0, 42, "Status: OFFLINE");
        return;
    }

    if (data.lastRepeaterBattMv > 0 && data.lastRepeaterBattPct >= 0) {
        snprintf(line, sizeof(line), "Akku: %umV (%d%%)",
                 static_cast<unsigned>(data.lastRepeaterBattMv),
                 static_cast<int>(data.lastRepeaterBattPct));
    } else if (data.lastRepeaterBattMv > 0) {
        snprintf(line, sizeof(line), "Akku: %umV", static_cast<unsigned>(data.lastRepeaterBattMv));
    } else {
        snprintf(line, sizeof(line), "Akku: --");
    }
    _u8g2->drawStr(0, 42, line);

    snprintf(line, sizeof(line), "RSSI %.0f  SNR %.1f",
             data.lastRepeaterRssi,
             data.lastRepeaterSnr);
    _u8g2->drawStr(0, 58, line);
}

void DisplayManager::drawPageRadio(const DisplaySnapshot& data) {
    drawHeader("LORA", 3, data.nowEpoch);
    _u8g2->setFont(u8g2_font_6x10_tf);

    char line[32];
    snprintf(line, sizeof(line), "%.3f MHz  BW%.1f", LORA_FREQ_MHZ, LORA_BW_KHZ);
    _u8g2->drawStr(0, 25, line);

    snprintf(line, sizeof(line), "SF%u  CR4/%u  %ddBm", LORA_SF, LORA_CR, LORA_TX_POWER_DBM);
    _u8g2->drawStr(0, 37, line);

    if (data.hasNoiseFloor) {
        snprintf(line, sizeof(line), "NF: %.1f dBm", data.noiseFloorDbm);
        _u8g2->drawStr(0, 49, line);
        // Kompakter Noise-Floor-Balken (-130 dBm = ruhig .. -80 dBm = viel Rauschen)
        const int barX = 82, barY = 41, barW = 44, barH = 8;
        _u8g2->drawFrame(barX, barY, barW, barH);
        const float norm = min(1.0f, max(0.0f, (data.noiseFloorDbm + 130.0f) / 50.0f));
        const int fillW = static_cast<int>(lroundf(norm * static_cast<float>(barW - 2)));
        if (fillW > 0) {
            _u8g2->drawBox(barX + 1, barY + 1, fillW, barH - 2);
        }
    } else {
        _u8g2->drawStr(0, 49, "NF: --");
    }

    snprintf(line, sizeof(line), "RX Pakete: %lu", static_cast<unsigned long>(data.rxPackets));
    _u8g2->drawStr(0, 62, line);
}

void DisplayManager::drawProgressBar(int x, int y, int w, int h, uint8_t pct) const {
    if (pct > 100) pct = 100;
    _u8g2->drawFrame(x, y, w, h);
    const int fillW = static_cast<int>((static_cast<uint32_t>(pct) * static_cast<uint32_t>(w - 2)) / 100UL);
    if (fillW > 0) {
        _u8g2->drawBox(x + 1, y + 1, fillW, h - 2);
    }
}

void DisplayManager::drawPageHardware(const DisplaySnapshot& data) {
    drawHeader("HARDWARE", 4, data.nowEpoch);
    _u8g2->setFont(u8g2_font_6x10_tf);

    char line[24];

    // Zeile 1: CPU % + Balken
    snprintf(line, sizeof(line), "CPU %3u%%", static_cast<unsigned>(data.cpuUsagePct));
    _u8g2->drawStr(0, 25, line);
    drawProgressBar(54, 17, 72, 8, data.cpuUsagePct);

    // Zeile 2: RAM % + Balken
    uint8_t ramPct = 0;
    if (data.totalHeapKb > 0 && data.freeHeapKb <= data.totalHeapKb) {
        ramPct = static_cast<uint8_t>(((data.totalHeapKb - data.freeHeapKb) * 100UL) / data.totalHeapKb);
    }
    snprintf(line, sizeof(line), "RAM %3u%%", static_cast<unsigned>(ramPct));
    _u8g2->drawStr(0, 37, line);
    drawProgressBar(54, 29, 72, 8, ramPct);

    // Zeile 3: Akku % + Balken (oder USB Power)
    if (data.observerBattMv > 0 && data.observerBattPct >= 0) {
        snprintf(line, sizeof(line), "BAT %3d%%", static_cast<int>(data.observerBattPct));
        _u8g2->drawStr(0, 49, line);
        drawProgressBar(54, 41, 72, 8, static_cast<uint8_t>(data.observerBattPct));
    } else {
        _u8g2->drawStr(0, 49, "BAT  USB Power");
    }

    // Zeile 4: SoC-Temperatur + freier Heap
    snprintf(line, sizeof(line), "Temp:%.0fC  Free:%luKB",
             data.chipTempC,
             static_cast<unsigned long>(data.freeHeapKb));
    _u8g2->drawStr(0, 62, line);
}

void DisplayManager::drawPageObserver(const DisplaySnapshot& data) {
    drawHeader("OBSERVER", 5, data.nowEpoch);
    _u8g2->setFont(u8g2_font_6x10_tf);

    String titleLine = data.nodeName.isEmpty() ? String(BOARD_SLUG) : data.nodeName;
    if (!data.iata.isEmpty()) {
        titleLine += " [" + data.iata + "]";
    }
    _u8g2->drawStr(0, 25, truncateStr(titleLine, 21).c_str());

    if (data.publicKey.length() >= 16) {
        String keyShort = "ID: " + data.publicKey.substring(0, 8) + ".." + data.publicKey.substring(data.publicKey.length() - 6);
        _u8g2->drawStr(0, 37, keyShort.c_str());
    } else {
        _u8g2->drawStr(0, 37, "ID: --");
    }

    char line[32];
    if (data.wifiConnected) {
        snprintf(line, sizeof(line), "WiFi: %d dBm", data.wifiRssi);
    } else {
        snprintf(line, sizeof(line), "WiFi: AP Mode");
    }
    _u8g2->drawStr(0, 49, line);

    _u8g2->drawStr(0, 62, truncateStr(String("FW: ") + FIRMWARE_VERSION, 21).c_str());
}

String DisplayManager::formatUptimeShort(uint32_t sec) {
    uint32_t d = sec / 86400UL;
    uint32_t h = (sec % 86400UL) / 3600UL;
    uint32_t m = (sec % 3600UL) / 60UL;
    char buf[20];
    if (d > 0) {
        snprintf(buf, sizeof(buf), "%lud %luh", static_cast<unsigned long>(d), static_cast<unsigned long>(h));
    } else if (h > 0) {
        snprintf(buf, sizeof(buf), "%luh %lum", static_cast<unsigned long>(h), static_cast<unsigned long>(m));
    } else {
        snprintf(buf, sizeof(buf), "%lum %lus", static_cast<unsigned long>(m), static_cast<unsigned long>(sec % 60UL));
    }
    return String(buf);
}

String DisplayManager::formatTimeShort(time_t epoch) {
    if (epoch < 1700000000L) {
        return "--:--:--";
    }
    struct tm tmUtc;
    gmtime_r(&epoch, &tmUtc);
    char buf[16];
    strftime(buf, sizeof(buf), "%H:%M:%S UTC", &tmUtc);
    return String(buf);
}

String DisplayManager::truncateStr(const String& s, size_t maxLen) {
    if (s.length() <= maxLen) {
        return s;
    }
    return s.substring(0, maxLen - 1) + ".";
}

const char* DisplayManager::brightnessLabel(uint8_t b) {
    if (b <= 10) return "Min";
    if (b < 100) return "Low";
    if (b < 210) return "Med";
    return "High";
}

#endif
