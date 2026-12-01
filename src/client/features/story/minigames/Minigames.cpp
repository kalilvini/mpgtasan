// The story's music minigames played by two. DE script numbers below come from mainV1.scm and scriptv1.img.
#include "features/story/minigames/Minigames.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/session/Flow.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::minigames {

namespace {
using namespace game;
using game::script::Cmd;
using game::de::Id;

enum : uint8_t { BEAT_PRELOAD = 1, BEAT_PLAY = 2, BEAT_STOP = 3, BEAT_DANCE = 5, BEAT_TIME = 6 };
enum : uint8_t { SCORE_JOIN = 1, SCORE_POINTS = 2, SCORE_DONE = 3 };
enum : uint8_t { KIND_LOWRIDER = 1, KIND_DANCE = 2 };
constexpr uint32_t kBdisply = 0x1F6E1;  // DE mainV1.scm: BDISPLY (1.0 0x1CDEA)
constexpr int kDanceScript = 25;        // DE scriptv1.img: dance.scm (1.0 35)
constexpr int kLoanerModel = 567, kHydraulics = 1087;
constexpr int kGirlModel = 64;

// DE SWEET6 in mainV1.scm: the same meet cameras as 1.0 (0x9A41C, 0x9A771).
const CVector kMeetCar{1793.496f, -1907.423f, 12.399f};
const CVector kOpenCam{1788.516f, -1910.318f, 14.890f}, kOpenLook{1789.355f, -1909.843f, 14.627f};
const CVector kMeetCams[5] = {{1803.978f, -1909.369f, 15.067f}, {1795.369f, -1900.999f, 14.179f},
                              {1788.793f, -1902.990f, 13.720f}, {1789.377f, -1912.195f, 14.067f},
                              {1796.409f, -1912.231f, 13.832f}};

// DE mainV1.scm globals (byte offsets into ScriptSpace); comments are the 1.0 offsets.
int32_t& Var(uint32_t off) { return Ref<int32_t>(DE(CTheScripts_ScriptSpace) + off); }
constexpr uint32_t kLowRunning = 4160, kLowScore = 4164;  // 4068, 4072
constexpr uint32_t kLowHit = 4280, kBeatStop = 4296, kBeatShown = 4312;  // 4172, 4176, 4192
// DE dance.scm: flags, score, then the six five-float camera arrays (1.0 21180, 21184, 21260).
constexpr uint32_t kDanceFlags = 26872, kDanceScore = 26876;
constexpr uint32_t kDanceCams = 26952;
constexpr int kDanceCamFloats = 30;
// DE: CRunningScript::Process and game::script::Cmd use name +0x10 and locals +0x6C (map_game.tsv/Script.cpp).
constexpr int kScriptName = 0x10, kScriptLocals = 0x6C;

std::string ScriptName(void* script) {
    return script ? std::string(Field<char[8]>(script, kScriptName), strnlen(Field<char[8]>(script, kScriptName), 8))
                  : std::string();
}

// ---------------------------------------------------------------- host
struct Taking {  // a partner who plays along
    int32_t lastBeat = -1, danceTotal = 0;
    bool done = false;
};
struct Host {
    uint8_t kind = 0;
    bool joined = false, done = false;
    uint64_t holdUntil = 0;
    std::map<uint8_t, Taking> took;
} g_host;

void SendBeat(uint8_t op, const std::function<void(Writer&)>& more = nullptr) {
    Writer w(proto::G_BEAT);
    w.U8(op);
    if (more) more(w);
    Net().Send(proto::CH_RELIABLE, w);
}

// DE has no CAEStreamThread here: the static audio-hardware getter returns the same track position in milliseconds.
void SendBeatTime() {
    static uint64_t lastMs = 0;
    if (NowMs() - lastMs < 100 || !de::Has(Id::CAEAudioHardware_GetTrackPlayTime)) return;
    lastMs = NowMs();
    int status = 0;
    Cmd(0x0953).Out(&status).Run();  // GET_BEAT_TRACK_STATUS: 3 playing
#ifdef __ANDROID__  // a member there
    int32_t t = status == 3 ? Call<int32_t>(DE(CAEAudioHardware_GetTrackPlayTime), (void*)DE(AEAudioHardware)) : -1;
#else
    int32_t t = status == 3 ? Call<int32_t>(DE(CAEAudioHardware_GetTrackPlayTime)) : -1;
#endif
    if (t < 0) return;
    Writer w(proto::G_BEAT);
    w.U8(BEAT_TIME);
    w.I32(t);
    Net().Send(proto::CH_STATE, w);
}

void ReleaseHold() {
    if (!g_host.holdUntil) return;
    g_host.holdUntil = 0;
    if (g_host.kind == KIND_LOWRIDER) Var(kLowRunning) = 0;
    else Var(kDanceFlags) &= 0x7FFFFFFF;
    LOGI("Minigame %u: its end goes on (%s)", g_host.kind, g_host.done ? "the partner is done" : "no word from the partner");
}

void HandleScore(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), kind = r.U8();
    int32_t beat = r.I32(), points = r.I32();
    if (!r.Ok() || !Net().IsHost() || from == Net().MyId() || kind != g_host.kind || !g_host.kind) return;
    Taking& t = g_host.took[from];
    if (op == SCORE_JOIN) {
        g_host.joined = true;
        LOGI("Minigame %u: player %u plays along", kind, from);
    } else if (op == SCORE_POINTS && kind == KIND_LOWRIDER) {
        if (beat <= t.lastBeat) return;  // each beat once
        t.lastBeat = beat;
        Var(kLowScore) += std::clamp(points, 0, 500);
    } else if (op == SCORE_POINTS && kind == KIND_DANCE) {
        if (points > t.danceTotal) Var(kDanceScore) += std::min(points - t.danceTotal, 200);
        t.danceTotal = std::max(t.danceTotal, points);  // a quit zeroes only the partner's own run
    } else if (op == SCORE_DONE) {
        t.done = true;
        for (auto& [id, other] : g_host.took)  // the end waits for the last of those who play along
            if (!other.done) return;
        g_host.done = true;
        ReleaseHold();
    }
}

