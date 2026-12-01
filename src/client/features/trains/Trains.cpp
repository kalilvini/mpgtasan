// Trains both games share. A train is its own game's (a random one, a mission's): that game tells the others where it
// is (kind, track, distance along the rails, speed), and they show it as a mission train of the same kind kept where the
// real one is, set every frame. The copies are locked, the driver is in the train's game. Random trains come from the
// host's game while the players are together: the partner's game makes its own only while its player is far from the
// host (CTrain::DisableRandomTrains). Whoever rides a train sits in the cab of its copy (Players). The kind of a train is
// not kept on it: it is noted when the train is made (CTrain::CreateMissionTrain makes the random ones too).
// A copy's engine is open while no player drives it and no story mission of the host's runs: the player who gets in drives
// it in its own game (its pad, CTrain::ProcessControl), and the train's own game follows (TRAIN_DRIVE) with the copy of
// that player at its wheel (TRAIN_ENTER: its walk to the cab, which with no word there followed its owner up the step and
// dropped back, "landing"). Every copy was locked, and the partner could not get into a train at all (Holder, 29.10).
#include <cmath>
#include <cstdlib>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

enum : uint8_t { TRAIN_STATE = 1, TRAIN_GONE = 2, TRAIN_DRIVE = 3, TRAIN_ENTER = 4 };
constexpr uint16_t kMissionTrain = 0x20;  // CTrain::m_nTrainFlags: CTrain::DoTrainGenerationAndRemoval keeps it
// DE CTrain (CreateMissionTrain sub_1413C29E0): the 1.0 fields +0x308 (speed +0x8AC, rail distance +0x8B0, flags +0x8C0,
// track +0x8C8), the carriage links 8 B wide (previous +0x8E0, next +0x8E8)
constexpr uint16_t kFrontCarriage = 0x8, kClockwise = 0x40;  // CTrain::m_nTrainFlags (+0x8C0)
constexpr int kTrainModels[] = {449, 537, 538, 569, 570, 590};  // tram, freight, streak and their carriages
// The partner's game makes random trains this far from the host. The host's game removes its random trains 220 m from
// its camera (CTrain::DoTrainGenerationAndRemoval, sub_1413C32E0): the partner 220 to 600 m away saw none.
constexpr float kOwnRandomFrom = 220.0f;
constexpr float kSendWithin = 300.0f;  // a train is sent this near another player (a copy goes 3 s after the last state)

float& Speed(CVehicle* t) { return Field<float>(t, 0x8AC); }         // CTrain::m_fTrainSpeed
float& RailDistance(CVehicle* t) { return Field<float>(t, 0x8B0); }  // CTrain::m_fCurrentRailDistance
uint16_t& Flags(CVehicle* t) { return Field<uint16_t>(t, 0x8C0); }
int8_t Track(CVehicle* t) { return Field<int8_t>(t, 0x8C8); }
CVehicle* NextCarriage(CVehicle* t) { return Field<CVehicle*>(t, 0x8E8); }

// ours
std::map<CVehicle*, uint8_t> g_kinds;  // engines CTrain::CreateMissionTrain made here, and their kind
std::map<CVehicle*, uint16_t> g_ids;   // the ones announced
uint16_t g_nextId = 1;
uint64_t g_sendMs = 0;
bool g_copying = false;                // a copy is being made: not ours

// the other games'
struct Copy {
    CVehicle* engine;
    uint8_t kind;
    float rail, speed;
    uint64_t ms;
};
std::map<uint32_t, Copy> g_copies;  // by owner << 16 | its id
bool g_randomOff = false;           // we switched the random trains off

// ours another game's player drives (its copy there): where that game has it, and whether it was a mission's before
struct Driven {
    float rail = 0, speed = 0;
    uint64_t ms = 0;
    bool wasMission = false;
};
std::map<CVehicle*, Driven> g_driven;
CVehicle* g_entering = nullptr;  // the copy our player last set off into

bool WeDrive(CVehicle* t) {
    CPlayerPed* me = FindPlayerPed(0);
    return me && me->InVehicle() && me->Vehicle() == t && t->Driver() == me;
}

