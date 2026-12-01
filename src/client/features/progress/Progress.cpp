// Separate progression and looks.
//  * the host progresses in its own save; the partner keeps a profile on the server (money, every stat:
//    fat, muscle, stamina, lung capacity, weapon/driving skills..., clothes with haircut and tattoos,
//    weapons, fighting style, max health/armour, what it bought (the wardrobe's list) and the rewards of side missions: no
//    tiring, fast reload, fireproof, free jail and hospital). It is applied over the host's world after each world load
//    and saved back when it changes, and at once when the host saves its game. A partner without a profile starts from
//    what the world gave him. Each game of the host has the profiles of its own: a new game starts them over, a save of
//    an older game brings that game's back (the slot's game id is in coop_games.ini);
//  * both players broadcast their look (clothes description incl. fat/muscle) and their stats block: the
//    other game rebuilds the remote ped's clothes and uses those stats while processing it;
//  * each player has a look of its own: a partner brings the CJ of its own game into the host's world (the game it
//    played before joining) instead of keeping the host's CJ the world came with. Skins (models) are not ported to DE.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <random>
#include <vector>

#ifdef __ANDROID__
#include "common/lib/ini/Ini.h"
#else
#include <windows.h>
#endif

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/profile/Profile.h"
#include "entities/session/Flow.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;
using game::de::Id;

constexpr uint32_t kProfileMagic = 0x46504353;  // "SCPF"
constexpr uint16_t kProfileVersion = 7;  // 2: the rewards of side missions; 3: whose look; 4: DE stats block, no skins; 5: look keys as names; 6: the gym's moves; 7: what was bought
// DE stats block (Players.cpp keeps the same one for the remote ped's context and G_PLAYER_STATS carries it): ints for the
// stat ids 82..305, then the 82 floats (CStats::IncrementStat: id < 82 float, else int)
constexpr int kStatInts = 224, kStatFloats = 82, kStatIntFirst = 82;
constexpr size_t kStatsSize = (kStatInts + kStatFloats) * 4;  // 0x4C8
uint32_t* StatInts() { return game::de::Has(Id::CStats_StatTypesInt) ? (uint32_t*)(DE(CStats_StatTypesInt) + kStatIntFirst * 4) : nullptr; }
float* StatFloats() { return game::de::Has(Id::CStats_StatTypesFloat) ? (float*)DE(CStats_StatTypesFloat) : nullptr; }
std::vector<uint8_t> StatsBlock() {
    std::vector<uint8_t> b(kStatsSize);
    if (uint32_t* si = StatInts()) memcpy(b.data(), si, kStatInts * 4);
    if (float* sf = StatFloats()) memcpy(b.data() + kStatInts * 4, sf, kStatFloats * 4);
    return b;
}
void SetStatsBlock(const uint8_t* b) {
    if (uint32_t* si = StatInts()) memcpy(si, b, kStatInts * 4);
    if (float* sf = StatFloats()) memcpy(sf, b + kStatInts * 4, kStatFloats * 4);
}
// stats the world owns, not the player (stat ids): the profile keeps the values of the world it was saved in, and laid
// over a newer one it took the city back (STAT_CITY_UNLOCKED: wanted stars over the bridges, the hospitals, the radio)
// and the story's accomplished missions, gang strength and territory. Of 1.0's story range 302..342 only 302..305 are in the block.
// The collectibles' counts too (snapshots 231, horseshoes 241, oysters 243; the tags are counted on the map itself): what
// is left to pick up is the world's, and a partner's own count ran apart from it for good once the host's world rolled
// back to its last save (50 of 50 against 20 of 50, #4)
constexpr int kWorldStats[][2] = {{146, 148}, {180, 181}, {213, 213}, {231, 231}, {241, 241}, {243, 243}, {302, 305}};  // + cars exported (213)
// and the story's progress (STAT_PROGRESS_MADE, STAT_TOTAL_PROGRESS: float stats 0 and 1): the menu's per cent stood where
// the partner's profile began (3.21% for a whole story played together, issue #59)
constexpr int kWorldFloatStats = 2;
constexpr uintptr_t kAllowedMoves = 0xA2E;  // DE: CPed::m_nAllowedAttackMoves (1.0 +0x72E), the byte after FightingStyle +0xA2D (opcode 0x7FE handler sub_1410C0A00 writes both)
constexpr size_t kClothesSize = sizeof(CPedClothesDesc);

void RebuildPlayer(CPlayerPed* ped, bool keepDescFatMuscle) {
    if (!game::de::Has(Id::CClothes_RebuildPlayer)) return;
    Call<void>(DE(CClothes_RebuildPlayer), ped, (int)keepDescFatMuscle);
}

// DE: the 28 keys of a CPedClothesDesc are FNames {ComparisonIndex, Number} (sub_14103AB20, inside RebuildPlayer, fills unset
// ones with FName("torso"), FName("head"), ... through 0x141A7C4C0): an index is the order the name entered the pool of
// this process (CJ's torso 0x884930, 0x88495A, 0x884946 in three runs), so a look crosses the wire and the save as names.
std::string KeyName(uint32_t index) {
    if (!game::de::Has(Id::FName_NamePool)) return {};
    uintptr_t block = index >> 16 < 0x2000 ? Ref<uintptr_t>(DE(FName_NamePool) + 8 * (2 + (index >> 16))) : 0;
    if (!block) return {};
    const uint8_t* e = (const uint8_t*)(block + 2 * (index & 0xFFFF));
    uint16_t head = *(const uint16_t*)e;  // bit 0 wide, length = head >> 6
    return head & 1 ? std::string() : std::string((const char*)e + 2, head >> 6);
}

uint64_t NameKey(const std::string& name, uint32_t number) {
    if (name.empty() || !game::de::Has(Id::FName_FromString)) return 0;
    uint32_t key[2] = {};
#ifdef __ANDROID__  // FName::FName(const char*, int32 number, EFindName)
    Call<void>(DE(FName_FromString), key, name.c_str(), (int)number, 1);  // 1 = FNAME_Add
#else
    struct {
        const char* text;
        uint32_t len;
        uint8_t wide, pad[3];
    } s{name.c_str(), (uint32_t)name.size(), 0, {}};
    Call<void>(DE(FName_FromString), key, &s, 1, (int)number);  // 1 = FNAME_Add
#endif
    return key[0] | (uint64_t)key[1] << 32;
}

