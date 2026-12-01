// Pool for two over the network. DE: POOL2's local indices come from mainV1.scm (mission 8, 0x69BFC); CPad state and
// RenderWare clump initialisation are gone (Game.h / Anim.h).
#include "features/story/pool/Pool.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "entities/profile/Profile.h"
#include "entities/vehicle/VehicleState.h"
#include "features/story/contest/Contest.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"

namespace coop::pool {

namespace {
using namespace game;
using game::script::Cmd;
using game::script::NextArg;
using game::script::OutVar;

enum : uint8_t {
    OP_START = 1, OP_END = 2, OP_FAIL = 3, OP_VIEW = 4, OP_OBJECTS = 5, OP_INPUT = 6, OP_RESULT = 7, OP_TABLE = 8, OP_STAKE = 9,
    OP_BUSY = 10
};
constexpr int kScriptName = 0x10, kScriptIsMission = 0x12C, kScriptLocals = 0x6C;  // DE: CRunningScript layout, Script.cpp
// DE mainV1.scm POOL2: two-player flag 187@ set at 0x6B1CF; current pad/turn 189@ at 0x6EABB; cues 115@/116@ and
// players 221@/222@ paired at 0x6B50F; animation opponent/cue aliases 368@/369@ at 0x6F828; table 172@ at 0x6A0D0.
constexpr int kOurCue = 115, kTheirCue = 116, kOpponent = 368, kTwoPlayers = 187, kTurn = 189, kTable = 172;
// kAskMs: the owner's time to make its bet once the other player said yes
constexpr uint64_t kAskMs = 60000, kViewMs = 50, kQuietMs = 10000, kGlideMs = 60, kTableMs = 1000, kTableQuietMs = 3000;
// DE mainV1.scm POOL2 (0x69BFC): the bet 164@ (1.0 155@, +9 as the cues): its bet screen's `164@ >= 10000 / 1000 / 100`
// steps (the same bytes as 1.0's at 0x58847+7798) and its stage 44@ (1.0 35@), `44@ == 3` on the bet screen (+4629 here, +7723 there)
constexpr int kBet = 164, kStage = 44;

int32_t& Money() { return PlayerInfos()[0].money; }
void SendStake(uint8_t to, int32_t stake) {
    Writer w(proto::G_POOL);
    w.U8(OP_STAKE), w.U8(to), w.I32(stake);
    Net().Send(proto::CH_RELIABLE, w);
}
// the loser of a game for two gives the stake to the winner: each game pays or takes its own player's share
void Settle(int32_t stake, bool won) {
    if (stake <= 0) return;
    Money() += won ? stake : -stake;
    if (!Net().IsHost()) SaveProfileNow();  // a world reload puts the profile's money back
    ui::TheChat().AddSystem(Format(won ? TR("Выигрыш: $%d.", "You win $%d.") : TR("Проигрыш: $%d.", "You lose $%d."), stake));
    LOGI("Pool for two: %s $%d", won ? "won" : "lost", stake);
}

int32_t Local(int n) { return Ref<int32_t>(DE(CTheScripts_LocalVariablesForCurrentMission) + (uintptr_t)n * 4); }
const int32_t* Params() { return (const int32_t*)DE(CTheScripts_ScriptParams); }
#ifdef __ANDROID__
bool Named(void* script, const char* name) { return !strncasecmp(Field<char[8]>(script, kScriptName), name, 8); }
#else
bool Named(void* script, const char* name) { return !_strnicmp(Field<char[8]>(script, kScriptName), name, 8); }
#endif
void* Pool2() {
    void* s = RunningMission();
    return s && Named(s, "pool2") ? s : nullptr;
}
bool TableModel(int model) { return model == 2964 || model == 3094; }  // k_pooltablesm, k_pooltableb
std::string Name(uint8_t id) { return Net().PeerName(id); }
void Send(uint8_t op, uint8_t to, uint8_t value = 0) {
    Writer w(proto::G_POOL);
    w.U8(op), w.U8(to), w.U8(value);
    Net().Send(proto::CH_RELIABLE, w);
}

// POOL2 asks for button ids 0..19; buttons are binary through the DE opcode, sticks retain their analogue values.
int16_t Button(const int16_t pad[24], int b) { return b >= 0 && b < 20 ? pad[b] : 0; }

// ---------------------------------------------------------------- the owner: the table is ours
struct Owner {
    uint8_t with = 0xFF;
    uint64_t askUntil = 0;
    bool on = false;
    bool alone = false;
    bool ballTold = false;
    bool accepted = false;  // our bet made on the bet screen: the game for two starts with it
    int32_t stake = 0;      // what the loser gives the winner
    int16_t pad[24] = {};  // wire order: four stick axes, then button ids 4..19
    bool joypad = false;
    float mx = 0.0f, my = 0.0f;
    int turn = 0;
    int opponent = -1;
    int cue = -1;
    uint64_t sentMs = 0;
} g_own;

// The opponent's cue in our copy's hand. POOL2 still plays the cue's own animation in step with the hidden one's.
void HandCue() {
    const RemotePlayer* rp = Players::Instance().Get(g_own.with);
    int cue = Local(kTheirCue);
    if (!rp || !rp->ped || rp->ped->InVehicle() || !GetObject(cue)) return;
    if (Cmd(0x0737).I(g_own.opponent).I(cue).Run()) Cmd(0x070B).I(g_own.opponent).I(0).Run();
    Cmd(0x06AB).I(rp->pedHandle).I(1).Run();
    // (what the copy held dropped first: DROP_OBJECT, CTaskSimpleHoldEntity::DropEntity)
    if (!Cmd(0x0737).I(rp->pedHandle).I(cue).Run()) {
        Cmd(0x070B).I(rp->pedHandle).I(0).Run();
        Cmd(0x070A).I(rp->pedHandle).I(cue).F(0.0f).F(0.0f).F(0.0f).I(6).I(16).S("NULL").S("NULL").I(1).Run();
    }
    g_own.cue = cue;
}

void CueBack() {
    const RemotePlayer* rp = g_own.cue >= 0 && g_own.with != 0xFF ? Players::Instance().Get(g_own.with) : nullptr;
    if (rp && rp->ped && GetObject(g_own.cue) && Cmd(0x0737).I(rp->pedHandle).I(g_own.cue).Run())
        Cmd(0x070B).I(rp->pedHandle).I(0).Run();
    if (rp && rp->ped) Cmd(0x06AB).I(rp->pedHandle).I(0).Run();
    g_own.cue = -1;
}

void OwnerStart() {
    g_own.on = true, g_own.askUntil = 0;
    // POOL2 gives the bet back when its second pad joins and pays nothing to either player: the game for money is ours
    g_own.stake = g_own.accepted ? std::clamp(Local(kBet), 0, 1000) : 0;
    Send(OP_START, g_own.with);
    if (g_own.stake > 0) SendStake(g_own.with, g_own.stake);
    contest::Drop();
    ui::TheChat().AddSystem(Format(TR("Партия вдвоём: %s играет вторым, удары по очереди.", "A game for two: %s plays second, turn by turn."),
                                   Name(g_own.with).c_str()));
    if (g_own.stake > 0)
        ui::TheChat().AddSystem(Format(TR("Ставка $%d: проигравший отдаёт её победителю.", "The stake is $%d: the loser gives it to the winner."),
                                       g_own.stake));
    LOGI("Pool for two with %s at our table, stake $%d", Name(g_own.with).c_str(), g_own.stake);
}

void OwnerEnd() {
    if (CPed* npc = GetPed(g_own.opponent)) npc->Flags() |= 0x80u;
    CueBack();
    if (g_own.with != 0xFF) Players::Instance().SetAvatar(g_own.with, -1);
    if (!g_own.on) {
        Send(OP_FAIL, g_own.with, Pool2() ? 0 : 1);
        LOGI("Pool for two: our game began alone or the table was left");
    } else if (!g_own.alone) {
        Send(OP_END, g_own.with);
        LOGI("Pool for two over");
    }
    g_own = {};
}

void OwnerAlone(bool busy = false) {
    if (CPed* npc = GetPed(g_own.opponent)) npc->Flags() |= 0x80u;
    CueBack();
    g_own.alone = true;
    ui::TheChat().AddSystem(Format(busy ? TR("У игрока %s своя партия: удары второго игрока теперь ваши.",
                                             "%s plays a game of their own: the second player's shots are yours now.")
                                        : TR("%s нет в игре: удары второго игрока теперь ваши.", "%s is gone: the second player's shots are yours now."),
                                   Name(g_own.with).c_str()));
}

void Won(uint8_t second) {
    Send(OP_RESULT, g_own.with, second);
    ui::TheChat().AddSystem(second ? Format(TR("Партия: побеждает %s.", "The game: %s wins."), Name(g_own.with).c_str())
                                   : TR("Партия: побеждаете вы.", "The game: you win."));
    LOGI("Pool for two: %s won", second ? "the second player" : "we");
    Settle(g_own.stake, !second);
    g_own.stake = 0;
}

void SendView(CPed* npc) {
    // Limitation: DE's transition/interpolated camera fields are unmapped; send the active CCam, add its transition pose when mapped.
    CVector src = cam::Source(), front = cam::Front();
    float fov = cam::Fov();
    CVector at = npc->GetPosition();
    void* a = anim::Main(npc->RwObject());
    int block = -1, idx = -1;
    if (!a || !anim::Locate(anim::Hierarchy(a), block, idx)) block = -1;  // Locate leaves an unknown block's number
    CObject* cue = GetObject(Local(kTheirCue));
    void* ca = cue ? anim::Main(cue->RwObject()) : nullptr;
    int cueBlock = -1, cueIdx = -1;
    if (!ca || !anim::Locate(anim::Hierarchy(ca), cueBlock, cueIdx)) cueBlock = -1;
    Writer w(proto::G_POOL);
    w.U8(OP_VIEW), w.U8(g_own.with);
    w.Vec({src.x, src.y, src.z}), w.Vec({front.x, front.y, front.z}), w.F32(fov);
    w.Vec({at.x, at.y, at.z}), w.F32(npc->CurrentRotation());
    w.U32(block >= 0 ? anim::BlockKey(block) : 0), w.U32(a ? anim::NameKey(anim::Hierarchy(a)) : 0);
    w.F32(a ? anim::CurrentTime(a) : 0.0f), w.F32(a ? Field<float>(a, 0x3C) : 1.0f), w.U16(a ? anim::Flags(a) : 0);  // DE: assoc speed +0x3C
    w.U8((uint8_t)g_own.turn);
    w.I8(npc->AreaCode());
    w.U32(cueBlock >= 0 ? anim::BlockKey(cueBlock) : 0), w.U32(ca ? anim::NameKey(anim::Hierarchy(ca)) : 0);
    w.F32(ca ? anim::CurrentTime(ca) : 0.0f), w.U16(ca ? anim::Flags(ca) : 0);
    Net().Send(proto::CH_STATE, w);
}

void SendObjects() {
    struct Entry {
        uint8_t slot;
        uint16_t model;
        CVector pos;
        float q[4];
        uint8_t look;  // 1: shown, 2: held there
    };
    std::vector<Entry> list;
    int ourCue = Local(kOurCue), theirCue = Local(kTheirCue);
    for (int i = 0; i < 75; ++i) {
        uintptr_t e = DE(CTheScripts_MissionCleanUp) + (uintptr_t)i * 8;  // DE: map_scriptsave.tsv, 75 x {u8 type, i32 handle}
        int h = Ref<int32_t>(e + 4);
        CObject* o = Ref<uint8_t>(e) == 3 ? GetObject(h) : nullptr;
        if (!o || h == ourCue) continue;
        // Shown as here. The aiming line's ten small cue balls (347@, SET_OBJECT_SCALE 0.3) are made anew each frame and
        // have no model in place yet when sent: asked for one too, they went out hidden and the second player aimed
        // with no line (30.10). Their size goes in bits 2-7 of the look, in 32nds (older games read bits 0-1).
        int scale = std::clamp((int)std::lround(Field<float>(o, 0x1D8) * 32.0f), 1, 63);  // CObject::m_fScale (Objects.cpp kScale: DE +0x1D8)
        Entry x{(uint8_t)i, (uint16_t)o->ModelIndex(), o->GetPosition(), {0, 0, 0, 1},
                (uint8_t)((o->IsVisible() ? 1 : 0) | (h == theirCue ? 2 : 0) | (scale << 2))};
        if (CMatrix* mx = o->Matrix()) {
            Quat r = Quat::FromMatrix(*mx);
            x.q[0] = r.x, x.q[1] = r.y, x.q[2] = r.z, x.q[3] = r.w;
        }
        list.push_back(x);
        if (!g_own.ballTold && h != theirCue && (x.look & 1)) {
            g_own.ballTold = true;
            LOGI("Pool for two: our object %d (model %d) at %.2f,%.2f,%.2f, area %d", i, (int)x.model, x.pos.x, x.pos.y, x.pos.z,
                 (int)o->AreaCode());
        }
    }
    Writer w(proto::G_POOL);
    w.U8(OP_OBJECTS), w.U8(g_own.with);
    w.U8((uint8_t)list.size());
    for (const Entry& x : list) {
        w.U8(x.slot), w.U16(x.model), w.Vec({x.pos.x, x.pos.y, x.pos.z});
        for (float f : x.q) w.F32(f);
        w.U8(x.look);
    }
    Net().Send(proto::CH_STATE, w);
}

void OwnerUpdate() {
    if (g_own.with == 0xFF) return;
    if (!Pool2() || (g_own.on && Local(kTwoPlayers) != 1)) return OwnerEnd();
    if (!g_own.on) {
        if (Local(kTwoPlayers) == 1) OwnerStart();
        else if (NowMs() > g_own.askUntil) OwnerEnd();
        return;
    }
    int turn = Local(kTurn);
    if (turn != g_own.turn) g_own.mx = g_own.my = 0.0f;
    g_own.turn = turn;
    if (g_own.alone) return;
    g_own.opponent = Local(kOpponent);
    CPed* npc = GetPed(g_own.opponent);
    if (!npc) return;
    npc->Flags() &= ~0x80u;
    Players::Instance().SetAvatar(g_own.with, g_own.opponent);
    HandCue();
    if (NowMs() - g_own.sentMs < kViewMs) return;
    g_own.sentMs = NowMs();
    SendView(npc);
    SendObjects();
}

void ReadInput(Reader& r) {
    int16_t v[24] = {};
    for (int i = 0; i < 20; ++i) v[i] = r.I16();
    bool joypad = r.U8() != 0;
    float mx = r.F32(), my = r.F32();
    if (!r.Ok() || !std::isfinite(mx) || !std::isfinite(my)) return;
    memcpy(g_own.pad, v, sizeof v);
    g_own.joypad = joypad;
    if (g_own.turn == 1) g_own.mx += std::clamp(mx, -200.0f, 200.0f), g_own.my += std::clamp(my, -200.0f, 200.0f);
}

// ---------------------------------------------------------------- the second player: the table is the owner's
struct Mirror {
    int handle = -1;
    uint16_t model = 0;
    CVector from, to;
    float qFrom[4] = {0, 0, 0, 1}, qTo[4] = {0, 0, 0, 1};
    uint64_t ms = 0;
};
struct Joined {
    uint8_t from = 0xFF;
    uint64_t viewMs = 0;
    CVector src, front;
    float fov = 70.0f;
    bool camOn = false;
    CVector shownSrc, shownFront;
    float shownFov = 70.0f;
    uint64_t shownMs = 0;
    CVector at, start;
    float heading = 0.0f;
    int16_t block = -1;  // this game's IFP block of the opponent's animation, and its name's key
    uint32_t key = 0;
    float time = 0.0f, speed = 1.0f;
    uint16_t flags = 0;
    int8_t area = 0;
    bool placed = false;
    void* applied = nullptr;
    int16_t cueBlock = -1;  // the opponent's cue's own animation there, at its time
    uint32_t cueKey = 0;
    float cueTime = 0.0f;
    uint16_t cueFlags = 0;
    int cueSlot = -1;
    void* cueApplied = nullptr;
    std::map<uint8_t, Mirror> mirrors;
    std::vector<CPed*> hidden;
    uint64_t hideMs = 0;
    int told = -1;
    bool ballTold = false;
    int32_t stake = 0;  // what the loser gives the winner (ours: no more than we have)
} g_join;

void DeleteMirror(Mirror& m) {
    if (m.handle >= 0 && GetObject(m.handle)) Cmd(0x0108).I(m.handle).Run();
    m.handle = -1;
}

int CueMirror() {
    auto it = g_join.mirrors.find((uint8_t)g_join.cueSlot);
    return g_join.cueSlot >= 0 && it != g_join.mirrors.end() && it->second.handle >= 0 && GetObject(it->second.handle) ? it->second.handle : -1;
}

void StopCamera() {
    if (!g_join.camOn) return;
    g_join.camOn = false;
    Cmd(0x0925).Run();
    Cmd(0x02EB).Run();
    Cmd(0x0373).Run();
}

// the second player: we said yes to that player's pool contest and its bet comes (Expect): our own table offers no game
// meanwhile. With the owner betting (0.3.3) the second player started one at its own table, and the game for two then
// put the owner's cue in its hand over its own POOL2's one, which went out of the world: its POOL2 crashed (31.10).
uint8_t g_expectFrom = 0xFF;
uint64_t g_expectUntil = 0;

void JoinStart(uint8_t from) {
    g_expectFrom = 0xFF;
    if (Pool2()) {  // a game of our own runs all the same: the owner plays the second player's shots itself
        Send(OP_BUSY, from);
        ui::TheChat().AddSystem(Format(TR("У вас своя партия: за столом игрока %s удары второго игрока делает он сам.",
                                          "You play a game of your own: at %s's table they take the second player's shots."),
                                       Name(from).c_str()));
        LOGI("Pool for two at %s's table refused: a POOL2 of our own runs", Name(from).c_str());
        return;
    }
    g_join = {};
    g_join.from = from;
    g_join.viewMs = NowMs();
    contest::Drop();
    Cmd(0x01B4).I(0).I(0).Run();
    Cmd(0x0581).I(0).Run();
    Cmd(0x0826).I(0).Run();
    if (CPlayerPed* me = FindPlayerPed(0)) {
        Cmd(0x04D7).I(GetPedRef(me)).I(1).Run();
        Cmd(0x06AB).I(GetPedRef(me)).I(1).Run();
    }
    ui::TheChat().AddSystem(Format(TR("Партия вдвоём за столом игрока %s: вы играете вторым, удары по очереди.",
                                      "A game for two at %s's table: you play second, turn by turn."),
                                   Name(from).c_str()));
    LOGI("Pool for two at %s's table", Name(from).c_str());
}

void LetGo(CPlayerPed* me);

void JoinEnd() {
    if (g_join.from == 0xFF) return;
    if (CPlayerPed* me = FindPlayerPed(0); me && CueMirror() >= 0 && Cmd(0x0737).I(GetPedRef(me)).I(CueMirror()).Run())
        Cmd(0x070B).I(GetPedRef(me)).I(0).Run();
    for (auto& [slot, m] : g_join.mirrors) DeleteMirror(m);
    for (CPed* p : g_join.hidden)
        if (IsPedValid(p)) p->Flags() |= 0x80u;
    StopCamera();
    if (CPlayerPed* me = FindPlayerPed(0)) {
        if (void* clump = me->RwObject())
            for (void* a = anim::First(clump); a; a = anim::Next(a))
                if (anim::Hierarchy(a) == g_join.applied && anim::BlendDelta(a) >= 0.0f) anim::FadeOut(a);
        LetGo(me);
        Cmd(0x06AB).I(GetPedRef(me)).I(0).Run();
        Cmd(0x0792).I(GetPedRef(me)).Run();
    }
    Cmd(0x01B4).I(0).I(1).Run();
    Cmd(0x0581).I(1).Run();
    Cmd(0x0826).I(1).Run();
    LOGI("Pool for two at %s's table: over", Name(g_join.from).c_str());
    g_join = {};
}

void ReadView(Reader& r) {
    Vec3 s = r.Vec(), f = r.Vec();
    float fov = r.F32();
    Vec3 at = r.Vec();
    float heading = r.F32();
    int16_t block = (int16_t)anim::BlockByKey(r.U32());  // by names: each game's indices are its own
    uint32_t key = r.U32();
    float time = r.F32(), speed = r.F32();
    uint16_t flags = r.U16();
    r.U8();
    int8_t area = r.I8();
    int16_t cueBlock = (int16_t)anim::BlockByKey(r.U32());
    uint32_t cueKey = r.U32();
    float cueTime = r.F32();
    uint16_t cueFlags = r.U16();
    CVector front{f.x, f.y, f.z};
    float fl = front.Length();
    if (!r.Ok() || !std::isfinite(s.x) || !std::isfinite(at.x) || !(fl > 0.5f && fl < 1.5f) || !(fov > 5.0f && fov < 170.0f) ||
        !std::isfinite(time) || !std::isfinite(speed) || !std::isfinite(cueTime))
        return;
    g_join.src = {s.x, s.y, s.z}, g_join.front = front, g_join.fov = fov;
    g_join.at = {at.x, at.y, at.z}, g_join.heading = heading;
    g_join.block = block, g_join.key = key, g_join.time = time, g_join.speed = std::clamp(speed, 0.0f, 10.0f), g_join.flags = flags;
    g_join.cueBlock = cueBlock, g_join.cueKey = cueKey, g_join.cueTime = cueTime, g_join.cueFlags = cueFlags;
    g_join.area = area;
    g_join.viewMs = NowMs();
    if (!g_join.placed) {
        if (const RemotePlayer* owner = Players::Instance().Get(g_join.from)) Players::Instance().GoTo(*owner, g_join.at, true);
        g_join.start = g_join.at;
        g_join.placed = true;
    }
    if (!g_join.camOn) {
        CVector look = g_join.src + g_join.front * 10.0f;
        Cmd(0x015F).F(g_join.src.x).F(g_join.src.y).F(g_join.src.z).F(0.0f).F(0.0f).F(0.0f).Run();
        Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();
        Cmd(0x0925).Run();
        Cmd(0x0930).I(1).Run();
        Cmd(0x092F).I(1).Run();
        Cmd(0x0931).I(1).Run();
        g_join.shownSrc = g_join.src, g_join.shownFront = g_join.front, g_join.shownFov = g_join.fov, g_join.shownMs = NowMs();
        g_join.camOn = true;
    }
}

float Glide(const Mirror& m, uint64_t now) { return std::clamp((float)(now - m.ms) / (float)kGlideMs, 0.0f, 1.0f); }
void Shown(const Mirror& m, float k, CVector& at, float q[4]) {
    at = m.from + (m.to - m.from) * k;
    float dot = 0.0f, len = 0.0f;
    for (int i = 0; i < 4; ++i) dot += m.qFrom[i] * m.qTo[i];
    float s = dot < 0.0f ? -1.0f : 1.0f;
    for (int i = 0; i < 4; ++i) q[i] = m.qFrom[i] + (s * m.qTo[i] - m.qFrom[i]) * k, len += q[i] * q[i];
    len = std::sqrt(len);
    for (int i = 0; i < 4; ++i) q[i] = len > 1e-6f ? q[i] / len : m.qTo[i];
}

void Place(CObject* o, const CVector& at, const float q[4]) {
    CMatrix* mx = o->Matrix();
    if (!mx) return;
    WorldRemove(o);
    Quat{q[0], q[1], q[2], q[3]}.ToMatrix(*mx);
    mx->pos = at;
    Call<void>(DE(CEntity_UpdateRwFrame), o);  // DE: also stands in for 1.0 CEntity::UpdateRW (map_game.tsv)
    WorldAdd(o);
}
bool Still(const Mirror& m) { return (m.to - m.from).Length() < 0.001f && !memcmp(m.qFrom, m.qTo, sizeof m.qTo); }

// Android: CObject::CreateActor, the override the engine runs for a CObject (it calls CEntity::CreateActor, then the
// object's own setup). PC: CEntity::CreateRwObject, one generic function for every entity.
#ifdef __ANDROID__
constexpr auto kActorId = game::de::Id::CObject_CreateActor;
constexpr const char* kActorName = "CObject::CreateActor";
#else
constexpr auto kActorId = game::de::Id::CEntity_CreateRwObject;
constexpr const char* kActorName = "CEntity::CreateRwObject";
#endif
void* CreateActor(CObject* o) { return Call<void*>(game::de::g_addr[(size_t)kActorId], o); }

void MoveMirrors() {
    uint64_t now = NowMs();
    for (auto& [slot, m] : g_join.mirrors) {
        CObject* o = m.handle >= 0 ? GetObject(m.handle) : nullptr;
        if (!o || slot == g_join.cueSlot || Still(m) || now - m.ms > kGlideMs + 100) continue;
        CVector at;
        float q[4];
        Shown(m, Glide(m, now), at, q);
        Place(o, at, q);
    }
}

void ReadObjects(Reader& r) {
    uint8_t n = r.U8();
    std::set<uint8_t> seen;
    for (int k = 0; k < n; ++k) {
        uint8_t slot = r.U8();
        uint16_t model = r.U16();
        Vec3 p = r.Vec();
        float q[4];
        for (float& f : q) f = r.F32();
        uint8_t look = r.U8();
        bool visible = look & 1, held = look & 2;  // held: the opponent's cue, in our hand (HoldCue)
        float scale = (look >> 2) ? (look >> 2) / 32.0f : 1.0f;  // an older owner's game sends none
        if (!r.Ok() || !std::isfinite(p.x) || !std::isfinite(q[0])) return;
        if (held) g_join.cueSlot = slot;
        seen.insert(slot);
        Mirror& m = g_join.mirrors[slot];
        if (m.handle >= 0 && (m.model != model || !GetObject(m.handle))) DeleteMirror(m);
        bool made = false;
        if (m.handle < 0) {
            if (!IsValidModel(model)) continue;
            if (!IsModelLoaded(model)) {
                RequestModel(model, 0x10);
                continue;
            }
            Cmd(0x0107).I(model).F(p.x).F(p.y).F(p.z).Out(&m.handle).Run();
            if (m.handle < 0) continue;
            m.model = model;
            Cmd(0x0382).I(m.handle).I(0).Run();
            Cmd(0x0550).I(m.handle).I(1).Run();
            made = true;
        }
        CObject* o = GetObject(m.handle);
        if (!o) continue;
        if (!o->RwObject()) CreateActor(o);
        if (CPlayerPed* me = FindPlayerPed(0); me && o->AreaCode() != me->AreaCode()) Cmd(0x0566).I(m.handle).I(me->AreaCode()).Run();
        Field<float>(o, 0x1D8) = scale;  // CObject::m_fScale (Objects.cpp kScale: DE +0x1D8), applied by CObject::PreRender
        if (held) continue;
        uint64_t now = NowMs();
        CVector at, to{p.x, p.y, p.z};
        float shown[4];
        Shown(m, Glide(m, now), at, shown);
        bool jump = made || (to - at).Length() > 1.0f;
        m.from = jump ? to : at;
        memcpy(m.qFrom, jump ? q : shown, sizeof m.qFrom);
        m.to = to;
        memcpy(m.qTo, q, sizeof m.qTo);
        m.ms = now;
        if (jump) Place(o, to, q);
        if (o->IsVisible() != visible) Cmd(0x0750).I(m.handle).I(visible ? 1 : 0).Run();
    }
    for (auto it = g_join.mirrors.begin(); it != g_join.mirrors.end();)
        if (!seen.count(it->first)) {
            DeleteMirror(it->second);
            it = g_join.mirrors.erase(it);
        } else {
            ++it;
        }
    int shown = 0, hidden = 0;
    for (auto& [slot, m] : g_join.mirrors)
        if (CObject* o = m.handle >= 0 ? GetObject(m.handle) : nullptr) ++(o->IsVisible() ? shown : hidden);
    if ((shown << 8 | hidden) != g_join.told) {
        g_join.told = shown << 8 | hidden;
        LOGI("Pool for two: %d of the table's %d objects made here, %d shown", shown + hidden, (int)n, shown);
    }
    for (auto& [slot, m] : g_join.mirrors) {
        CObject* o = m.handle >= 0 && !g_join.ballTold && slot != g_join.cueSlot ? GetObject(m.handle) : nullptr;
        if (!o || !o->IsVisible()) continue;
        g_join.ballTold = true;
        CVector at = o->GetPosition(), table{0, 0, 0};
        if (CPoolHeader* pool = ObjectPool())
            for (int i = 0; i < pool->size; ++i) {
                auto* t = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
                if (pool->byteMap[i] >= 0 && TableModel(t->ModelIndex()) && (t->GetPosition() - at).Length() < 5.0f)
                    table = t->GetPosition();
            }
        int area = FindPlayerPed(0) ? FindPlayerPed(0)->AreaCode() : 0;
        LOGI("Pool for two: object %d (model %d) at %.2f,%.2f,%.2f, area %d (ours %d), model in place %d, on screen %d, "
             "%.1f m from the camera, the table here at %.2f,%.2f,%.2f", (int)slot, (int)o->ModelIndex(), at.x, at.y, at.z,
             (int)o->AreaCode(), area, o->RwObject() != nullptr, (int)Call<bool>(DE(CEntity_GetIsOnScreen), o),
             (at - cam::Source()).Length(), table.x, table.y, table.z);
        break;
    }
}

void Puppet() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!g_join.placed || !me || me->InVehicle()) return;
    me->CurrentRotation() = me->AimingRotation() = g_join.heading;
    Cmd(0x0173).I(GetPedRef(me)).F(g_join.heading * 57.29578f).Run();  // SET_CHAR_HEADING: DE's matrix update, as Players::FollowAvatar
    SetEntityPosition(me, g_join.at);
    me->MoveSpeed() = CVector{};
    void* clump = me->RwObject();
    void* h = g_join.block >= 0 ? anim::Find(g_join.block, g_join.key) : nullptr;
    if (!clump || !h) return;
    void* mine = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == h && anim::BlendDelta(a) >= 0.0f) mine = a;
    if (!mine) mine = anim::Blend(clump, h, g_join.flags, 8.0f);
    if (!mine) return;
    Field<float>(mine, 0x3C) = g_join.speed;  // DE: CAnimBlendAssociation::m_fSpeed, as Players::FollowAvatar
    float t = g_join.time + (float)(NowMs() - g_join.viewMs) / 1000.0f * g_join.speed, total = anim::TotalTime(h);
    t = (g_join.flags & anim::F_LOOPED) && total > 0.0f ? std::fmod(t, total) : std::min(t, total);
    if (std::fabs(anim::CurrentTime(mine) - t) > 0.15f) anim::SetCurrentTime(mine, t);
    g_join.applied = h;
}

