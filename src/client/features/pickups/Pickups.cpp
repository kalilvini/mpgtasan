// Pickups both players see. Both games start from the same save, so their pickups match by model and place (the
// position is stored in eighths of a metre). What one player takes goes in the other game too:
//  * a pickup that comes back (weapons, health, armour on the street) is gone there for the same time;
//  * one that does not is removed and recorded as collected, so a script waiting for it (the host's mission) goes on;
//    a horseshoe or an oyster is counted there as well (the engine counts those, not the scripts);
//  * a snapshot photographed here counts there, an asset's takings collected here are gone there;
// Pickups that appear in one game only are announced: the loot of a ped killed here, a dropped jetpack, the pickups of
// the host's mission. Pickups of the scripts both games run (the street weapons, the collectibles) are not, and neither
// are save disks, info icons and houses for sale, whose scripts react in each game (houses go through Property.cpp).
// A spray tag painted here is painted there (see "spray tags").
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "entities/session/Flow.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

// DE: CPickups::aPickUps[620], 0x24 bytes (packed, the object pointer is 8 bytes): +0 revenue, +4 object, +0xC ammo/money,
// +0x10 regeneration time, +0x14 int16 x/y/z (eighths of a metre), +0x1A money per day, +0x1C model, +0x1E reference
// index, +0x20 type, +0x21 flags (1 disabled, 2 empty)
constexpr int kNumPickups = 620;
constexpr uintptr_t kPickupSize = 0x24;
enum : uint8_t {
    PU_ON_STREET = 2, PU_ONCE = 3, PU_ONCE_TIMEOUT = 4, PU_ONCE_TIMEOUT_SLOW = 5, PU_MONEY = 8, PU_ON_STREET_SLOW = 15,
    PU_ASSET_REVENUE = 16, PU_MONEY_DOESNTDISAPPEAR = 19, PU_SNAPSHOT = 20, PU_ONCE_FOR_MISSION = 22,
};
enum : uint8_t { EV_TAKEN = 1, EV_TAKINGS = 2, EV_PHOTOGRAPHED = 3, EV_TAG = 4, EV_STATE = 5, EV_TAG_AREA = 6, EV_GONE = 7 };
constexpr int kModelInfo = 1239, kModelSave = 1277;  // info icon, save disk

uintptr_t Pickup(int i) { return DE(CPickups_aPickUps) + (uintptr_t)i * kPickupSize; }
uint8_t& Type(uintptr_t p) { return Ref<uint8_t>(p + 0x20); }
int16_t Model(uintptr_t p) { return Ref<int16_t>(p + 0x1C); }
int16_t* Pos(uintptr_t p) { return &Ref<int16_t>(p + 0x14); }
int16_t ModelIndexVar(uintptr_t a) { return Ref<int16_t>(a); }  // CModelInfo MI_* variables

bool g_applying = false;               // this module creates or takes a pickup itself
std::vector<int> g_announced;          // handles of pickups announced from here (for a restarted partner)

bool Shared(uint8_t type, int model) {
    switch (type) {
    case PU_ON_STREET: case PU_ONCE: case PU_ONCE_TIMEOUT: case PU_ONCE_TIMEOUT_SLOW: case PU_MONEY:
    case PU_ON_STREET_SLOW: case PU_ASSET_REVENUE: case PU_MONEY_DOESNTDISAPPEAR: case PU_ONCE_FOR_MISSION:
        return model != kModelInfo && model != kModelSave;
    }
    return false;
}

// the local pickup matching one of the other game (same model, within 1.5 m), or -1
int Find(int model, const int16_t* pos, uint8_t type) {
    int best = -1, bestDist = 13;
    for (int i = 0; i < kNumPickups; ++i) {
        uintptr_t p = Pickup(i);
        if (!Type(p) || Model(p) != model || (Type(p) == PU_SNAPSHOT) != (type == PU_SNAPSHOT)) continue;
        int16_t* q = Pos(p);
        int d = std::max({std::abs(q[0] - pos[0]), std::abs(q[1] - pos[1]), std::abs(q[2] - pos[2])});
        if (d < bestDist) best = i, bestDist = d;
    }
    return best;
}

void SendEvent(uint8_t what, uintptr_t p, uint8_t type) {
    Writer w(proto::G_PICKUP_EVENT);
    w.U8(what);
    w.U16((uint16_t)Model(p));
    for (int k = 0; k < 3; ++k) w.I16(Pos(p)[k]);
    w.U8(type);
    Net().Send(proto::CH_RELIABLE, w);
}