// ---------------------------------------------------------------- partner
struct Partner {
    uint8_t kind = 0;
    int stage = 0;
    int16_t track = 0;
    CVector at;
    float heading = 0.0f;
    int car = -1;
    bool loaner = false, play = false;
    int32_t lastBeat = -1;
    int combo = 0, perfect = 0, good = 0, bad = 0, judged = 0;
    uint8_t index = 0;
    int32_t sent = -1;
    uint64_t since = 0;
    bool sawThread = false;
    float cams[kDanceCamFloats] = {};
    int girl = -1;
    bool girlOnCar = false, girlShared = false, ifp = false;
    int level = -1, shown = -1, cheers = 0, boos = 0, lastMove = 0;
    bool slip = false;
    const char* once = nullptr;
    const char* loop = nullptr;
    uint64_t onceMs = 0;
    CVector hostCar, camShift;
    int cam = -2;
    uint64_t camMs = 0;
    bool camButton = false;
} g_part;

struct BeatClock {
    bool have = false;
    int64_t offset = 0;
    uint64_t recvMs = 0;
} g_clock;
void HearBeatTime(int32_t t) {
    int64_t sample = (int64_t)t - (int64_t)NowMs();
    if (!g_clock.have || std::abs(sample - g_clock.offset) > 250) g_clock.offset = sample;
    else g_clock.offset += (sample - g_clock.offset) / 8;
    g_clock.have = true, g_clock.recvMs = NowMs();
}

