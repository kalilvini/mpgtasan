// A PC DE host's world (save format 41) rewritten into the Android 1.87 format (35), so a phone partner loads the host's
// story. Same rules as tools/android/pc_save_to_android.py (android/STORY_PLAN.md):
//  * format words +4, +0x18, +0x30, +0x34 and CRC32("GTASA<n>") in SIMPLE_VARIABLES; MD5 at +8 of the file with its first
//    24 bytes zeroed (FGTAScriptMetadata::CheckSaveHash);
//  * METADATA: UE chunked zlib CSV, Android's column set (5-column locals, no SyncPoints). The game itself moves script
//    positions with the labels it keeps (FGTAScriptMetadata::FixStackPointer): checked on the phone, all of them land on
//    the same instruction;
//  * POOLS: PC has one more byte after each ped, vehicle and object save structure.
#include "entities/session/PcSave.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>

#include "server/shared/api/turn-relay/Digest_posix.h"

namespace coop::flow {
namespace {
constexpr uint32_t kPcFormat = 41, kAndroidFormat = 35, kTag = 0x9E2A83C1, kChunk = 0x20000;
const char* const kBlocks[] = {"METADATA", "SCRIPTS", "POOLS", "GARAGES", "GAMELOGIC", "PATHS", "PICKUPS", "RESTART",
                               "RADAR", "ZONES", "GANGS", "CARGENERATORS", "PLAYERINFO", "STATS", "SETPIECES", "STREAMING",
                               "PEDTYPE", "TAGS", "IPLS", "SHOPPING", "GANGWARS", "STUNTJUMPS", "ENTRYEXIT", "RADIO",
                               "USER_3DMARKERS", "POSTEFFECTS", "BRIEFS", "SEARCHLIGHTS"};
using Bytes = std::vector<uint8_t>;

uint32_t U32(const Bytes& b, size_t o) { uint32_t v; memcpy(&v, b.data() + o, 4); return v; }
uint64_t U64(const Bytes& b, size_t o) { uint64_t v; memcpy(&v, b.data() + o, 8); return v; }
void Put32(Bytes& b, size_t o, uint32_t v) { memcpy(b.data() + o, &v, 4); }
void Add64(Bytes& b, uint64_t v) { b.insert(b.end(), (uint8_t*)&v, (uint8_t*)&v + 8); }
uint32_t VersionCrc(uint32_t n) { std::string s = "GTASA" + std::to_string(n); return (uint32_t)crc32(0, (const Bytef*)s.data(), s.size()) ^ 0xFFFFFFFFu; }

// Start of each named block (its u32 name length), in the save's fixed order; empty when one is missing
std::vector<size_t> Blocks(const Bytes& d) {
    std::vector<size_t> at;
    size_t o = 276;
    for (const char* n : kBlocks) {
        Bytes tag(4 + strlen(n) + 1, 0);
        Put32(tag, 0, (uint32_t)strlen(n) + 1);
        memcpy(tag.data() + 4, n, strlen(n));
        auto it = std::search(d.begin() + o, d.end(), tag.begin(), tag.end());
        if (it == d.end()) return {};
        o = it - d.begin();
        at.push_back(o);
        o += tag.size();
    }
    at.push_back(d.size());
    return at;
}

bool Decompress(const Bytes& b, size_t o, size_t end, Bytes& out) {
    while (o < end) {
        if (o + 32 > end || U64(b, o) != kTag || U64(b, o + 8) != kChunk) return false;
        uint64_t total = U64(b, o + 24), n = (total + kChunk - 1) / kChunk;
        size_t data = o + 32 + 16 * n;
        for (uint64_t i = 0; i < n; ++i) {
            uLongf c = (uLongf)U64(b, o + 32 + 16 * i), u = (uLongf)U64(b, o + 40 + 16 * i);
            if (data + c > end) return false;
            size_t at = out.size();
            out.resize(at + u);
            if (uncompress(out.data() + at, &u, b.data() + data, c) != Z_OK) return false;
            data += c;
        }
        o = data;
    }
    return true;
}

Bytes Compress(const Bytes& in) {
    Bytes out;
    for (size_t i = 0; i < in.size(); i += kChunk) {
        uLong u = std::min<size_t>(kChunk, in.size() - i);
        uLongf c = compressBound(u);
        Bytes z(c);
        compress2(z.data(), &c, in.data() + i, u, 9);
        for (uint64_t v : {(uint64_t)kTag, (uint64_t)kChunk, (uint64_t)c, (uint64_t)u, (uint64_t)c, (uint64_t)u}) Add64(out, v);
        out.insert(out.end(), z.begin(), z.begin() + c);
    }
    return out;
}

// METADATA's CSV in Android's columns
std::string ConvertText(std::string_view text) {
    constexpr std::string_view kLocals = "//MissionName, VariableName, ArrayCount, Index, Used, Type, ScopeStart, ScopeEnd";
    constexpr std::string_view kGlobals = "//MissionName, VariableName, ArrayCount, Index, Used, Type";
    std::string out;
    bool locals = false;
    for (size_t o = 0; o < text.size();) {
        size_t e = text.find('\n', o);
        std::string_view l = text.substr(o, e == std::string_view::npos ? text.size() - o : e - o);
        o = e == std::string_view::npos ? text.size() : e + 1;
        if (l == std::string_view("\0", 1)) continue;
        if (l.starts_with("//SyncPoints")) break;  // Android has none: the rest is that section
        std::string row(l);
        if (l.starts_with("//")) {
            locals = l == kLocals;
            if (locals) row = "//MissionName, Variable, Size, Index, used";
            else if (l == kGlobals) row = "//MissionName, VariableName, arrayCount, index, used";
        } else if (locals) {  // name, var, count, index, used, type, scope start, scope end -> 4 fields + used 0/1
            size_t f = 0, cut = 0;
            for (int i = 0; i < 4 && (cut = row.find(',', f)) != std::string::npos; ++i) f = cut + 1;
            size_t end = row.find(',', f);
            row = row.substr(0, f) + (row.substr(f, end - f) != "0" ? "1" : "0");
        }
        out += row;
        out += '\n';
    }
    out += '\0';
    return out;
}

// (offset of the object count, count): u32 n, then n x {handle, model, size 0x58, blob, `extra` byte}, to the block's end
bool ObjectChain(const Bytes& b, int extra, size_t& at, uint32_t& count) {
    for (size_t o = 10; o + 16 <= b.size(); ++o) {
        uint32_t n = U32(b, o);
        if (!n || n >= 5000 || U32(b, o + 12) != 0x58) continue;
        size_t q = o + 4;
        uint32_t i = 0;
        for (; i < n && q + 12 <= b.size() && U32(b, q + 8) == 0x58; ++i) q += 12 + 0x58 + extra;
        if (i == n && q == b.size()) return at = o, count = n, true;
    }
    return false;
}

bool ConvertPools(Bytes& b, std::string& why) {
    if (b.size() < 34 || U32(b, 10) != 1) return why = "POOLS: not exactly one ped", false;  // the player's tail is not parsed
    std::vector<size_t> drop{30 + U32(b, 26)};
    size_t objects;
    uint32_t nobj;
    if (!ObjectChain(b, 1, objects, nobj)) return why = "POOLS: no object list", false;
    std::vector<size_t> cars;
    for (size_t k = drop[0]; k + 12 < objects; ++k) {
        uint32_t model = U32(b, k + 4);
        if (b[k] && model >= 400 && model <= 611 && U32(b, k + 8) == 208) cars.push_back(k);
    }
    if (!cars.empty() && U32(b, cars[0] - 4) != cars.size()) return why = "POOLS: vehicle records do not match their count", false;
    for (size_t k : cars) drop.push_back(k + 12 + 208);
    for (uint32_t i = 0, q = (uint32_t)objects + 4; i < nobj; ++i, q += 12 + 0x58 + 1) drop.push_back(q + 12 + 0x58);
    std::sort(drop.rbegin(), drop.rend());
    for (size_t k : drop) b.erase(b.begin() + k);
    size_t at;
    uint32_t n;
    if (!ObjectChain(b, 0, at, n) || n != nobj) return why = "POOLS: objects do not line up after the rewrite", false;
    return true;
}
}  // namespace

bool IsPcSave(const std::vector<uint8_t>& d) { return d.size() > 0x40 && U32(d, 0) == 0xFF00FF00u && U32(d, 4) == kPcFormat; }

bool ConvertPcSave(std::vector<uint8_t>& d, std::string& why) {
    std::vector<size_t> at = Blocks(d);
    if (at.empty()) return why = "a block is missing", false;
    // METADATA: u32 name length, "METADATA\0", u32 packed size, packed
    size_t start = at[0], end = at[1], head = 13;
    Bytes text;
    if (!Decompress(d, start + head + 4, end, text) || text.size() < 4 || U32(text, 0) != text.size() - 4)
        return why = "METADATA does not unpack", false;
    std::string body = ConvertText(std::string_view((const char*)text.data() + 4, text.size() - 4));
    Bytes plain(4);
    Put32(plain, 0, (uint32_t)body.size());
    plain.insert(plain.end(), body.begin(), body.end());
    Bytes packed = Compress(plain), meta(d.begin() + start, d.begin() + start + head + 4);
    Put32(meta, head, (uint32_t)packed.size());
    meta.insert(meta.end(), packed.begin(), packed.end());

    Bytes pools(d.begin() + at[2], d.begin() + at[3]);
    if (!ConvertPools(pools, why)) return false;

    Bytes out(d.begin(), d.begin() + start);
    out.insert(out.end(), meta.begin(), meta.end());
    out.insert(out.end(), d.begin() + end, d.begin() + at[2]);
    out.insert(out.end(), pools.begin(), pools.end());
    out.insert(out.end(), d.begin() + at[3], d.end());
    for (size_t off : {4, 0x18, 0x30, 0x34}) {
        if (U32(out, off) != kPcFormat) return why = "format word missing", false;
        Put32(out, off, kAndroidFormat);
    }
    uint32_t pc = VersionCrc(kPcFormat);
    auto crc = std::search(out.begin(), out.begin() + 276, (uint8_t*)&pc, (uint8_t*)&pc + 4);
    if (crc == out.begin() + 276) return why = "format CRC missing", false;
    Put32(out, crc - out.begin(), VersionCrc(kAndroidFormat));
    Bytes hashed(out);
    memset(hashed.data(), 0, 24);
    std::vector<uint8_t> md5 = server::digest::Md5(hashed.data(), hashed.size());
    memcpy(out.data() + 8, md5.data(), 16);
    d.swap(out);
    return true;
}
}  // namespace coop::flow