void PutDesc(Writer& w, const void* raw) {
    const auto* d = (const CPedClothesDesc*)raw;
    for (int i = 0; i < 28; ++i) {
        uint64_t k = i < 10 ? d->modelKeys[i] : d->textureKeys[i - 10];
        w.Str(KeyName((uint32_t)k), 64);
        w.U32((uint32_t)(k >> 32));
    }
    w.F32(d->fatStat);
    w.F32(d->muscleStat);
}

bool GetDesc(Reader& r, std::vector<uint8_t>& raw) {
    CPedClothesDesc d{};
    for (int i = 0; i < 28; ++i) {
        std::string name = r.Str(64);
        uint64_t k = NameKey(name, r.U32());
        (i < 10 ? d.modelKeys[i] : d.textureKeys[i - 10]) = k;
    }
    d.fatStat = r.F32();
    d.muscleStat = r.F32();
    if (!r.Ok()) return false;
    raw.assign((const uint8_t*)&d, (const uint8_t*)&d + sizeof d);
    return true;
}

// The partner's look in the host's world is its own, or one it was given (the host's CJ the world came with, on a
// first visit with no CJ of its own to bring, or in a profile older than version 3): that one gives way to its own CJ
// once there is one, unless the partner changed its clothes meanwhile.
bool g_lookOwn = false;
uint32_t g_givenKeys[28] = {};   // the clothes (model and texture keys) of a given look
std::vector<uint8_t> g_ownLook;  // the CJ of the last game of its own this player played (not a host's world)
// and kept on disk: joined right after the game's start, the CJ was taken from the newest save, often the host's world
// the player had saved as a partner, and the host's clothes became the partner's own. In the player's own user files:
// copies of the game on one PC, each with its user_dir, keep their own. The file holds the look as names (PutDesc): the
// keys of a CPedClothesDesc are indices of this process's name pool.
std::wstring OwnLookPath() {
    std::wstring dir = core::UserFilesDir();
    return dir.empty() ? std::wstring() : dir + L"coop_own_look.bin";
}
bool g_foreignGame = false;      // the game was started as a partner: a host's world, kept after leaving it too

bool LookIsOwn() { return g_lookOwn || memcmp(FindPlayerPed(0)->ClothesDesc(), g_givenKeys, sizeof g_givenKeys) != 0; }

// Puts the player's own CJ on (the one of the last game of its own this player played; DE keeps its saves to itself): with
// its body on a first visit (later the body is that of the profile's stats)
bool WearOwnLook(bool body) {
    std::vector<uint8_t> look = g_ownLook;
    if (look.size() != kClothesSize) {  // the game played before, kept on disk
        std::vector<uint8_t> file;
        look.clear();
        if (!OwnLookPath().empty() && ReadFileBytes(OwnLookPath(), file)) {
            Reader r(file.data(), file.size());
            if (!GetDesc(r, look)) look.clear();
        }
    }
    if (look.size() != kClothesSize) return false;
    const auto* desc = (const CPedClothesDesc*)look.data();
    CPlayerPed* me = FindPlayerPed(0);
    if (!memcmp(look.data(), me->ClothesDesc(), sizeof g_givenKeys)) {  // the host's world's own CJ: nothing of ours
        LOGI("The look found is the world's CJ: not taken as ours");
        return false;
    }
    if (body) StatFloats()[21] = desc->fatStat, StatFloats()[23] = desc->muscleStat;  // CStats: fat, muscle
    memcpy(me->ClothesDesc(), look.data(), kClothesSize);
    RebuildPlayer(me, false);  // fat and muscle from the stats
    LOGI("Own look put on: torso %08X, head %08X", (uint32_t)desc->textureKeys[0], (uint32_t)desc->textureKeys[1]);
    return true;
}

// ---------------------------------------------------------------- the stats tab, shared
// Both players' stats tab goes on together: each game sends what changed in it every second, counters as amounts added
// (distances, fares, kills, photos...), records as values (the higher, a best time or place the lower), and the host the
// world's own. What each game counts by itself stays its own: the body and the gym, lungs, guns, money, dates, respect.
// The skills hard to get (driving, flying, a bike, a bicycle, gambling) go to the better of the two.
// DE: the stat ids are 1.0's (CStats::IncrementStat: < 82 float, else int, StatTypesInt[id] with ids from 82; the
// specials 245 and 335 are the same ids), so the ranges are 1.0's.
enum : uint8_t { R_ADD = 1, R_MAX = 2, R_MIN = 3, R_SET = 4 };
struct StatRange {
    uint16_t first, last;
    uint8_t rule;
};
constexpr StatRange kSharedStats[] = {
    {3, 9, R_ADD},       {26, 27, R_ADD},     {36, 36, R_ADD},     {41, 41, R_ADD},     {121, 132, R_ADD},  // distances, kills
    {138, 138, R_ADD},   {149, 155, R_ADD},   {161, 163, R_ADD},   {166, 169, R_ADD},   {171, 171, R_ADD},  // jobs, gangs
    {173, 173, R_ADD},   {177, 179, R_ADD},   {182, 183, R_ADD},   {191, 192, R_ADD},   {194, 197, R_ADD},
    {201, 201, R_ADD},   {217, 218, R_ADD},   {234, 235, R_ADD},   {238, 240, R_ADD},
    {2, 2, R_MAX},       {10, 12, R_MAX},     {17, 19, R_MAX},     {40, 40, R_MAX},     {51, 51, R_MAX},    // records
    {81, 81, R_MAX},     {139, 143, R_MAX},   {157, 160, R_MAX},   {174, 175, R_MAX},   {205, 211, R_MAX},  // and skills
    {215, 215, R_MAX},   {223, 223, R_MAX},   {229, 230, R_MAX},
    {48, 49, R_MIN},     {172, 172, R_MIN},   {202, 202, R_MIN},   {212, 212, R_MIN},   {219, 222, R_MIN},  // best times
    {246, 250, R_MIN},   {258, 301, R_MIN},
    {0, 1, R_SET},       {146, 148, R_SET},   {180, 181, R_SET},   {302, 342, R_SET},  // the world's, host -> partner
    {213, 213, R_SET},   {231, 231, R_SET},   {241, 241, R_SET},   {243, 243, R_SET},  // its exports and collectibles (kWorldStats)
};
uint8_t RuleOf(uint16_t id) {
    for (const StatRange& r : kSharedStats)
        if (id >= r.first && id <= r.last) return r.rule;
    return 0;
}
uint32_t& StatBits(uint16_t id) {  // ids 0..81 are floats (StatTypesFloat), 82.. ints (StatTypesInt, indexed by the id)
    return id < 82 ? Ref<uint32_t>(DE(CStats_StatTypesFloat) + id * 4u) : Ref<uint32_t>(DE(CStats_StatTypesInt) + id * 4u);
}
double StatNum(uint16_t id, uint32_t bits) {
    if (id >= 82) return (double)(int32_t)bits;
    float f;
    memcpy(&f, &bits, 4);
    return f;
}
uint32_t StatBitsOf(uint16_t id, double v) {
    if (id >= 82) return (uint32_t)(int32_t)std::llround(v);
    float f = (float)v;
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}