void HoldCue() {
    CPlayerPed* me = FindPlayerPed(0);
    int cue = CueMirror();
    CObject* o = cue >= 0 ? GetObject(cue) : nullptr;
    if (!g_join.placed || !me || me->InVehicle() || !o) return;
    int ref = GetPedRef(me);
    // IS_CHAR_HOLDING_OBJECT; TASK_PICK_UP_OBJECT as POOL2 gives it: into the right hand, no animation. Whatever else is
    // in that hand is dropped first: a new hold task over it takes it out of the world (CTaskSimpleHoldEntity)
    if (!Cmd(0x0737).I(ref).I(cue).Run()) {
        Cmd(0x070B).I(ref).I(0).Run();  // DROP_OBJECT: CTaskSimpleHoldEntity::DropEntity of whatever the hand holds
        Cmd(0x070A).I(ref).I(cue).F(0.0f).F(0.0f).F(0.0f).I(6).I(16).S("NULL").S("NULL").I(1).Run();
    }
    void* clump = o->RwObject();
    if (!clump) return;
    void* h = g_join.cueBlock >= 0 ? anim::Find(g_join.cueBlock, g_join.cueKey) : nullptr;
    if (!h && g_join.cueBlock >= 0) return;
    void* mine = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == g_join.cueApplied && anim::BlendDelta(a) >= 0.0f) mine = a;
    if (mine && h != g_join.cueApplied) {
        if (!h) anim::FadeOut(mine);
        mine = nullptr;
    }
    if (h && !mine) mine = anim::Blend(clump, h, g_join.cueFlags, 1000.0f);
    g_join.cueApplied = h;
    if (!mine) return;
    Field<float>(mine, 0x3C) = 0.0f;  // DE: association speed
    float t = g_join.cueTime + (float)(NowMs() - g_join.viewMs) / 1000.0f * g_join.speed, total = anim::TotalTime(h);
    anim::SetCurrentTime(mine, (g_join.cueFlags & anim::F_LOOPED) && total > 0.0f ? std::fmod(t, total) : std::clamp(t, 0.0f, total));
}

