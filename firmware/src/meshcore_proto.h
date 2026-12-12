#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace MeshCoreProto {

constexpr uint8_t ROUTE_TYPE_TRANSPORT_FLOOD = 0x00;
constexpr uint8_t ROUTE_TYPE_FLOOD = 0x01;
constexpr uint8_t ROUTE_TYPE_DIRECT = 0x02;
constexpr uint8_t ROUTE_TYPE_TRANSPORT_DIRECT = 0x03;

constexpr uint8_t PAYLOAD_TYPE_REQ = 0x00;
constexpr uint8_t PAYLOAD_TYPE_RESPONSE = 0x01;
constexpr uint8_t PAYLOAD_TYPE_ANON_REQ = 0x07;
constexpr uint8_t PAYLOAD_TYPE_PATH = 0x08;
constexpr uint8_t PAYLOAD_TYPE_TRACE = 0x09;
constexpr uint8_t PAYLOAD_VER_1 = 0x00;

constexpr uint8_t RESP_SERVER_LOGIN_OK = 0x00;

constexpr uint8_t REQ_TYPE_GET_STATUS = 0x01;
constexpr uint8_t REQ_TYPE_GET_TELEMETRY_DATA = 0x03;
constexpr uint8_t REQ_TYPE_GET_OWNER_INFO = 0x07;

constexpr size_t PUB_KEY_SIZE = 32;
constexpr size_t SHARED_SECRET_SIZE = 32;
constexpr size_t CIPHER_KEY_SIZE = 16;
constexpr size_t CIPHER_MAC_SIZE = 2;
constexpr size_t MAX_PACKET_SIZE = 255;

struct RepeaterStatusData {
    bool valid = false;
    uint16_t battMv = 0;
    uint16_t txQueueLen = 0;
    int16_t noiseFloor = 0;
    int16_t lastRssi = 0;
    uint32_t packetsRecv = 0;
    uint32_t packetsSent = 0;
    uint32_t airTimeS = 0;
    uint32_t uptimeS = 0;
    uint32_t sentFlood = 0;
    uint32_t sentDirect = 0;
    uint32_t recvFlood = 0;
    uint32_t recvDirect = 0;
    uint16_t errEvents = 0;
    float lastSnr = 0.0f;
    uint16_t directDups = 0;
    uint16_t floodDups = 0;
    bool hasRxAirTime = false;
    uint32_t rxAirTimeS = 0;
    int8_t battPct = -1;
    float txDutyCyclePct = 0.0f;
    float rxDutyCyclePct = 0.0f;
};

bool hexToBytes(const String& hex, uint8_t* out, size_t expectedBytes);
String bytesToHex(const uint8_t* data, size_t len);

// Konvertiert einen 32-Byte Ed25519-Public-Key in den entsprechenden X25519-Montgomery-Key
void ed25519PubKeyToX25519(uint8_t x25519Pub[32], const uint8_t edPub[32]);

// Berechnet das 32-Byte X25519 Shared Secret aus eigenem Ed25519-Private-Seed und Ziel-Ed25519-PubKey
bool calcSharedSecret(uint8_t sharedSecret[32],
                      const uint8_t ownEdPrivSeed[32],
                      const uint8_t remoteEdPub[32]);

// MeshCore AES-128-ECB + 2-Byte HMAC-SHA256 (encrypt-then-MAC)
size_t encryptThenMAC(const uint8_t sharedSecret[32],
                      uint8_t* dest,
                      size_t destMaxLen,
                      const uint8_t* src,
                      size_t srcLen);

// MeshCore MAC-then-decrypt (prueft 2-Byte HMAC-SHA256 konstantzeitsicher, entschluesselt AES-128-ECB)
size_t macThenDecrypt(const uint8_t sharedSecret[32],
                      uint8_t* dest,
                      size_t destMaxLen,
                      const uint8_t* src,
                      size_t srcLen);

// Baut ein ROUTE_TYPE_DIRECT + PAYLOAD_TYPE_REQ Paket mit 2-Byte-Hop-Encoding
size_t buildDirectRequestPacket(uint8_t* outPacket,
                                size_t maxPacketLen,
                                const uint8_t ownPub[32],
                                const uint8_t remotePub[32],
                                const uint8_t sharedSecret[32],
                                const uint8_t* rawPathBytes,
                                size_t rawPathLen,
                                uint32_t tag,
                                uint8_t reqType,
                                const uint8_t* extraData = nullptr,
                                size_t extraLen = 0);

// Baut ein ROUTE_TYPE_DIRECT + PAYLOAD_TYPE_ANON_REQ (0x07) Login-Paket mit 2-Byte-Hop-Encoding
size_t buildDirectLoginPacket(uint8_t* outPacket,
                              size_t maxPacketLen,
                              const uint8_t ownPub[32],
                              const uint8_t remotePub[32],
                              const uint8_t sharedSecret[32],
                              const uint8_t* rawPathBytes,
                              size_t rawPathLen,
                              uint32_t timestamp,
                              const String& password);