struct StatEntry {
    uint16_t id;
    uint8_t rule;
    uint32_t bits;
};
uint32_t g_statBase[343];  // the shared stats as last seen: what changed since goes out
bool g_statBased = false;  // false: rebase first (a world loaded, a profile went on, a player came)
std::vector<StatEntry> g_statQueue;  // arrived before this game could take them (a world loading, no profile yet)
bool g_statAnswer = false;  // a full set came: ours goes back once we are ready

template <typename F>
void ForSharedStats(F f) {
    for (const StatRange& r : kSharedStats)
        for (uint16_t id = r.first; id <= r.last; ++id) f(id, r.rule);
}

void SendStats(uint8_t full, const std::vector<StatEntry>& out) {
    for (size_t at = 0; at < out.size(); at += 200) {
        size_t n = std::min<size_t>(200, out.size() - at);
        Writer w(proto::G_STAT_SYNC);
        w.U8(full);
        w.U8((uint8_t)n);
        for (size_t i = at; i < at + n; ++i) w.U16(out[i].id), w.U8(out[i].rule), w.U32(out[i].bits);
        Net().Send(proto::CH_RELIABLE, w);
    }
}

// all our records, skills and (the host) world stats: a newcomer takes the better ones
void SendFullStats(uint8_t full) {
    std::vector<StatEntry> out;
    ForSharedStats([&](uint16_t id, uint8_t rule) {
        if (rule == R_ADD || (rule == R_SET && !Net().IsHost())) return;
        out.push_back({id, rule, StatBits(id)});
    });
    SendStats(full, out);
}

void ApplyStat(const StatEntry& e) {
    uint32_t& cur = StatBits(e.id);
    double a = StatNum(e.id, cur), b = StatNum(e.id, e.bits);
    if (e.rule == R_ADD) {
        b = std::clamp(b, 0.0, e.id < 82 ? 1e6 : 100000.0);
        cur = StatBitsOf(e.id, a + b);
        g_statBase[e.id] = StatBitsOf(e.id, StatNum(e.id, g_statBase[e.id]) + b);  // ours did not change: nothing goes back
        return;
    }
    if (e.rule == R_MAX && b > a) cur = e.bits;
    else if (e.rule == R_MIN && b > 0 && (a == 0 || b < a)) cur = e.bits;
    else if (e.rule == R_SET && !Net().IsHost()) cur = e.bits;
    g_statBase[e.id] = cur;
}

void HandleStatSync(uint8_t from, Reader& r) {
    uint8_t full = r.U8();
    std::vector<StatEntry> in(r.U8());
    for (StatEntry& e : in) e.id = r.U16(), e.rule = r.U8(), e.bits = r.U32();
    if (!r.Ok() || from == Net().MyId()) return;
    for (const StatEntry& e : in) {
        // only the listed stats with their own rule: the message comes from another game
        if (e.id > 342 || (e.id >= 82 && e.id < 120) || RuleOf(e.id) != e.rule || (e.rule == R_SET && from != Net().HostId()))
            continue;
        if (g_statQueue.size() < 2000) g_statQueue.push_back(e);
    }
    if (full == 1) g_statAnswer = true;
    LOGD("Shared stats: %zu from player %u%s", in.size(), from, full ? " (all records)" : "");
}

// every second, in the shared world (the partner: once its profile is on)
void StatTick(bool ready) {
    if (!ready) return;
    if (!g_statBased) {  // a load nobody's stats came from: taken as it is, then our records go out
        ForSharedStats([](uint16_t id, uint8_t) { g_statBase[id] = StatBits(id); });
        g_statBased = true;
        SendFullStats(1);
    }
    for (const StatEntry& e : g_statQueue) ApplyStat(e);
    g_statQueue.clear();
    if (g_statAnswer) g_statAnswer = false, SendFullStats(2);
    std::vector<StatEntry> out;
    ForSharedStats([&](uint16_t id, uint8_t rule) {
        uint32_t cur = StatBits(id), &base = g_statBase[id];
        if (cur == base || (rule == R_SET && !Net().IsHost())) return;
        if (rule != R_ADD) out.push_back({id, rule, cur});
        else if (double d = StatNum(id, cur) - StatNum(id, base); d > 0) out.push_back({id, rule, StatBitsOf(id, d)});
        base = cur;  // a counter that went down (a fare folded into the odd jobs' total) only moves the base
    });
    // many at once is a world or a profile nobody announced: taken as it is
    if (out.size() > 40) LOGI("Shared stats: %zu changed at once, taken as they are", out.size());
    else SendStats(0, out);
}

// The game the host plays: the server keeps the partners' profiles per game. A new game moved the old profiles aside, and
// the partner who came back to an older save with the host found nothing of it (01.11). The game of each save slot is in
// coop_games.ini next to the saves, a new game takes a new id.
uint32_t g_gameId = 0;     // 0: a save never saved with the mod (made before 0.3.3), the profiles kept before
bool g_newGame = false;    // this game's prologue was seen
uint64_t g_gameStartMs = 0;
uint32_t g_gameSent = 0;
bool g_gameSentOk = false;  // g_gameSent went to this session's server
int g_loadSlot = -1;        // the slot the game last loaded (CGenericGameStorage::SaveLoadSlot, 0-based), -1: none

