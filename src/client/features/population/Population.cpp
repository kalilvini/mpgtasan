// Population control for co-op:
//  * near the host only the host generates random peds, traffic and parked cars (the partner sees the
//    host's population through Peds/Vehicles sync), unless the partner is wanted (police chases);
//  * entities owned by this game are not removed while the other player is close to them
//    (CPopulation::ManagePed / CCarCtrl::PossiblyRemoveVehicle measure distance to the nearest player);
//  * farther from this game's player, an ordinary ped the other player is nearer to goes to the other game
//    instead of being dropped here (it vanished in front of the other player). The car version of this belongs to the
//    vehicles slice (Vehicles::QueueGiveAway is not ported yet), so cars are only kept, not handed over.
// DE: CPopulation::Update has no `generate` argument any more, so the ped generator CPopulation::AddToPopulation is the
// switch; the car generators are walked inline by CGame::Process, so CCarGenerator::Process is (docs/de/map_peds.tsv).
#include <algorithm>
#include <cmath>

#include "features/population/Population.h"
#include "shared/game/Script.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;

// partner closer than this to the host: the host's population (spawned 40-55 m around the host) covers both
constexpr float kShareRadius = 60.0f;
constexpr float kShareRadiusOff = 90.0f;  // hysteresis

bool g_suppress = false;
// The game whose people cover ours makes the parked cars here while our player is wanted as well: the chase is our
// traffic's and police's. A wanted partner's game made its own cars on the same spots of a car park as the host's,
// both announced them at once and each one's copy cleared the other's (08.11, four players).
bool g_covered = false;
bool g_hooked = false;
int g_blocked = 0;  // generator calls refused since the last summary line
constexpr uintptr_t kFadeAlpha = 0xAC4;  // DE: TheCamera+0xAC4 CCamera::m_fFadeAlpha (1.0 +0xBFC)
// Android: CCamera::Fade stores s0 at [x20,#0xac4] (x20 = this, 0x5424d48)
// in an interior only the game of the player who came in first makes its people: the second one filled the attractors
// the copies stand on (copies use none) before they were even spawned, and the host's generation never stopped
bool g_guest = false;
// partner: the host's game made the people of this interior (G_INTERIOR_POP)
int8_t g_hostPopArea = 0;
CVector g_hostPopAt;
uint64_t g_hostPopMs = 0;

bool OtherPlayerInside(const CVector& at);
void HandleInteriorPop(uint8_t from, Reader& r);

int LocalWantedLevel() {
    CPlayerPed* me = FindPlayerPed(0);
    void* wanted = me && me->PlayerData() ? me->Wanted() : nullptr;
    return wanted ? Field<int32_t>(wanted, 0x2C) : 0;  // DE: CWanted::m_nWantedLevel (Players.cpp WantedLevel)
}