void HideOwnOpponent() {
    if (!g_join.placed || NowMs() - g_join.hideMs < 500) return;
    g_join.hideMs = NowMs();
    auto hide = [](CPed* ped) {
        ped->Flags() &= ~0x80u;
        g_join.hidden.push_back(ped);
    };
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        if (!ped->IsPlayer() && ped->IsVisible() && (ped->GetPosition() - g_join.start).Length() <= 2.0f) hide(ped);
    }
    for (void* s = Ref<void*>(DE(CTheScripts_pActiveScripts)); s; s = Field<void*>(s, 0x00))
        if (Named(s, "pool"))
            if (CPed* own = GetPed(Field<int32_t>(s, kScriptLocals + 1 * 4)); own && !own->IsPlayer() && own->IsVisible()) hide(own);
}

void ApplyCamera() {
    uint64_t now = NowMs();
    float frame = std::min(0.1f, (now - g_join.shownMs) / 1000.0f);
    g_join.shownMs = now;
    if ((g_join.src - g_join.shownSrc).Length() > 3.0f) {
        g_join.shownSrc = g_join.src, g_join.shownFront = g_join.front, g_join.shownFov = g_join.fov;
    } else {
        float k = 1.0f - std::exp(-12.0f * frame);
        g_join.shownSrc += (g_join.src - g_join.shownSrc) * k;
        g_join.shownFront += (g_join.front - g_join.shownFront) * k;
        g_join.shownFov += (g_join.fov - g_join.shownFov) * k;
    }
    g_join.shownFront = g_join.shownFront.Normalized();
    CVector look = g_join.shownSrc + g_join.shownFront * 10.0f;
    Cmd(0x015F).F(g_join.shownSrc.x).F(g_join.shownSrc.y).F(g_join.shownSrc.z).F(0.0f).F(0.0f).F(0.0f).Run();
    Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();
    cam::Fov() = std::clamp(g_join.shownFov, 5.0f, 170.0f);  // DE: global CDraw::ms_fFOV (map_camera.tsv)
}