std::wstring GamesPath() {
    std::wstring dir = core::UserFilesDir();
    return dir.empty() ? std::wstring() : dir + L"coop_games.ini";
}
uint32_t GameOfSlot(int slot) {
#ifdef __ANDROID__
    std::wstring path = GamesPath();
    if (slot >= 0 && !path.empty()) {
        Ini ini;
        if (ini.Load(path)) {
            std::string val = ini.Get("games", "slot" + std::to_string(slot + 1), "");
            return strtoul(val.c_str(), nullptr, 16);
        }
    }
    return 0;
#else
    wchar_t v[16] = L"";
    std::wstring path = GamesPath();
    if (slot >= 0 && !path.empty())
        GetPrivateProfileStringW(L"games", (L"slot" + std::to_wstring(slot + 1)).c_str(), L"", v, 16, path.c_str());
    return wcstoul(v, nullptr, 16);
#endif
}
void NoteSavedGame(int slot) {
#ifdef __ANDROID__
    std::wstring path = GamesPath();
    if (slot < 0 || path.empty()) return;
    char v[16];
    snprintf(v, sizeof(v), "%08X", g_gameId);
    Ini ini;
    ini.Load(path);
    ini.Set("games", "slot" + std::to_string(slot + 1), v);
    ini.Save(path);
#else
    std::wstring path = GamesPath();
    if (slot < 0 || path.empty()) return;
    wchar_t v[16];
    swprintf(v, 16, L"%08X", g_gameId);
    WritePrivateProfileStringW(L"games", (L"slot" + std::to_wstring(slot + 1)).c_str(), v, path.c_str());
#endif
}

// What was bought is the list the wardrobe goes by (HAS_PLAYER_BOUGHT_ITEM over each shop's stock). It is in the save, so
// each load of the host's world put the host's list here: the partner's wardrobe held the host's clothes and none of its
// own (04.11). The profile keeps it by key: shopping.dat is each game's. DE: keys are u32 at +0 of 24-byte entries
// (map_033_S4.tsv, CShopping::ms_keys; the same code on both builds), the flags a byte per item.
constexpr uint32_t kShopMax = 560;  // the size of both arrays
bool ShopRows() {
    return game::de::Has(Id::CShopping_ms_bHasBought) && game::de::Has(Id::CShopping_ms_keys) &&
           game::de::Has(Id::CShopping_ms_numBuyableItems);
}
uint32_t ShopItems() { return ShopRows() ? std::min(Ref<uint32_t>(DE(CShopping_ms_numBuyableItems)), kShopMax) : 0; }
#ifdef __ANDROID__  // a plain uint32[560] (CShopping::GetItemIndex `ldr w10,[x9,x0,lsl #2]`)
uint32_t ShopKey(uint32_t i) { return Ref<uint32_t>(DE(CShopping_ms_keys) + (uintptr_t)i * 4); }
#else
uint32_t ShopKey(uint32_t i) { return Ref<uint32_t>(DE(CShopping_ms_keys) + (uintptr_t)i * 24); }
#endif
uint8_t& Bought(uint32_t i) { return Ref<uint8_t>(DE(CShopping_ms_bHasBought) + i); }

std::vector<uint32_t> BoughtKeys() {
    std::vector<uint32_t> keys;
    for (uint32_t i = 0; i < ShopItems(); ++i)
        if (Bought(i)) keys.push_back(ShopKey(i));
    return keys;
}
void SetBought(const std::vector<uint32_t>& keys) {
    for (uint32_t i = 0; i < ShopItems(); ++i) Bought(i) = std::find(keys.begin(), keys.end(), ShopKey(i)) != keys.end();
}

// The list of the last game of its own, kept on disk as its look is
std::vector<uint32_t> g_ownBought;
std::wstring OwnBoughtPath() {
    std::wstring dir = core::UserFilesDir();
    return dir.empty() ? std::wstring() : dir + L"coop_own_bought.bin";
}

// A first visit, or a profile older than the list: what it bought in its own game comes along with its CJ. With no game of
// its own to go by the world's list stays. (1.0 also read it from the newest save and marked what the CJ wears as bought:
// DE keeps its saves to itself and its clothes keys are names, not shop keys.)
void BringOwnBought() {
    std::vector<uint32_t> keys = g_ownBought;
    std::vector<uint8_t> file;
    if (keys.empty() && ReadFileBytes(OwnBoughtPath(), file) && !file.empty() && file.size() % 4 == 0) {
        keys.resize(file.size() / 4);
        memcpy(keys.data(), file.data(), file.size());
    }
    if (!keys.empty()) SetBought(keys);
    LOGI("Bought items: %zu from its own game, %zu now", keys.size(), BoughtKeys().size());
}

std::vector<uint8_t> CaptureProfile() {
    CPlayerPed* me = FindPlayerPed(0);
    CPlayerInfo& info = PlayerInfos()[0];
    Writer w;
    w.U32(kProfileMagic);
    w.U16(kProfileVersion);
    w.I32(info.money);
    w.Bytes(StatsBlock().data(), kStatsSize);
    uint8_t clothes[kClothesSize];
    memcpy(clothes, me->ClothesDesc(), kClothesSize);
    MissionClothesUnder(clothes);  // a mask the host's mission put on is not the player's own
    PutDesc(w, clothes);
    w.U8(NUM_WEAPON_SLOTS);
    std::string guns;
    for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) {
        int type = me->Weapons()[i].type, ammo = me->Weapons()[i].ammoTotal;
        MissionWeaponUnder(type, ammo);  // a gun the host's mission gave is not the player's own
        w.U8((uint8_t)type);
        w.I32(ammo);
        if (type > 0) guns += " " + std::to_string(type) + "x" + std::to_string(ammo);
    }
    // a partner left with no weapons after a load (29.10): what the profile holds, said when it changes
    static std::string lastGuns = "-";
    if (guns != lastGuns) LOGI("Profile weapons:%s", guns.empty() ? " none" : guns.c_str()), lastGuns = guns;
    w.U8(me->FightingStyle());
    w.U8(info.maxHealth);
    w.U8(info.maxArmour);
    w.U8(info.notTired);
    w.U8(info.fastReload);
    w.U8(info.fireProof);
    w.U8(info.reward5);  // 1.0 m_bGetOutOfJailFree
    w.U8(info.reward6);  // m_bFreeHealthCare
    w.U8(LookIsOwn());
    w.U8(Field<uint8_t>(me, kAllowedMoves));  // the gym's moves
    std::vector<uint32_t> bought = BoughtKeys();
    w.U16((uint16_t)bought.size());
    for (uint32_t key : bought) w.U32(key);
    return w.Buffer();
}