void UpdateSuppression() {
    bool want = false, covered = false;
    // whose people and cars cover two players together: the host's, and while a joint side activity runs, its leader's.
    // A taxi job's fares, a pimp's clients and a vigilante's targets are the leading game's own people and cars: led by
    // the partner near the host, the job had none (#2)
    uint8_t source = SideLeading() ? Net().MyId() : SideLeader() != 0xFF ? SideLeader() : Net().HostId();
    if (Net().Online() && source != Net().MyId() && core::IsPlayerReady()) {
        CPlayerPed* me = FindPlayerPed(0);
        float limit = g_suppress || g_covered ? kShareRadiusOff : kShareRadius;
        auto covers = [&](const RemotePlayer* src) {
            if (!src || !src->hasState) return false;
            // a remote-controlled toy: the engine makes the people and cars around it (FindPlayerCentreOfWorld), not
            // around its player. Both CJs on Zero's roof, the partner's toy had none of its own and none of the host's
            // (31.10).
            CVector ours = me->GetPosition(), theirs = src->state.pos;
            if (CVehicle* toy = PlayerInfos()[0].remoteVehicle) ours = toy->GetPosition();
            if (CVehicle* t = RemoteToy(*src)) theirs = t->GetPosition();
            return src->state.area == me->AreaCode() && (theirs - ours).Length2D() < limit;
        };
        const RemotePlayer* host = Players::Instance().Get(source);
        covered = covers(host);
        // two partners together away from the host: the people of the first of them, or the street had both games' at once
        for (auto& [id, rp] : Players::Instance().All()) {
            if (covered || source != Net().HostId() || id == source || id > Net().MyId() || !covers(&rp)) continue;
            bool byHost = host && host->hasState && host->state.area == rp.state.area && (host->state.pos - rp.state.pos).Length2D() < limit;
            if (!byHost) covered = true, source = id;  // that one makes its own
        }
        want = covered && LocalWantedLevel() == 0;
    }
    static bool wantedThere = false;
    if (covered && !want && !wantedThere) LOGI("Our player is wanted near player %d: our traffic and police, that game's parked cars", source);
    wantedThere = covered && !want;
    g_covered = covered;
    if (Net().Online() && core::IsPlayerReady()) {
        CPlayerPed* me = FindPlayerPed(0);
        if (me->AreaCode() == 0) g_guest = false;
        else want = want || (g_guest && OtherPlayerInside(me->GetPosition()));
        // indoors during the host's mission: its interiors hold who its script put there. The game fills a house's chairs
        // and television (its attractors) by the density, and "Home Invasion" puts it back to 1 while the host is out:
        // the partner alone in the house had people standing about
        if (!Net().IsHost() && me->AreaCode() != 0 && HostMissionRecent(0)) want = true;
    }
    if (want != g_suppress) LOGI("Population generation %s (player %d's)", want ? "handed over" : "local", want ? source : Net().MyId());
    // The engine adds one ped a frame at the edge of view: the empty streets around would fill slowly. The countdowns of
    // a game's start (and of a respawn) fill them at once (100 peds / 100 cars when they run out), but they place people
    // 10 m away in view and park cars next to the player ("NPCs and cars pop up in front of me"): only behind a dark
    // screen. Not indoors: the countdown filled the house of "Home Invasion" with people behind its fades.
    if (g_suppress && !want && Ref<float>(DE(TheCamera) + kFadeAlpha) > 200.0f &&  // DE: CCamera::m_fFadeAlpha (map_camera.tsv)
        core::IsPlayerReady() && FindPlayerPed(0)->AreaCode() == 0) {
        Ref<uint8_t>(DE(CPopulation_m_CountDownToPedsAtStart)) = 2;
        Ref<uint8_t>(DE(CCarCtrl_CountDownToCarsAtStart)) = 2;
    }
    g_suppress = want;
}

char (*g_origAddToPopulation)(float, float, float, float) = nullptr;
char HookAddToPopulation(float a, float b, float c, float d) {
    if (g_suppress) {
        ++g_blocked;
        return 0;
    }
    return g_origAddToPopulation(a, b, c, d);
}

void (*g_origGenerateRandomCars)() = nullptr;
void HookGenerateRandomCars() {
    if (g_suppress) return;
    g_origGenerateRandomCars();
}



// the other player is in the game (states keep coming): what it is given goes nowhere while it loads a world
bool CanTake(uint8_t who) {
    const RemotePlayer* rp = Players::Instance().Get(who);
    return rp && rp->ped && NowMs() - rp->stateRecvMs < 1500;
}

// nearest remote player position (same interior) within maxDist, or nullptr
const CVector* NearestRemote(const CVector& p, float maxDist, int8_t area, uint8_t* who = nullptr) {
    const CVector* best = nullptr;
    float bestD = maxDist;
    for (auto& [id, rp] : Players::Instance().All()) {
        if (!rp.hasState || rp.state.area != area) continue;
        float d = (rp.state.pos - p).Length2D();
        if (d < bestD) {
            bestD = d;
            best = &rp.state.pos;
            if (who) *who = id;
        }
    }
    return best;
}