// ---------------------------------------------------------------- this game's player takes a pickup
using PickupUpdateFn = bool (*)(void*, CPlayerPed*, CVehicle*, int);
PickupUpdateFn g_origPickupUpdate = nullptr;
bool HookPickupUpdate(void* pickup, CPlayerPed* player, CVehicle* veh, int playerId) {
    auto p = (uintptr_t)pickup;
    uint8_t type = Type(p);
    float takings = Ref<float>(p);
    uint8_t before[kPickupSize];
    memcpy(before, pickup, sizeof(before));  // Remove() clears the type and the object
    bool taken = g_origPickupUpdate(pickup, player, veh, playerId);
    if (!flow::InSharedWorld() || g_applying || player != FindPlayerPed(0) || !Shared(type, Model((uintptr_t)before)))
        return taken;
    if (taken) {
        SendEvent(EV_TAKEN, (uintptr_t)before, type);
    } else if (type == PU_ASSET_REVENUE && takings >= 10.0f && Ref<float>(p) == 0.0f) {
        SendEvent(EV_TAKINGS, p, type);
    }
    return taken;
}

// a snapshot photographed here (CPickups::PictureTaken removes it without recording)
using PictureFn = int64_t (*)();
PictureFn g_origPictureTaken = nullptr;
int64_t HookPictureTaken() {
    std::vector<std::pair<int, std::vector<uint8_t>>> snapshots;
    for (int i = 0; i < kNumPickups; ++i)
        if (Type(Pickup(i)) == PU_SNAPSHOT)
            snapshots.emplace_back(i, std::vector<uint8_t>((uint8_t*)Pickup(i), (uint8_t*)Pickup(i) + kPickupSize));
    int64_t r = g_origPictureTaken();
    if (!flow::InSharedWorld()) return r;
    for (auto& [i, bytes] : snapshots)
        if (Type(Pickup(i)) != PU_SNAPSHOT) SendEvent(EV_PHOTOGRAPHED, (uintptr_t)bytes.data(), PU_SNAPSHOT);
    return r;
}

// ---------------------------------------------------------------- spray tags
// DE: CTagManager::ms_tagDesc[100], 0x10 B each {CEntity* tag, u8 alpha, pad}; the row points at the first alpha (+8). Above
// 228 a tag counts as sprayed. CWorld::SprayPaintWorld has CTagManager::SetAlpha inlined (it stores the alpha byte and
// recounts ms_numTagged itself), so a tag painted here is seen by its alpha byte going over 228. The others find the tag
// by its place (the order of the tag table follows the streaming), store the alpha and let SetAlpha(tag) show it.
constexpr int kMaxTags = 100;
bool g_tags = false;                    // the rows are resolved
bool g_tagsSeen = false;                // g_tagSeen holds the current world's alphas
uint8_t g_tagSeen[kMaxTags] = {};       // the alphas as last polled
uint8_t& TagAlpha(int i) { return Ref<uint8_t>(DE(CTagManager_ms_tagDesc) + (uintptr_t)i * 16); }
CEntity* TagEntity(int i) { return Ref<CEntity*>(DE(CTagManager_ms_tagDesc) - 8 + (uintptr_t)i * 16); }
int NumTags() { return std::min(Ref<int32_t>(DE(CTagManager_ms_numTags)), kMaxTags); }

void SetTag(int i, uint8_t alpha) {  // what SprayPaintWorld does to a tag
    TagAlpha(i) = alpha;
#ifdef __ANDROID__  // CTagManager::SetAlpha(CEntity*, uchar)
    Call<void>(DE(CTagManager_SetAlpha), (void*)TagEntity(i), alpha);
#else
    Call<void>(DE(CTagManager_SetAlpha), (void*)TagEntity(i));
#endif
    int n = 0;
    for (int k = 0; k < NumTags(); ++k) n += TagAlpha(k) > 228;
    Ref<int32_t>(DE(CTagManager_ms_numTagged)) = n;
}

