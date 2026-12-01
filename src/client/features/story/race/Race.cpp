// A race with the players who joined it (Race.h). CPRACE keeps its racers in arrays of its mission locals (the player among them at 442@) and
// its route in three more: what it compares is read from there.
#include "features/story/race/Race.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/renderer/Renderer.h"
#include "widgets/overlay/Overlay.h"

namespace coop::race {

namespace {
using namespace game;
using game::script::Cmd;

enum : uint8_t {
    OP_STATE = 1, OP_DONE = 2, OP_WATCH = 3,
    OP_RACHA_INVITE = 10, OP_RACHA_JOIN = 11, OP_RACHA_START = 12, OP_RACHA_WIN = 13, OP_RACHA_CANCEL = 14
};
// DE: CTheScripts::LocalVariablesForCurrentMission; the numbers below are CPRACE's of mainV1.scm (mission at 0x110A2E, 1.0
// 0xFE6FE), found by aligning its commands with 1.0's; the 1.0 number is the comment
constexpr int kScriptName = 0x10;  // DE: CRunningScript::name
// CPRACE's locals: its stage (7..10 the countdown, 11 and 12 the race, 13 its player finished), the laps, the route's
// checkpoints (a lap), the racers, the player's index among them, a checkpoint's radii, the race checkpoint's type and
// size; arrays of 16 racers: the car, the ped, the laps done, the next checkpoint and its place; the route: x, y, z
constexpr int kAhead = 61;  // the racers ahead of its player, as its screen shows the place (1.0 229@)
constexpr int kStage = 62, kLaps = 237, kCheckpoints = 262, kRacers = 268, kPlayer = 454, kRadius = 335, kType = 218,  // 1.0 49, 224, 250, 256, 442, 322, 205
              kSize = 334, kRacerPed = 407, kRacerLaps = 285, kRacerNext = 269, kNextX = 343, kNextY = 359, kNextZ = 375,  // 1.0 325, 395, 273, 257, 331, 347, 363
              kRouteX = 466, kRouteY = 548, kRouteZ = 630, kRoute = 82;  // 1.0 454, 536, 618; 82 is the routes' length in both
constexpr uint64_t kStateMs = 250, kQuietMs = 3000;

int32_t Int(int n) { return Ref<int32_t>(DE(CTheScripts_LocalVariablesForCurrentMission) + (uintptr_t)n * 4); }
float Float(int n) { return Ref<float>(DE(CTheScripts_LocalVariablesForCurrentMission) + (uintptr_t)n * 4); }
CVector Route(int i) { return {Float(kRouteX + i), Float(kRouteY + i), Float(kRouteZ + i)}; }

void* Cprace() {
    void* s = RunningMission();
    return s && !_strnicmp(Field<char[8]>(s, kScriptName), "cprace", 8) ? s : nullptr;
}

struct Progress {
    bool done = false;
    int laps = 0, next = 0;
    float dist = 0;
};
// CPRACE's rule (its racers' loop at 0x113BE1, 1.0 0x10173D): who finished, then more laps, then a later checkpoint, then nearer to it
bool Ahead(const Progress& a, const Progress& b) {
    if (a.done != b.done) return a.done;
    if (a.laps != b.laps) return a.laps > b.laps;
    if (a.next != b.next) return a.next > b.next;
    return a.dist < b.dist;
}
bool RacerOf(int i, Progress& p) {
    CPed* ped = GetPed(Int(kRacerPed + i));
    if (!ped || ped->Health() <= 0.0f) return false;  // CPRACE leaves a dead one out too
    p.laps = Int(kRacerLaps + i), p.next = Int(kRacerNext + i);
    p.done = p.laps >= Int(kLaps) || Float(kNextZ + i) == 99999.0f;  // a finished one's mark
    p.dist = (ped->GetPosition() - CVector{Float(kNextX + i), Float(kNextY + i), Float(kNextZ + i)}).Length();
    return true;
}

// ---------------------------------------------------------------- the owner
struct Owner {
    Progress them;      // that player's run
    bool racing = false;
    bool told = false;  // its end said
    uint64_t sentMs = 0;
};
std::map<uint8_t, Owner> g_own;  // who joined our race

void SendDone(uint8_t with, Owner& o, uint8_t place, uint8_t racers, bool finished) {
    Writer w(proto::G_RACE);
    w.U8(OP_DONE), w.U8(with), w.U8(place), w.U8(racers), w.U8(finished ? 1 : 0);
    Net().Send(proto::CH_RELIABLE, w);
    o.told = true;
    LOGI("Race for two: %s %s, place %u of %u", Net().PeerName(with).c_str(), finished ? "finished" : "stopped", place, racers);
}

// the places now: that player's and ours among the racers and those who joined
void Places(const Owner& o, int& theirs, int& ours, int& racers) {
    int n = std::clamp(Int(kRacers), 0, 16), me = Int(kPlayer);
    Progress own;
    bool haveOwn = me >= 0 && me < n && RacerOf(me, own);
    theirs = ours = 1, racers = n + (int)g_own.size();
    for (int i = 0; i < n; ++i) {
        Progress p;
        if (!RacerOf(i, p)) continue;
        if (Ahead(p, o.them)) ++theirs;
        if (i != me && haveOwn && Ahead(p, own)) ++ours;
    }
    for (auto& [id, other] : g_own) {
        if (&other != &o && Ahead(other.them, o.them)) ++theirs;
        if (haveOwn && Ahead(other.them, own)) ++ours;
    }
}

void OwnerRun(uint8_t with, Owner& o);

void OwnerUpdate() {
    void* s = Cprace();
    std::vector<uint8_t> helpers = s && SideLeading() ? SideHelpers() : std::vector<uint8_t>{};
    for (auto it = g_own.begin(); it != g_own.end();) {  // its end, or that player left it
        if (std::find(helpers.begin(), helpers.end(), it->first) != helpers.end()) {
            ++it;
            continue;
        }
        if (it->second.racing && !it->second.told) {
            int theirs, ours, racers;
            Places(it->second, theirs, ours, racers);
            SendDone(it->first, it->second, (uint8_t)theirs, (uint8_t)racers, false);
        }
        it = g_own.erase(it);
    }
    for (uint8_t with : helpers) {
        if (!g_own.count(with)) LOGI("Race for two with %s", Net().PeerName(with).c_str());
        OwnerRun(with, g_own[with]);
    }
}

void OwnerRun(uint8_t with, Owner& o) {
    const RemotePlayer* rp = Players::Instance().Get(with);
    if (!rp || !rp->ped) return;
    int stage = Int(kStage), count = Int(kCheckpoints), laps = Int(kLaps);
    if (stage < 7 || count <= 0 || count > kRoute || laps <= 0) return;
    Progress& t = o.them;
    CVector at = rp->ped->GetPosition();
    if (stage < 11) {
        t = {};  // the countdown: from the start line
    } else if (!t.done && !o.told) {
        o.racing = true;
        CVector next = Route(t.next), d = at - next;
        if (std::fabs(d.x) < Float(kRadius) && std::fabs(d.y) < Float(kRadius + 1) && std::fabs(d.z) < Float(kRadius + 2)) {
            if (++t.next >= count) t.next = 0, ++t.laps;  // as CPRACE does for its racers
            if (t.laps >= laps) {
                int done = 1, n = std::clamp(Int(kRacers), 0, 16);  // the ones that finished before it
                for (int i = 0; i < n; ++i)
                    if (Progress p; RacerOf(i, p) && p.done) ++done;
                for (auto& [id, other] : g_own) done += &other != &o && other.them.done;
                t.done = true;
                SendDone(with, o, (uint8_t)done, (uint8_t)(n + (int)g_own.size()), true);
                return;
            }
        }
    }
    if (o.told || NowMs() - o.sentMs < kStateMs) return;
    o.sentMs = NowMs();
    t.dist = (at - Route(t.next)).Length();
    int theirs, ours, racers;
    Places(o, theirs, ours, racers);
    bool last = t.laps == laps - 1 && t.next == count - 1;  // its next one is the finish
    CVector next = Route(t.next), after = Route((t.next + 1) % count);
    Writer w(proto::G_RACE);
    w.U8(OP_STATE), w.U8(with), w.U8((uint8_t)theirs), w.U8((uint8_t)racers), w.U8((uint8_t)ours);
    w.U8((uint8_t)std::min(t.laps + 1, laps)), w.U8((uint8_t)laps);
    w.Vec({next.x, next.y, next.z}), w.Vec({after.x, after.y, after.z});
    w.U8(last ? 1 : (uint8_t)std::clamp(Int(kType), 0, 8)), w.F32(last ? 6.0f : Float(kSize));
    Net().Send(proto::CH_STATE, w);
}

// Our race for the other player riding with us or near us without racing itself: our place as our screen shows it,
// twice a second
uint64_t g_watchSentMs = 0;
void SendWatch() {
    void* s = Cprace();
    int stage = s ? Int(kStage) : 0, racers = s ? Int(kRacers) : 0;
    if (!s || stage < 11 || stage > 13 || racers < 2 || racers > 16 || NowMs() - g_watchSentMs < 500) return;
    g_watchSentMs = NowMs();
    Writer w(proto::G_RACE);
    w.U8(OP_WATCH), w.U8(0xFF), w.U8((uint8_t)std::clamp(Int(kAhead) + 1, 1, racers)), w.U8((uint8_t)racers);
    Net().Send(proto::CH_STATE, w);
}

// ---------------------------------------------------------------- the one who joined
struct Joined {
    uint8_t from = 0xFF;
    uint64_t heardMs = 0;
    int place = 0, racers = 0, ownerPlace = 0, lap = 0, laps = 0;
    CVector next;
    int checkpoint = -1, blip = -1;
} g_join;

void Unmark() {
    if (g_join.checkpoint != -1) Cmd(0x06D6).I(g_join.checkpoint).Run();  // DELETE_CHECKPOINT
    if (g_join.blip != -1) Cmd(0x0164).I(g_join.blip).Run();               // REMOVE_BLIP
    g_join.checkpoint = g_join.blip = -1;
}
void JoinEnd() {
    if (g_join.from == 0xFF) return;
    Unmark();
    g_join = {};
}

void ReadState(uint8_t from, Reader& r) {
    int place = r.U8(), racers = r.U8(), ownerPlace = r.U8(), lap = r.U8(), laps = r.U8();
    Vec3 n = r.Vec(), a = r.Vec();
    int type = r.U8();
    float size = r.F32();
    if (!r.Ok() || !std::isfinite(n.x) || !std::isfinite(n.y) || !std::isfinite(n.z) || !std::isfinite(a.x) || !std::isfinite(a.y) ||
        !std::isfinite(a.z) || !std::isfinite(size) || size <= 0.0f || size > 50.0f || type > 8 || racers > 19)
        return;
    if (g_join.from != from) {
        JoinEnd();
        g_join.from = from;
        ui::TheChat().AddSystem(TR("Гонка вдвоём: вы тоже соревнуетесь, место видно справа.",
                                   "A race for two: you race too, your place shows on the right."));
        LOGI("Race for two at %s's race", Net().PeerName(from).c_str());
    }
    g_join.heardMs = NowMs();
    g_join.place = place, g_join.racers = racers, g_join.ownerPlace = ownerPlace, g_join.lap = lap, g_join.laps = laps;
    CVector next{n.x, n.y, n.z};
    if (g_join.checkpoint != -1 && (next - g_join.next).Length() < 0.5f) return;
    Unmark();  // our next checkpoint moved on
    g_join.next = next;
    Cmd(0x06D5).I(type).F(n.x).F(n.y).F(n.z).F(a.x).F(a.y).F(a.z).F(size).Out(&g_join.checkpoint).Run();  // CREATE_CHECKPOINT
    Cmd(0x018A).F(n.x).F(n.y).F(n.z).Out(&g_join.blip).Run();  // ADD_BLIP_FOR_COORD
}

// "2-е место из 5": Russian puts the ending after the number
std::string Place(int place, int of) { return Format(TR("%d-е место из %d", "place %d of %d"), place, of); }

// ---------------------------------------------------------------- one riding with the racer or near it
struct Watch {
    uint8_t from = 0xFF;
    uint64_t heardMs = 0;
    int place = 0, racers = 0;
} g_watch;
void ReadWatch(uint8_t from, Reader& r) {
    int place = r.U8(), racers = r.U8();
    if (!r.Ok() || racers < 2 || racers > 16 || place < 1 || place > racers || g_join.from == from) return;  // racing ourselves
    const RemotePlayer* rp = Players::Instance().Get(from);
    CPlayerPed* me = FindPlayerPed(0);
    if (!rp || !rp->ped || !me || rp->ped->AreaCode() != me->AreaCode() || (rp->ped->GetPosition() - me->GetPosition()).Length() > 150.0f)
        return;  // elsewhere: its race is not ours to watch
    if (g_watch.from != from) LOGI("Watching %s's race", Net().PeerName(from).c_str());
    g_watch = {from, NowMs(), place, racers};
}

// ---------------------------------------------------------------- free-roam /racha (2..5 players to waypoint)
struct Racha {
    enum class Phase { Idle, Inviting, Invited, Countdown, Racing };
    Phase phase = Phase::Idle;
    uint8_t org = 0xFF;
    CVector dst{};
    CVector startPos{};
    float startHeading = 0.0f;
    int gridSlot = 0;
    int32_t stake = 0, pot = 0;
    int carModel = 0;
    bool sameCar = false;
    bool needCar = false;
    bool needGridWarp = false;
    bool joined = false;
    uint64_t deadlineMs = 0, startMs = 0, goBannerUntil = 0;
    std::set<uint8_t> accepted, answered;
    int checkpoint = 0, blip = 0;
} g_racha;

bool ReadLocalWaypoint(CVector& out) {
    if (!game::de::Has(game::de::Id::CRadar_ms_RadarTrace)) return false;
    for (int i = 0; i < 250; ++i) {
        uintptr_t t = DE(CRadar_ms_RadarTrace) + (uintptr_t)i * 0x30;
        if (!(Ref<uint8_t>(t + 0x29) & 2) || !(Ref<uint8_t>(t + 0x2A) & 0x40)) continue;
        CVector p = Ref<CVector>(t + 0x08);
        bool ok = false;
        float z = game::de::Has(game::de::Id::CWorld_FindGroundZFor3DCoord)
                      ? Call<float>(DE(CWorld_FindGroundZFor3DCoord), p.x, p.y, 1000.0f, &ok, (CEntity**)nullptr, (void*)nullptr)
                      : 0.0f;
        out = {p.x, p.y, ok ? z : p.z};
        return true;
    }
    return false;
}

void RachaClearMarkers() {
    if (g_racha.checkpoint) Cmd(0x06D6).I(g_racha.checkpoint).Run(), g_racha.checkpoint = 0;  // DELETE_CHECKPOINT
    if (g_racha.blip) Cmd(0x0164).I(g_racha.blip).Run(), g_racha.blip = 0;                    // REMOVE_BLIP
}

void RachaReset(bool refund = false) {
    if (refund && g_racha.stake > 0 && (g_racha.phase == Racha::Phase::Countdown || g_racha.phase == Racha::Phase::Racing))
        Cmd(0x0109).I(0).I(g_racha.stake).Run();  // ADD_SCORE refund
    RachaClearMarkers();
    g_racha = {};
}

void RachaSpawnFinish() {
    RachaClearMarkers();
    CVector p = g_racha.dst;
    bool ok = false;
    if (game::de::Has(game::de::Id::CWorld_FindGroundZFor3DCoord)) {
        float z = Call<float>(DE(CWorld_FindGroundZFor3DCoord), p.x, p.y, 1000.0f, &ok, (CEntity**)nullptr, (void*)nullptr);
        if (ok) p.z = z, g_racha.dst.z = z;
    }
    // type 1 = finish (checkered) race checkpoint
    Cmd(0x06D5).I(1).F(p.x).F(p.y).F(p.z).F(p.x).F(p.y).F(p.z).F(10.0f).Out(&g_racha.checkpoint).Run();
    Cmd(0x018A).F(p.x).F(p.y).F(p.z).Out(&g_racha.blip).Run();  // ADD_BLIP_FOR_COORD
    if (g_racha.blip) Cmd(0x0165).I(g_racha.blip).I(4).Run();   // CHANGE_BLIP_COLOUR yellow
}

CVector RachaGridSpot(int slot) {
    int row = slot / 2, col = slot % 2;
    float h = g_racha.startHeading;
    CVector fwd{-std::sin(h), std::cos(h), 0.0f}, right{std::cos(h), std::sin(h), 0.0f};
    CVector p = g_racha.startPos - fwd * (7.5f * (float)row) + right * (3.8f * (float)col);
    bool ok = false;
    if (game::de::Has(game::de::Id::CWorld_FindGroundZFor3DCoord)) {
        float z = Call<float>(DE(CWorld_FindGroundZFor3DCoord), p.x, p.y, g_racha.startPos.z + 3.0f, &ok, (CEntity**)nullptr, (void*)nullptr);
        if (ok && std::fabs(z - g_racha.startPos.z) < 6.0f) p.z = z + 0.5f;
    }
    return p;
}

void RachaBeginLocal(int32_t pot, int gridSlot, const CVector& startPos, float startHeading) {
    g_racha.pot = pot;
    g_racha.gridSlot = gridSlot;
    g_racha.startPos = startPos;
    g_racha.startHeading = startHeading;
    g_racha.phase = Racha::Phase::Countdown;
    g_racha.startMs = NowMs() + 4000;
    g_racha.goBannerUntil = g_racha.startMs + 1200;
    if (g_racha.stake > 0) Cmd(0x0109).I(0).I(-g_racha.stake).Run();  // deduct bet
    CPlayerPed* me = FindPlayerPed(0);
    bool wantCar = g_racha.carModel > 0 && (g_racha.sameCar || (me && !me->InVehicle()));
    if (gridSlot == 0 && me && me->InVehicle()) wantCar = false;  // organizer (pole position) keeps their reference car
    g_racha.needCar = wantCar;
    g_racha.needGridWarp = gridSlot > 0;
    RachaSpawnFinish();
}

void RachaStartAsOrg() {
    CPlayerPed* me = FindPlayerPed(0);
    CVector sp = me && me->InVehicle() && me->Vehicle() ? me->Vehicle()->GetPosition() : (me ? me->GetPosition() : CVector{});
    float sh = 0.0f;
    if (me && me->InVehicle() && me->Vehicle() && me->Vehicle()->Matrix()) {
        CMatrix* m = me->Vehicle()->Matrix();
        sh = std::atan2(-m->forward.x, m->forward.y);
    } else if (me) {
        sh = me->CurrentRotation();
    }
    int count = 1 + (int)g_racha.accepted.size();
    int32_t pot = g_racha.stake * count;
    Writer w(proto::G_RACE);
    w.U8(OP_RACHA_START), w.U8(0xFF), w.I32(pot), w.Vec({sp.x, sp.y, sp.z}), w.F32(sh), w.U8((uint8_t)count);
    for (uint8_t id : g_racha.accepted) w.U8(id);
    Net().Send(proto::CH_RELIABLE, w);
    RachaBeginLocal(pot, 0, sp, sh);
    ui::TheChat().AddSystem(Format(TR("Гонка началась! Участников: %d, банк: $%d!", "RACHA started! Racers: %d, pot: $%d!"), count, pot));
}

void RachaCancelAsOrg(const char* msg) {
    Writer w(proto::G_RACE);
    w.U8(OP_RACHA_CANCEL), w.U8(0xFF);
    Net().Send(proto::CH_RELIABLE, w);
    RachaReset(true);
    ui::TheChat().AddSystem(msg);
}

void RachaUpdate() {
    if (g_racha.phase == Racha::Phase::Idle) return;
    uint64_t now = NowMs();
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;

    if (g_racha.phase == Racha::Phase::Inviting) {
        bool allAnswered = !Net().Peers().empty() && g_racha.answered.size() >= Net().Peers().size();
        if (allAnswered || now >= g_racha.deadlineMs) {
            if (g_racha.accepted.empty()) RachaCancelAsOrg(TR("Никто не принял вызов.", "Nobody accepted the racha."));
            else RachaStartAsOrg();
        }
        return;
    }
    if (g_racha.phase == Racha::Phase::Invited) {
        if (now >= g_racha.deadlineMs) RachaReset(false);
        return;
    }
    if (g_racha.needGridWarp && !g_racha.needCar) {
        int h = GetPedRef(me);
        CVector spot = RachaGridSpot(g_racha.gridSlot);
        float deg = g_racha.startHeading * 57.29578f;
        if (me->AreaCode() != 0) Cmd(0x04BB).I(0).Run(), Cmd(0x0860).I(h).I(0).Run();
        Cmd(0x03CB).F(spot.x).F(spot.y).F(spot.z).Run();  // LOAD_SCENE
        spot = RachaGridSpot(g_racha.gridSlot);           // re-sample GroundZ after scene loaded
        if (me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me) {
            int vh = GetVehicleRef(me->Vehicle());
            Cmd(0x00AB).I(vh).F(spot.x).F(spot.y).F(spot.z).Run();  // SET_CAR_COORDINATES
            Cmd(0x0175).I(vh).F(deg).Run();                          // SET_CAR_HEADING
            Cmd(0x04BA).I(vh).F(0.0f).Run();                         // SET_CAR_FORWARD_SPEED
        } else {
            if (me->InVehicle()) Cmd(0x0362).I(h).F(spot.x).F(spot.y).F(spot.z).Run();
            Cmd(0x00A1).I(h).F(spot.x).F(spot.y).F(spot.z).Run();  // SET_CHAR_COORDINATES
            Cmd(0x0173).I(h).F(deg).Run();                          // SET_CHAR_HEADING
        }
        g_racha.needGridWarp = false;
    }
    if (g_racha.needCar && g_racha.carModel > 0) {
        if (!IsModelLoaded(g_racha.carModel)) {
            RequestModel(g_racha.carModel, 0);
        } else {
            int h = GetPedRef(me);
            CVector spot = RachaGridSpot(g_racha.gridSlot);
            float deg = g_racha.startHeading * 57.29578f;
            if (me->AreaCode() != 0) Cmd(0x04BB).I(0).Run(), Cmd(0x0860).I(h).I(0).Run();
            Cmd(0x03CB).F(spot.x).F(spot.y).F(spot.z).Run();  // LOAD_SCENE
            spot = RachaGridSpot(g_racha.gridSlot);
            int car = -1;
            Cmd(0x00A5).I(g_racha.carModel).F(spot.x).F(spot.y).F(spot.z).Out(&car).Run();  // CREATE_CAR at F1 grid spot
            if (car >= 0) {
                Cmd(0x0175).I(car).F(deg).Run();  // SET_CAR_HEADING
                if (me->InVehicle()) Cmd(0x0362).I(h).F(spot.x).F(spot.y).F(spot.z).Run();
                Cmd(0x036A).I(h).I(car).Run();  // WARP_CHAR_INTO_CAR
                Cmd(0x01C3).I(car).Run();       // MARK_CAR_AS_NO_LONGER_NEEDED
                MarkModelNotNeeded(g_racha.carModel);
                g_racha.needCar = false;
                g_racha.needGridWarp = false;
            }
        }
    }
    if (g_racha.phase == Racha::Phase::Countdown) {
        if (me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me)
            Cmd(0x04BA).I(GetVehicleRef(me->Vehicle())).F(0.0f).Run();  // SET_CAR_FORWARD_SPEED 0 during 3..2..1
        if (now >= g_racha.startMs) g_racha.phase = Racha::Phase::Racing;
        return;
    }
    if (g_racha.phase == Racha::Phase::Racing) {
        CVector pos = me->InVehicle() && me->Vehicle() ? me->Vehicle()->GetPosition() : me->GetPosition();
        // Refresh ground Z once player approaches destination (terrain collision is now streamed in)
        float dist2d = (pos - g_racha.dst).Length2D();
        if (dist2d < 120.0f && g_racha.dst.z == 0.0f) RachaSpawnFinish();
        if (dist2d <= 16.0f && me->AreaCode() == 0) {
            int32_t pot = g_racha.pot;
            Writer w(proto::G_RACE);
            w.U8(OP_RACHA_WIN), w.U8(0xFF), w.I32(pot);
            Net().Send(proto::CH_RELIABLE, w);
            if (pot > 0) Cmd(0x0109).I(0).I(pot).Run();
            ui::TheChat().AddSystem(pot > 0 ? Format(TR("Вы выиграли гонку! Приз: $%d!", "YOU WON THE RACHA! Prize: $%d!"), pot)
                                            : TR("Вы выиграли гонку!", "YOU WON THE RACHA!"));
            RachaReset(false);
        }
    }
}

void HandleRacha(uint8_t from, uint8_t op, Reader& r) {
    if (op == OP_RACHA_INVITE) {
        Vec3 dst = r.Vec();
        int32_t stake = r.I32();
        int32_t model = r.I32();
        bool sameCar = r.U8() != 0;
        if (!r.Ok() || g_racha.phase != Racha::Phase::Idle) return;
        g_racha = {};
        g_racha.phase = Racha::Phase::Invited;
        g_racha.org = from;
        g_racha.dst = {dst.x, dst.y, dst.z};
        g_racha.stake = std::max(stake, 0);
        g_racha.carModel = model;
        g_racha.sameCar = sameCar;
        g_racha.deadlineMs = NowMs() + 15000;
        ui::TheChat().AddSystem(Format(TR("%s зовёт на гонку (ставка $%d%s)! Y — принять, N — отказаться.",
                                          "%s invites you to a RACHA ($%d%s)! Press Y to join, N to decline."),
                                       Net().PeerName(from).c_str(), g_racha.stake,
                                       sameCar ? TR(", одинаковые машины", ", same cars") : ""));
    } else if (op == OP_RACHA_JOIN) {
        bool accept = r.U8() != 0;
        if (!r.Ok() || g_racha.phase != Racha::Phase::Inviting || g_racha.org != Net().MyId()) return;
        g_racha.answered.insert(from);
        if (accept) {
            g_racha.accepted.insert(from);
            ui::TheChat().AddSystem(Format(TR("%s участвует в гонке!", "%s joined the racha!"), Net().PeerName(from).c_str()));
        }
    } else if (op == OP_RACHA_START) {
        int32_t pot = r.I32();
        Vec3 sp = r.Vec();
        float sh = r.F32();
        uint8_t n = r.U8();
        int mySlot = -1;
        for (uint8_t i = 0; i + 1 < n; ++i)
            if (r.U8() == Net().MyId()) mySlot = (int)i + 1;
        if (!r.Ok() || from != g_racha.org) return;
        if (mySlot >= 0 && (g_racha.phase == Racha::Phase::Invited || g_racha.phase == Racha::Phase::Inviting)) {
            RachaBeginLocal(pot, mySlot, {sp.x, sp.y, sp.z}, sh);
            ui::TheChat().AddSystem(Format(TR("Гонка началась! Участников: %u, банк: $%d!", "RACHA started! Racers: %u, pot: $%d!"),
                                           (unsigned)n, pot));
        } else {
            RachaReset(false);
        }
    } else if (op == OP_RACHA_WIN) {
        int32_t pot = r.I32();
        if (!r.Ok()) return;
        if (g_racha.phase == Racha::Phase::Racing || g_racha.phase == Racha::Phase::Countdown) {
            ui::TheChat().AddSystem(pot > 0
                                        ? Format(TR("%s выиграл гонку и забрал $%d!", "%s WON THE RACHA and took $%d!"),
                                                 Net().PeerName(from).c_str(), pot)
                                        : Format(TR("%s выиграл гонку!", "%s WON THE RACHA!"), Net().PeerName(from).c_str()));
            RachaReset(false);
        }
    } else if (op == OP_RACHA_CANCEL) {
        if (g_racha.org == from) {
            RachaReset(true);
            ui::TheChat().AddSystem(TR("Гонка отменена.", "Racha cancelled."));
        }
    }
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    if (!r.Ok() || (to != Net().MyId() && to != 0xFF) || from == Net().MyId() || !core::IsPlayerReady()) return;
    if (op >= OP_RACHA_INVITE && op <= OP_RACHA_CANCEL) return HandleRacha(from, op, r);
    if (op == OP_WATCH) return ReadWatch(from, r);
    if (to != Net().MyId()) return;
    if (op == OP_STATE) return ReadState(from, r);
    if (op != OP_DONE || from != g_join.from) return;
    int place = r.U8(), racers = r.U8();
    bool finished = r.U8() != 0;
    if (!r.Ok()) return;
    ui::TheChat().AddSystem(Format(finished ? TR("Финиш: %s.", "Finish: %s.") : TR("Гонка окончена: %s.", "The race is over: %s."),
                                   Place(place, racers).c_str()));
    LOGI("Race for two: %s, place %d of %d", finished ? "finished" : "over", place, racers);
    JoinEnd();
}

class RaceModule : public Module {
public:
    const char* Name() const override { return "Race"; }
    void OnInstallHooks() override { Net().SetHandler(proto::G_RACE, &Handle); }
    void OnSessionEnd() override { JoinEnd(), g_own.clear(), RachaReset(false); }
    void OnGameShutdown() override { g_join = {}, g_own.clear(), g_racha = {}; }  // the world's checkpoints and blips go with it
    void OnPeerLeave(uint8_t id) override {
        if (g_racha.org == id) RachaReset(true);
        else g_racha.accepted.erase(id), g_racha.answered.erase(id);
    }
    bool OnCommand(const std::string& cmd, const std::vector<std::string>& args) override {
        if (cmd != "racha" && cmd != "race") return false;
        if (!Net().Online() || !core::IsPlayerReady()) return true;
        if (!args.empty() && (ToLower(args[0]) == "cancelar" || ToLower(args[0]) == "cancel" || ToLower(args[0]) == "stop")) {
            if (g_racha.phase != Racha::Phase::Idle && g_racha.org == Net().MyId())
                RachaCancelAsOrg(TR("Гонка отменена.", "Racha cancelled."));
            return true;
        }
        if (Net().Peers().empty()) {
            ui::TheChat().AddSystem(TR("Нет других игроков для гонки.", "No other players online for a racha."));
            return true;
        }
        if (g_racha.phase != Racha::Phase::Idle) {
            ui::TheChat().AddSystem(TR("Гонка уже идёт (/racha cancelar).", "A racha is already active (/racha cancelar)."));
            return true;
        }
        CVector dst;
        if (!ReadLocalWaypoint(dst)) {
            ui::TheChat().AddSystem(TR("Сначала поставьте метку (waypoint) на карте!", "Set a map waypoint (target) first!"));
            return true;
        }
        int32_t stake = 0;
        bool sameCar = false;
        for (const std::string& a : args) {
            std::string lo = ToLower(a);
            if (lo == "igual" || lo == "same") sameCar = true;
            else if (int v = atoi(a.c_str()); v > 0) stake = std::min(v, 1000000);
        }
        if (stake > 0 && PlayerInfos()[0].money < stake) {
            ui::TheChat().AddSystem(Format(TR("Недостаточно денег для ставки $%d.", "Not enough money for a $%d bet."), stake));
            return true;
        }
        CPlayerPed* me = FindPlayerPed(0);
        int model = me && me->InVehicle() && me->Vehicle() ? me->Vehicle()->ModelIndex() : 0;
        g_racha = {};
        g_racha.phase = Racha::Phase::Inviting;
        g_racha.org = Net().MyId();
        g_racha.dst = dst;
        g_racha.stake = stake;
        g_racha.carModel = model;
        g_racha.sameCar = sameCar;
        g_racha.deadlineMs = NowMs() + 15000;
        Writer w(proto::G_RACE);
        w.U8(OP_RACHA_INVITE), w.U8(0xFF), w.Vec({dst.x, dst.y, dst.z}), w.I32(stake), w.I32(model), w.U8(sameCar ? 1 : 0);
        Net().Send(proto::CH_RELIABLE, w);
        ui::TheChat().AddSystem(Format(TR("Вызов на гонку отправлен (ставка $%d%s). Ждём 15 с...",
                                          "Racha invite sent ($%d%s). Waiting 15s for players..."),
                                       stake, sameCar ? TR(", одинаковые машины", ", same cars") : ""));
        return true;
    }
    bool OnKeyDown(int vk) override {
        if (g_racha.phase != Racha::Phase::Invited || g_racha.joined || !Net().Online() || !core::IsPlayerReady()) return false;
        if (vk != 'Y' && vk != 'N') return false;
        bool yes = vk == 'Y';
        if (yes && g_racha.stake > 0 && PlayerInfos()[0].money < g_racha.stake) {
            ui::TheChat().AddSystem(Format(TR("Недостаточно денег для ставки $%d.", "Not enough money for the $%d bet."), g_racha.stake));
            yes = false;
        }
        Writer w(proto::G_RACE);
        w.U8(OP_RACHA_JOIN), w.U8(g_racha.org), w.U8(yes ? 1 : 0);
        Net().Send(proto::CH_RELIABLE, w);
        if (yes) {
            g_racha.joined = true;
            ui::TheChat().AddSystem(TR("Вы приняли вызов! Ожидание старта...", "Joined the racha! Waiting for start..."));
            g_racha.deadlineMs = NowMs() + 20000;
        } else {
            RachaReset(false);
        }
        return true;
    }
    void OnPostProcess() override {
        if (!Net().Online() || !core::IsPlayerReady()) return;
        OwnerUpdate();
        SendWatch();
        RachaUpdate();
        if (g_join.from != 0xFF && NowMs() - g_join.heardMs > kQuietMs) JoinEnd();  // its race is over there
        if (g_watch.from != 0xFF && NowMs() - g_watch.heardMs > 2000) g_watch = {};
    }
    void OnRender() override {
        if (!core::IsPlayerReady() || core::GameMenuOpen()) return;
        auto& g = ui::Gfx();
        float s = g.Scale(), x = g.Width() - 48 * s, y = g.Height() * 0.34f;
        if (g_racha.phase == Racha::Phase::Invited) {
            ui::SetStatusBox(Format(TR("Гонка от %s ($%d%s)", "RACHA by %s ($%d%s)"), Net().PeerName(g_racha.org).c_str(),
                                    g_racha.stake, g_racha.sameCar ? TR(", равные авто", ", same cars") : ""),
                             g_racha.joined ? TR("Ждём старта...", "Waiting for start...") : TR("Y — участвовать, N — отказ", "Y: join, N: decline"));
        } else if (g_racha.phase == Racha::Phase::Inviting) {
            uint64_t rem = g_racha.deadlineMs > NowMs() ? (g_racha.deadlineMs - NowMs() + 999) / 1000 : 0;
            ui::SetStatusBox(Format(TR("Гонка: ждём игроков (%zu) — %llu с", "RACHA: waiting (%zu joined) — %llu s"),
                                    g_racha.accepted.size() + 1, (unsigned long long)rem),
                             "/racha cancelar");
        } else if (g_racha.phase == Racha::Phase::Countdown) {
            uint64_t rem = g_racha.startMs > NowMs() ? (g_racha.startMs - NowMs() + 999) / 1000 : 1;
            g.GameText(ui::GAME_FONT_PRICEDOWN, g.Width() * 0.5f, g.Height() * 0.28f, std::to_string(rem), 96 * s, 0xFFE2C063,
                       ui::TEXT_CENTER);
        } else if (g_racha.phase == Racha::Phase::Racing) {
            if (NowMs() < g_racha.goBannerUntil)
                g.GameText(ui::GAME_FONT_PRICEDOWN, g.Width() * 0.5f, g.Height() * 0.28f, "GO!", 96 * s, 0xFF66E07A, ui::TEXT_CENTER);
            if (CPlayerPed* me = FindPlayerPed(0)) {
                CVector p = me->InVehicle() && me->Vehicle() ? me->Vehicle()->GetPosition() : me->GetPosition();
                int dist = (int)std::lround((p - g_racha.dst).Length2D());
                g.Text(ui::FONT_MENU_SMALL, x, y, "RACHA", 0xFFE2C063, ui::TEXT_RIGHT | ui::TEXT_OUTLINE);
                y += g.LineHeight(ui::FONT_MENU_SMALL);
                g.GameText(ui::GAME_FONT_PRICEDOWN, x, y, Format("%dm", dist), 46 * s, 0xFFFFFFFF, ui::TEXT_RIGHT);
                if (g_racha.pot > 0) {
                    y += 50 * s;
                    g.Text(ui::FONT_SMALL, x, y, Format("$%d", g_racha.pot), 0xFF66E07A, ui::TEXT_RIGHT | ui::TEXT_OUTLINE);
                }
            }
        }
        if (g_join.from == 0xFF && g_watch.from != 0xFF) {  // the place of the one we ride with
            g.Text(ui::FONT_MENU_SMALL, x, y, Format(TR("Место игрока %s", "%s's place"), Net().PeerName(g_watch.from).c_str()),
                   0xFFE2C063, ui::TEXT_RIGHT | ui::TEXT_OUTLINE);
            y += g.LineHeight(ui::FONT_MENU_SMALL);
            g.GameText(ui::GAME_FONT_PRICEDOWN, x, y, Format("%d/%d", g_watch.place, g_watch.racers), 52 * s, 0xFFFFFFFF, ui::TEXT_RIGHT);
            return;
        }
        if (g_join.from == 0xFF || !g_join.racers) return;
        g.Text(ui::FONT_MENU_SMALL, x, y, TR("Место", "Place"), 0xFFE2C063, ui::TEXT_RIGHT | ui::TEXT_OUTLINE);
        y += g.LineHeight(ui::FONT_MENU_SMALL);
        g.GameText(ui::GAME_FONT_PRICEDOWN, x, y, Format("%d/%d", g_join.place, g_join.racers), 52 * s, 0xFFFFFFFF, ui::TEXT_RIGHT);
        y += 56 * s;
        if (g_join.laps > 1) {
            g.Text(ui::FONT_SMALL, x, y, Format(TR("Круг %d из %d", "Lap %d of %d"), g_join.lap, g_join.laps), 0xFFFFFFFF,
                   ui::TEXT_RIGHT | ui::TEXT_OUTLINE);
            y += g.LineHeight(ui::FONT_SMALL);
        }
        g.Text(ui::FONT_SMALL, x, y, Format("%s: %d/%d", Net().PeerName(g_join.from).c_str(), g_join.ownerPlace, g_join.racers),
               0xFFB4C8DC, ui::TEXT_RIGHT | ui::TEXT_OUTLINE);
    }

    static RaceModule& Instance() {
        static RaceModule m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&RaceModule::Instance()); }
} g_reg;
}  // namespace

bool ForTwo() { return !g_own.empty() && Cprace(); }

}  // namespace coop::race