// DE has no usable CControllerState/NewMouseControllerState: ask the script engine for pad 0 instead. Player control is
// off at the joined table, and every CPad getter returns zero while its disable flag is set, so clear it only for these
// synchronous queries (map_game.tsv CPad::DisablePlayerControls[0]).
void SendInput() {
    uint16_t& disabled = Ref<uint16_t>(DE(CPad_DisablePlayerControls_0));
    uint16_t saved = disabled;
    disabled = 0;
    int16_t v[24] = {};
    int32_t sticks[4] = {};
    game::script::PadSticks(sticks);
    for (int i = 0; i < 4; ++i) v[i] = (int16_t)std::clamp(sticks[i], -32768, 32767);
    for (int i = 4; i < 20; ++i) v[i] = game::script::PadHeld(i) ? 1 : 0;
    bool joypad = Cmd(0x0A4B).Run();
    float mx = 0.0f, my = 0.0f;
    Cmd(0x0A4A).Out(&mx).Out(&my).Run();
    disabled = saved;
    Writer w(proto::G_POOL);
    w.U8(OP_INPUT), w.U8(g_join.from);
    for (int i = 0; i < 20; ++i) w.I16(v[i]);
    w.U8(joypad ? 1 : 0);
    w.F32(mx), w.F32(my);
    Net().Send(proto::CH_STATE, w);
}

