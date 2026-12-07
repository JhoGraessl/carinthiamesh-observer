#pragma once

// Zentrale Hardware- und Pin-Abstraktion fuer unterstuetzte Boards.
// Steuerung ueber Build-Flags in platformio.ini:
//   -DBOARD_XIAO_ESP32S3
//   -DBOARD_HELTEC_V3

#ifndef FIRMWARE_BASE_VERSION
#define FIRMWARE_BASE_VERSION "v0.1.0"
#endif

#if !defined(BOARD_XIAO_ESP32S3) && !defined(BOARD_HELTEC_V3)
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

#else
    #error "Unbekanntes Board! Bitte BOARD_XIAO_ESP32S3 oder BOARD_HELTEC_V3 in platformio.ini setzen."
#endif

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION FIRMWARE_BASE_VERSION "-" BOARD_SLUG
#endif