// "Tagging Up Turf" wipes each pair of its tags as it gets to them (SET_TAG_STATUS_IN_AREA 0), and wiped what the
// partner had sprayed there already: one player sprayed the next tags while the host's mission was still at the first,
// and the tag was gone again, the tags' count one less (a player's comment, 02.11). A tag the partner sprays while the
// host's story mission runs stays sprayed through the mission's wipes, in both games, until that mission ends.
std::vector<CVector> g_partnerTags;
bool HostStoryRuns() {
    if (!Net().Online()) return false;
    if (!Net().IsHost()) return !HostMissionName().empty();
    void* mission = RunningMission();
    return mission && StoryMission(mission);
}
void KeepPartnerTags() {
    int kept = 0;
    for (int i = 0, n = NumTags(); i < n; ++i) {
        CEntity* tag = TagEntity(i);
        if (!tag || TagAlpha(i) > 228) continue;
        for (const CVector& v : g_partnerTags)
            if ((tag->GetPosition() - v).Length() < 1.0f) {
                SetTag(i, 255);
                g_tagSeen[i] = 255;
                ++kept;
                break;
            }
    }
    if (!kept) return;
    LOGI("The mission's wipe left %d tag(s) the partner had sprayed", kept);
}
void SendTag(int i, uint8_t alpha) {
    CVector pos = TagEntity(i)->GetPosition();
    Writer w(proto::G_PICKUP_EVENT);


    w.U8(EV_TAG);
    w.Vec({pos.x, pos.y, pos.z});
    w.U8(alpha);
    Net().Send(proto::CH_RELIABLE, w);
    if (!Net().IsHost() && HostStoryRuns()) g_partnerTags.push_back(pos);
    LOGI("Tag %d painted here (alpha %d)", i, alpha);
}

void HandleTag(uint8_t from, Reader& r) {
    Vec3 v = r.Vec();
    uint8_t alpha = r.U8();
    if (!r.Ok() || !g_tags || !core::IsPlayerReady() || !flow::InSharedWorld() || alpha <= 228) return;
    for (int i = 0; i < NumTags(); ++i) {
        CEntity* tag = TagEntity(i);
        if (!tag || (tag->GetPosition() - CVector{v.x, v.y, v.z}).Length() > 1.0f) continue;
        if (Net().IsHost() && HostStoryRuns()) g_partnerTags.push_back(tag->GetPosition());
        if (TagAlpha(i) > 228) continue;

        uint8_t was = TagAlpha(i);
        SetTag(i, alpha);
        LOGI("Tag %d painted by player %d (alpha %d -> %d), tagged %d", i, from, was, alpha, Ref<int32_t>(DE(CTagManager_ms_numTagged)));
        g_tagSeen[i] = alpha;  // not ours to send again
        return;
    }
}

// ---------------------------------------------------------------- pickups that appear in one game only
using GenerateFn = int64_t (*)(const float*, int16_t, uint8_t, uint32_t, uint16_t, uint8_t, const char*);
#ifdef __ANDROID__  // GenerateNewOne(CVector, uint, uchar, uint, uint, bool, char*): the position by value in s0..s2
using GenerateAbiFn = int64_t (*)(CVector, uint32_t, uint8_t, uint32_t, uint32_t, bool, const char*);
GenerateAbiFn g_origGenerateAbi = nullptr;
int64_t CallGenerate(const float* p, int16_t model, uint8_t type, uint32_t ammo, uint16_t perDay, uint8_t empty, const char* msg) {
    return g_origGenerateAbi({p[0], p[1], p[2]}, (uint32_t)model, type, ammo, perDay, empty != 0, msg);
}
GenerateFn g_origGenerate = &CallGenerate;
#else
GenerateFn g_origGenerate = nullptr;
#endif
bool Announced(int type, int model) {
    if (g_applying || !flow::InSharedWorld() || !core::IsPlayerReady() || PlayerInFocus() != 0) return false;  // the remote
    if (!Shared((uint8_t)type, model)) return false;                                  // player's drops are its game's
    if (void* script = CurrentScript())  // a script: only the host's mission is not run by both games, and Big Smoke's courier
        return Net().IsHost() && ((Field<uint8_t>(script, 0x12C) && HostReplicating()) || CourierThread(script));  // DE: CRunningScript::m_bIsMission
    return true;  // the engine: loot, a dropped jetpack, gang war rewards
}
void SendCreate(uintptr_t p) {
    Writer w(proto::G_PICKUP_CREATE);
    w.U16((uint16_t)Model(p));
    for (int k = 0; k < 3; ++k) w.I16(Pos(p)[k]);
    w.U8(Type(p));
    w.U32(Ref<uint32_t>(p + 0x0C));  // ammo, money
    w.U16(Ref<uint16_t>(p + 0x1A));  // money per day
    w.U8(Ref<uint8_t>(p + 0x21) & 2);  // empty
    Net().Send(proto::CH_RELIABLE, w);
}
int64_t HookGenerateNewOne(const float* pos, int16_t model, uint8_t type, uint32_t ammo, uint16_t moneyPerDay, uint8_t isEmpty,
                           const char* message) {
    int handle = (int)g_origGenerate(pos, model, type, ammo, moneyPerDay, isEmpty, message);
    if (handle >= 0 && Announced(type, (int)model)) {
        SendCreate(Pickup(handle & 0xFFFF));
        g_announced.push_back(handle);
    }
    return handle;
}
#ifdef __ANDROID__
int64_t HookGenerateNewOneAbi(CVector pos, uint32_t model, uint8_t type, uint32_t ammo, uint32_t perDay, bool empty, const char* msg) {
    const float p[3] = {pos.x, pos.y, pos.z};
    return HookGenerateNewOne(p, (int16_t)model, type, ammo, (uint16_t)perDay, empty, msg);
}
#endif