// The other player looks at p: within 60 m of its camera and ~60 degrees of where it looks (its state carries the
// camera). The engine's culling knows only this game's camera: off it and over 25 m a ped went in 4 s, in front of the
// other player ("they vanish when my partner turns around").
bool RemoteSees(const CVector& p, int8_t area, float within = 60.0f) {
    for (auto& [id, rp] : Players::Instance().All()) {
        if (!rp.hasState || rp.state.area != area || NowMs() - rp.stateRecvMs > 1500) continue;
        CVector d = p - (rp.state.pos + rp.state.cam.sourceOffset);
        const CVector& f = rp.state.cam.front;
        float len = d.Length();
        if (len < within && d.x * f.x + d.y * f.y + d.z * f.z > len * 0.5f) return true;
    }
    return false;
}

void (*g_origManagePed)(CPed*, const CVector*) = nullptr;
void HookManagePed(CPed* ped, const CVector* centre) {
    // a script let it go to fade out (REMOVE_CHAR_ELEGANTLY: CPed::bFadeOut, flags2 bit 3): kept or handed over, a
    // failed mission's Catalina stood twice at the restart
    if (Net().Online() && ped && centre && !(ped->PedFlags2() & 8)) {
        CVector p = ped->GetPosition();
        float local = (p - *centre).Length2D();
        int8_t area = AreaOf(ped);
        uint8_t who = 0;
        const CVector* r = NearestRemote(p, local, area, &who);
        // far from this game's player and clearly nearer the other one: the other game keeps it (the margin keeps a ped
        // from going back and forth between two players standing together). Past this game's ground (collision loads
        // ~120 m around its player) it goes even in view here: it would fall through the map
        if (r && local > 60.0f && (p - *r).Length2D() < local - 30.0f && CanTake(who) &&
            Peds::Instance().QueueGiveAway(ped, who, local >= 100.0f))
            return;
        // the other player still needs it (next to it, or in its view) while this game has ground under it
        if (local < 100.0f && ped->Health() > 0.0f && ((r && (p - *r).Length2D() < 50.0f) || RemoteSees(p, area))) return;
        if (r) {
            g_origManagePed(ped, r);
            return;
        }
    }
    g_origManagePed(ped, centre);
}

// Through a door this game deletes all its passers-by (CEntryExit::TransitionFinished -> CPopulation::
// RemoveAllRandomPeds): the street around the other player emptied whenever this player entered a shop, and the
// interior's people vanished for the one who stayed inside when the other walked out. Those near the other player go
// to its game first.
void (*g_origRemoveAllRandom)() = nullptr;
void HookRemoveAllRandomPeds() {
    CPoolHeader* pool = PedPool();
    for (int i = 0; Net().Online() && core::IsPlayerReady() && pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        NetPed* np = Peds::Instance().Find(ped);
        if (!np || np->owner != Net().MyId() || !Peds::CanGiveAwayType(*np) || ped->Health() <= 0.0f ||
            ped->CreatedBy() != 1 /* PED_GAME */ || ped->InVehicle() || (ped->PedFlags2() & 8) ||  // fading out
            !Call<bool>(DE(CPed_CanBeDeleted), (void*)ped))
            continue;
        // our player is in the new area already while it still stands at the door: a street ped is the street's
        int8_t area = ped->GetPosition().z > 900.0f ? AreaOf(ped) : ped->AreaCode();
        uint8_t who = 0;
        if (NearestRemote(ped->GetPosition(), 60.0f, area, &who) && CanTake(who)) Peds::Instance().GiveAway(np->netId, who);
    }
    g_origRemoveAllRandom();
}


void (*g_origPossiblyRemove)(CVehicle*) = nullptr;
void HookPossiblyRemoveVehicle(CVehicle* v) {
    // kept for the other player while this game has ground under it (see HookManagePed); a wreck goes as usual (kept,
    // they filled the vehicle pool around two players)
    if (Net().Online() && v && v->Status() != 5 /* STATUS_WRECKED */)
        if (NearestRemote(v->GetPosition(), 140.0f, v->AreaCode()) && (v->GetPosition() - FindPlayerPed(0)->GetPosition()).Length2D() < 100.0f)
            return;
    g_origPossiblyRemove(v);
}