void JoinUpdate() {
    if (g_join.from == 0xFF) return;
    if (NowMs() - g_join.viewMs > kQuietMs) {
        LOGI("Pool for two: no view of the table for %llu s", (unsigned long long)(kQuietMs / 1000));
        return JoinEnd();
    }
    Puppet();
    HoldCue();
    MoveMirrors();
    HideOwnOpponent();
    SendInput();
}

// ---------------------------------------------------------------- the table: POOL2 lowers it
struct Table {
    int ref = -1;
    CVector pos;
    float q[4] = {0, 0, 0, 1};
    uint64_t ms = 0;
};
std::map<uint8_t, Table> g_tables;
CVector g_toldTable;
uint64_t g_toldTableMs = 0;

void SendTable() {
    CObject* t = Pool2() ? GetObject(Local(kTable)) : nullptr;
    if (!t || !TableModel(t->ModelIndex()) || !t->Matrix()) return;
    CVector at = t->GetPosition();
    if ((at - g_toldTable).Length() < 0.01f && NowMs() - g_toldTableMs < kTableMs) return;
    g_toldTable = at, g_toldTableMs = NowMs();
    Quat r = Quat::FromMatrix(*t->Matrix());
    Writer w(proto::G_POOL);
    w.U8(OP_TABLE), w.U8(0xFF);
    w.U16((uint16_t)t->ModelIndex()), w.Vec({at.x, at.y, at.z});
    w.F32(r.x), w.F32(r.y), w.F32(r.z), w.F32(r.w);
    Net().Send(proto::CH_STATE, w);
}