// The host's courier script takes its package's pickup away (laid on the ground anew, or the courier's end): the
// partners' copy goes as well. A mission's pickup stays there as before. DE: RemovePickUp is inlined in the REMOVE_PICKUP
// opcode, so CPickup::Remove (which it calls) is hooked: the pickup's index is its handle's low word.
using RemovePickUpFn = void (*)(void*);
RemovePickUpFn g_origRemovePickUp = nullptr;
void HookRemovePickUp(void* pickup) {
    int i = (int)(((uintptr_t)pickup - Pickup(0)) / kPickupSize);
    bool tell = i >= 0 && i < kNumPickups && Net().Online() && Net().IsHost() && CourierThread(CurrentScript()) &&
                std::any_of(g_announced.begin(), g_announced.end(), [i](int h) { return (h & 0xFFFF) == i; });
    int16_t pos[3] = {};
    uint16_t model = 0;
    if (tell) {
        uintptr_t p = Pickup(i);
        for (int k = 0; k < 3; ++k) pos[k] = Pos(p)[k];
        model = (uint16_t)Model(p);
    }
    g_origRemovePickUp(pickup);
    if (!tell) return;
    Writer w(proto::G_PICKUP_EVENT);
    w.U8(EV_GONE);
    w.U16(model);
    for (int16_t c : pos) w.I16(c);
    Net().Send(proto::CH_RELIABLE, w);
}

// ---------------------------------------------------------------- the other game's player took one
void Take(int i, uint8_t type) {
    uintptr_t p = Pickup(i);
    if (type == PU_ON_STREET || type == PU_ON_STREET_SLOW) {
        // as if taken here: back after the same time (CPickup::Update)
        if (Ref<uint8_t>(p + 0x21) & 1) return;
        uint32_t wait = type == PU_ON_STREET ? 30000 : Model(p) == ModelIndexVar(DE(CModelInfo_MI_BRIBE)) ? 300000 : 360000;  // bribe
        Ref<uint32_t>(p + 0x10) = TimeMs() + wait;
        Call<void>(DE(CPickup_GetRidOfObjects), (void*)p);
        Ref<uint8_t>(p + 0x21) |= 1;
        return;
    }
    // The other player's find counts here too, as CPickups::PickedUpHorseShoe / PickedUpOyster count it (its luck share
    // of all of them for a horseshoe). The $100, the $100 000 for the last one and the message are the finder's: this
    // game paid them as well.
    int model = Model(p);
    if (model == ModelIndexVar(DE(CModelInfo_MI_HORSESHOE))) {
        Call<void>(DE(CStats_IncrementStat), (uint16_t)241, 1.0f);  // horseshoes collected
        float all = (float)Ref<int32_t>(DE(CStats_StatTypesInt) + 4 * 242);  // DE: int stat 242, all of them
        Call<void>(DE(CStats_IncrementStat), (uint16_t)233, 1000.0f / std::max(all, 1.0f));  // luck
    } else if (model == ModelIndexVar(DE(CModelInfo_MI_OYSTER))) {
        Call<void>(DE(CStats_IncrementStat), (uint16_t)243, 1.0f);  // oysters collected
    }
    Call<void>(DE(CPickup_Remove), (void*)p);
    Call<void>(DE(CPickups_AddToCollectedPickupsArray), i);  // HAS_PICKUP_BEEN_COLLECTED
}

