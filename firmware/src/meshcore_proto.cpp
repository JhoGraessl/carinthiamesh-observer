#include "meshcore_proto.h"

#include <AES.h>
#include <Curve25519.h>
#include <SHA256.h>
#include <SHA512.h>
#include <cmath>
#include <cstring>

namespace MeshCoreProto {

namespace {

// --- GF(2^255 - 19) Arithmetik (TweetNaCl 16-Limb Darstellung) fuer Ed25519 -> X25519 ---
using gf = int64_t[16];

void set25519(gf r, const gf a) {
    for (int i = 0; i < 16; ++i) r[i] = a[i];
}

void car25519(gf o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

void sel25519(gf p, gf q, int b) {
    int64_t c = ~(b - 1);
    for (int i = 0; i < 16; ++i) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

void unpack25519(gf o, const uint8_t n[32]) {
    for (int i = 0; i < 16; ++i) {
        o[i] = static_cast<int64_t>(n[2 * i]) + (static_cast<int64_t>(n[2 * i + 1]) << 8);
    }
    o[15] &= 0x7FFF;  // Sign-Bit des Ed25519-Y-Wertes ausmaskieren
}

void pack25519(uint8_t o[32], const gf n) {
    gf t, m;
    for (int i = 0; i < 16; ++i) t[i] = n[i];
    car25519(t);
    car25519(t);
    car25519(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xFFED;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xFFFF - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xFFFF;
        }
        m[15] = t[15] - 0x7FFF - ((m[14] >> 16) & 1);
        int b = static_cast<int>((m[15] >> 16) & 1);
        m[14] &= 0xFFFF;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = static_cast<uint8_t>(t[i] & 0xFF);
        o[2 * i + 1] = static_cast<uint8_t>((t[i] >> 8) & 0xFF);
    }
}

void addGf(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

void subGf(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

void mulGf(gf o, const gf a, const gf b) {
    int64_t t[31] = {};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    car25519(o);
    car25519(o);
}

void sqGf(gf o, const gf a) {
    mulGf(o, a, a);
}

void inv25519(gf o, const gf i) {
    gf c;
    set25519(c, i);
    for (int a = 253; a >= 0; --a) {
        sqGf(c, c);
        if (a != 2 && a != 4) {
            mulGf(c, c, i);
        }
    }
    set25519(o, c);
}

uint16_t readU16LE(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

int16_t readI16LE(const uint8_t* p) {
    return static_cast<int16_t>(readU16LE(p));
}

uint32_t readU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void writeU32LE(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

int16_t readI16BE(const uint8_t* p) {
    return static_cast<int16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint16_t readU16BE(const uint8_t* p) {
    return (static_cast<uint16_t>(p[0]) << 8) | p[1];
}

int32_t readI24BE(const uint8_t* p) {
    int32_t v = (static_cast<int32_t>(p[0]) << 16) |
                (static_cast<int32_t>(p[1]) << 8) |
                static_cast<int32_t>(p[2]);
    if (v & 0x800000) {
        v |= 0xFF000000;
    }
    return v;
}

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

}  // namespace

bool hexToBytes(const String& hex, uint8_t* out, size_t expectedBytes) {
    if (!out || hex.length() != expectedBytes * 2) {
        return false;
    }
    for (size_t i = 0; i < expectedBytes; ++i) {
        int hi = hexNibble(hex.charAt(2 * i));
        int lo = hexNibble(hex.charAt(2 * i + 1));
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

String bytesToHex(const uint8_t* data, size_t len) {
    static constexpr char HEX_CHARS[] = "0123456789ABCDEF";
    String out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out += HEX_CHARS[(data[i] >> 4) & 0x0F];
        out += HEX_CHARS[data[i] & 0x0F];
    }
    return out;
}

void ed25519PubKeyToX25519(uint8_t x25519Pub[32], const uint8_t edPub[32]) {
    // Birational map: u = (1 + y) * inv(1 - y) mod (2^255 - 19)
    gf y, one = {1}, num, den, invDen, u;
    unpack25519(y, edPub);
    addGf(num, one, y);
    subGf(den, one, y);
    inv25519(invDen, den);
    mulGf(u, num, invDen);
    pack25519(x25519Pub, u);
}

bool calcSharedSecret(uint8_t sharedSecret[32],
                      const uint8_t ownEdPrivSeed[32],
                      const uint8_t remoteEdPub[32]) {
    uint8_t hash[64];
    SHA512 sha;
    sha.reset();
    sha.update(ownEdPrivSeed, 32);
    sha.finalize(hash, sizeof(hash));

    uint8_t scalar[32];
    memcpy(scalar, hash, 32);
    scalar[0] &= 248;
    scalar[31] &= 127;
    scalar[31] |= 64;

    uint8_t remoteX25519[32];
    ed25519PubKeyToX25519(remoteX25519, remoteEdPub);

    bool ok = Curve25519::eval(sharedSecret, scalar, remoteX25519);

    memset(hash, 0, sizeof(hash));
    memset(scalar, 0, sizeof(scalar));
    return ok;
}

size_t encryptThenMAC(const uint8_t sharedSecret[32],
                      uint8_t* dest,
                      size_t destMaxLen,
                      const uint8_t* src,
                      size_t srcLen) {
    if (!dest || !src || srcLen == 0) {
        return 0;
    }

    const size_t paddedLen = ((srcLen + 15) / 16) * 16;
    if (CIPHER_MAC_SIZE + paddedLen > destMaxLen) {
        return 0;
    }

    uint8_t* cipherOut = dest + CIPHER_MAC_SIZE;
    AES128 aes;
    aes.setKey(sharedSecret, CIPHER_KEY_SIZE);

    uint8_t block[16];
    for (size_t offset = 0; offset < paddedLen; offset += 16) {
        memset(block, 0, sizeof(block));
        size_t chunk = (offset < srcLen) ? min<size_t>(16, srcLen - offset) : 0;
        if (chunk > 0) {
            memcpy(block, src + offset, chunk);
        }
        aes.encryptBlock(cipherOut + offset, block);
    }

    uint8_t hmac[32];
    SHA256 sha;
    sha.resetHMAC(sharedSecret, SHARED_SECRET_SIZE);
    sha.update(cipherOut, paddedLen);
    sha.finalizeHMAC(sharedSecret, SHARED_SECRET_SIZE, hmac, sizeof(hmac));

    memcpy(dest, hmac, CIPHER_MAC_SIZE);
    return CIPHER_MAC_SIZE + paddedLen;
}

size_t macThenDecrypt(const uint8_t sharedSecret[32],
                      uint8_t* dest,
                      size_t destMaxLen,
                      const uint8_t* src,
                      size_t srcLen) {
    if (!dest || !src || srcLen < CIPHER_MAC_SIZE + 16) {
        return 0;
    }

    const size_t cipherLen = srcLen - CIPHER_MAC_SIZE;
    if ((cipherLen % 16) != 0 || cipherLen > destMaxLen) {
        return 0;
    }

    const uint8_t* cipherIn = src + CIPHER_MAC_SIZE;
    uint8_t expectedHmac[32];
    SHA256 sha;
    sha.resetHMAC(sharedSecret, SHARED_SECRET_SIZE);
    sha.update(cipherIn, cipherLen);
    sha.finalizeHMAC(sharedSecret, SHARED_SECRET_SIZE, expectedHmac, sizeof(expectedHmac));

    // Konstantzeit-Vergleich des 2-Byte MAC
    uint8_t diff = 0;
    for (size_t i = 0; i < CIPHER_MAC_SIZE; ++i) {
        diff |= (src[i] ^ expectedHmac[i]);
    }
    if (diff != 0) {
        return 0;
    }

    AES128 aes;
    aes.setKey(sharedSecret, CIPHER_KEY_SIZE);
    for (size_t offset = 0; offset < cipherLen; offset += 16) {
        aes.decryptBlock(dest + offset, cipherIn + offset);
    }

    return cipherLen;
}

size_t buildDirectRequestPacket(uint8_t* outPacket,
                                size_t maxPacketLen,
                                const uint8_t ownPub[32],
                                const uint8_t remotePub[32],
                                const uint8_t sharedSecret[32],
                                const uint8_t* rawPathBytes,
                                size_t rawPathLen,
                                uint32_t tag,
                                uint8_t reqType,
                                const uint8_t* extraData,
                                size_t extraLen) {
    if (!outPacket || (rawPathLen % 2) != 0) {
        return 0;
    }

    const size_t hopCount = rawPathLen / 2;
    if (hopCount > 63) {
        return 0;
    }

    // Klartext: [4B LE tag/timestamp][1B req_type][optional extraData]
    uint8_t plain[64];
    const size_t plainLen = 5 + extraLen;
    if (plainLen > sizeof(plain)) {
        return 0;
    }

    writeU32LE(plain, tag);
    plain[4] = reqType;
    if (extraData && extraLen > 0) {
        memcpy(plain + 5, extraData, extraLen);
    }

    size_t idx = 0;
    if (idx + 2 + rawPathLen + 2 >= maxPacketLen) {
        return 0;
    }

    // 1. Header: Version 1 (0), PAYLOAD_TYPE_REQ (0x00), ROUTE_TYPE_DIRECT (0x02)
    outPacket[idx++] = static_cast<uint8_t>((PAYLOAD_VER_1 << 6) | (PAYLOAD_TYPE_REQ << 2) | ROUTE_TYPE_DIRECT);

    // 2. path_len Byte: Bits 6..7 = (hash_size - 1) = 1 fuer 2-Byte Hops; Bits 0..5 = hopCount
    if (hopCount > 0) {
        outPacket[idx++] = static_cast<uint8_t>((1U << 6) | (hopCount & 0x3F));
        memcpy(outPacket + idx, rawPathBytes, rawPathLen);
        idx += rawPathLen;
    } else {
        outPacket[idx++] = 0x00;
    }

    // 3. Payload-Wrapper: [dest_hash (1B)][src_hash (1B)][MAC (2B) + AES-128 Ciphertext]
    outPacket[idx++] = remotePub[0];
    outPacket[idx++] = ownPub[0];

    size_t encLen = encryptThenMAC(sharedSecret, outPacket + idx, maxPacketLen - idx, plain, plainLen);
    if (encLen == 0) {
        return 0;
    }

    return idx + encLen;
}

size_t buildDirectLoginPacket(uint8_t* outPacket,
                              size_t maxPacketLen,
                              const uint8_t ownPub[32],
                              const uint8_t remotePub[32],
                              const uint8_t sharedSecret[32],
                              const uint8_t* rawPathBytes,
                              size_t rawPathLen,
                              uint32_t timestamp,
                              const String& password) {
    if (!outPacket || (rawPathLen % 2) != 0) {
        return 0;
    }

    const size_t hopCount = rawPathLen / 2;
    if (hopCount > 63) {
        return 0;
    }

    // Klartext fuer ANON_REQ Login: [4B LE Unix-Timestamp][Passwort-String (nullterminiert, leer fuer Gastmodus)]
    uint8_t plain[64];
    const size_t passLen = min<size_t>(password.length(), sizeof(plain) - 5);
    writeU32LE(plain, timestamp);
    if (passLen > 0) {
        memcpy(plain + 4, password.c_str(), passLen);
    }
    plain[4 + passLen] = 0x00;
    const size_t plainLen = 4 + passLen + 1;

    size_t idx = 0;
    if (idx + 2 + rawPathLen + 1 + PUB_KEY_SIZE >= maxPacketLen) {
        return 0;
    }

    // 1. Header: Version 1 (0), PAYLOAD_TYPE_ANON_REQ (0x07), ROUTE_TYPE_DIRECT (0x02)
    outPacket[idx++] = static_cast<uint8_t>((PAYLOAD_VER_1 << 6) | (PAYLOAD_TYPE_ANON_REQ << 2) | ROUTE_TYPE_DIRECT);

    // 2. path_len Byte (2-Byte Hops)
    if (hopCount > 0) {
        outPacket[idx++] = static_cast<uint8_t>((1U << 6) | (hopCount & 0x3F));
        memcpy(outPacket + idx, rawPathBytes, rawPathLen);
        idx += rawPathLen;
    } else {
        outPacket[idx++] = 0x00;
    }

    // 3. ANON_REQ Payload: [dest_hash (1B)][own_pubkey (32B)][MAC (2B) + AES-128 Ciphertext]
    outPacket[idx++] = remotePub[0];
    memcpy(outPacket + idx, ownPub, PUB_KEY_SIZE);
    idx += PUB_KEY_SIZE;

    size_t encLen = encryptThenMAC(sharedSecret, outPacket + idx, maxPacketLen - idx, plain, plainLen);
    memset(plain, 0, sizeof(plain));
    if (encLen == 0) {
        return 0;
    }

    return idx + encLen;
}

size_t buildDirectPathPacket(uint8_t* outPacket,
                             size_t maxPacketLen,
                             const uint8_t ownPub[32],
                             const uint8_t remotePub[32],
                             const uint8_t sharedSecret[32],
                             const uint8_t* rawOutboundPathBytes,
                             size_t rawOutboundPathLen,
                             const uint8_t* rawReturnPathBytes,
                             size_t rawReturnPathLen,
                             const uint8_t randomBlob[4]) {
    if (!outPacket || (rawOutboundPathLen % 2) != 0 || (rawReturnPathLen % 2) != 0) {
        return 0;
    }

    const size_t outHopCount = rawOutboundPathLen / 2;
    const size_t retHopCount = rawReturnPathLen / 2;
    if (outHopCount > 63 || retHopCount > 63) {
        return 0;
    }

    // Klartext nach Mesh::createPathReturn (extra_len == 0):
    // [1B return_path_len][return_path bytes][0xFF dummy extra_type][4B random blob]
    uint8_t plain[128];
    const size_t plainLen = 1 + rawReturnPathLen + 1 + 4;
    if (plainLen > sizeof(plain)) {
        return 0;
    }

    size_t pIdx = 0;
    if (retHopCount > 0) {
        plain[pIdx++] = static_cast<uint8_t>((1U << 6) | (retHopCount & 0x3F));
        memcpy(plain + pIdx, rawReturnPathBytes, rawReturnPathLen);
        pIdx += rawReturnPathLen;
    } else {
        plain[pIdx++] = 0x00;
    }
    plain[pIdx++] = 0xFF;  // dummy extra_type (MeshCore Standard bei extra_len == 0)
    if (randomBlob) {
        memcpy(plain + pIdx, randomBlob, 4);
    } else {
        memset(plain + pIdx, 0, 4);
    }
    pIdx += 4;

    size_t idx = 0;
    if (idx + 2 + rawOutboundPathLen + 2 >= maxPacketLen) {
        return 0;
    }

    // 1. Header: Version 1 (0), PAYLOAD_TYPE_PATH (0x08), ROUTE_TYPE_DIRECT (0x02) -> 0x22
    outPacket[idx++] = static_cast<uint8_t>((PAYLOAD_VER_1 << 6) | (PAYLOAD_TYPE_PATH << 2) | ROUTE_TYPE_DIRECT);

    // 2. Aeusserer Pfad (Hinweg mit 2-Byte Hops)
    if (outHopCount > 0) {
        outPacket[idx++] = static_cast<uint8_t>((1U << 6) | (outHopCount & 0x3F));
        memcpy(outPacket + idx, rawOutboundPathBytes, rawOutboundPathLen);
        idx += rawOutboundPathLen;
    } else {
        outPacket[idx++] = 0x00;
    }

    // 3. Payload-Wrapper: [dest_hash (1B)][src_hash (1B)][MAC (2B) + AES-128 Ciphertext]
    outPacket[idx++] = remotePub[0];
    outPacket[idx++] = ownPub[0];

    size_t encLen = encryptThenMAC(sharedSecret, outPacket + idx, maxPacketLen - idx, plain, pIdx);
    memset(plain, 0, sizeof(plain));
    if (encLen == 0) {
        return 0;
    }

    return idx + encLen;
}

const char* routeTypeName(uint8_t routeType) {
    switch (routeType & 0x03) {
        case ROUTE_TYPE_TRANSPORT_FLOOD: return "T_FLOOD";
        case ROUTE_TYPE_FLOOD:           return "FLOOD";
        case ROUTE_TYPE_DIRECT:          return "DIRECT";
        case ROUTE_TYPE_TRANSPORT_DIRECT:return "T_DIRECT";
        default:                         return "UNKNOWN";
    }
}

ResponseHeaderInfo inspectResponseHeader(const uint8_t* packet, size_t packetLen) {
    ResponseHeaderInfo info;
    if (!packet || packetLen < 4) {
        return info;
    }

    const uint8_t header = packet[0];
    info.routeType = header & 0x03;
    const uint8_t payloadType = (header >> 2) & 0x0F;
    if (payloadType != PAYLOAD_TYPE_RESPONSE) {
        return info;
    }
    info.isResponse = true;

    size_t idx = 1;
    if (info.routeType == ROUTE_TYPE_TRANSPORT_FLOOD || info.routeType == ROUTE_TYPE_TRANSPORT_DIRECT) {
        idx += 4;
    }
    if (idx >= packetLen) {
        return info;
    }

    const uint8_t pathLenByte = packet[idx++];
    const uint8_t hashSizeCode = (pathLenByte >> 6) & 0x03;
    if (hashSizeCode == 0x03) {
        return info;  // Reserviert / ungueltig
    }

    info.hashSize = static_cast<size_t>(hashSizeCode) + 1;
    info.hopCount = pathLenByte & 0x3F;
    const size_t pathBytes = info.hashSize * info.hopCount;
    info.pathOffset = idx;
    info.pathByteLen = pathBytes;

    if (idx + pathBytes + 2 + CIPHER_MAC_SIZE + 16 > packetLen) {
        return info;
    }
    idx += pathBytes;

    info.destHash = packet[idx++];
    info.srcHash = packet[idx++];
    info.encOffset = idx;
    info.encLen = packetLen - idx;
    info.validFrame = true;
    return info;
}

bool parseLoginResponsePacket(const uint8_t* packet,
                              size_t packetLen,
                              const uint8_t ownPub[32],
                              const uint8_t remotePub[32],
                              const uint8_t sharedSecret[32],
                              bool& outIsAdmin,
                              uint8_t* outRespCode,
                              bool* outMacOk) {
    outIsAdmin = false;
    if (outRespCode) *outRespCode = 0xFF;
    if (outMacOk) *outMacOk = false;

    const ResponseHeaderInfo info = inspectResponseHeader(packet, packetLen);
    if (!info.isResponse || !info.validFrame) {
        return false;
    }

    if (info.destHash != ownPub[0] || info.srcHash != remotePub[0]) {
        return false;
    }

    uint8_t decrypted[128];
    const size_t plainLen = macThenDecrypt(
        sharedSecret, decrypted, sizeof(decrypted), packet + info.encOffset, info.encLen);
    if (plainLen < 5) {
        return false;
    }
    if (outMacOk) *outMacOk = true;

    // MeshCore Login Response: [4B Server-Timestamp][1B resp_code (0x00 = LOGIN_OK)][1B keepalive][1B is_admin]...
    const uint8_t respCode = decrypted[4];
    if (outRespCode) *outRespCode = respCode;
    if (respCode != RESP_SERVER_LOGIN_OK) {
        return false;
    }

    if (plainLen >= 7) {
        outIsAdmin = (decrypted[6] != 0);
    }
    return true;
}

size_t parseResponsePacket(const uint8_t* packet,
                           size_t packetLen,
                           const uint8_t ownPub[32],
                           const uint8_t remotePub[32],
                           const uint8_t sharedSecret[32],
                           uint32_t expectedTag,
                           uint8_t* outBody,
                           size_t maxBodyLen,
                           bool* outMacOk) {
    if (outMacOk) *outMacOk = false;
    if (!outBody) {
        return 0;
    }

    const ResponseHeaderInfo info = inspectResponseHeader(packet, packetLen);
    if (!info.isResponse || !info.validFrame) {
        return 0;
    }

    if (info.destHash != ownPub[0] || info.srcHash != remotePub[0]) {
        return 0;
    }

    uint8_t decrypted[224];
    const size_t plainLen = macThenDecrypt(
        sharedSecret, decrypted, sizeof(decrypted), packet + info.encOffset, info.encLen);
    if (plainLen < 4) {
        return 0;
    }
    if (outMacOk) *outMacOk = true;

    const uint32_t respTag = readU32LE(decrypted);
    if (respTag != expectedTag) {
        return 0;
    }

    const size_t bodyLen = plainLen - 4;
    const size_t copyLen = min(bodyLen, maxBodyLen);
    memcpy(outBody, decrypted + 4, copyLen);
    return copyLen;
}

int8_t mvToLiIonPercent(uint16_t mv) {
    if (mv == 0) {
        return -1;
    }

    struct Point {
        uint16_t mv;
        uint8_t pct;
    };
    static constexpr Point CURVE[] = {
        {4200, 100}, {4060, 90}, {3980, 80}, {3920, 70},
        {3870, 60},  {3820, 50}, {3790, 40}, {3770, 30},
        {3740, 20},  {3680, 10}, {3450, 5},  {3300, 0}
    };

    if (mv >= CURVE[0].mv) return 100;
    constexpr size_t N = sizeof(CURVE) / sizeof(CURVE[0]);
    if (mv <= CURVE[N - 1].mv) return 0;

    for (size_t i = 0; i + 1 < N; ++i) {
        if (mv <= CURVE[i].mv && mv >= CURVE[i + 1].mv) {
            const float ratio = static_cast<float>(mv - CURVE[i + 1].mv) /
                                static_cast<float>(CURVE[i].mv - CURVE[i + 1].mv);
            const float pct = static_cast<float>(CURVE[i + 1].pct) +
                              ratio * static_cast<float>(CURVE[i].pct - CURVE[i + 1].pct);
            return static_cast<int8_t>(lroundf(pct));
        }
    }
    return 0;
}

void computeDerivedStats(RepeaterStatusData& st) {
    st.battPct = mvToLiIonPercent(st.battMv);
    if (st.uptimeS > 0) {
        st.txDutyCyclePct = roundf((static_cast<float>(st.airTimeS) / static_cast<float>(st.uptimeS)) * 10000.0f) / 100.0f;
        st.rxDutyCyclePct = st.hasRxAirTime
                                ? (roundf((static_cast<float>(st.rxAirTimeS) / static_cast<float>(st.uptimeS)) * 10000.0f) / 100.0f)
                                : 0.0f;
    } else {
        st.txDutyCyclePct = 0.0f;
        st.rxDutyCyclePct = 0.0f;
    }
}

bool parseRepeaterStats(const uint8_t* body, size_t len, RepeaterStatusData& out) {
    // MeshCore RepeaterStats: minimal 24 Bytes (batt_mv..uptime_s), standard 48 Bytes, mit rx_air_time_s 52 Bytes
    if (!body || len < 24) {
        out.valid = false;
        return false;
    }

    out = RepeaterStatusData{};
    out.valid = true;
    out.battMv = readU16LE(body + 0);
    out.txQueueLen = readU16LE(body + 2);
    out.noiseFloor = readI16LE(body + 4);
    out.lastRssi = readI16LE(body + 6);
    out.packetsRecv = readU32LE(body + 8);
    out.packetsSent = readU32LE(body + 12);
    out.airTimeS = readU32LE(body + 16);
    out.uptimeS = readU32LE(body + 20);

    if (len >= 40) {
        out.sentFlood = readU32LE(body + 24);
        out.sentDirect = readU32LE(body + 28);
        out.recvFlood = readU32LE(body + 32);
        out.recvDirect = readU32LE(body + 36);
    }
    if (len >= 48) {
        out.errEvents = readU16LE(body + 40);
        out.lastSnr = static_cast<float>(readI16LE(body + 42)) / 4.0f;
        out.directDups = readU16LE(body + 44);
        out.floodDups = readU16LE(body + 46);
    }
    if (len >= 52) {
        out.hasRxAirTime = true;
        out.rxAirTimeS = readU32LE(body + 48);
    }
    computeDerivedStats(out);
    return true;
}

void decodeCayenneLpp(const uint8_t* data, size_t len, JsonObject target) {
    if (!data || len == 0) {
        target["raw_hex"] = "";
        return;
    }

    // Trailing Zero-Padding vom AES-128 Block fuer raw_hex belassen oder bis Ende parsen
    size_t effectiveLen = len;
    while (effectiveLen > 0 && data[effectiveLen - 1] == 0x00) {
        effectiveLen--;
    }
    target["raw_hex"] = bytesToHex(data, effectiveLen > 0 ? effectiveLen : len);

    size_t i = 0;
    while (i + 2 <= effectiveLen) {
        const uint8_t ch = data[i];
        const uint8_t type = data[i + 1];
        if (ch == 0 && type == 0) {
            break;  // Padding erreicht
        }
        i += 2;

        String prefix = (ch <= 1) ? String("") : (String("ch") + String(ch) + "_");

        switch (type) {
            case 0x00:  // Digital Input (1B)
                if (i + 1 > effectiveLen) return;
                target[prefix + "digital_in"] = data[i];
                i += 1;
                break;
            case 0x01:  // Digital Output (1B)
                if (i + 1 > effectiveLen) return;
                target[prefix + "digital_out"] = data[i];
                i += 1;
                break;
            case 0x02: {  // Analog Input (2B signed, 0.01)
                if (i + 2 > effectiveLen) return;
                float val = static_cast<float>(readI16BE(data + i)) / 100.0f;
                target[prefix + "analog_in"] = val;
                if (target["analog_in"].isNull()) target["analog_in"] = val;
                i += 2;
                break;
            }
            case 0x67: {  // Temperature (2B signed, 0.1 C)
                if (i + 2 > effectiveLen) return;
                float val = static_cast<float>(readI16BE(data + i)) / 10.0f;
                target[prefix + "temp_c"] = val;
                if (target["temp_c"].isNull()) target["temp_c"] = val;
                i += 2;
                break;
            }
            case 0x68: {  // Relative Humidity (1B unsigned, 0.5 %)
                if (i + 1 > effectiveLen) return;
                float val = static_cast<float>(data[i]) / 2.0f;
                target[prefix + "humidity"] = val;
                if (target["humidity"].isNull()) target["humidity"] = val;
                i += 1;
                break;
            }
            case 0x73: {  // Barometric Pressure (2B unsigned, 0.1 hPa)
                if (i + 2 > effectiveLen) return;
                float val = static_cast<float>(readU16BE(data + i)) / 10.0f;
                target[prefix + "pressure_hpa"] = val;
                if (target["pressure_hpa"].isNull()) target["pressure_hpa"] = val;
                i += 2;
                break;
            }
            case 0x74: {  // Voltage (2B unsigned, 0.01 V)
                if (i + 2 > effectiveLen) return;
                float val = static_cast<float>(readU16BE(data + i)) / 100.0f;
                target[prefix + "voltage_v"] = val;
                if (target["voltage_v"].isNull()) target["voltage_v"] = val;
                i += 2;
                break;
            }
            case 0x75: {  // Current (2B unsigned, 0.001 A)
                if (i + 2 > effectiveLen) return;
                float val = static_cast<float>(readU16BE(data + i)) / 1000.0f;
                target[prefix + "current_a"] = val;
                if (target["current_a"].isNull()) target["current_a"] = val;
                i += 2;
                break;
            }
            case 0x88:  // GPS (9B: lat 3B, lon 3B, alt 3B)
                if (i + 9 > effectiveLen) return;
                target[prefix + "gps_lat"] = static_cast<double>(readI24BE(data + i)) / 10000.0;
                target[prefix + "gps_lon"] = static_cast<double>(readI24BE(data + i + 3)) / 10000.0;
                target[prefix + "gps_alt"] = static_cast<double>(readI24BE(data + i + 6)) / 100.0;
                i += 9;
                break;
            default:
                // Unbekannter LPP-Typ -> sauber abbrechen, raw_hex ist bereits enthalten
                return;
        }
    }
}

String parseOwnerInfo(const uint8_t* body, size_t len) {
    if (!body || len == 0) {
        return "";
    }
    String out;
    out.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = body[i];
        if (c == 0x00) {
            break;
        }
        if (c >= 0x20 || c == '\n' || c == '\r' || c == '\t') {
            out += static_cast<char>(c);
        }
    }
    out.trim();
    return out;
}

size_t buildTracePacket(uint8_t* outPacket,
                        size_t maxPacketLen,
                        uint32_t tag,
                        uint32_t authCode,
                        const uint8_t* rawHopHashes,
                        size_t rawHopBytes,
                        uint8_t pathSz) {
    const uint8_t clampedSz = pathSz & 0x03;
    const size_t hashSize = static_cast<size_t>(1u) << clampedSz;
    if (!outPacket || !rawHopHashes || rawHopBytes == 0 || (rawHopBytes % hashSize) != 0) {
        return 0;
    }

    // Header (1) + path_len=0 (1) + tag (4) + auth_code (4) + flags (1) + hopHashes
    const size_t totalLen = 2 + 9 + rawHopBytes;
    if (totalLen > maxPacketLen || totalLen > MAX_PACKET_SIZE) {
        return 0;
    }

    size_t idx = 0;
    outPacket[idx++] = static_cast<uint8_t>((PAYLOAD_VER_1 << 6) | (PAYLOAD_TYPE_TRACE << 2) | ROUTE_TYPE_DIRECT);
    outPacket[idx++] = 0x00;  // path_len startet bei 0 (jeder Hop haengt 1 Byte SNR an)

    outPacket[idx++] = static_cast<uint8_t>(tag & 0xFF);
    outPacket[idx++] = static_cast<uint8_t>((tag >> 8) & 0xFF);
    outPacket[idx++] = static_cast<uint8_t>((tag >> 16) & 0xFF);
    outPacket[idx++] = static_cast<uint8_t>((tag >> 24) & 0xFF);

    outPacket[idx++] = static_cast<uint8_t>(authCode & 0xFF);
    outPacket[idx++] = static_cast<uint8_t>((authCode >> 8) & 0xFF);
    outPacket[idx++] = static_cast<uint8_t>((authCode >> 16) & 0xFF);
    outPacket[idx++] = static_cast<uint8_t>((authCode >> 24) & 0xFF);

    outPacket[idx++] = clampedSz;
    memcpy(outPacket + idx, rawHopHashes, rawHopBytes);
    idx += rawHopBytes;
    return idx;
}

bool parseTracePacket(const uint8_t* packet,
                      size_t packetLen,
                      uint32_t expectedTag,
                      float rxRssi,
                      float rxSnr,
                      TraceResultData& out) {
    out = TraceResultData{};
    if (!packet || packetLen < 11) {
        return false;
    }

    const uint8_t header = packet[0];
    const uint8_t routeType = header & 0x03;
    const uint8_t payloadType = (header >> 2) & 0x0F;
    if (payloadType != PAYLOAD_TYPE_TRACE) {
        return false;
    }
    if (routeType != ROUTE_TYPE_DIRECT && routeType != ROUTE_TYPE_TRANSPORT_DIRECT) {
        return false;
    }

    size_t idx = 1;
    if (routeType == ROUTE_TYPE_TRANSPORT_DIRECT) {
        if (packetLen < idx + 4 + 1) {
            return false;
        }
        idx += 4;
    }

    const uint8_t pathLen = packet[idx++];
    // In MeshCore TRACE speichert path[] 1-Byte-SNRs (path_len < 64)
    if (pathLen >= 64 || idx + pathLen + 9 > packetLen) {
        return false;
    }

    const uint8_t* snrBytes = packet + idx;
    idx += pathLen;

    const uint32_t tag = static_cast<uint32_t>(packet[idx]) |
                         (static_cast<uint32_t>(packet[idx + 1]) << 8) |
                         (static_cast<uint32_t>(packet[idx + 2]) << 16) |
                         (static_cast<uint32_t>(packet[idx + 3]) << 24);
    idx += 4;

    if (tag != expectedTag) {
        return false;
    }

    const uint32_t authCode = static_cast<uint32_t>(packet[idx]) |
                              (static_cast<uint32_t>(packet[idx + 1]) << 8) |
                              (static_cast<uint32_t>(packet[idx + 2]) << 16) |
                              (static_cast<uint32_t>(packet[idx + 3]) << 24);
    idx += 4;

    const uint8_t flags = packet[idx++];
    const uint8_t pathSz = flags & 0x03;
    const size_t hashSize = static_cast<size_t>(1u) << pathSz;
    const size_t hashBytesLen = packetLen - idx;

    // Nur abgeschlossene Traces akzeptieren (offset >= hashBytesLen)
    const uint16_t offset = static_cast<uint16_t>(pathLen) << pathSz;
    if (hashBytesLen == 0 || offset < hashBytesLen) {
        return false;
    }

    const size_t hopCount = hashBytesLen / hashSize;
    out.valid = true;
    out.tag = tag;
    out.authCode = authCode;
    out.flags = flags;
    out.hashSize = static_cast<uint8_t>(hashSize);
    out.returnSnr = rxSnr;
    out.returnRssi = rxRssi;
    out.hops.reserve(hopCount);
    out.hopSnrs.reserve(hopCount);

    for (size_t h = 0; h < hopCount; ++h) {
        out.hops.push_back(bytesToHex(packet + idx + h * hashSize, hashSize));
        if (h < pathLen) {
            out.hopSnrs.push_back(static_cast<float>(static_cast<int8_t>(snrBytes[h])) / 4.0f);
        }
    }
    return true;
}

}  // namespace MeshCoreProto