// The people of an interior (the entrance's: a police station's officers, a shop's customers; a furnished house's) come
// in the game of the player who is there first, and the other player sees that game's (Peds): each game had its own,
// and none of the other's.
// `at`: where in the interior (one area holds several interiors far apart)
bool OtherPlayerInside(const CVector& at) {
    CPlayerPed* me = FindPlayerPed(0);
    // Limitation: the player's area code stands for 1.0's CGame::currArea (no DE row); it can lag the door by a frame
    int area = me ? me->AreaCode() : 0;
    if (!Net().Online() || !core::IsPlayerReady() || area == 0) return false;
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.hasState && rp.state.area == area && (rp.state.pos - at).Length() < 80.0f) return true;
    return false;
}

bool HostPopulated(int8_t area, const CVector& at) {
    return !Net().IsHost() && NowMs() - g_hostPopMs < 5000 && g_hostPopArea == area && (g_hostPopAt - at).Length() < 80.0f;
}

#ifdef __ANDROID__
// Android: CPopulation::PopulateInterior takes the position by value (s0..s2); the shim passes a pointer on, as the PC body wants
void (*g_origPopulateInteriorVal)(int, CVector) = nullptr;
void g_origPopulateInterior(int count, const CVector* at) { g_origPopulateInteriorVal(count, *at); }
#else
void (*g_origPopulateInterior)(int, const CVector*) = nullptr;
#endif
void HookPopulateInterior(int count, const CVector* at) {  // CEntryExit::GenerateAmbientPeds, on coming in
    if (!at) return g_origPopulateInterior(count, at);
    int8_t area = FindPlayerPed(0) ? FindPlayerPed(0)->AreaCode() : 0;  // Limitation: stands for CGame::currArea (see OtherPlayerInside)
    // our player is still at the door outside, `at` is in the interior
    g_guest = OtherPlayerInside(*at) || HostPopulated(area, *at);
    if (g_guest) {
        LOGI("The interior's people are the other game's (%d not made here)", count);
        return;
    }
    // the host's mission runs: its interiors hold who its script put there ("Home Invasion"'s house, through the door the
    // mission opens, had a family walking about in the partner's game only)
    if (!Net().IsHost() && Net().Online() && HostMissionRecent(0)) {
        LOGI("The host's mission runs: no people of our own in this interior (%d not made)", count);
        return;
    }
    g_origPopulateInterior(count, at);
    if (Net().Online() && Net().IsHost()) {  // two through the door at once: each saw the other still outside
        Writer w(proto::G_INTERIOR_POP);
        w.I8(area);
        w.Vec({at->x, at->y, at->z});
        Net().Send(proto::CH_RELIABLE, w);
    }
}
#ifdef __ANDROID__
void HookPopulateInteriorVal(int count, CVector at) { HookPopulateInterior(count, &at); }
#endif


// InteriorGroup_c::Update makes its peds once per group (type 0 and 1 have a maker each). None here when the other player's
// are in this interior, and during the host's mission: its interiors hold who its script put there (a furnished house's
// family about the furniture, "Home Invasion": none here).
#ifdef __ANDROID__
void (*g_origSetupPeds0)(void*) = nullptr;
void (*g_origSetupPeds1)(void*) = nullptr;
#else
int64_t (*g_origSetupPeds0)(void*, int64_t, int64_t, int64_t) = nullptr;
int64_t (*g_origSetupPeds1)(void*, int64_t, int64_t, int64_t) = nullptr;
#endif
bool InteriorPedsAreTheOthers() {
    CPlayerPed* me = FindPlayerPed(0);
    if (Net().Online() && !Net().IsHost() && HostMissionRecent(0)) return true;
    return me && OtherPlayerInside(me->GetPosition());
}
// Android: InteriorGroup_c::SetupHousePeds / SetupShopPeds take only `this` and return void
#ifdef __ANDROID__
void HookSetupPeds0(void* g) {
    if (!InteriorPedsAreTheOthers()) g_origSetupPeds0(g);
}
void HookSetupPeds1(void* g) {
    if (!InteriorPedsAreTheOthers()) g_origSetupPeds1(g);
}
#else
int64_t HookSetupPeds0(void* g, int64_t a, int64_t b, int64_t c) { return InteriorPedsAreTheOthers() ? 0 : g_origSetupPeds0(g, a, b, c); }
int64_t HookSetupPeds1(void* g, int64_t a, int64_t b, int64_t c) { return InteriorPedsAreTheOthers() ? 0 : g_origSetupPeds1(g, a, b, c); }
#endif