// x64: the 12-byte position goes by pointer (the callee reads *pos)
#ifdef __ANDROID__  // arm64: CVector in s0..s2, and a ninth int (passed on; 0 from our own calls)
using CreateTrainFn = int64_t (*)(CVector, bool, uint32_t, CVehicle**, CVehicle**, int32_t, int32_t, bool, int32_t);
#else
using CreateTrainFn = int64_t (*)(CVector, bool, uint32_t, CVehicle**, CVehicle**, int32_t, int32_t, bool);
#endif
CreateTrainFn g_origCreateTrain = nullptr;
#ifdef __ANDROID__
int64_t HookCreateMissionTrain(CVector pos, bool clockwise, uint32_t kind, CVehicle** first, CVehicle** last, int32_t node,
                               int32_t track, bool mission, int32_t ninth) {
    int64_t r = g_origCreateTrain(pos, clockwise, kind, first, last, node, track, mission, ninth);
#else
int64_t HookCreateMissionTrain(CVector pos, bool clockwise, uint32_t kind, CVehicle** first, CVehicle** last, int32_t node,
                               int32_t track, bool mission) {
    int64_t r = g_origCreateTrain(pos, clockwise, kind, first, last, node, track, mission);
#endif
    if (first && *first && !g_copying) g_kinds[*first] = (uint8_t)kind;
    return r;
}

bool IsEngine(CVehicle* v) { return IsVehicleValid(v) && v->IsTrain() && (Flags(v) & kFrontCarriage); }

// CTrain::CreateMissionTrain without a node takes the nearest node of all four tracks (CTrain::FindClosestTrackNode,
// sub_1413C2FA0) and drops the track it is given. Track 3 runs a few metres beside the main line through Los Santos: a copy
// made there went onto the other track, where the owner's rail distance is another place ("Catalyst": the partner saw
// only the tarp). The nearest node of the owner's own track keeps it there.
int NearestNode(int track, const CVector& p) {
    int n = Ref<int32_t>(DE(CTrain_NumTrackNodes) + (uintptr_t)track * 4);
    auto* nodes = Ref<const uint8_t*>(DE(CTrain_pTrackNodes) + (uintptr_t)track * 8);  // x, y, z in 1/8 m, 10 bytes each
    int best = -1;
    float bestD = 1e30f;
    for (int i = 0; nodes && i < n; ++i) {
        auto* xyz = (const int16_t*)(nodes + (size_t)i * 10);
        float dx = xyz[0] / 8.0f - p.x, dy = xyz[1] / 8.0f - p.y, dz = xyz[2] / 8.0f - p.z;
        if (float d = dx * dx + dy * dy + dz * dz; d < bestD) bestD = d, best = i;
    }
    return best;
}

void SendGone(uint16_t id) {
    Writer w(proto::G_TRAIN);
    w.U8(TRAIN_GONE);
    w.U16(id);
    Net().Send(proto::CH_RELIABLE, w);
}

void SendOurs() {
    for (auto it = g_kinds.begin(); it != g_kinds.end();) {
        CVehicle* t = it->first;
        auto id = g_ids.find(t);
        if (!IsEngine(t)) {
            if (id != g_ids.end()) SendGone(id->second), g_ids.erase(id);
            it = g_kinds.erase(it);
            continue;
        }
        if (id == g_ids.end()) id = g_ids.emplace(t, g_nextId++).first;
        CVector p = t->GetPosition();
        if (RemoteDistance(p, 0) > kSendWithin) {
            ++it;
            continue;
        }
        Writer w(proto::G_TRAIN);
        w.U8(TRAIN_STATE);
        w.U16(id->second);
        w.U8(it->second);
        w.I8(Track(t));
        w.U8((Flags(t) & kClockwise) ? 1 : 0);
        w.F32(RailDistance(t));
        w.F32(Speed(t));
        w.Vec({p.x, p.y, p.z});
        Net().Send(proto::CH_STATE, w);
        ++it;
    }
}

// the copy goes with whoever is in it put out first (a vehicle deleted with peds inside leaves them dangling), then each
// carriage as DELETE_ALL_TRAINS (0x6D9) does: CWorld::Remove, the deleting destructor (the carriage list is read first)
void RemoveCopy(const Copy& c) {
    if (!IsEngine(c.engine)) return;
    std::vector<CVehicle*> carriages;
    for (CVehicle* t = c.engine; t; t = NextCarriage(t)) carriages.push_back(t);
    for (CVehicle* t : carriages) {
        CVector p = t->GetPosition();
        if (CPed* d = t->Driver()) Cmd(0x0362).I(GetPedRef(d)).F(p.x).F(p.y).F(p.z + 3.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        for (int s = 0; s < 8; ++s)
            if (CPed* q = t->Passengers()[s]) Cmd(0x0362).I(GetPedRef(q)).F(p.x).F(p.y).F(p.z + 3.0f).Run();
    }
    for (CVehicle* t : carriages) {
        WorldRemove(t);
#ifdef __ANDROID__  // the deleting destructor is slot 1 there (Itanium: D1, D0)
        CallVirtual<void>(t, 1);
#else
        CallVirtual<void>(t, 0, (int64_t)1);
#endif
    }
}

void RemoveCopies(int owner = -1) {
    for (auto it = g_copies.begin(); it != g_copies.end();)
        if (owner < 0 || (int)(it->first >> 16) == owner) RemoveCopy(it->second), it = g_copies.erase(it);
        else ++it;
}

CVehicle* OursById(uint16_t id) {
    for (auto& [t, i] : g_ids)
        if (i == id && IsEngine(t)) return t;
    return nullptr;
}

// the other player at the wheel of its copy of our train: where it drives it, or its walk to the cab
void HandleDriver(uint8_t from, uint8_t op, uint16_t id, Reader& r) {
    uint8_t owner = r.U8();
    CVehicle* t = owner == Net().MyId() ? OursById(id) : nullptr;
    if (!r.Ok() || !t || t->Driver() == FindPlayerPed(0)) return;  // ours at its wheel here: ours drives
    if (op == TRAIN_ENTER) {
        RemotePlayer* rp = Players::Instance().Get(from);
        if (!rp || !rp->ped || rp->ped->InVehicle()) return;
        rp->enterTaskMs = NowMs();
        Cmd(0x05CB).I(rp->pedHandle).I(GetVehicleRef(t)).I(10000).Run();  // TASK_ENTER_CAR_AS_DRIVER
        LOGI("Player %d gets into our train %d", from, id);
        return;
    }
    float rail = r.F32(), speed = r.F32();
    if (!r.Ok() || !std::isfinite(rail) || !std::isfinite(speed) || std::fabs(rail) > 1e6f || std::fabs(speed) > 50.0f) return;
    Driven& d = g_driven[t];
    if (!d.ms) {
        d.wasMission = (Flags(t) & kMissionTrain) != 0;
        LOGI("Player %d drives our train %d", from, id);
    }
    d.rail = rail, d.speed = speed, d.ms = NowMs();
}

// our player sets off into the cab of a copy: the copy of our player there walks in too
void SendEntering() {
    void* task = nullptr;
    CVehicle* target = ActivePrimaryTaskType(FindPlayerPed(0), &task) == 701 ? Field<CVehicle*>(task, 0x18) : nullptr;  // TASK_COMPLEX_ENTER_CAR_AS_DRIVER, m_Car
    if (target == g_entering) return;
    g_entering = target;
    for (auto& [key, c] : g_copies)
        if (target && c.engine == target && target->DoorLock() == 1) {  // open: no player drives it there
            Writer w(proto::G_TRAIN);
            w.U8(TRAIN_ENTER);
            w.U16((uint16_t)key);
            w.U8((uint8_t)(key >> 16));
            Net().Send(proto::CH_RELIABLE, w);
        }
}

void SendDriven() {
    for (auto& [key, c] : g_copies)
        if (IsEngine(c.engine) && WeDrive(c.engine)) {
            Writer w(proto::G_TRAIN);
            w.U8(TRAIN_DRIVE);
            w.U16((uint16_t)key);
            w.U8((uint8_t)(key >> 16));
            w.F32(RailDistance(c.engine));
            w.F32(Speed(c.engine));
            Net().Send(proto::CH_STATE, w);
        }
}

void ForgetDriven() {  // our trains are their own again
    for (auto& [t, d] : g_driven)
        if (IsEngine(t) && !d.wasMission) Flags(t) &= ~kMissionTrain;
    g_driven.clear();
    g_entering = nullptr;
}

void HandleTrain(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t id = r.U16();
    if (!r.Ok() || !core::IsPlayerReady()) return;
    if (op == TRAIN_DRIVE || op == TRAIN_ENTER) return HandleDriver(from, op, id, r);
    uint32_t key = (uint32_t)from << 16 | id;
    auto it = g_copies.find(key);
    if (op == TRAIN_GONE) {
        if (it != g_copies.end()) RemoveCopy(it->second), g_copies.erase(it);
        return;
    }
    uint8_t kind = r.U8();
    int8_t track = r.I8();
    bool clockwise = r.U8() != 0;
    float rail = r.F32(), speed = r.F32();
    Vec3 p = r.Vec();
    if (!r.Ok() || kind > 15 || track < 0 || track > 3) return;  // CTrain's kinds and tracks
    // CTrain::ProcessControl brings the distance back onto the track a length at a time: NaN or a huge one froze it
    if (!std::isfinite(rail) || !std::isfinite(speed) || std::fabs(rail) > 1e6f || std::fabs(speed) > 50.0f) return;
    if (it != g_copies.end() && (it->second.kind != kind || !IsEngine(it->second.engine))) {
        RemoveCopy(it->second);
        g_copies.erase(it);
        it = g_copies.end();
    }
    if (it == g_copies.end()) {
        CVector at{p.x, p.y, p.z};
        if (FarFromUs(at, 0, kSendWithin)) return;  // near a third player only
        int node = NearestNode(track, at);
        if (node < 0) return;  // no such track here
        // asked and streamed in the background, the copy comes with a later state: six blocking loads at once (the
        // whole streaming queue flushed) were a freeze each time a train came within 300 m
        bool loaded = true;
        for (int model : kTrainModels)
            if (!IsModelLoaded(model)) RequestModel(model), loaded = false;
        if (!loaded) return;
        CVehicle *first = nullptr, *last = nullptr;
        g_copying = true;
#ifdef __ANDROID__
        g_origCreateTrain(at, clockwise, kind, &first, &last, node, track, true, 0);
#else
        g_origCreateTrain(at, clockwise, kind, &first, &last, node, track, true);
#endif
        g_copying = false;
        if (!first) return;
        for (CVehicle* t = first; t; t = NextCarriage(t)) t->DoorLock() = 2;  // CARLOCK_LOCKED: driven in its game
        it = g_copies.emplace(key, Copy{first, kind, rail, speed, NowMs()}).first;
        LOGI("Train %d of player %d (kind %d, track %d) copied on track %d", id, from, kind, track, Track(first));
    }
    it->second.rail = rail;
    it->second.speed = speed;
    it->second.ms = NowMs();
}

// the partner near the host makes no random trains: the host's game makes them for both
void SwitchRandomTrains() {
    bool off = false;
    if (!Net().IsHost()) {
        RemotePlayer* host = Players::Instance().Get(Net().HostId());
        CPlayerPed* me = FindPlayerPed(0);
        off = host && host->ped && (host->ped->GetPosition() - me->GetPosition()).Length2D() < kOwnRandomFrom;
    }
    if (off == g_randomOff) return;
    Ref<uint8_t>(DE(CTrain_bDisableRandomTrains)) = off ? 1 : 0;
    g_randomOff = off;
}

class Trains : public Module {
public:
    const char* Name() const override { return "Trains"; }

    void OnInstallHooks() override {
        if (!game::de::Has(game::de::Id::CTrain_CreateMissionTrain) || !game::de::Has(game::de::Id::CTrain_bDisableRandomTrains) ||
            !game::de::Has(game::de::Id::CTrain_pTrackNodes) || !game::de::Has(game::de::Id::CTrain_NumTrackNodes)) {
            LOGE("Trains: address row unresolved: train sync is off");
            return;
        }
        mem::HookFn(DE(CTrain_CreateMissionTrain), &HookCreateMissionTrain, &g_origCreateTrain, "CTrain::CreateMissionTrain");
        Net().SetHandler(proto::G_TRAIN, &HandleTrain);
        m_hooked = true;
    }
    void OnSessionEnd() override {
        RemoveCopies();
        ForgetDriven();
        g_ids.clear();
        if (g_randomOff) Ref<uint8_t>(DE(CTrain_bDisableRandomTrains)) = 0, g_randomOff = false;
    }
    void OnPeerLeave(uint8_t id) override { RemoveCopies(id); }
    void OnPeerResync(uint8_t id) override { RemoveCopies(id); }  // its game started over
    void OnGameStarted() override {
        g_copies.clear();  // the old world's trains are gone
        g_driven.clear();
        g_entering = nullptr;
        g_kinds.clear();
        g_ids.clear();
        g_randomOff = false;
    }

    void OnPreProcess() override {
        if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
        SwitchRandomTrains();
        E2eDrive();
        // where the real train is now: its place and speed as sent, moved on by the time since (a step is 20 ms)
        for (auto it = g_copies.begin(); it != g_copies.end();) {
            Copy& c = it->second;
            if (!IsEngine(c.engine) || NowMs() - c.ms > 3000) {
                RemoveCopy(c);
                it = g_copies.erase(it);
                continue;
            }
            if (WeDrive(c.engine)) {  // our pad moves it (CTrain::ProcessControl), its owner follows
                c.ms = NowMs();
                ++it;
                continue;
            }
            // open while no player drives it and no story mission of the host's runs (its trains are its own)
            CPed* drv = c.engine->Driver();
            c.engine->DoorLock() = (drv && drv->IsPlayer()) || HostMissionRecent(0) ? 2 : 1;  // CARLOCK_LOCKED, CARLOCK_UNLOCKED
            Speed(c.engine) = c.speed;
            RailDistance(c.engine) = c.rail + c.speed * (float)(NowMs() - c.ms) / 20.0f;
            ++it;
        }
        // ours the other player drives: where its game has it, kept as a mission's from the clear-out far from our camera
        // (a mission's clean-up releases all mission trains: set every frame)
        for (auto it = g_driven.begin(); it != g_driven.end();) {
            CVehicle* t = it->first;
            Driven& d = it->second;
            if (!IsEngine(t) || NowMs() - d.ms > 1000) {
                if (IsEngine(t) && !d.wasMission) Flags(t) &= ~kMissionTrain;
                it = g_driven.erase(it);
                continue;
            }
            Flags(t) |= kMissionTrain;
            Speed(t) = d.speed;
            RailDistance(t) = d.rail + d.speed * (float)(NowMs() - d.ms) / 20.0f;
            ++it;
        }
    }

    void OnPostProcess() override {
        E2e();
        if (!m_hooked || !Net().Online() || Net().Peers().empty() || !core::IsPlayerReady()) return;
        SendEntering();
        if (NowMs() - g_sendMs < 100) return;
        g_sendMs = NowMs();
        SendOurs();
        SendDriven();
    }

    // E2E (tools/e2e/worldb2.py): SACOOP_E2E_WORLDB2=1. Once both games see each other, each moves its player to the LS rail
    // line at Unity Station (a train is sent only within 300 m of the other player); 8 s later the server's host makes a
    // mission train there, drives it (speed 0.3 for 6 s) and stops it. Both print "E2E train: ..." lines: the partner's
    // copy must exist with the same kind, move, stop at the host's rail distance, and the partner's random trains must be off.
    static CVector E2eSpot() { return {1741.0f, -1941.0f, 14.0f}; }
    void E2eDrive() {
        if (!m_e2eTrain) return;
        if (!IsEngine(m_e2eTrain)) {
            m_e2eTrain = nullptr;
            return;
        }
        uint64_t age = NowMs() - m_e2eMade;
        Speed(m_e2eTrain) = age < (RideAt() ? 40000u : 6000u) ? 0.3f : 0.0f;  // ProcessControl brings it back to its cruise speed each frame
    }
    // SACOOP_E2E_TRAINRIDE=<s> (with SACOOP_E2E_WORLDB2): the same timeline starting <s> seconds after the first copy instead of 20,
    // and the host sits in the train it made (tools/e2e/players_polish.py: the partner's copy must ride it)
    static uint64_t RideAt() {
        static const uint64_t s = getenv("SACOOP_E2E_TRAINRIDE") ? (uint64_t)atoi(getenv("SACOOP_E2E_TRAINRIDE")) * 1000 : 0;
        return s;
    }
    void E2e() {
        static const bool on = getenv("SACOOP_E2E_WORLDB2") != nullptr;
        if (!on || !m_hooked || !Net().Online() || !core::IsPlayerReady() || NowMs() - m_e2eMs < 1000) return;
        m_e2eMs = NowMs();
        bool copy = false;
        for (auto& [id, rp] : Players::Instance().All()) copy |= rp.ped != nullptr;
        if (!copy) return;
        if (!m_e2eSeen) m_e2eSeen = NowMs();
        CPlayerPed* me = FindPlayerPed(0);
        uint64_t t = NowMs() - m_e2eSeen;
        const uint64_t start = RideAt() ? RideAt() : 20000;
        if (t > start && m_e2eStage == 0) {
            m_e2eStage = 1;
            CVector at = E2eSpot();
            // no LOAD_SCENE: the far teleport leaves the area unstreamed, as a driving peer does (mirror creation must wait)
            Cmd(0x00A1).I(GetPedRef(me)).F(at.x + 6.0f).F(at.y).F(at.z + 1.0f).Run();  // SET_CHAR_COORDINATES
            LOGI("E2E train: %s moved to the rails", Net().IsHost() ? "host" : "partner");
        }
        if (t > start + 8000 && m_e2eStage == 1 && Net().IsHost()) {
            m_e2eStage = 2;
            for (int model : kTrainModels) LoadModelNow(model);
            CVehicle *first = nullptr, *last = nullptr;
#ifdef __ANDROID__
            HookCreateMissionTrain(E2eSpot(), true, 0, &first, &last, -1, 0, true, 0);
#else
            HookCreateMissionTrain(E2eSpot(), true, 0, &first, &last, -1, 0, true);
#endif
            m_e2eTrain = first;
            m_e2eMade = NowMs();
            LOGI("E2E train: host made engine %s kind 0 track %d rail %.1f flags %04X, %.0f m from its player", first ? "yes" : "NO",
                 first ? Track(first) : -1, first ? RailDistance(first) : 0.0f, first ? Flags(first) : 0,
                 first ? (first->GetPosition() - me->GetPosition()).Length() : -1.0f);
        }
        if (RideAt() && t > start + 12000 && m_e2eStage == 2 && m_e2eTrain && Net().IsHost()) {
            m_e2eStage = 3;
            Cmd(0x036A).I(GetPedRef(me)).I(GetVehicleRef(m_e2eTrain)).Run();  // WARP_CHAR_INTO_CAR
            LOGI("E2E train: host rides it (in vehicle %d)", (int)me->InVehicle());
        }
        if (m_e2eTrain) {
            LOGI("E2E train: host rail %.1f speed %.3f %s random-off %d", RailDistance(m_e2eTrain), Speed(m_e2eTrain),
                 NowMs() - m_e2eMade < 6000 ? "driving" : "stopped", Ref<uint8_t>(DE(CTrain_bDisableRandomTrains)));
        } else if (!Net().IsHost() && m_e2eStage >= 1) {
            LOGI("E2E train: partner copies %d random-off %d", (int)g_copies.size(), Ref<uint8_t>(DE(CTrain_bDisableRandomTrains)));
            for (auto& [key, c] : g_copies)
                if (IsEngine(c.engine))
                    LOGI("E2E train: partner copy kind %d rail %.1f speed %.3f", c.kind, RailDistance(c.engine), Speed(c.engine));
        }
    }

    bool m_hooked = false;
    uint64_t m_e2eMs = 0, m_e2eSeen = 0, m_e2eMade = 0;
    int m_e2eStage = 0;
    CVehicle* m_e2eTrain = nullptr;

    static Trains& Instance() {
        static Trains m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Trains::Instance()); }
} g_reg;
}  // namespace