// DE GetBeatInfo calls the static getter at this call site; replacing its result retimes both BDISPLY and our judge.
#ifdef __ANDROID__  // CAEAudioHardware::GetTrackPlayTime() is a member there: `this` in x0 is passed on
using PlayTimeFn = int32_t (*)(void*);
#else
using PlayTimeFn = int32_t (*)();
#endif
PlayTimeFn g_origPlayTime = nullptr;
bool g_beatHook = false;
#ifdef __ANDROID__
int32_t HookBeatPlayTime(void* self) {
    int32_t own = g_origPlayTime(self);
#else
int32_t HookBeatPlayTime() {
    int32_t own = g_origPlayTime();
#endif
    if (own < 0 || g_part.kind != KIND_LOWRIDER || g_part.stage != 2 || !g_clock.have || NowMs() - g_clock.recvMs > 2000)
        return own;
    return (int32_t)std::max<int64_t>(0, (int64_t)NowMs() + g_clock.offset);
}

void SendScore(uint8_t op, int32_t beat, int32_t points) {
    Writer w(proto::G_BEAT_SCORE);
    w.U8(op);
    w.U8(g_part.kind);
    w.I32(beat);
    w.I32(points);
    Net().Send(proto::CH_RELIABLE, w);
}

bool Eligible(const CVector& at, float range) {
    CPlayerPed* me = FindPlayerPed(0);
    return flow::InHostWorld() && core::IsPlayerReady() && me->Health() > 0.0f && !RunningMission() &&
           (me->GetPosition() - at).Length2D() < range;
}

// LOWGAME's eight directions (1.0 0x1C934; the same thresholds and key ids occur in DE mainV1.scm).
int Direction(int x, int y) {
    if (x * x + y * y <= 64 * 64) return 0;
    float a = std::atan2((float)x, (float)-y) * 57.29578f;
    float m = std::fabs(a);
    if (m < 15.0f) return 13;
    if (m < 75.0f) return a > 0 ? 11 : 15;
    if (m < 105.0f) return a > 0 ? 10 : 9;
    if (m < 165.0f) return a > 0 ? 16 : 12;
    return 14;
}

// LOWGAME's beat grading (1.0 0x1A5AD; DE LOWGAME keeps the same proximity windows and grades).
int Grade(int t, int key, int dir) {
    if (!dir) return t < -200 ? 3 : -1;
    if (dir != key) return 5;
    int a = std::abs(t);
    return a < 35 ? 0 : a < 50 ? 1 : a < 100 ? 2 : t < 0 ? 3 : 4;
}

void GirlAnim(const char* name, bool loop) {
    Cmd(0x0812).I(g_part.girl).S(name).S("LOWRIDER").F(4.0f).I(loop).I(0).I(0).I(loop ? 0 : 1).I(-1).Run();
}
void GirlPlay(const char* once, const char* loop) {
    GirlAnim(once ? once : loop, !once);
    g_part.once = once, g_part.loop = loop, g_part.onceMs = NowMs();
}
float GirlProgress() {
    if (!g_part.once) return 1.0f;
    float t = NowMs() - g_part.onceMs < 250 ? 0.0f : 1.0f;
    if (Cmd(0x0611).I(g_part.girl).S(g_part.once).Run()) Cmd(0x0613).I(g_part.girl).S(g_part.once).Out(&t).Run();
    return t;
}
void SpawnGirl() {
    if (!IsModelLoaded(kGirlModel)) LoadModelNow(kGirlModel);
    int girl = -1;
    Cmd(0x009A).I(24).I(kGirlModel).F(g_part.at.x).F(g_part.at.y).F(g_part.at.z + 2.0f).Out(&girl).Run();
    if (girl < 0) return;
    g_part.girl = girl;
    Cmd(0x0430).I(girl).I(g_part.car).I(0).Run();
    if (!Cmd(0x0137).I(g_part.car).I(kLoanerModel).Run()) return;
    Cmd(0x0792).I(girl).Run();
    Cmd(0x0464).I(girl).I(g_part.car).F(0.62f).F(0.31f).F(-0.167f).I(0).F(0.0f).I(0).Run();
    g_part.girlOnCar = true;
    if (!Cmd(0x04EE).S("LOWRIDER").Run()) Cmd(0x04ED).S("LOWRIDER").Run(), g_part.ifp = true;
}

// DE LOWGAME 0x1D0F4..0x1E60B (1.0 0x1ABAB..0x1B947); SWEET6's attachment is unchanged (1.0 0x9A517).
void MoveGirl(int move) {
    int& level = g_part.level;
    if (!g_part.girlOnCar || !GetPed(g_part.girl) || !Cmd(0x04EE).S("LOWRIDER").Run()) return;
    static const char* const kLoop[] = {"LRGIRL_L0_LOOP", "LRGIRL_L1_LOOP", "LRGIRL_L2_LOOP",
                                        "LRGIRL_L3_LOOP", "LRGIRL_L4_LOOP", "LRGIRL_L5_LOOP"};
    static const char* const kUp[] = {"LRGIRL_L0_TO_L1", "LRGIRL_L1_TO_L2", "LRGIRL_L2_TO_L3", "LRGIRL_L3_TO_L4", "LRGIRL_L4_TO_L5"};
    static const char* const kBounce[] = {"LRGIRL_L0_BNCE", "LRGIRL_L1_BNCE", "LRGIRL_L2_BNCE",
                                          "LRGIRL_L3_BNCE", "LRGIRL_L4_BNCE", "LRGIRL_L5_BNCE"};
    if (g_part.shown == -1 && !g_part.loop) GirlPlay(nullptr, "LRGIRL_IDLELOOP");
    if (level == -1 && move) level = 0;
    if (level == 0 && g_part.cheers > 5) level = 1, g_part.cheers = 0;
    if (level == 1 && g_part.cheers > 5) level = 2, g_part.cheers = g_part.boos = 0;
    for (int n = 2; n <= 4; ++n)
        if (level == n) {
            if (g_part.cheers > 5) level = n + 1, g_part.cheers = g_part.boos = 0;
            if (g_part.boos > 1) level = n - 1, g_part.boos = 0;
        }
    if (level == 5 && g_part.boos > 1) level = 4, g_part.cheers = g_part.boos = 0;
    if (level != g_part.shown) {
        int from = g_part.shown;
        if (from == -1 && level == 0) GirlPlay("LRGIRL_IDLE_TO_L0", kLoop[0]);
        else if (from >= 0 && level == from + 1) GirlPlay(kUp[from], kLoop[level]);
        else if (from > 1 && level == 1) GirlPlay("LRGIRL_L345_TO_L1", kLoop[1]);
        else if (from == 1 && level == 0) GirlPlay("LRGIRL_L12_TO_L0", kLoop[0]);
        g_part.shown = level;
    }
    if (move && move != g_part.lastMove) {
        g_part.lastMove = move;
        if (level >= 0 && (!g_part.once || strstr(g_part.once, "_BNCE") || GirlProgress() >= 0.9f))
            GirlPlay(kBounce[level], g_part.loop ? g_part.loop : kLoop[level]);
    }
    if (g_part.slip) {
        g_part.slip = false;
        if (!move && level > 0) {
            if (!Cmd(0x0611).I(g_part.girl).S("LRGIRL_BDBNCE").Run()) GirlPlay("LRGIRL_BDBNCE", kLoop[1]);
            level = g_part.shown = 1;
        }
    }
    if (g_part.once && GirlProgress() >= 0.99f) {
        g_part.once = nullptr;
        GirlAnim(g_part.loop, true);
    }
}

void PlaceCamera() {
    CVector src = (g_part.cam < 0 ? kOpenCam : kMeetCams[g_part.cam]) + g_part.camShift, look = kOpenLook + g_part.camShift;
    if (CVehicle* v = g_part.cam >= 0 ? GetVehicle(g_part.car) : nullptr) look = v->GetPosition();
    Cmd(0x015F).F(src.x).F(src.y).F(src.z).F(0.0f).F(0.0f).F(0.0f).Run();
    Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();
}
void StartCamera() {
    if ((g_part.hostCar - kMeetCar).Length() > 30.0f) return;
    g_part.camShift = g_part.at - g_part.hostCar;
    g_part.cam = -1, g_part.camMs = NowMs();
    Cmd(0x0826).I(0).Run();
    Cmd(0x0581).I(0).Run();
    PlaceCamera();
}
void TurnCamera() {
    if (g_part.cam == -2 || SceneWatched()) return;
    bool button = game::script::PadHeld(13);
    if ((button && !g_part.camButton) || NowMs() - g_part.camMs > 5000) {
        g_part.cam = (g_part.cam + 1) % 5, g_part.camMs = NowMs();
        PlaceCamera();
    }
    // Limitation: DE's m_bLookingAtPlayer offset is unproved; map it to restore the 1.0 camera-reassertion check.
    g_part.camButton = button;
}

void FinishLowrider() {
    Var(kBeatStop) = 1;
    int status = 0;
    Cmd(0x0953).Out(&status).Run();
    if (status == 3) Cmd(0x0955).Run();
    Cmd(0x0221).I(0).I(0).Run();
    Cmd(0x09EE).I(0).Run();
    if (g_part.cam != -2) {
        if (!SceneWatched()) {
            Cmd(0x02EB).Run();
            Cmd(0x0373).Run();
        }
        Cmd(0x0826).I(1).Run();
        Cmd(0x0581).I(1).Run();
    }
    if (g_part.girl >= 0 && GetPed(g_part.girl)) Cmd(0x009B).I(g_part.girl).Run();
    if (g_part.ifp) Cmd(0x04EF).S("LOWRIDER").Run();
    if (GetVehicle(g_part.car)) {
        Cmd(0x020A).I(g_part.car).I(1).Run();
        if (g_part.loaner) Cmd(0x01C3).I(g_part.car).Run();
    }
    SendScore(SCORE_DONE, 0, 0);
    LOGI("Lowrider contest: our part is over");
    g_part = {};
    g_clock = {};
}

void StartLowrider(int16_t track, const CVector& hostCar, float heading) {
    if (!g_beatHook) return;
    CPlayerPed* me = FindPlayerPed(0);
    if (!Eligible(hostCar, 60.0f)) return;
    CVector right = PartnerSide(heading, Net().MyId(), 4.5f);
    CVector at = hostCar + right;  // beside the host's car, the same way
    int car = -1;
    bool loaner = false;
    if (CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr; v && v->Driver() == me && Cmd(0x0803).I(GetVehicleRef(v)).Run())
        car = GetVehicleRef(v);
    if (car < 0) {
        if (!IsModelLoaded(kLoanerModel)) LoadModelNow(kLoanerModel);
        Cmd(0x00A5).I(kLoanerModel).F(at.x).F(at.y).F(at.z).Out(&car).Run();
        if (car < 0) return;
        loaner = true;
        Cmd(0x06E9).I(kHydraulics).Run();
        if (!Cmd(0x06EA).I(kHydraulics).Run()) LoadModelNow(kHydraulics);
        int mod = -1;
        Cmd(0x06E7).I(car).I(kHydraulics).Out(&mod).Run();
    }
    int h = GetPedRef(me);
    if (!me->InVehicle() || GetVehicleRef(me->Vehicle()) != car) {
        if (me->InVehicle()) {
            CVector p = me->GetPosition();
            Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z + 1.0f).Run();
        }
        Cmd(0x036A).I(h).I(car).Run();
    }
    Cmd(0x00AB).I(car).F(at.x).F(at.y).F(at.z).Run();
    Cmd(0x0175).I(car).F(heading * 57.29578f).Run();
    Cmd(0x020A).I(car).I(4).Run();
    Cmd(0x0221).I(0).I(1).Run();
    Cmd(0x09EE).I(1).Run();
    Cmd(0x0952).I(track).Run();
    g_part = {};
    g_clock = {};
    g_part.kind = KIND_LOWRIDER, g_part.stage = 1, g_part.track = track, g_part.at = at, g_part.heading = heading;
    g_part.car = car, g_part.loaner = loaner, g_part.since = NowMs(), g_part.hostCar = hostCar;
    SpawnGirl();
    LOGI("Lowrider contest: our car beside the host's (%s, %s)", loaner ? "a loaner" : "our own",
         g_part.girlOnCar ? "a girl on its door" : g_part.girl >= 0 ? "a girl beside us" : "no girl");
}