// CPopulation::Update keeps the interior's attractors filled (Ammu-Nation's customers) by this game's own count: the
// other game's people there are copies on no attractor, so a player who came in second put a second one on each
// (DE: CPopulation::Update's call of sub_141260BF0 (CVector* at, r1, r2, r3, r4, dm, count))
#ifdef __ANDROID__
// Android: GeneratePedsAtAttractors takes the position by value (s0..s2); its BL in CPopulation::Update is redirected here
void (*g_origAttractorPedsVal)(CVector, float, float, float, float, int, int) = nullptr;
void HookAttractorPedsVal(CVector at, float r1, float r2, float r3, float r4, int dm, int count) {
    if (!OtherPlayerInside(at)) g_origAttractorPedsVal(at, r1, r2, r3, r4, dm, count);
}
#else
int64_t (*g_origAttractorPeds)(const CVector*, float, float, float, float, int, int) = nullptr;
int64_t HookAttractorPeds(const CVector* at, float r1, float r2, float r3, float r4, int dm, int count) {
    return at && OtherPlayerInside(*at) ? 0 : g_origAttractorPeds(at, r1, r2, r3, r4, dm, count);
}
#endif

// We came in together with the host, each before the other's state said so: the host's people stay, ours go
void HandleInteriorPop(uint8_t from, Reader& r) {
    int8_t area = r.I8();
    Vec3 v = r.Vec();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !game::de::Has(game::de::Id::CPed_CanBeDeleted)) return;
    CVector at{v.x, v.y, v.z};
    g_hostPopArea = area, g_hostPopAt = at, g_hostPopMs = NowMs();
    CPlayerPed* me = FindPlayerPed(0);
    if (g_guest || area == 0 || me->AreaCode() != area || (me->GetPosition() - at).Length() > 80.0f) return;
    int n = 0;
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        NetPed* np = Peds::Instance().Find(ped);
        if (ped->IsPlayer() || ped->CreatedBy() != 1 /* PED_GAME */ || ped->InVehicle() || (np && np->owner != Net().MyId()) ||
            (ped->GetPosition() - at).Length() > 80.0f || !Call<bool>(DE(CPed_CanBeDeleted), (void*)ped))
            continue;
        game::script::Cmd(0x009B).I(GetPedRef(ped)).Run();  // DELETE_CHAR: 1.0's CPopulation::RemovePed (the host's copies of ours go as they vanish: Peds)
        ++n;
    }
    g_guest = true;
    LOGI("Came into interior %d with the host: its game's people stay, ours (%d) go", area, n);
}

// This game judges a new person's spot by its own camera alone: the other player nearby saw people appear 5-45 m in front
// of it. A spot in its view waits for the next try, as one in ours. DE: IsPositionClearForPed is inlined in
// CPopulation::AddToPopulation; its first use (not clear: the attempt is dropped) calls the world query sub_14118F0A0, which
// says "something is there" by its count.
int g_skipped = 0;  // spots skipped for the other player's view (logged every 10 s)
uint64_t g_skippedMs = 0;