struct Slot {
    uint8_t type;
    int32_t ammo;
};

void GiveWeapons(int h, const Slot* slots) {
    Cmd(0x048F).I(h).Run();  // REMOVE_ALL_CHAR_WEAPONS
    std::string guns;
    for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) {
        const Slot& s = slots[i];
        if (s.type == 0 || s.type > 46) continue;  // eWeaponType ends with the parachute
        int model = -1;
        Cmd(0x0781).I(s.type).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
        if (model > 0) LoadModelNow(model);
        Cmd(0x01B2).I(h).I(s.type).I(std::max(s.ammo, 1)).Run();  // GIVE_WEAPON_TO_CHAR
        guns += " " + std::to_string(s.type) + "x" + std::to_string(s.ammo);
    }
    LOGI("Profile weapons given:%s", guns.empty() ? " none" : guns.c_str());
    Cmd(0x01B9).I(h).I(0).Run();  // fists in hand
}

// What the partner carried when the host last saved. The profile is the partner's latest state and no save's: died after
// the save, it had nothing when the host loaded it, the host having its guns back (11c). The user's word, 04.11:
// only the weapons go back. On the partner's disk: the load may come days later. load: the host's load of that save.
constexpr uint32_t kSavedGunsMagic = 0x4E554753;  // "SGUN"
struct SavedGuns {
    uint32_t magic, game, load;
    Slot slots[NUM_WEAPON_SLOTS];
};
std::wstring SavedGunsPath() {
    std::wstring dir = core::UserFilesDir();
    return dir.empty() ? std::wstring() : dir + L"coop_saved_guns.bin";
}
uint32_t g_hostLoad = 0, g_hostLoadSent = 0;  // host: this load of its game, a new number each time
uint64_t g_hostLoadSentMs = 0;

bool ApplyProfile(const std::vector<uint8_t>& blob, bool& lookOwn, bool& boughtOwn) {
    Reader r(blob.data(), blob.size());
    if (r.U32() != kProfileMagic) return false;
    uint16_t version = r.U16();
    if (version < 1 || version > kProfileVersion) return false;
    int32_t money = r.I32();
    std::vector<uint8_t> stats = r.Bytes(kStatsSize);
    std::vector<uint8_t> clothes;  // empty: the keys of a profile before version 5 were this process's indices, no use
    if (version >= 5) GetDesc(r, clothes);
    else r.Bytes(kClothesSize);
    uint8_t n = r.U8();
    Slot slots[NUM_WEAPON_SLOTS] = {};
    for (int i = 0; i < n && i < NUM_WEAPON_SLOTS; ++i) slots[i] = {r.U8(), r.I32()};
    uint8_t fight = r.U8(), maxHealth = r.U8(), maxArmour = r.U8();
    uint8_t perks[5] = {};
    if (version >= 2)
        for (uint8_t& b : perks) b = r.U8();
    uint8_t own = version >= 3 ? r.U8() : 0;
    uint8_t moves = version >= 6 ? r.U8() : 0;
    std::vector<uint32_t> bought;
    uint32_t boughtCount = version >= 7 ? r.U16() : 0;
    if (boughtCount > kShopMax) return false;
    for (uint32_t i = 0; i < boughtCount; ++i) bought.push_back(r.U32());
    if (!r.Ok() || stats.size() != kStatsSize) return false;
    lookOwn = own != 0;
    boughtOwn = version >= 7;

    CPlayerPed* me = FindPlayerPed(0);
    CPlayerInfo& info = PlayerInfos()[0];
    int h = GetPedRef(me);
    info.money = info.displayMoney = money;
    std::vector<uint8_t> world = StatsBlock();
    SetStatsBlock(stats.data());
    for (const auto& range : kWorldStats)
        for (int id = range[0]; id <= range[1]; ++id)
            StatInts()[id - kStatIntFirst] = ((const uint32_t*)world.data())[id - kStatIntFirst];
    for (int id = 0; id < kWorldFloatStats; ++id)  // the story's progress floats
        StatFloats()[id] = ((const float*)(world.data() + kStatInts * 4))[id];
    if (!clothes.empty()) memcpy(me->ClothesDesc(), clothes.data(), kClothesSize);
    RebuildPlayer(me, false);  // body from the profile's fat/muscle stats
    GiveWeapons(h, slots);
    me->FightingStyle() = fight;
    if (version >= 6) Field<uint8_t>(me, kAllowedMoves) = moves;
    info.maxHealth = maxHealth;
    info.maxArmour = maxArmour;
    if (version >= 2) {  // the host's rewards came with its world: the partner has its own
        info.notTired = perks[0], info.fastReload = perks[1], info.fireProof = perks[2];
        info.reward5 = perks[3], info.reward6 = perks[4];
    }
    if (boughtOwn) SetBought(bought);
    return true;
}

struct RemoteLook {
    std::vector<uint8_t> desc;
    uint8_t style = 0, moves = 0;  // the gym's fighting style and moves (CPed +0xA2D, +0xA2E): the copy fights as its owner does
    int appliedTo = -1;  // handle of the ped it was last rebuilt on: a respawned ped can reuse the old one's address
};
std::map<uint8_t, RemoteLook> g_looks;


// The wire format is 1.0's (clothes, skin model, special character): skins are not ported to DE, the look is the clothes
void HandleLook(uint8_t from, Reader& r) {
    std::vector<uint8_t> desc;
    bool got = GetDesc(r, desc);
    r.U16();
    r.Str(16);
    uint8_t style = r.U8(), moves = r.U8();
    if (!got || !r.Ok() || from == Net().MyId()) return;
    RemoteLook& l = g_looks[from];
    if (l.style != style) LOGI("Player %d fights in style %d (moves %d)", from, style, moves);
    l.style = style;
    l.moves = moves;
    if (l.desc != desc) l.appliedTo = -1;
    l.desc = std::move(desc);
}

