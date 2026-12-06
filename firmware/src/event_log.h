#pragma once

#include <Arduino.h>
#include <cstddef>
#include <cstdint>
#include <time.h>

class EventLog {
public:
    static constexpr size_t CAPACITY = 50;

    struct Entry {
        uint32_t id = 0;
        time_t epoch = 0;
        uint32_t uptimeS = 0;
        char category[8] = {};  // RX, HEALTH, MQTT, SYS
        char level[8] = {};     // info, ok, warn, error
        char message[112] = {};
        bool hasRadio = false;
        float rssi = 0.0f;
        float snr = 0.0f;
    };

    static EventLog& instance();

    void log(const char* category,
             const char* level,
             const String& message,
             bool hasRadio = false,
             float rssi = 0.0f,
             float snr = 0.0f);

    void logf(const char* category,
              const char* level,
              const char* fmt,
              ...);

    String toJson() const;

private:
    EventLog() = default;

    Entry _entries[CAPACITY];
    size_t _head = 0;
    size_t _count = 0;
    uint32_t _nextId = 1;
    mutable portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;
};