// DE LOWGAME 0x1EECE..0x1F05F (1.0 0x1C5BF).
void Combo() {
    if (g_part.judged < 4) return;
    const char* text;
    if (g_part.perfect == 4) {
        text = g_part.combo >= 1 ? "DNC_002" : "DNC_004";
        g_part.combo = g_part.combo >= 1 ? 2 : 1;
    } else if (g_part.good > g_part.bad || g_part.combo == 2) {
        text = "DNC_004";
        g_part.combo = 1;
    } else {
        text = "DNC_003";
        g_part.combo = 0;
    }
    Cmd(0x00BA).S8(text).I(50000).I(7).Run();
    g_part.judged = g_part.perfect = g_part.good = g_part.bad = 0;
}

void JudgeBeat(int dir) {
    int t = 0, key = 0, n = 0;
    Cmd(0x07B1).I(0).Out(&t).Out(&key).Out(&n).Run();
    if (n == g_part.lastBeat) return;
    int grade = Grade(t, key, dir);
    if (grade < 0) return;
    g_part.lastBeat = n;
    Combo();
    int points = (grade == 0 ? 50 : grade == 1 ? 20 : grade == 2 ? 10 : 0) * (g_part.combo == 2 ? 10 : 1);
    ++g_part.judged;
    if (grade == 0) ++g_part.perfect;
    else if (grade <= 2) ++g_part.good;
    else ++g_part.bad;
    if (grade <= 1) ++g_part.cheers;
    else ++g_part.boos;
    g_part.slip = grade >= 3;
    Var(kLowHit) = grade == 0 ? 3 : grade == 1 ? 2 : 1;
    Cmd(0x015B).I(0).I(200).I(grade == 0 ? 255 : grade == 1 ? 200 : grade == 2 ? 110 : 50).Run();
    SendScore(SCORE_POINTS, n, points);
}