// a horseshoe, an oyster or a snapshot: the collectibles of the world
bool Collectible(uintptr_t p) {
    int model = Model(p);
    return Type(p) == PU_SNAPSHOT || model == ModelIndexVar(DE(CModelInfo_MI_HORSESHOE)) || model == ModelIndexVar(DE(CModelInfo_MI_OYSTER));
}

// host: the world as it is now, for a partner whose game (re)started: the painted tags and the collectibles still lying
// there. Its world save can be older (no save during a mission or a ride), and only the live events had said the rest:
// after a rejoin the partner's tags were unpainted and the oysters and snapshots back.
void SendState() {
    Writer w(proto::G_PICKUP_EVENT);
    w.U8(EV_STATE);
    std::vector<CVector> painted;
    for (int i = 0; i < NumTags(); ++i)
        if (TagEntity(i) && TagAlpha(i) > 228) painted.push_back(TagEntity(i)->GetPosition());
    w.U8((uint8_t)painted.size());
    for (const CVector& v : painted) w.Vec({v.x, v.y, v.z});
    std::vector<int> present;
    for (int i = 0; i < kNumPickups; ++i)
        if (Type(Pickup(i)) && Collectible(Pickup(i))) present.push_back(i);
    w.U16((uint16_t)present.size());
    for (int i : present) {
        w.U16((uint16_t)Model(Pickup(i)));
        for (int k = 0; k < 3; ++k) w.I16(Pos(Pickup(i))[k]);
    }
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("World state for a restarted partner: %zu tags painted, %zu collectibles left", painted.size(), present.size());
}

void ApplyState(Reader& r) {
    std::vector<CVector> painted(r.U8());
    for (CVector& v : painted) {
        Vec3 p = r.Vec();
        v = {p.x, p.y, p.z};
    }
    struct Left {
        int model;
        int16_t pos[3];
    };
    std::vector<Left> left(std::min<int>(r.U16(), kNumPickups));
    for (Left& l : left) {
        l.model = r.U16();
        for (auto& c : l.pos) c = r.I16();
    }
    if (!r.Ok()) return;
    int tags = 0, gone = 0;
    for (int i = 0; i < NumTags(); ++i) {
        CEntity* tag = TagEntity(i);
        if (!tag || TagAlpha(i) > 228) continue;
        for (const CVector& v : painted)
            if ((tag->GetPosition() - v).Length() < 1.0f) {
                SetTag(i, 255);  // quietly: the stat and the sound are the sprayer's
                g_tagSeen[i] = 255;  // not ours to send again
                ++tags;
                break;
            }
    }
    for (int i = 0; i < kNumPickups; ++i) {
        uintptr_t p = Pickup(i);
        if (!Type(p) || !Collectible(p)) continue;
        bool there = false;
        for (const Left& l : left) {
            const int16_t* q = Pos(p);
            there = there || (l.model == Model(p) && std::max({std::abs(q[0] - l.pos[0]), std::abs(q[1] - l.pos[1]), std::abs(q[2] - l.pos[2])}) < 13);
        }
        if (there) continue;
        Call<void>(DE(CPickup_Remove), (void*)p);  // found in the host's world (its finder's stats counted it)
        ++gone;
    }
    LOGI("The host's world as it is now: %d tags painted, %d collectibles gone here", tags, gone);
}

// The host's mission wipes or paints the tags of an area (SET_TAG_STATUS_IN_AREA: "Tagging Up Turf" cleans its own): the
// partner's stayed painted, it could not spray them, and the mission waited for tags it never got.
using AlphaInAreaFn = void (*)(const float*, uint8_t);
AlphaInAreaFn g_origAlphaInArea = nullptr;
void HookSetAlphaInArea(const float* rect, uint8_t alpha) {
    g_origAlphaInArea(rect, alpha);
    if (!Net().Online() || !Net().IsHost() || !StoryMission(CurrentScript())) return;
    if (!alpha && !g_partnerTags.empty()) KeepPartnerTags();
    if (!HostReplicating()) return;

    Writer w(proto::G_PICKUP_EVENT);
    w.U8(EV_TAG_AREA);
    for (int k = 0; k < 4; ++k) w.F32(rect[k]);
    w.U8(alpha);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("The mission sets the tags in %.0f,%.0f .. %.0f,%.0f to %u: sent", rect[0], rect[1], rect[2], rect[3], alpha);
}

