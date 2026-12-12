#pragma once

// Zentrale Hardware- und Pin-Abstraktion fuer unterstuetzte Boards.
// Steuerung ueber Build-Flags in platformio.ini:
//   -DBOARD_XIAO_ESP32S3
//   -DBOARD_HELTEC_V3
//   -DBOARD_HELTEC_WSL3
//   -DBOARD_HELTEC_V4
//   -DBOARD_LILYGO_T3S3

#ifndef FW_VERSION
#define FW_VERSION "v1.3.0"
#endif

#if !defined(BOARD_XIAO_ESP32S3) && !defined(BOARD_HELTEC_V3) && !defined(BOARD_HELTEC_WSL3) && \
    !defined(BOARD_HELTEC_V4) && !defined(BOARD_LILYGO_T3S3)
#define BOARD_XIAO_ESP32S3
#endif

#if defined(BOARD_XIAO_ESP32S3)
    #define BOARD_SLUG          "xiao-s3"
    #define BOARD_NAME          "Seeed XIAO ESP32-S3"
    #define HARDWARE_MODEL      "XIAO-ESP32S3-SX1262"

    // Seeed Wio-SX1262 B2B Pinout
    #define LORA_SCK            7
    #define LORA_MISO           8
    #define LORA_MOSI           9
    #define LORA_CS             41
    #define LORA_RST            42
    #define LORA_BUSY           40
    #define LORA_DIO1           39
    #define LORA_HAS_RF_SW_PIN  1
    #define LORA_RF_SW          38
    #define LORA_TCXO_VOLTAGE   1.8f

    #define HAS_DISPLAY         0
    #define HAS_USER_BTN        0
    #define LED_PIN             21
    #define LED_ACTIVE_LOW      1
    #define HAS_BATT_ADC        0

#elif defined(BOARD_HELTEC_V3)
    #define BOARD_SLUG          "heltec-v3"
    #define BOARD_NAME          "Heltec WiFi LoRa 32 V3"
    #define HARDWARE_MODEL      "HELTEC-V3-SX1262"

    // Heltec WiFi LoRa 32 V3 (ESP32-S3 + SX1262)
    #define LORA_SCK            9
    #define LORA_MISO           11
    #define LORA_MOSI           10
    #define LORA_CS             8
    #define LORA_RST            12
    #define LORA_BUSY           13
    #define LORA_DIO1           14
    #define LORA_HAS_RF_SW_PIN  0
    #define LORA_TCXO_VOLTAGE   1.8f

    // SSD1306 128x64 I2C OLED (Vext Active LOW)
    #define HAS_DISPLAY         1
    #define OLED_SDA            17
    #define OLED_SCL            18
    #define OLED_RST            21
    #define OLED_ADDR           0x3C
    #define VEXT_PIN            36

    // PRG User-Button (Active LOW, INPUT_PULLUP)
    #define HAS_USER_BTN        1
    #define BTN_PIN             0
    #define LED_PIN             35
    #define LED_ACTIVE_LOW      0

    // Akku-Spannungsteiler (Heltec V3: GPIO1 ADC, GPIO37 Ctrl)
    #define HAS_BATT_ADC        1
    #define BATT_ADC_PIN        1
    #define BATT_ADC_CTRL       37
    #define BATT_DIVIDER        4.9f

#elif defined(BOARD_HELTEC_WSL3)
    #define BOARD_SLUG          "heltec-wsl3"
    #define BOARD_NAME          "Heltec Wireless Stick Lite V3"
    #define HARDWARE_MODEL      "HELTEC-WSL3-SX1262"

    // Heltec Wireless Stick Lite V3 (ESP32-S3 + SX1262, Headless)
    #define LORA_SCK            9
    #define LORA_MISO           11
    #define LORA_MOSI           10
    #define LORA_CS             8
    #define LORA_RST            12
    #define LORA_BUSY           13
    #define LORA_DIO1           14
    #define LORA_HAS_RF_SW_PIN  0
    #define LORA_TCXO_VOLTAGE   1.8f

    #define HAS_DISPLAY         0
    #define HAS_USER_BTN        1
    #define BTN_PIN             0
    #define LED_PIN             35
    #define LED_ACTIVE_LOW      0

    #define HAS_BATT_ADC        1
    #define BATT_ADC_PIN        1
    #define BATT_ADC_CTRL       37
    #define BATT_DIVIDER        4.9f