// Baut ein ROUTE_TYPE_DIRECT + PAYLOAD_TYPE_PATH (0x08) Paket, um dem Repeater den gespiegelten Rueckweg mitzuteilen
size_t buildDirectPathPacket(uint8_t* outPacket,
                             size_t maxPacketLen,
                             const uint8_t ownPub[32],
                             const uint8_t remotePub[32],
                             const uint8_t sharedSecret[32],
                             const uint8_t* rawOutboundPathBytes,
                             size_t rawOutboundPathLen,
                             const uint8_t* rawReturnPathBytes,
                             size_t rawReturnPathLen,
                             const uint8_t randomBlob[4]);

struct ResponseHeaderInfo {
    bool isResponse = false;
    bool validFrame = false;
    uint8_t routeType = 0;
    size_t hashSize = 1;
    size_t hopCount = 0;
    size_t pathOffset = 0;
    size_t pathByteLen = 0;
    uint8_t destHash = 0;
    uint8_t srcHash = 0;
    size_t encOffset = 0;
    size_t encLen = 0;
};

const char* routeTypeName(uint8_t routeType);

// Analysiert Header, Multi-Byte-Pfad und Ziel-/Quell-Hash eines eingehenden PAYLOAD_TYPE_RESPONSE Pakets
ResponseHeaderInfo inspectResponseHeader(const uint8_t* packet, size_t packetLen);

// Prueft und entschluesselt eine PAYLOAD_TYPE_RESPONSE auf ein ANON_REQ Login-Paket.
// Gibt true zurueck, wenn der Repeater mit RESP_SERVER_LOGIN_OK antwortet.
bool parseLoginResponsePacket(const uint8_t* packet,
                              size_t packetLen,
                              const uint8_t ownPub[32],
                              const uint8_t remotePub[32],
                              const uint8_t sharedSecret[32],
                              bool& outIsAdmin,
                              uint8_t* outRespCode = nullptr,
                              bool* outMacOk = nullptr);

// Prueft und entschluesselt ein eingehendes PAYLOAD_TYPE_RESPONSE Paket fuer einen erwarteten Request-Tag.
// Gibt die Laenge des entschluesselten Response-Bodys (nach dem 4-Byte Tag) zurueck, oder 0 bei Mismatch.
size_t parseResponsePacket(const uint8_t* packet,
                           size_t packetLen,
                           const uint8_t ownPub[32],
                           const uint8_t remotePub[32],
                           const uint8_t sharedSecret[32],
                           uint32_t expectedTag,
                           uint8_t* outBody,
                           size_t maxBodyLen,
                           bool* outMacOk = nullptr);

// Stueckweise lineare 1S Li-Ion/LiPo Kennlinie (mV -> 0..100%, oder -1 bei 0 mV)
int8_t mvToLiIonPercent(uint16_t mv);

// Berechnet abgeleitete Felder (battPct, txDutyCyclePct, rxDutyCyclePct)
void computeDerivedStats(RepeaterStatusData& st);

// Dekodiert die binäre RepeaterStats-Struktur aus REQ_TYPE_GET_STATUS
bool parseRepeaterStats(const uint8_t* body, size_t len, RepeaterStatusData& out);

// Dekodiert CayenneLPP-Nutzdaten in ein JsonObject (inkl. raw_hex)
void decodeCayenneLpp(const uint8_t* data, size_t len, JsonObject target);

// Extrahiert einen druckbaren Owner-Info-Textstring aus der Antwort
String parseOwnerInfo(const uint8_t* body, size_t len);

struct TraceResultData {
    bool valid = false;
    uint32_t tag = 0;
    uint32_t authCode = 0;
    uint8_t flags = 0;
    uint8_t hashSize = 2;
    std::vector<String> hops;
    std::vector<float> hopSnrs;
    float returnSnr = 0.0f;
    float returnRssi = 0.0f;
};

// Baut ein ROUTE_TYPE_DIRECT + PAYLOAD_TYPE_TRACE (0x09) Paket (Standard: pathSz=1 -> 2-Byte-Hops)
size_t buildTracePacket(uint8_t* outPacket,
                        size_t maxPacketLen,
                        uint32_t tag,
                        uint32_t authCode,
                        const uint8_t* rawHopHashes,
                        size_t rawHopBytes,
                        uint8_t pathSz = 1);

// Prueft ein eingehendes PAYLOAD_TYPE_TRACE (0x09) Paket auf unseren erwarteten Tag und abgeschlossenen Pfad
bool parseTracePacket(const uint8_t* packet,
                      size_t packetLen,
                      uint32_t expectedTag,
                      float rxRssi,
                      float rxSnr,
                      TraceResultData& out);

}  // namespace MeshCoreProto