void HandleEvent(uint8_t from, Reader& r) {
    uint8_t what = r.U8();
    if (what == EV_STATE || what == EV_TAG_AREA) {
        if (from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InSharedWorld() || !g_tags) return;
        if (what == EV_STATE) return ApplyState(r);
        float rect[4];
        for (float& f : rect) f = r.F32();
        uint8_t alpha = r.U8();
        if (!r.Ok() || !g_origAlphaInArea) return;
        g_origAlphaInArea(rect, alpha);
        LOGI("The host's mission set the tags in %.0f,%.0f .. %.0f,%.0f to %u: here too", rect[0], rect[1], rect[2], rect[3], alpha);
        if (!alpha) KeepPartnerTags();
        return;

    }
    if (what == EV_GONE) {
        uint16_t model = r.U16();
        int16_t pos[3];
        for (int16_t& c : pos) c = r.I16();
        if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady()) return;
        for (int i = 0; i < kNumPickups; ++i) {
            uintptr_t p = Pickup(i);
            const int16_t* q = Pos(p);
            if (!Type(p) || Model(p) != model || std::max({std::abs(q[0] - pos[0]), std::abs(q[1] - pos[1]), std::abs(q[2] - pos[2])}) >= 13)
                continue;
            g_applying = true;
            Call<void>(DE(CPickup_Remove), (void*)p);
            g_applying = false;
            LOGD("The host's courier took its pickup %d away: here too", model);
        }
        return;
    }
    if (what == EV_TAG) return HandleTag(from, r);
    int model = r.U16();
    int16_t pos[3];
    for (auto& c : pos) c = r.I16();
    uint8_t type = r.U8();
    if (!r.Ok() || !core::IsPlayerReady() || !flow::InSharedWorld()) return;
    int i = Find(model, pos, type);
    if (i < 0) return;
    uintptr_t p = Pickup(i);
    g_applying = true;
    if (what == EV_TAKINGS) {
        Ref<float>(p) = 0.0f;
    } else if (what == EV_PHOTOGRAPHED) {
        Call<void>(DE(CPickup_Remove), (void*)p);
        Call<void>(DE(CStats_IncrementStat), (uint16_t)231, 1.0f);  // snapshots taken
    } else {
        uint8_t kind = Type(p);
        int ammo = Ref<int32_t>(p + 0x0C);  // DE: ammo at +0x0C
        Take(i, kind);
        // A one-off weapon of the host's mission goes to both: the plane of "Stowaway" has one parachute, "Burning Desire" one
        // extinguisher, "Snail Trail" one rifle, and those missions go on to ask whether the host has it. Taken by the partner,
        // the host fell without one (found 04.11). Melee and the parachute take any count.
        CPlayerPed* me = FindPlayerPed(0);
        int weapon = kind == PU_ONCE && game::de::Has(game::de::Id::CPickups_WeaponForModel) ? Call<int>(DE(CPickups_WeaponForModel), model) : 0;
        if (weapon > 0 && weapon <= 46 && me && HostStoryRuns() && LoadModelNow(model))
            Cmd(0x01B2).I(GetPedRef(me)).I(weapon).I(ammo > 0 ? ammo : 100).Run();  // GIVE_WEAPON_TO_CHAR
    }

    g_applying = false;
    LOGI("Pickup %d (model %d) taken by player %d", i, model, from);
}

void HandleCreate(uint8_t from, Reader& r) {
    int model = r.U16();
    int16_t pos[3];
    for (auto& c : pos) c = r.I16();
    uint8_t type = r.U8();
    uint32_t ammo = r.U32();
    uint16_t perDay = r.U16();
    bool empty = r.U8() != 0;
    // a model of a mod this game lacks crashes the streamer, then CPickup::GiveUsAPickUpObject
    if (!r.Ok() || !core::IsPlayerReady() || !flow::InSharedWorld() || !Shared(type, model) || !IsObjectModel(model) ||
        Find(model, pos, type) >= 0)
        return;
    if (!IsModelLoaded(model)) RequestModel(model);
    g_applying = true;
    const float at[3] = {pos[0] / 8.0f, pos[1] / 8.0f, pos[2] / 8.0f};
    g_origGenerate(at, (int16_t)model, type, ammo, perDay, empty, nullptr);
    g_applying = false;
    LOGD("Pickup (model %d, type %d) from player %d", model, type, from);
}