void PlayLowrider() {
    int t = 0, key = 0, n = 0;
    Cmd(0x07B1).I(-1).Out(&t).Out(&key).Out(&n).Run();
    if (key == 33) return FinishLowrider();
    int lx = 0, ly = 0, rx = 0, ry = 0;
    int32_t sticks[4] = {};
    game::script::PadSticks(sticks);
    lx = sticks[0], ly = sticks[1], rx = sticks[2], ry = sticks[3];
    int dir = Direction(rx, ry);
    JudgeBeat(dir);
    MoveGirl(dir);
    TurnCamera();
}

void StartDance(uint8_t index, const CVector& at, float heading, int16_t track, const float* cams) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!Eligible(at, 40.0f)) return;
    CVector right = PartnerSide(heading * 0.0174533f, Net().MyId(), 1.8f);
    g_part = {};
    g_part.kind = KIND_DANCE, g_part.stage = 1, g_part.index = index, g_part.track = track, g_part.heading = heading;
    g_part.at = at + right;  // beside the host, out of its CLEAR_AREA
    g_part.since = NowMs();
    for (int i = 0; i < kDanceCamFloats; ++i)
        g_part.cams[i] = cams[i] + (i / 5 % 3 == 0 ? right.x : i / 5 % 3 == 1 ? right.y : 0.0f);
    if (me->InVehicle()) {
        CVector p = me->GetPosition();
        Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z + 1.0f).Run();
    }
    Cmd(0x08A9).I(index).Run();
    LOGI("Dance: ours beside the host's");
}

