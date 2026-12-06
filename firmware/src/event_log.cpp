#include "event_log.h"

#include <ArduinoJson.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

EventLog& EventLog::instance() {
    static EventLog inst;
    return inst;
}

void EventLog::log(const char* category,
                   const char* level,
                   const String& message,
                   bool hasRadio,
                   float rssi,
                   float snr) {
    Entry e;
    e.epoch = time(nullptr);
    e.uptimeS = static_cast<uint32_t>(millis() / 1000UL);
    strlcpy(e.category, category ? category : "SYS", sizeof(e.category));
    strlcpy(e.level, level ? level : "info", sizeof(e.level));
    strlcpy(e.message, message.c_str(), sizeof(e.message));
    e.hasRadio = hasRadio;
    e.rssi = rssi;
    e.snr = snr;

    portENTER_CRITICAL(&_mux);
    e.id = _nextId++;
    _entries[_head] = e;
    _head = (_head + 1) % CAPACITY;
    if (_count < CAPACITY) {
        _count++;
    }
    portEXIT_CRITICAL(&_mux);
}

void EventLog::logf(const char* category,
                    const char* level,
                    const char* fmt,
                    ...) {
    char buf[112];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    log(category, level, String(buf));
}

String EventLog::toJson() const {
    Entry snapshot[CAPACITY];
    size_t count = 0;

    portENTER_CRITICAL(&_mux);
    count = _count;
    size_t start = (_head + CAPACITY - _count) % CAPACITY;
    for (size_t i = 0; i < count; ++i) {
        snapshot[i] = _entries[(start + i) % CAPACITY];
    }
    portEXIT_CRITICAL(&_mux);

    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();

    // Neueste Eintraege zuerst ausliefern
    for (size_t i = count; i > 0; --i) {
        const Entry& e = snapshot[i - 1];
        JsonObject obj = arr.add<JsonObject>();
        obj["id"] = e.id;
        obj["uptime_s"] = e.uptimeS;
        if (e.epoch > 1700000000L) {
            struct tm tmUtc;
            gmtime_r(&e.epoch, &tmUtc);
            char tsBuf[24];
            strftime(tsBuf, sizeof(tsBuf), "%Y-%m-%dT%H:%M:%SZ", &tmUtc);
            obj["ts"] = tsBuf;
        } else {
            obj["ts"] = "";
        }
        obj["cat"] = e.category;
        obj["level"] = e.level;
        obj["msg"] = e.message;
        if (e.hasRadio) {
            obj["rssi"] = e.rssi;
            obj["snr"] = e.snr;
        }
    }

    String output;
    serializeJson(doc, output);
    return output;
}