bool SeenByOther(const CVector& p, float within) {
    if (!Net().Online() || !core::IsPlayerReady() || !RemoteSees(p, FindPlayerPed(0)->AreaCode(), within)) return false;
    ++g_skipped;
    if (NowMs() - g_skippedMs > 10000) {
        LOGD("Spots in the other player's view skipped: %d for people", g_skipped);
        g_skipped = 0;
        g_skippedMs = NowMs();
    }
    return true;
}

int64_t (*g_origCarGenerator)(void*) = nullptr;
int64_t HookCarGeneratorProcess(void* gen) {
    if (g_suppress || g_covered) return 0;
    if (Net().Online() && core::IsPlayerReady()) {
#ifdef __ANDROID__  // 1.0's layout there: model +0, coords int16 at +4/+6/+8 * 0.125 (DoInternalProcessing 0x5812990..)
        CVector at{Field<int16_t>(gen, 4) / 8.0f, Field<int16_t>(gen, 6) / 8.0f, Field<int16_t>(gen, 8) / 8.0f};
#else
        // DE: CCarGenerator coords: x at +0x14, y at +0x16, z at +0x18 (/ 4.0f)
        CVector at{Field<int16_t>(gen, 0x14) / 4.0f, Field<int16_t>(gen, 0x16) / 4.0f, Field<int16_t>(gen, 0x18) / 4.0f};
#endif
        if (NearestRemote(at, 20.0f, 0) || SeenByOther(at, 90.0f)) {
#ifdef __ANDROID__
            int model = Field<int16_t>(gen, 0);
#else
            int model = Field<int16_t>(gen, 0x12);
#endif
            static uint64_t toldMs = 0;
            if (NowMs() - toldMs > 30000) {
                toldMs = NowMs();
                LOGI("A car generator's car (model %d) waits: the other player is by its spot or sees it", model);
            }
            return 0;
        }
    }
    return g_origCarGenerator(gen);
}

#ifdef __ANDROID__
// Android: the call in AddToPopulation is CWorld::FindObjectsKindaColliding: five bools (x5..x7, then two on the stack)
using FindKindaFn = int64_t (*)(const float*, float, uint8_t, uint16_t*, int16_t, void*, char, char, char, char, char);
FindKindaFn g_origClearForPed = nullptr;
int64_t HookClearForPed(const float* pos, float r, uint8_t b2D, uint16_t* count, int16_t max, void* list, char a7, char a8, char a9,
                        char a10, char a11) {
    if (pos && count && SeenByOther({pos[0], pos[1], pos[2]}, 42.5f)) {
        *count = 1;
        return 0;
    }
    return g_origClearForPed(pos, r, b2D, count, max, list, a7, a8, a9, a10, a11);
}
#else
using FindKindaFn = int64_t (*)(const float*, float, uint8_t, uint16_t*, int16_t, void*, int64_t, char, char, char);
FindKindaFn g_origClearForPed = nullptr;
int64_t HookClearForPed(const float* pos, float r, uint8_t b2D, uint16_t* count, int16_t max, void* list, int64_t a7, char a8, char a9,
                        char a10) {
    if (pos && count && SeenByOther({pos[0], pos[1], pos[2]}, 42.5f)) {
        *count = 1;
        return 0;
    }
    return g_origClearForPed(pos, r, b2D, count, max, list, a7, a8, a9, a10);
}
#endif