void PutTableBack(Table& t) {
    if (CObject* o = t.ref >= 0 ? GetObject(t.ref) : nullptr) {
        Place(o, t.pos, t.q);
        LOGI("Pool table at %.2f,%.2f put back here", t.pos.x, t.pos.y);
    }
    t.ref = -1;
}

void ReadTable(uint8_t from, Reader& r) {
    uint16_t model = r.U16();
    Vec3 p = r.Vec();
    float q[4];
    for (float& f : q) f = r.F32();
    if (!r.Ok() || !TableModel(model) || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
        !std::all_of(q, q + 4, [](float f) { return std::isfinite(f); }))
        return;
    if (Pool2()) return;
    CVector at{p.x, p.y, p.z};
    Table& t = g_tables[from];
    CObject* o = t.ref >= 0 ? GetObject(t.ref) : nullptr;
    if (!o || o->ModelIndex() != model) {
        o = nullptr;
        float best = 1.0f;
        if (CPoolHeader* pool = ObjectPool())
            for (int i = 0; i < pool->size; ++i) {
                auto* c = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
                float d = pool->byteMap[i] >= 0 && c->ModelIndex() == model && c->Matrix() ? (c->GetPosition() - at).Length() : best;
                if (d < best) best = d, o = c;
            }
        if (!o) return;
        t.ref = GetObjectRef(o);
        t.pos = o->GetPosition();
        Quat was = Quat::FromMatrix(*o->Matrix());
        t.q[0] = was.x, t.q[1] = was.y, t.q[2] = was.z, t.q[3] = was.w;
    }
    t.ms = NowMs();
    if ((o->GetPosition() - at).Length() <= 0.005f) return;
    // Our own last game's balls: POOL2 leaves them on the table as temporary objects when it ends at the bet screen, and
    // only its own next game clears them (1.0: CObject::DeleteAllTempObjectsInArea). DE: no temp objects, none to clear.
    LOGI("Pool table at %.2f,%.2f: height %.2f here, as in %s's game (%.2f here before)", at.x, at.y, at.z, Name(from).c_str(),
         o->GetPosition().z);
    Place(o, at, q);
}