void* DanceThread() {
    for (void* s = Ref<void*>(DE(CTheScripts_pActiveScripts)); s; s = Field<void*>(s, 0x00))
        if (ScriptName(s) == "dance") return s;
    return nullptr;
}

void UpdatePartner() {
    if (!g_part.kind) return;
    bool hostOn = HostMissionRecent(0);
    if (g_part.kind == KIND_LOWRIDER) {
        if (!hostOn || !GetVehicle(g_part.car)) return FinishLowrider();
        if (g_part.stage == 1) {
            MoveGirl(0);
            if (g_part.girlOnCar && !g_part.girlShared)
                g_part.girlShared = SharePersonOnCar(true, g_part.girl, g_part.car, 0.62f, 0.31f, -0.167f);
            int status = 0;
            Cmd(0x0953).Out(&status).Run();
            if (!g_part.play || status != 2) {
                if (NowMs() - g_part.since > 30000) FinishLowrider();
                return;
            }
            Cmd(0x0954).Run();
            Var(kBeatShown) = 0;
            Cmd(0x004F).I((int32_t)kBdisply).End().Run();
            SendScore(SCORE_JOIN, 0, 0);
            g_part.stage = 2;
            StartCamera();
            return;
        }
        return PlayLowrider();
    }
    if (g_part.stage == 1) {
        if (!Cmd(0x08AB).I(g_part.index).Run()) {
            if (NowMs() - g_part.since > 10000) g_part = {};
            return;
        }
        memcpy(&Var(kDanceCams), g_part.cams, sizeof g_part.cams);
        Cmd(0x0913).I(g_part.index).F(g_part.at.x).F(g_part.at.y).F(-100.0f).F(g_part.heading).I(g_part.track).I(-1).End().Run();
        SendScore(SCORE_JOIN, 0, 0);
        g_part.stage = 2, g_part.since = NowMs();
        return;
    }
    void* dance = DanceThread();
    if (dance) {
        g_part.sawThread = true;
        // Limitation: DE dance.scm has no mapped equivalent of 1.0's $21192 quit request; find its new exit path to end early with the host.
        if (Var(kDanceScore) != g_part.sent) g_part.sent = Var(kDanceScore), SendScore(SCORE_POINTS, 0, g_part.sent);
        return;
    }
    if (!g_part.sawThread && NowMs() - g_part.since < 5000) return;
    SendScore(SCORE_DONE, 0, 0);
    Cmd(0x090F).I(g_part.index).Run();
    LOGI("Dance: ours is over");
    g_part = {};
}

