#ifndef _WIN32
#include "shared/api/turn-relay/Digest_posix.h"

#include <array>
#include <cmath>

namespace coop::server::digest {
namespace {

inline uint32_t Rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }
inline uint32_t Load32le(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
inline uint32_t Load32be(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// Message plus padding: 0x80, zeros up to 56 (mod 64), then the bit length (little- or big-endian).
std::vector<uint8_t> Pad(const void* data, size_t len, bool bigEndianLength) {
    const uint8_t* d = (const uint8_t*)data;
    std::vector<uint8_t> m(d, d + len);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; ++i) m.push_back((uint8_t)(bits >> (bigEndianLength ? 56 - 8 * i : 8 * i)));
    return m;
}

// RFC 1321: K[i] = floor(2^32 * |sin(i + 1)|)
const std::array<uint32_t, 64>& Md5K() {
    static const std::array<uint32_t, 64> k = [] {
        std::array<uint32_t, 64> t{};
        for (int i = 0; i < 64; ++i) t[i] = (uint32_t)(std::fabs(std::sin(i + 1.0)) * 4294967296.0);
        return t;
    }();
    return k;
}

}  // namespace

std::vector<uint8_t> Md5(const void* data, size_t len) {
    static const int s[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9,  14, 20, 5, 9,
                              14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    const auto& k = Md5K();
    uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    std::vector<uint8_t> m = Pad(data, len, false);
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[16];
        for (int i = 0; i < 16; ++i) w[i] = Load32le(&m[off + 4 * i]);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; ++i) {
            uint32_t f;
            int g;
            if (i < 16) {
                f = (b & c) | (~b & d);
                g = i;
            } else if (i < 32) {
                f = (d & b) | (~d & c);
                g = (5 * i + 1) % 16;
            } else if (i < 48) {
                f = b ^ c ^ d;
                g = (3 * i + 5) % 16;
            } else {
                f = c ^ (b | ~d);
                g = (7 * i) % 16;
            }
            f += a + k[i] + w[g];
            a = d, d = c, c = b;
            b += Rol(f, s[i]);
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d;
    }
    std::vector<uint8_t> out(16);
    for (int i = 0; i < 16; ++i) out[i] = (uint8_t)(h[i / 4] >> (8 * (i % 4)));
    return out;
}

std::vector<uint8_t> Sha1(const void* data, size_t len) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::vector<uint8_t> m = Pad(data, len, true);
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) w[i] = Load32be(&m[off + 4 * i]);
        for (int i = 16; i < 80; ++i) w[i] = Rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5A827999;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDC;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6;
            }
            uint32_t t = Rol(a, 5) + f + e + k + w[i];
            e = d, d = c, c = Rol(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    std::vector<uint8_t> out(20);
    for (int i = 0; i < 20; ++i) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
    return out;
}

std::vector<uint8_t> HmacSha1(const std::vector<uint8_t>& key, const void* data, size_t len) {
    std::vector<uint8_t> k = key;
    if (k.size() > 64) k = Sha1(k.data(), k.size());
    k.resize(64, 0);
    std::vector<uint8_t> inner(64), outer(64);
    for (int i = 0; i < 64; ++i) inner[i] = k[i] ^ 0x36, outer[i] = k[i] ^ 0x5c;
    const uint8_t* d = (const uint8_t*)data;
    inner.insert(inner.end(), d, d + len);
    std::vector<uint8_t> innerHash = Sha1(inner.data(), inner.size());
    outer.insert(outer.end(), innerHash.begin(), innerHash.end());
    return Sha1(outer.data(), outer.size());
}

}  // namespace coop::server::digest
#endif