class Pickups : public Module {
    uint64_t m_e2eMs = 0, m_e2eCreated = 0, m_gameStart = 0, m_e2eTagMs = 0, m_partnerSince = 0;
    int m_e2eStage = 0, m_e2eHandle = 0, m_tagStage = 0;
    bool m_hooked = false;

public:
    const char* Name() const override { return "Pickups"; }

    void OnInstallHooks() override {
        const game::de::Id need[] = {game::de::Id::CPickups_aPickUps, game::de::Id::CPickup_Update, game::de::Id::CPickups_GenerateNewOne,
                                     game::de::Id::CPickups_PictureTaken, game::de::Id::CPickup_Remove, game::de::Id::CPickup_GetRidOfObjects,
                                     game::de::Id::CPickups_AddToCollectedPickupsArray, game::de::Id::CModelInfo_MI_HORSESHOE,
                                     game::de::Id::CModelInfo_MI_OYSTER, game::de::Id::CModelInfo_MI_BRIBE, game::de::Id::CStats_IncrementStat,
                                     game::de::Id::CStats_StatTypesInt};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("Pickups: address row #%d unresolved: pickup sync is off", (int)id);
                return;
            }
        m_hooked = true;
        mem::HookFn(DE(CPickup_Update), &HookPickupUpdate, &g_origPickupUpdate, "CPickup::Update");
        mem::HookFn(DE(CPickups_PictureTaken), &HookPictureTaken, &g_origPictureTaken, "CPickups::PictureTaken");
#ifdef __ANDROID__
        mem::HookFn(DE(CPickups_GenerateNewOne), &HookGenerateNewOneAbi, &g_origGenerateAbi, "CPickups::GenerateNewOne");
#else
        mem::HookFn(DE(CPickups_GenerateNewOne), &HookGenerateNewOne, &g_origGenerate, "CPickups::GenerateNewOne");
#endif
        Net().SetHandler(proto::G_PICKUP_EVENT, &HandleEvent);
        Net().SetHandler(proto::G_PICKUP_CREATE, &HandleCreate);
        using game::de::Id;
        g_tags = game::de::Has(Id::CTagManager_ms_tagDesc) && game::de::Has(Id::CTagManager_ms_numTags) &&
                 game::de::Has(Id::CTagManager_ms_numTagged) && game::de::Has(Id::CTagManager_SetAlpha);
        if (!g_tags) LOGE("Pickups: spray tag rows unresolved: tag sync is off");
        mem::HookFn(DE(CPickup_Remove), &HookRemovePickUp, &g_origRemovePickUp, "CPickup::Remove");
        if (g_tags && game::de::Has(Id::CTagManager_SetAlphaInArea))
            mem::HookFn(DE(CTagManager_SetAlphaInArea), &HookSetAlphaInArea, &g_origAlphaInArea, "CTagManager::SetAlphaInArea");
    }
    // E2E (tools/e2e/worlda.py): SACOOP_E2E_WORLDA=1 makes both games make the same once-only pickup (a money bag, model 1212 type 8,
    // a script CREATE_PICKUP in Grove Street) and the server's host walks onto it. Both print the pickup's type every
    // few seconds ("E2E pickup: ..."): the partner's goes 0 (gone) when the host took it.
    void OnPostProcess() override {
        PollTags();
        E2ePickup();
        E2eTag();
    }

    void E2ePickup() {
        static const bool on = getenv("SACOOP_E2E_WORLDA") != nullptr;
        if (!m_hooked || !on || !core::IsPlayerReady() || !Net().Online() || NowMs() - m_e2eMs < 1500) return;
        m_e2eMs = NowMs();
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        CPlayerPed* me = FindPlayerPed(0);
        if (!partner || !me || me->AreaCode() != 0) return;
        if (m_e2eStage == 0 && NowMs() - m_gameStart > 20000) {  // after the partner's world reload
            m_e2eStage = 1;
            LoadModelNow(1212);
            int handle = 0;
            Cmd(0x0213).I(1212).I(8).F(2495.0f).F(-1666.0f).F(13.3f).Out(&handle).Run();  // CREATE_PICKUP model, type, x, y, z
            m_e2eHandle = handle;
            m_e2eCreated = NowMs();
            LOGI("E2E pickup: created handle %d", handle);
        } else if (m_e2eStage == 1 && Net().IsHost() && NowMs() - m_e2eCreated > 12000) {  // the partner's copy exists by then
            m_e2eStage = 2;
            Cmd(0x00A1).I(GetPedRef(me)).F(2495.0f).F(-1666.0f).F(14.3f).Run();  // SET_CHAR_COORDINATES: onto it
            LOGI("E2E pickup: host moved onto the pickup");
        }
        if (m_e2eStage == 0) return;
        int i = m_e2eHandle & 0xFFFF;
        CVector at = me->GetPosition();
        LOGI("E2E pickup: %s type %d model %d, player at %.1f %.1f %.1f", Net().IsHost() ? "host" : "partner", i < kNumPickups ? Type(Pickup(i)) : -1,
             i < kNumPickups ? Model(Pickup(i)) : -1, at.x, at.y, at.z);
    }

    // a tag painted here (the alpha byte over 228) goes to the others
    void PollTags() {
        if (!g_tags) return;
        if (!flow::InSharedWorld() || !core::IsPlayerReady()) {
            g_tagsSeen = false;
            return;
        }
        for (int i = 0; i < NumTags(); ++i) {
            uint8_t a = TagAlpha(i);
            if (g_tagsSeen && a > 228 && g_tagSeen[i] <= 228 && TagEntity(i)) SendTag(i, a);
            g_tagSeen[i] = a;
        }
        g_tagsSeen = true;
    }
    // E2E: the server's host paints the nearest tag the way SprayPaintWorld does (alpha byte, then the tag's actor);
    // both games print the sprayed count ("E2E tag: ...").
    void E2eTag() {
        static const bool on = getenv("SACOOP_E2E_WORLDA") != nullptr;
        CPlayerPed* me = FindPlayerPed(0);
        if (!g_tags || !on || !core::IsPlayerReady() || !me || !Net().Online() || NowMs() - m_e2eTagMs < 2500) return;
        m_e2eTagMs = NowMs();
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (!partner) m_partnerSince = 0;
        else if (!m_partnerSince) m_partnerSince = NowMs();
        if (!partner || NowMs() - m_partnerSince < 35000) return;  // the partner is in the world by then
        if (Net().IsHost() && !m_tagStage) {
            int best = -1;
            float bestDist = 1e9f;
            for (int i = 0; i < NumTags(); ++i) {
                if (!TagEntity(i) || TagAlpha(i) > 228) continue;
                float d = (TagEntity(i)->GetPosition() - me->GetPosition()).Length();
                if (d < bestDist) best = i, bestDist = d;
            }
            if (best < 0) {
                LOGI("E2E tag: host sees no free tag");
                return;
            }
            m_tagStage = 1;
            CVector at = TagEntity(best)->GetPosition();
            LOGI("E2E tag: host paints tag %d at %.1f %.1f %.1f (%.0f m away), alpha %d -> 255", best, at.x, at.y, at.z, bestDist, TagAlpha(best));
            SetTag(best, 255);
        }
        LOGI("E2E tag: %s tagged %d", Net().IsHost() ? "host" : "partner", Ref<int32_t>(DE(CTagManager_ms_numTagged)));
    }
    void OnPreProcess() override {
        if (!g_partnerTags.empty() && !HostStoryRuns()) g_partnerTags.clear();
    }
    void OnSessionEnd() override {
        g_announced.clear();
        g_partnerTags.clear();
    }
    void OnGameStarted() override {
        g_announced.clear();
        g_tagsSeen = false;
        m_gameStart = NowMs();
    }
    void OnPeerResync(uint8_t) override {
        if (Net().IsHost() && flow::InSharedWorld() && g_tags) SendState();
        // a restarted game lost what was announced to it: what is still here goes again
        std::vector<int> alive;
        for (int h : g_announced) {
            int i = h & 0xFFFF;
            if (i >= kNumPickups || Ref<uint16_t>(Pickup(i) + 0x1E) != (uint16_t)(h >> 16) || !Type(Pickup(i))) continue;
            SendCreate(Pickup(i));
            alive.push_back(h);
        }
        g_announced = std::move(alive);
    }

    static Pickups& Instance() {
        static Pickups m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Pickups::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