void HandleBeat(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    if (from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady()) return;
    if (op == BEAT_PRELOAD) {
        int16_t track = r.I16();
        uint8_t kind = r.U8();
        Vec3 at = r.Vec();
        float heading = r.F32();
        if (r.Ok() && kind == KIND_LOWRIDER && track >= 0 && track < 14 && std::isfinite(heading) && !g_part.kind)
            StartLowrider(track, {at.x, at.y, at.z}, heading);
    } else if (op == BEAT_PLAY) {
        if (g_part.kind == KIND_LOWRIDER) g_part.play = true;
    } else if (op == BEAT_TIME) {
        int32_t t = r.I32();
        if (r.Ok() && g_part.kind == KIND_LOWRIDER && t >= 0) HearBeatTime(t);
    } else if (op == BEAT_STOP) {
        if (g_part.kind == KIND_LOWRIDER) FinishLowrider();
    } else if (op == BEAT_DANCE) {
        uint8_t index = r.U8();
        Vec3 at = r.Vec();
        float heading = r.F32();
        int16_t track = r.I16();
        float cams[kDanceCamFloats];
        bool finite = std::isfinite(heading);
        for (float& c : cams) c = r.F32(), finite = finite && std::isfinite(c);
        if (r.Ok() && finite && index == kDanceScript && track >= 0 && track < 14 && !g_part.kind)
            StartDance(index, {at.x, at.y, at.z}, heading, track, cams);
    }
}

class Minigames : public Module {
public:
    const char* Name() const override { return "Minigames"; }
    void OnInstallHooks() override {
        Net().SetHandler(proto::G_BEAT, &HandleBeat);
        Net().SetHandler(proto::G_BEAT_SCORE, &HandleScore);
        g_beatHook = de::Has(Id::CAEAudioHardware_GetTrackPlayTime) &&
                     de::Has(Id::CAEAudioHardware_GetBeatInfo_GetTrackPlayTime_call) &&
                     mem::RedirectCallFn(DE(CAEAudioHardware_GetBeatInfo_GetTrackPlayTime_call), &HookBeatPlayTime, &g_origPlayTime);
        if (!g_beatHook) LOGW("Minigames: beat clock hook unavailable; the partner's lowrider contest is off");
    }
    void OnPostProcess() override {
        if (!Net().Online() || !core::IsPlayerReady()) return;
        if (Net().IsHost()) {
            if (g_host.holdUntil && (g_host.done || NowMs() > g_host.holdUntil)) ReleaseHold();
            if (g_host.kind && !g_host.holdUntil && !HostReplicating()) g_host = {};
            if (g_host.kind == KIND_LOWRIDER && !Net().Peers().empty()) SendBeatTime();
        } else {
            UpdatePartner();
        }
    }
    void OnSessionEnd() override {
        if (g_part.kind == KIND_LOWRIDER && core::IsPlayerReady()) FinishLowrider();
        g_host = {}, g_part = {}, g_clock = {};
    }
    void OnGameStarted() override { g_host = {}, g_part = {}, g_clock = {}; }
    void OnPeerLeave(uint8_t id) override {
        g_host.took.erase(id);
        g_host.joined = !g_host.took.empty();
        if (!g_host.joined) ReleaseHold();
    }