class Population : public Module {
public:
    const char* Name() const override { return "Population"; }
    void OnInstallHooks() override {
        const game::de::Id need[] = {game::de::Id::CPopulation_AddToPopulation, game::de::Id::CCarCtrl_GenerateRandomCars,
                                     game::de::Id::CCarGenerator_Process, game::de::Id::CPopulation_ManagePed,
                                     game::de::Id::CCarCtrl_PossiblyRemoveVehicle, game::de::Id::CPopulation_m_CountDownToPedsAtStart,
                                     game::de::Id::CCarCtrl_CountDownToCarsAtStart};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("Population: address row #%d unresolved: population control is off", (int)id);
                return;
            }
        g_hooked = true;
        mem::HookFn(DE(CPopulation_AddToPopulation), &HookAddToPopulation, &g_origAddToPopulation, "CPopulation::AddToPopulation");
        mem::HookFn(DE(CCarCtrl_GenerateRandomCars), &HookGenerateRandomCars, &g_origGenerateRandomCars, "CCarCtrl::GenerateRandomCars");
        mem::HookFn(DE(CCarGenerator_Process), &HookCarGeneratorProcess, &g_origCarGenerator, "CCarGenerator::Process");
        mem::HookFn(DE(CPopulation_ManagePed), &HookManagePed, &g_origManagePed, "CPopulation::ManagePed");
        mem::HookFn(DE(CCarCtrl_PossiblyRemoveVehicle), &HookPossiblyRemoveVehicle, &g_origPossiblyRemove, "CCarCtrl::PossiblyRemoveVehicle");
#ifdef __ANDROID__
        if (game::de::Has(game::de::Id::CPopulation_PopulateInterior))
            mem::HookFn(DE(CPopulation_PopulateInterior), &HookPopulateInteriorVal, &g_origPopulateInteriorVal, "CPopulation::PopulateInterior");
#else
        if (game::de::Has(game::de::Id::CPopulation_PopulateInterior_call))
            mem::RedirectCallFn(DE(CPopulation_PopulateInterior_call), &HookPopulateInterior, &g_origPopulateInterior);
#endif
        Net().SetHandler(proto::G_INTERIOR_POP, &HandleInteriorPop);
        if (game::de::Has(game::de::Id::InteriorGroup_c_SetupPeds0))
            mem::HookFn(DE(InteriorGroup_c_SetupPeds0), &HookSetupPeds0, &g_origSetupPeds0, "InteriorGroup_c::SetupPeds0");
        if (game::de::Has(game::de::Id::InteriorGroup_c_SetupPeds1))
            mem::HookFn(DE(InteriorGroup_c_SetupPeds1), &HookSetupPeds1, &g_origSetupPeds1, "InteriorGroup_c::SetupPeds1");
        if (game::de::Has(game::de::Id::CPopulation_RemoveAllRandomPeds_call) && game::de::Has(game::de::Id::CPed_CanBeDeleted))
            mem::RedirectCallFn(DE(CPopulation_RemoveAllRandomPeds_call), &HookRemoveAllRandomPeds, &g_origRemoveAllRandom);
#ifdef __ANDROID__
        if (game::de::Has(game::de::Id::CPopulation_GeneratePedsAtAttractors_call))
            mem::RedirectCallFn(DE(CPopulation_GeneratePedsAtAttractors_call), &HookAttractorPedsVal, &g_origAttractorPedsVal);
#else
        if (game::de::Has(game::de::Id::CPopulation_GeneratePedsAtAttractors_call))
            mem::RedirectCallFn(DE(CPopulation_GeneratePedsAtAttractors_call), &HookAttractorPeds, &g_origAttractorPeds);
#endif
        if (game::de::Has(game::de::Id::CPopulation_AddToPopulation_IsPositionClearForPed_call))
            mem::RedirectCallFn(DE(CPopulation_AddToPopulation_IsPositionClearForPed_call), &HookClearForPed, &g_origClearForPed);
    }
    void OnPreProcess() override {
        if (g_hooked) UpdateSuppression();
    }
    void OnPostProcess() override {
        // one line every 2 s under verbose_log: the E2E reads it
        if (!g_hooked || !Cfg().verboseLog || NowMs() - m_lastLog < 2000) return;
        m_lastLog = NowMs();
        LOGD("POPULATION suppressed=%d blocked=%d", g_suppress, g_blocked);
        g_blocked = 0;
    }
    void OnSessionEnd() override { g_suppress = g_guest = g_covered = false; }

private:
    uint64_t m_lastLog = 0;
};

Population g_pop;
struct Reg {
    Reg() { core::RegisterModule(&g_pop); }
} g_reg;
}  // namespace

bool PopulationSuppressed() { return g_suppress; }

}  // namespace coop