#elif defined(BOARD_HELTEC_V4)
    #define BOARD_SLUG          "heltec-v4"
    #define BOARD_NAME          "Heltec WiFi LoRa 32 V4"
    #define HARDWARE_MODEL      "HELTEC-V4-SX1262"

    // Heltec WiFi LoRa 32 V4 (ESP32-S3 + SX1262 + PA/FEM)
    #define LORA_SCK            9
    #define LORA_MISO           11
    #define LORA_MOSI           10
    #define LORA_CS             8
    #define LORA_RST            12
    #define LORA_BUSY           13
    #define LORA_DIO1           14
    #define LORA_HAS_RF_SW_PIN  0
    #define LORA_TCXO_VOLTAGE          1.8f
    #define HAS_LORA_FEM               1
    #define LORA_PA_POWER_PIN          7
    #define LORA_PA_EN_PIN             2
    #define LORA_GC1109_PA_EN_PIN      2
    #define LORA_GC1109_PA_TX_EN_PIN   46
    #define LORA_KCT8103L_PA_CSD_PIN   2
    #define LORA_KCT8103L_PA_CTX_PIN   5
    // SX1262-Eingangsleistung fuer PA: 10 dBm -> ca. 22 dBm Ausgangsleistung (wie MeshCore)
    #define LORA_DEFAULT_TX_POWER_DBM  10

    // SSD1306 128x64 I2C OLED (Vext Active LOW)
    #define HAS_DISPLAY         1
    #define OLED_SDA            17
    #define OLED_SCL            18
    #define OLED_RST            21
    #define OLED_ADDR           0x3C
    #define VEXT_PIN            36

    #define HAS_USER_BTN        1
    #define BTN_PIN             0
    #define LED_PIN             35
    #define LED_ACTIVE_LOW      0

    #define HAS_BATT_ADC        1
    #define BATT_ADC_PIN        1
    #define BATT_ADC_CTRL       37
    #define BATT_DIVIDER        4.9f

#elif defined(BOARD_LILYGO_T3S3)
    #define BOARD_SLUG          "lilygo-t3s3"
    #define BOARD_NAME          "LilyGO T3-S3 (SX1262)"
    #define HARDWARE_MODEL      "LILYGO-T3S3-SX1262"

    // LilyGO T3-S3 V1.2/V1.3 (ESP32-S3 + SX1262)
    #define LORA_SCK            5
    #define LORA_MISO           3
    #define LORA_MOSI           6
    #define LORA_CS             7
    #define LORA_RST            8
    #define LORA_BUSY           34
    #define LORA_DIO1           33
    #define LORA_HAS_RF_SW_PIN  0
    #define LORA_TCXO_VOLTAGE   1.8f

    // 0.96" SSD1306 I2C OLED (kein separater Vext/RST-Pin)
    #define HAS_DISPLAY         1
    #define OLED_SDA            18
    #define OLED_SCL            17
    #define OLED_RST            -1
    #define OLED_ADDR           0x3C
    #define VEXT_PIN            -1

    #define HAS_USER_BTN        1
    #define BTN_PIN             0
    #define LED_PIN             37
    #define LED_ACTIVE_LOW      0

    // Akku-Spannungsteiler (GPIO1, 100k/100k -> Faktor 2.0, ohne Ctrl-Pin)
    #define HAS_BATT_ADC        1
    #define BATT_ADC_PIN        1
    #define BATT_ADC_CTRL       -1
    #define BATT_DIVIDER        2.0f

#else
    #error "Unbekanntes Board! Bitte ein gueltiges BOARD_* Flag in platformio.ini setzen."
#endif

#ifndef HAS_LORA_FEM
#define HAS_LORA_FEM 0
#endif

#ifndef LORA_DEFAULT_TX_POWER_DBM
#define LORA_DEFAULT_TX_POWER_DBM 22
#endif

#ifndef LORA_MIN_TX_POWER_DBM
#define LORA_MIN_TX_POWER_DBM 2
#endif

#ifndef LORA_MAX_TX_POWER_DBM
#define LORA_MAX_TX_POWER_DBM 22
#endif

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION FW_VERSION "-" BOARD_SLUG
#endif