    static Minigames& Instance() {
        static Minigames m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Minigames::Instance()); }
} g_reg;
}  // namespace

void AfterCommand(void* script, uint16_t op, const uint8_t* ip, bool story) {
    const auto* p = (const int32_t*)DE(CTheScripts_ScriptParams);
    if (op == 0x0952 && story) {
        CPlayerPed* me = FindPlayerPed(0);
        CVehicle* v = me && me->InVehicle() ? me->Vehicle() : nullptr;
        if (!v) return;
        g_host = {};
        g_host.kind = KIND_LOWRIDER;
        CVector at = v->GetPosition();
        float heading = v->GetHeading();
        int16_t track = (int16_t)p[0];
        SendBeat(BEAT_PRELOAD, [&](Writer& w) { w.I16(track), w.U8(KIND_LOWRIDER), w.Vec({at.x, at.y, at.z}), w.F32(heading); });
        LOGI("Lowrider contest (track %d): the partners may join", track);
    } else if (op == 0x0954 && story && g_host.kind == KIND_LOWRIDER) {
        SendBeat(BEAT_PLAY);
    } else if (op == 0x0955 && g_host.kind == KIND_LOWRIDER) {
        SendBeat(BEAT_STOP);
    } else if (op == 0x0913 && story) {
        int32_t index = -1;
        if (!ip || !game::script::ArgValue(ip + 2, index) || index != kDanceScript) return;
        void* dance = Ref<void*>(DE(CTheScripts_pActiveScripts));
        if (!dance || (ScriptName(dance) != "noname" && ScriptName(dance) != "dance")) return;
        const auto* loc = (const int32_t*)((uint8_t*)dance + kScriptLocals);
        float x, y, z, heading;
        memcpy(&x, &loc[0], 4), memcpy(&y, &loc[1], 4), memcpy(&z, &loc[2], 4), memcpy(&heading, &loc[3], 4);
        if (loc[5] != -1) return;
        g_host = {};
        g_host.kind = KIND_DANCE;
        int16_t track = (int16_t)loc[4];
        SendBeat(BEAT_DANCE, [&](Writer& w) {
            w.U8((uint8_t)kDanceScript), w.Vec({x, y, z}), w.F32(heading), w.I16(track);
            for (int i = 0; i < kDanceCamFloats; ++i) w.F32(Ref<float>(DE(CTheScripts_ScriptSpace) + kDanceCams + i * 4));
        });
        LOGI("Dance (track %d): the partners may join", track);
    }
    if (!g_host.joined || g_host.done || g_host.holdUntil || !ip || ip[2] != 0x02) return;
    uint16_t var = *(const uint16_t*)(ip + 3);
    std::string name = ScriptName(script);
    if (op == 0x0004 && g_host.kind == KIND_LOWRIDER && name == "lowgame" && var == kLowRunning && Var(kLowRunning) == 0) {
        Var(kLowRunning) = 1;
        g_host.holdUntil = NowMs() + 3000;
    } else if (op == 0x08C0 && g_host.kind == KIND_DANCE && name == "dance" && var == kDanceFlags) {
        Var(kDanceFlags) |= (int32_t)0x80000000;
        g_host.holdUntil = NowMs() + 3000;
    }
    if (g_host.holdUntil) LOGI("Minigame %u: its end waits for the partner's last points", g_host.kind);
}

bool OwnDance() { return g_part.kind == KIND_DANCE && g_part.stage == 2; }
bool HostMinigame() { return g_host.kind != 0; }
bool PartnerShowsOwn(void* script) {
    return g_host.kind == KIND_LOWRIDER && g_host.joined && ScriptName(script) == "lowgame";
}

}  // namespace coop::minigames