struct Leave {
    CVector at;
    uint64_t untilMs = 0;
} g_leave;

void LetGo(CPlayerPed* me) {
    CObject* table = nullptr;
    if (auto it = g_tables.find(g_join.from); it != g_tables.end() && it->second.ref >= 0) table = GetObject(it->second.ref);
    if (CPoolHeader* pool = ObjectPool(); !table && pool)
        for (int i = 0; i < pool->size; ++i) {
            auto* t = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
            if (pool->byteMap[i] >= 0 && TableModel(t->ModelIndex()) && (t->GetPosition() - me->GetPosition()).Length() < 3.0f) table = t;
        }
    g_leave.at = table && table->Matrix() ? table->GetPosition() - table->Matrix()->forward * 1.8f : me->GetPosition();
    g_leave.untilMs = NowMs() + 5000;
}

void LeaveUpdate() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || g_join.from != 0xFF) {
        g_leave = {};
        return;
    }
    bool found = false;
    float z = Call<float>(DE(CWorld_FindGroundZFor3DCoord), g_leave.at.x, g_leave.at.y, g_leave.at.z + 1.0f, &found,
                          (CEntity**)nullptr, (void*)nullptr);  // DE: six args; the hit record is written when found
    bool floor = found && z > g_leave.at.z - 2.5f;
    if (!floor && NowMs() < g_leave.untilMs) return;
    int h = GetPedRef(me);
    if (floor) Cmd(0x00A1).I(h).F(g_leave.at.x).F(g_leave.at.y).F(z).Run();
    Cmd(0x04D7).I(h).I(0).Run();
    LOGI("Pool for two: let go at %.1f,%.1f,%.1f%s", g_leave.at.x, g_leave.at.y, floor ? z : g_leave.at.z, floor ? "" : ", no floor found there");
    g_leave = {};
}

void TablesUpdate() {
    SendTable();
    if (Pool2()) return;
    for (auto it = g_tables.begin(); it != g_tables.end();)
        if (NowMs() - it->second.ms > kTableQuietMs) {
            PutTableBack(it->second);
            it = g_tables.erase(it);
        } else {
            ++it;
        }
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    if (op == OP_TABLE) {
        if (r.Ok() && from != Net().MyId() && core::IsPlayerReady()) ReadTable(from, r);
        return;
    }
    if (!r.Ok() || to != Net().MyId() || from == Net().MyId() || !core::IsPlayerReady()) return;
    switch (op) {
        case OP_START:
            JoinStart(from);
            break;
        case OP_END:
            if (from == g_join.from) JoinEnd();
            break;
        case OP_BUSY:  // the second player's own game runs, or (1) its world went: its shots are ours
            if (from == g_own.with && g_own.on && !g_own.alone) OwnerAlone(r.U8() == 0);
            break;
        case OP_FAIL: {
            if (from == g_expectFrom) g_expectFrom = 0xFF;
            bool away = r.U8() != 0;
            ui::TheChat().AddSystem(Format(away ? TR("Игрок %s сейчас не за столом: сыграйте свою партию на деньги, сравнится выигрыш.",
                                                     "%s is not at the table now: play your own game for money, the winnings are compared.")
                                                : TR("У игрока %s уже идёт партия с соперником из бара: сыграйте свою за другим столом.",
                                                     "%s plays the bar's player already: play your own game at another table."),
                                           Name(from).c_str()));
            break;
        }
        case OP_RESULT: {
            bool second = r.U8() != 0;
            if (!r.Ok() || from != g_join.from) return;
            ui::TheChat().AddSystem(second ? TR("Партия: побеждаете вы.", "The game: you win.")
                                           : Format(TR("Партия: побеждает %s.", "The game: %s wins."), Name(from).c_str()));
            Settle(g_join.stake, second);
            g_join.stake = 0;
            break;
        }
        case OP_STAKE: {
            int32_t stake = r.I32();
            if (!r.Ok() || stake <= 0 || stake > 1000) return;
            if (from == g_join.from) {  // the owner's bet: ours is no more than we have, and the owner is told so
                g_join.stake = std::min(stake, std::max(Money(), 0));
                if (g_join.stake < stake) SendStake(from, g_join.stake);
                ui::TheChat().AddSystem(g_join.stake > 0 ? Format(TR("Ставка $%d: проигравший отдаёт её победителю.",
                                                                     "The stake is $%d: the loser gives it to the winner."),
                                                                  g_join.stake)
                                                         : TR("У вас нет денег: партия без ставки.", "You have no money: the game has no stake."));
                LOGI("Pool for two: the owner's stake $%d, ours $%d", stake, g_join.stake);
            } else if (from == g_own.with && g_own.on && stake < g_own.stake) {
                g_own.stake = stake;
                ui::TheChat().AddSystem(Format(TR("У игрока %s только $%d: ставка теперь такая.", "%s has only $%d: that is the stake now."),
                                               Name(from).c_str(), stake));
                LOGI("Pool for two: the second player's stake is only $%d", stake);
            }
            break;
        }
        case OP_VIEW:
            if (from == g_join.from) ReadView(r);
            break;
        case OP_OBJECTS:
            if (from == g_join.from) ReadObjects(r);
            break;
        case OP_INPUT:
            if (from == g_own.with && g_own.on && !g_own.alone) ReadInput(r);
            break;
    }
}