bool TrainOf(CVehicle* v, uint16_t& id, uint8_t& index) {
    index = 0;
    while (IsVehicleValid(v) && !(Flags(v) & kFrontCarriage)) {
        v = Field<CVehicle*>(v, 0x8E0);  // previous carriage
        if (++index > 32) return false;
    }
    auto it = g_ids.find(v);
    if (it == g_ids.end()) return false;
    id = it->second;
    return true;
}

CVehicle* TrainCarriage(uint8_t owner, uint16_t id, uint8_t index) {
    auto it = g_copies.find((uint32_t)owner << 16 | id);
    if (it == g_copies.end() || !IsEngine(it->second.engine)) return nullptr;
    CVehicle* t = it->second.engine;
    for (; index && t; --index) t = NextCarriage(t);
    return t;
}

// 1.0 CTrain::FindNearestTrain (the map row of that name is another function): the engines are the copies and the ones made here
CVehicle* NearestTrainEngine(const CVector& p, float range) {
    CVehicle* best = nullptr;
    float bestD = range;
    auto consider = [&](CVehicle* t) {
        if (!IsEngine(t)) return;
        if (float d = (t->GetPosition() - p).Length(); d < bestD) bestD = d, best = t;
    };
    for (auto& [key, c] : g_copies) consider(c.engine);
    for (auto& [t, kind] : g_kinds) consider(t);
    return best;
}
}  // namespace coop