void HandleStats(uint8_t from, Reader& r) {
    std::vector<uint8_t> stats = r.Bytes(kStatsSize);
    if (!r.Ok() || stats.size() != kStatsSize || from == Net().MyId()) return;
    RemotePlayer* rp = Players::Instance().Get(from);
    if (!rp) return;
    if (rp->stats.size() == kStatsSize)  // a change of its stats (a skill, a stat of a mission), seen in the log once
        for (size_t i = 0; i < kStatInts; ++i)
            if (memcmp(&rp->stats[i * 4], &stats[i * 4], 4)) {
                LOGI("Stats of player %d changed: id %d = %d", from, (int)(i + kStatIntFirst), *(const int32_t*)&stats[i * 4]);
                break;
            }
    rp->stats = std::move(stats);
}

// the host's save (the game's save menu or autosave; not the private slot the session snapshots into)
#ifdef __ANDROID__  // the row is CGenericGameStorage::GTASerialize(int slot, bool save, bool): the third is passed on
using SaveLoadSlotFn = bool (*)(int, bool, bool);
#else
using SaveLoadSlotFn = bool (*)(int, bool);
#endif
SaveLoadSlotFn g_origSaveLoad = nullptr;
void PartnerSaved();
#ifdef __ANDROID__
bool HookSaveLoad(int slot, bool save, bool third) {
#else
bool HookSaveLoad(int slot, bool save) {
#endif
    bool own = slot != flow::kRedirectSlot && (!Net().Online() || Net().IsHost());  // a partner's save is the host's game
    if (own && !save) g_loadSlot = slot;
#ifdef __ANDROID__
    bool ok = g_origSaveLoad(slot, save, third);
#else
    bool ok = g_origSaveLoad(slot, save);
#endif
    if (ok && own && save) NoteSavedGame(slot);
    if (!ok || !save || slot == flow::kRedirectSlot || !Net().Online()) return ok;
    if (Net().IsHost()) {
        Net().Send(proto::CH_RELIABLE, Writer(proto::G_HOST_SAVED));
        flow::RequestFreshWorld();  // the server keeps the world as saved
        LOGI("The host saved its game: the partners save their profiles");
    } else {
        PartnerSaved();  // at a save point of his own game: his money, skills and look go to the host's server too
    }
    return ok;
}

class Progress : public Module {
public:
    const char* Name() const override { return "Progress"; }

    void OnInstallHooks() override {
        const Id need[] = {Id::CClothes_RebuildPlayer,
                           Id::CGenericGameStorage_SaveLoadSlot,
                           Id::CStats_StatTypesFloat,
                           Id::CStats_StatTypesInt,
                           Id::FName_FromString,
                           Id::FName_NamePool};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("Progress: address row #%d unresolved: progress sync is off", (int)id);
                return;
            }
        m_ready = true;
        mem::HookFn(DE(CGenericGameStorage_SaveLoadSlot), &HookSaveLoad, &g_origSaveLoad, "CGenericGameStorage::SaveLoadSlot");
        Net().onProfile = [](const std::vector<uint8_t>& blob, uint32_t game) {
            Progress& p = Instance();
            p.m_profileGame = game;
            // an empty profile after a real one, or during a prologue, in the same session (the first one of a session
            // is the newcomer's): the host began a new game, which this game is not in yet
            if (blob.empty() && p.m_profileReceived && (!p.m_profile.empty() || !flow::InHostWorld())) p.m_resetPending = true;
            p.m_profile = blob;
            p.m_profileReceived = true;
            p.m_applied = false;
        };
        Net().SetHandler(proto::G_PLAYER_LOOK, &HandleLook);
        Net().SetHandler(proto::G_PLAYER_STATS, &HandleStats);
        Net().SetHandler(proto::G_STAT_SYNC, &HandleStatSync);
        Net().SetHandler(proto::G_HOST_LOADED, [](uint8_t from, Reader& r) {
            uint32_t load = r.U32();
            if (r.Ok() && from == Net().HostId() && !Net().IsHost()) Instance().m_hostLoad = load;
        });
        Net().SetHandler(proto::G_HOST_SAVED, [](uint8_t from, Reader&) {
            if (from != Net().HostId() || Net().IsHost() || !Instance().m_applied || !core::IsPlayerReady()) return;
            Instance().SaveNow(true);
            Instance().KeepWeaponsOfSave();
            ui::TheChat().AddSystem(TR("Хост сохранил игру. Ваши деньги, навыки и внешность тоже сохранены.",
                                       "The host saved the game. Your money, skills and look are saved too."));
        });
    }

    void OnPeerResync(uint8_t) override { m_lookSentMs = m_statsSentMs = 0; }  // a newcomer gets look and stats at once
    void OnSessionStart() override {
        g_statBased = false;
        g_gameSentOk = false;
    }
    void OnPeerJoin(uint8_t) override { g_statBased = false; }  // the newcomer gets our records and skills

    void OnSessionEnd() override {
        m_hostLoad = m_loadChecked = 0;
        g_hostLoadSent = 0;
        m_profileReceived = m_applied = m_resetPending = m_reset = false;
        m_profile.clear();
        g_looks.clear();
        g_statBased = false;
        g_statQueue.clear();
    }
    void OnGameStarted() override {  // a new world: the partner's profile goes on top again
        m_applied = false;
        std::random_device load;
        do g_hostLoad = load();
        while (!g_hostLoad);
        g_statBased = false;
        g_foreignGame = Net().Online() && !Net().IsHost();
        g_gameId = GameOfSlot(g_loadSlot);  // the save loaded (-1: none, a new game)
        g_loadSlot = -1;
        g_newGame = false;
        g_gameStartMs = NowMs();
        if (m_resetPending && flow::InHostWorld()) m_reset = true, m_resetPending = false;  // the new game's world
    }

    void OnPostProcess() override {
        if (!m_ready) return;
        if (core::IsPlayerReady() && !g_foreignGame) {  // a game of its own: the look it brings along
            const auto* d = (const uint8_t*)FindPlayerPed(0)->ClothesDesc();
            bool clothes = g_ownLook.size() != kClothesSize || memcmp(g_ownLook.data(), d, sizeof g_givenKeys);
            g_ownLook.assign(d, d + kClothesSize);
            if (clothes && !OwnLookPath().empty()) {  // on a change of clothes (fat and muscle drift)
                Writer w;
                PutDesc(w, d);
                WriteFileBytes(OwnLookPath(), w.Buffer().data(), w.Buffer().size());
            }
            if (std::vector<uint32_t> bought = BoughtKeys(); bought != g_ownBought) {
                g_ownBought = std::move(bought);
                WriteFileBytes(OwnBoughtPath(), g_ownBought.data(), g_ownBought.size() * 4);
            }
        }
        // a new game runs its prologue from its first frames (the slot the game loaded last is no save of it)
        if (!g_newGame && NowMs() - g_gameStartMs < 10000 && core::IsPlayerReady() && core::InPrologue()) {
            g_newGame = true;
            std::random_device rd;
            do g_gameId = rd();
            while (!g_gameId);
            LOGI("A new game: game %08X", g_gameId);
        }
        if (!Net().Online() || !core::IsPlayerReady()) return;
        CPlayerPed* me = FindPlayerPed(0);
        uint64_t now = NowMs();
        if (Net().IsHost() && (g_newGame || now - g_gameStartMs > 5000) && (!g_gameSentOk || g_gameSent != g_gameId)) {
            Writer w(proto::C_GAME_ID);
            w.U32(g_gameId);
            Net().Send(proto::CH_RELIABLE, w);
            g_gameSent = g_gameId;
            g_gameSentOk = true;
            LOGI("The host plays game %08X: the partners get its profiles", g_gameId);
        }
        // again now and then: a partner who came later has it
        if (Net().IsHost() && !Net().Peers().empty() && (g_hostLoadSent != g_hostLoad || now - g_hostLoadSentMs >= 15000)) {
            Writer w(proto::G_HOST_LOADED);
            w.U32(g_hostLoad);
            Net().Send(proto::CH_RELIABLE, w);
            g_hostLoadSent = g_hostLoad;
            g_hostLoadSentMs = now;
        }

        // only in the host's world: a game of its own (joined from single player, waiting) or an old world during a
        // new game's prologue is no profile, it would have gone to the server as one
        bool hostWorld = flow::InHostWorld();
        if (!Net().IsHost() && hostWorld && m_profileReceived && !m_applied && !m_resetPending) {
            m_applied = true;
            bool own = false, boughtOwn = false;
            // The host's new game: a new CJ for the partner too, in the clothes and body the game starts with. The look of
            // its own single player game went on as on a first visit, and the old CJ came into the new game (31.10).
            bool fresh = m_profile.empty() && (m_reset || flow::IsFollower());
            if (m_profile.empty()) {
                ui::TheChat().AddSystem(fresh ? TR("Хост начал новую игру. Деньги, оружие, навыки и внешность у вас тоже начинаются заново.",
                                                   "The host started a new game. Your money, weapons, skills and look start over too.")
                                              : TR("Вы здесь впервые. Дальше деньги, навыки и внешность у вас будут свои.",
                                                   "You are here for the first time. From now on your money, skills and look "
                                                   "are your own."));
                m_reset = false;
            } else if (ApplyProfile(m_profile, own, boughtOwn)) {
                LOGI("Profile applied (%zu bytes)", m_profile.size());
                ui::TheChat().AddSystem(TR("Загружены ваши деньги, навыки и внешность.", "Your money, skills and look are loaded."));
            } else {
                LOGW("Profile rejected (bad format), starting from the world's state");
            }
            g_lookOwn = own || (!fresh && WearOwnLook(m_profile.empty()));
            if (!g_lookOwn) memcpy(g_givenKeys, me->ClothesDesc(), sizeof g_givenKeys);
            if (!boughtOwn && !fresh) BringOwnBought();
            m_saved = m_profile;
            m_lastSaveMs = now;
            g_statBased = false;  // the profile's stats are ours: the shared ones start from them
        }

        if (!Net().IsHost() && hostWorld && m_applied && m_hostLoad != m_loadChecked && !me->InVehicle() && me->Health() > 0.0f &&
            !HostMissionRecent(0)) {
            m_loadChecked = m_hostLoad;
            BackToWeaponsOfSave();
        }

        // look for the other game: at once when it changes (a changing room's items came by a check a second, in bursts
        // with some left out, #21), and every 10 s for late joiners
        {
            std::vector<uint8_t> desc((uint8_t*)me->ClothesDesc(), (uint8_t*)me->ClothesDesc() + kClothesSize);
            uint16_t fight = me->FightingStyle() | Field<uint8_t>(me, kAllowedMoves) << 8;
            bool changed = desc != m_sentLook || fight != m_sentFight;
            if (changed && !m_sentLook.empty()) m_lookChangedMs = now;
            if ((changed && now - m_lookSentMs >= 200) || now - m_lookSentMs > 10000) {
                Writer w(proto::G_PLAYER_LOOK);
                PutDesc(w, desc.data());
                w.U16(0);
                w.Str(std::string(), 16);
                w.U8((uint8_t)fight);
                w.U8((uint8_t)(fight >> 8));
                Net().Send(proto::CH_RELIABLE, w);
                const auto* cd = (const CPedClothesDesc*)desc.data();
                LOGI("Look sent: torso '%s' key %08X, head '%s' key %08X", KeyName((uint32_t)cd->textureKeys[0]).c_str(),
                     (uint32_t)cd->textureKeys[0], KeyName((uint32_t)cd->textureKeys[1]).c_str(), (uint32_t)cd->textureKeys[1]);
                m_sentLook = std::move(desc);
                m_sentFight = fight;
                m_lookSentMs = now;
            }
        }
        // stats: on change (3 s apart at most) and every 10 s
        if (now - m_lastLookMs >= 1000) {
            m_lastLookMs = now;
            StatTick(Net().IsHost() ? flow::InSharedWorld() && !Net().Peers().empty() : hostWorld && m_applied);
            std::vector<uint8_t> stats = StatsBlock();
            if ((stats != m_sentStats && now - m_statsSentMs > 3000) || now - m_statsSentMs > 10000) {
                Writer w(proto::G_PLAYER_STATS);
                w.Bytes(stats.data(), stats.size());
                Net().Send(proto::CH_RELIABLE, w);
                m_sentStats = std::move(stats);
                m_statsSentMs = now;
            }
        }

        // remote looks: rebuild the remote ped once per new description (on foot: the rebuild swaps its clump)
        for (auto& [id, l] : g_looks) {
            RemotePlayer* rp = Players::Instance().Get(id);
            if (rp && rp->ped && l.style) rp->ped->FightingStyle() = l.style, Field<uint8_t>(rp->ped, kAllowedMoves) = l.moves;
            if (!rp || !rp->ped || (rp->pedHandle == l.appliedTo && !rp->lookStale) || rp->ped->InVehicle()) continue;
            memcpy(rp->ped->ClothesDesc(), l.desc.data(), kClothesSize);
            MuscleFrom muscle(rp->ped->ClothesDesc());
            CPlayerInfo& slot = PlayerInfos()[1];  // the rebuild walks CWorld::Players[1]: null there it crashes (see Players.cpp)
            CPlayerPed* saved = slot.ped;
            slot.ped = rp->ped;
            RebuildPlayer(rp->ped, true);  // fat/muscle from the description, not from our stats
            slot.ped = saved;
            l.appliedTo = rp->pedHandle;
            rp->lookStale = false;
            const auto* cd = rp->ped->ClothesDesc();
            LOGI("Look of player %d applied: torso '%s' key %08X, head '%s' key %08X", id, KeyName((uint32_t)cd->textureKeys[0]).c_str(),
                 (uint32_t)cd->textureKeys[0], KeyName((uint32_t)cd->textureKeys[1]).c_str(), (uint32_t)cd->textureKeys[1]);
        }

        // the partner's profile goes to the server when it changed (checked every 30 s), and 3 s after a new look settled
        // (bought clothes, a haircut): the host's world, reloaded at the next mission's marker, took the purchase back (#21)
        bool lookToSave = !Net().IsHost() && m_lookChangedMs > m_lastSaveMs && now - m_lookChangedMs >= 3000;
        if ((now - m_lastSaveMs >= 30000 || lookToSave) && hostWorld) SaveNow();
    }

    // the host saved: what we carry now is what its load brings back. Dead, we carry nothing we had: the last save's stay.
    void KeepWeaponsOfSave() {
        CPlayerPed* me = FindPlayerPed(0);
        std::wstring path = SavedGunsPath();
        if (!me || me->Health() <= 0.0f || path.empty()) return;
        SavedGuns s{kSavedGunsMagic, m_profileGame, m_hostLoad, {}};
        for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) {
            int type = me->Weapons()[i].type, ammo = me->Weapons()[i].ammoTotal;
            MissionWeaponUnder(type, ammo);  // a gun the host's mission gave is not the player's own
            s.slots[i] = {(uint8_t)type, ammo};
        }
        WriteFileBytes(path, &s, sizeof s);
    }

    // the host's game was loaded anew since that save (reconnecting to the same load changes nothing)
    void BackToWeaponsOfSave() {
        std::wstring path = SavedGunsPath();
        std::vector<uint8_t> bytes;
        SavedGuns s;
        bool read = !path.empty() && ReadFileBytes(path, bytes) && bytes.size() == sizeof s;
        if (read) memcpy(&s, bytes.data(), sizeof s);
        // No save of the host seen in this game (it saved before we came): what we came with is the nearest to it. With
        // nothing kept a death and the host's load gave nothing back.
        if (!read || s.magic != kSavedGunsMagic || s.game != m_profileGame) return KeepWeaponsOfSave();
        if (s.load == m_hostLoad) return;
        s.load = m_hostLoad;
        WriteFileBytes(path, &s, sizeof s);
        GiveWeapons(GetPedRef(FindPlayerPed(0)), s.slots);
        SaveNow(true);
        ui::TheChat().AddSystem(TR("Хост загрузил игру. Ваше оружие снова как при его сохранении.",
                                   "The host loaded a game. Your weapons are back as they were at that save."));
    }

    void SaveNow(bool always = false) {
        if (!m_ready || !Net().Online() || Net().IsHost() || !m_applied || !core::IsPlayerReady() || !flow::InHostWorld()) return;
        m_lastSaveMs = NowMs();
        std::vector<uint8_t> blob = CaptureProfile();
        if (blob == m_saved && !always) return;
        Writer w(proto::C_PROFILE_SAVE);
        w.Bytes(blob.data(), blob.size());
        w.U32(m_profileGame);
        Net().Send(proto::CH_RELIABLE, w);
        m_saved = std::move(blob);
        m_profile = m_saved;  // a reload of the world re-applies the latest state
        LOGI("Profile saved (%zu bytes)", m_saved.size());
    }

    static Progress& Instance() {
        static Progress p;
        return p;
    }

private:
    std::vector<uint8_t> m_profile, m_saved, m_sentLook, m_sentStats;
    bool m_ready = false;
    bool m_profileReceived = false, m_applied = false;
    bool m_resetPending = false, m_reset = false;  // a new game emptied the profile: applied in the next world
    uint64_t m_lastSaveMs = 0, m_lastLookMs = 0, m_lookSentMs = 0, m_statsSentMs = 0;
    uint16_t m_sentFight = 0;
    uint64_t m_lookChangedMs = 0;  // our look last changed
    uint32_t m_profileGame = 0;  // the host's game the profile is of: the server drops a save made for another
    uint32_t m_hostLoad = 0, m_loadChecked = 0;  // the host's load of its game (G_HOST_LOADED), and the one looked at
};

void PartnerSaved() {
    if (!flow::InHostWorld()) return;
    Progress::Instance().SaveNow(true);
    ui::TheChat().AddSystem(TR("Ваши деньги, навыки и внешность сохранены и у хоста.",
                               "Your money, skills and look are saved on the host's side too."));
}

struct Reg {
    Reg() { core::RegisterModule(&Progress::Instance()); }
} g_reg;
}  // namespace

void SaveProfileNow() { Progress::Instance().SaveNow(); }

}  // namespace coop