class PoolModule : public Module {
public:
    const char* Name() const override { return "Pool"; }
    void OnInstallHooks() override {
        if (!game::de::Has(kActorId)) {
            LOGE("Pool: %s unresolved; pool sync is off", kActorName);
            return;
        }
        Net().SetHandler(proto::G_POOL, &Handle);
    }
    void OnPreProcess() override {
        if (g_join.camOn) ApplyCamera();
    }
    void OnPostProcess() override {
        if (g_leave.untilMs && core::IsPlayerReady()) LeaveUpdate();
        if (!Net().Online() || !core::IsPlayerReady()) return;
        OwnerUpdate();
        JoinUpdate();
        TablesUpdate();
    }
    void OnPeerLeave(uint8_t id) override {
        if (id == g_expectFrom) g_expectFrom = 0xFF;
        if (id == g_own.with && g_own.on && !g_own.alone) OwnerAlone();
        else if (id == g_own.with && !g_own.on) g_own = {};
        if (id == g_join.from) JoinEnd();
        if (auto it = g_tables.find(id); it != g_tables.end()) it->second.ms = 0;
    }
    void OnSessionEnd() override {
        if (g_own.on && !g_own.alone) OwnerAlone();
        else if (!g_own.on) g_own = {};
        g_expectFrom = 0xFF;
        JoinEnd();
        if (!Pool2())
            for (auto& [id, t] : g_tables) PutTableBack(t);
        g_tables.clear();
    }
    void OnGameShutdown() override {  // the world goes: what was ours in it too
        // still in the session, so the owner never heard of it: its POOL2 waited for our pad for good, and the host could
        // only leave the game with what it had not saved (05.11)
        if (g_join.from != 0xFF) Send(OP_BUSY, g_join.from, 1);
        g_own = {};
        g_join = {};
        g_tables.clear();
        g_leave = {};
    }
};

PoolModule g_module;
struct Reg {
    Reg() { core::RegisterModule(&g_module); }
} g_reg;
}  // namespace

bool Ask(uint8_t partner) {
    if (!Pool2() || Local(kTwoPlayers) == 1 || g_own.with != 0xFF) {
        Send(OP_FAIL, partner, Pool2() ? 0 : 1);
        return false;
    }
    g_own = {};
    g_own.with = partner;
    g_own.askUntil = NowMs() + kAskMs;
    LOGI("Pool for two asked of our table (%s)", Name(partner).c_str());
    return true;
}

bool Owning() { return g_own.with != 0xFF && g_own.on && !g_own.alone; }
bool Playing() { return g_own.on || g_join.from != 0xFF; }
bool Betting() { return g_own.with != 0xFF && !g_own.on && g_own.askUntil != 0; }

void Expect(uint8_t owner) {
    g_expectFrom = owner;
    g_expectUntil = NowMs() + kAskMs + 10000;
    LOGI("Pool for two: waiting for %s's bet, our own table offers no game meanwhile", Name(owner).c_str());
}

bool TextsFrom(uint8_t id) { return g_join.from != 0xFF && id == g_join.from; }

int Answer(void* script, uint16_t op) {
    // LOCATE_CHAR_ON_FOOT_CHAR_3D of the table's attractor (POOL, no mission): the second player stands at the owner's
    // table by its own bar's opponent, whose F started a game of its own over the owner's: a second POOL2 with its own
    // balls, camera and animations (28.10)
    bool waiting = g_expectFrom != 0xFF && NowMs() < g_expectUntil;  // the owner's bet still to come
    if (op == 0x0105 && (g_join.from != 0xFF || waiting) && Named(script, "pool")) return 0;
    if (g_own.with == 0xFF || !Field<uint8_t>(script, kScriptIsMission) || script != Pool2()) return -1;
    const auto* p = Params();
    if (op == 0x0737 && g_own.cue >= 0 && p[0] == g_own.opponent && p[1] == g_own.cue) return 1;
    // Our bet made on the bet screen (its accept, 0 16, would start a game with the bar's player): the second pad's START
    // comes right after it in POOL2's loop, and the game for two starts with that bet (0.3.3, pool for money). DE: the
    // button asked of pad 0 by the script command, as the alone branch below
    if (op == 0x00E1 && p[0] == 0 && p[1] == 16 && !g_own.on && g_own.askUntil && Local(kStage) == 3 &&
        game::script::PadHeld(16)) {
        g_own.accepted = true;
        return 0;
    }
    if (op == 0x00E1 && p[0] == 1) {
        int button = p[1];
        if (!g_own.on) return g_own.accepted && button == 12 ? 1 : -1;  // START at the bet screen: the second player joins
        if (Local(kTurn) != 1) return 0;
        if (g_own.alone) return game::script::PadHeld(button) ? 1 : 0;
        return Button(g_own.pad, button) != 0 ? 1 : 0;
    }
    if (op == 0x0A4B && g_own.on && !g_own.alone && Local(kTurn) == 1) return g_own.joypad ? 1 : 0;
    return -1;
}

void AfterCommand(void* script, uint16_t op, const uint8_t* ip) {
    if (g_own.with == 0xFF || !g_own.on || script != Pool2()) return;
    bool theirs = Local(kTurn) == 1;
    int32_t padNo = -1;
    if (op == 0x0494 && game::script::ArgValue(ip + 2, padNo) && padNo == 1 && theirs) {
        int16_t v[4];
        if (g_own.alone) {
            int32_t local[4] = {};
            game::script::PadSticks(local);
            for (int i = 0; i < 4; ++i) v[i] = (int16_t)std::clamp(local[i], -32768, 32767);
        } else {
            memcpy(v, g_own.pad, sizeof v);
        }
        const uint8_t* a = NextArg(ip + 2);
        for (int i = 0; i < 4 && a; ++i, a = NextArg(a))
            if (int32_t* out = OutVar(a)) *out = v[i];
    } else if (op == 0x0A4A && theirs && !g_own.alone) {
        float m[2] = {g_own.mx, g_own.my};
        const uint8_t* a = ip + 2;
        for (int i = 0; i < 2 && a; ++i, a = NextArg(a))
            if (int32_t* out = OutVar(a)) memcpy(out, &m[i], 4);
        g_own.mx = g_own.my = 0.0f;
    } else if (op == 0x00BA && ip[2] == 0x09 && (!memcmp(ip + 3, "PL_08", 6) || !memcmp(ip + 3, "PL_09", 6))) {
        Won(ip[7] == '9' ? 1 : 0);
    }
}

}  // namespace coop::pool

namespace coop {

bool PoolTableCopy(void* object) {
    for (auto& [slot, m] : pool::g_join.mirrors)
        if (m.handle >= 0 && (void*)game::GetObject(m.handle) == object) return true;
    return false;
}

}  // namespace coop
