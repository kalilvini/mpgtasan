// Replication of animations that the pad replay cannot reproduce.
//
// Idle animations: CTaskSimplePlayerOnFoot::PlayIdleAnimations (0x6872C0) starts a random
// "playidles" animation after 20 s of inactivity, judged by the *local* pad touch timer. For the
// remote player ped this would use the wrong timer and a different random choice, so the function is
// skipped for it; instead the owner reports the idle animation it plays and the other side blends the
// same animation on the remote ped. A phone call's (phone_in, phone_talk, phone_out of the ped group, from
// CTaskComplexUseMobilePhone) go the same way; the phone in the hand goes with the player's state (Players).
//
// What a player does at a place (a barber's chair, a tattoo, a meal, a drink machine, the gym, a dance, a parachute):
// a script or an attractor plays these on the player, never its pad. The owner reports the one it plays (the names of its IFP
// block and of the animation: the indices differ between games) and the other game plays it on its copy of the player.
//
// The same channel (G_PLAYER_ANIM) carries both.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/session/Flow.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

constexpr int ANIM_GROUP_PLAYIDLES = 49;
constexpr uint16_t ANIMATION_IDLE_FLAG = 0x200;  // set by PlayIdleAnimations on its animations

// OP_ACTIVITY: by the names of the animation and its block (anim::BlockKey, NameKey), a player's own files' too (Emotes.cpp)
enum : uint8_t { OP_PLAY = 1, OP_STOP_IDLE = 2, OP_ACTIVITY = 3, OP_ACTIVITY_END = 4 };

// groups whose animations are replicated as events (they are not produced by the pad replay)
constexpr int kReplicatedGroups[] = {ANIM_GROUP_PLAYIDLES};
constexpr int ANIM_GROUP_DEFAULT = 0, ANIM_ID_PHONE_IN = 145, ANIM_ID_PHONE_TALK = 147;

// IFP blocks of what a player does at a place
constexpr const char* kActivityBlocks[] = {
    "HAIRCUTS", "TATTOOS",  "FOOD",     "VENDING", "GYMNASIUM", "BENCHPRESS", "FREEWEIGHTS", "DANCING", "CASINO",
    "BAR",      "CLOTHES",  "SHOP",     "BSKTBALL", "POOL",     "KISSING",    "STRIP",       "LAPDAN1", "LAPDAN2",
    "LAPDAN3",  "BOMBER",   "CARRY",    "PARACHUTE", "INT_HOUSE", "INT_OFFICE", "INT_SHOP", "GFUNK", "RUNNINGMAN",
    "WOP"};  // the last three: the dance minigame's moves (dance.scm), a girlfriend's dance

// a hit's flinch: the shot partials and HIT_* of the default group (SHOT_PARTIAL 28 .. HIT_BEHIND 40)
bool IsHitAnim(int id) { return id >= 28 && id <= 40; }
// and a blow's in a fist fight: HITA_1..3 of the fighting style's group (MELEE_1 33 .. PISTLWHP 45)
bool IsFlinch(int g, int id) { return (g == ANIM_GROUP_DEFAULT && IsHitAnim(id)) || (g >= 33 && g <= 45 && id >= 219 && id <= 221); }

bool IsReplicated(int g, int id) {
    if (g == ANIM_GROUP_DEFAULT) return (id >= ANIM_ID_PHONE_IN && id <= ANIM_ID_PHONE_TALK) || IsHitAnim(id);  // the phone; flinches
    // a gun's reload (ANIM_ID_RELOAD, CROUCHRELOAD of gun groups): copy's clip never runs dry so it never reloaded by itself
    if ((g >= 11 && g <= 31) || (g >= 57 && g <= 59)) return id == 226 || id == 227;
    if (IsFlinch(g, id)) return true;
    for (int r : kReplicatedGroups)
        if (r == g) return true;
    return false;
}

bool IsActivityBlock(int block) {
    const char* name = (const char*)anim::Block(block);  // CAnimBlock::name
    for (const char* b : kActivityBlocks)
        if (!_stricmp(name, b)) return true;
    return false;
}

struct Activity {
    int16_t block = -1;  // this game's
    uint32_t key = 0;    // its name's
    uint16_t flags = 0;
    float time = 0.0f;
    bool held = false;
    float speed = 1.0f;
    bool roll = false;
};

constexpr int TASK_SIMPLE_NAMED_ANIM = 401;         // what a script's TASK_PLAY_ANIM gives
// get up, fall, fall and get up, fall and stay down; busted (TASK_SIMPLE_BE_ARRESTED)
constexpr int kDownTasks[] = {205, 207, 208, 209, 1102};

void* FindTask(CPed* ped, int type) {
    void* intel = ped ? ped->Intelligence() : nullptr;
    return intel ? Call<void*>(DE(CTaskManager_FindActiveTaskByType), (uint8_t*)intel + 8, type) : nullptr;
}

int ActivePrimaryTaskType(CPed* ped, void** taskOut = nullptr) {
    if (taskOut) *taskOut = nullptr;
    void* intel = ped ? ped->Intelligence() : nullptr;
    if (!intel) return -1;
    // Android: CTaskManager at intel+8, 5 slots at +0..+0x20 (CTaskManager::FindActiveTaskByType 0x57aab28)
    for (int i = 0; i < 5; ++i)
        if (void* task = Field<void*>(intel, 8 + i * 8)) {
            if (taskOut) *taskOut = task;
            return CallVirtual<int>(task, VSLOT(4));
        }
    return -1;
}

bool HasBodyPose(CPed* ped) {
    for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a))
        if (!(anim::Flags(a) & anim::F_PARTIAL) && anim::BlendDelta(a) >= 0.0f)
            return true;
    return false;
}

std::string DescribeAnims(CPed* ped) {
    std::string s;
    for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
        int block = -1, idx = -1;
        anim::Locate(anim::Hierarchy(a), block, idx);
        s += Format(" %s/%d:%.2f/%.1f/%04X", block >= 0 ? (const char*)anim::Block(block) : "?", block >= 0 ? idx : anim::Id(a),
                    anim::BlendAmount(a), anim::BlendDelta(a), anim::Flags(a));
    }
    return s.empty() ? " none" : s;
}

// the activity animation the player plays now: the strongest one of those blocks
bool CurrentActivity(CPed* ped, Activity& out) {
    void* named = FindTask(ped, TASK_SIMPLE_NAMED_ANIM);
    void* script = named ? Field<void*>(named, 0x10) : nullptr;  // CTaskSimpleAnim::m_pAnim
    bool down = false;
    for (int t : kDownTasks) down = down || FindTask(ped, t);
    int walk = ped->AnimGroup();
    bool walked = TaskWalks(ped);
    void* best = nullptr;
    for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
        int block, idx;
        if (anim::BlendDelta(a) < 0.0f || (anim::BlendDelta(a) == 0.0f && anim::BlendAmount(a) < 0.3f) ||
            !anim::Locate(anim::Hierarchy(a), block, idx))
            continue;
        uint16_t f = anim::Flags(a);
        bool fall = !(f & (anim::F_INDESTRUCTIBLE | anim::F_SECONDARY)) && (f & (anim::F_PARTIAL | anim::F_LOOPED)) !=
                    (anim::F_PARTIAL | anim::F_LOOPED) && anim::Group(a) != walk;
        bool push = walked && anim::Group(a) == 0 && anim::Id(a) == 153;
        bool roll = anim::Group(a) == 0 && (anim::Id(a) == 57 || anim::Id(a) == 59);
        if (!IsActivityBlock(block) && a != script && !(down && fall) && !push && !roll) continue;
        if (best && anim::BlendAmount(a) <= anim::BlendAmount(best)) continue;
        best = a;
        out.roll = roll;
        out.block = (int16_t)block;
        out.key = anim::NameKey(anim::Hierarchy(a));
    }
    if (!best) return false;
    out.flags = anim::Flags(best);
    out.time = anim::CurrentTime(best);
    out.speed = Field<float>(best, 0x3C);
    out.held = (ActivePrimaryTaskType(ped) != 0 && !walked) || out.roll;
    return true;
}

// DE: CAnimManager::GetAnimationBlockIndex returns the CAnimBlock* (null when absent); blocks are 0x20 B apart
#ifdef __ANDROID__  // Android: the original function, it returns the index (csinv w0: -1 when absent)
int BlockIndex(const char* name) { return Call<int32_t>(DE(CAnimManager_GetAnimationBlockIndex), name); }
#else
int BlockIndex(const char* name) {
    auto b = Call<uintptr_t>(DE(CAnimManager_GetAnimationBlockIndex), name);
    return b ? (int)((b - anim::Blocks()) / 0x20) : -1;
}
#endif

bool EnsureBlockLoaded(const char* block) {
    int idx = BlockIndex(block);
    if (idx < 0) return false;
    if (anim::BlockLoaded(idx)) return true;
    RequestModel(anim::kIfpBase + idx, 2);
    LoadAllRequestedModels(false);
    return anim::BlockLoaded(idx);
}

// DE: ms_aAnimAssocGroups is a pointer to 0x20 B groups: anim array +8, number of anims +0x10, first id +0x14
uintptr_t GroupInfo(int group) { return Ref<uintptr_t>(DE(CAnimManager_ms_aAnimAssocGroups)) + (uintptr_t)group * 0x20; }

const char* BlockForGroup(int group) { return group == ANIM_GROUP_PLAYIDLES ? "playidles" : nullptr; }

using PlayIdleFn = void (*)(void*, CPlayerPed*);
PlayIdleFn g_origPlayIdle = nullptr;
void HookPlayIdleAnimations(void* task, CPlayerPed* player) {
    if (Players::Instance().FindByPed(player)) return;  // remote player: idles come from the network
    g_origPlayIdle(task, player);
}

class Anims : public Module {
public:
    const char* Name() const override { return "Anims"; }

    void OnInstallHooks() override {
        using game::de::Id;
        for (Id id : {Id::CTaskSimplePlayerOnFoot_PlayIdleAnimations, Id::CAnimManager_ms_aAnimAssocGroups, Id::CAnimManager_GetAnimationBlockIndex,
                      Id::CAnimManager_BlendAnimation, Id::CCutsceneMgr_ms_running, Id::CTaskManager_FindActiveTaskByType})
            if (!game::de::Has(id)) {
                LOGE("Anims: address row #%d unresolved: animation sync is off", (int)id);
                return;
            }
        m_hooked = true;
        mem::HookFn(DE(CTaskSimplePlayerOnFoot_PlayIdleAnimations), &HookPlayIdleAnimations, &g_origPlayIdle, "CTaskSimplePlayerOnFoot::PlayIdleAnimations");
        Net().SetHandler(proto::G_PLAYER_ANIM, [](uint8_t from, Reader& r) { Instance().Handle(from, r); });
    }

    void OnPostProcess() override {
        // in a cutscene both games animate the partner themselves (ScenePartner), idle variations included
        bool on = m_hooked && Net().Online() && core::IsPlayerReady() && !Ref<uint8_t>(DE(CCutsceneMgr_ms_running));
        if (on) {
            CPlayerPed* me = FindPlayerPed(0);
            SendIdle(me);
            SendHit(me);
            SendActivity(me);
            ApplyActivities();
        }
        for (auto& [id, w] : m_remote)
            if (RemotePlayer* rp = Players::Instance().Get(id)) {
                bool held = on && Holds(rp->ped, w);
                if (held != rp->animHeld) LOGD("Remote player %d %s", id, held ? "held by its owner's activity" : "free of the activity");
                rp->animHeld = held;
            }
        if (on) KeepPoses();
        CPlayerPed* me = FindPlayerPed(0);
        if (me) E2e(me);
    }

    void Handle(uint8_t from, Reader& r) {
        uint8_t op = r.U8();
        if (op == OP_ACTIVITY || op == OP_ACTIVITY_END) {
            Wanted& w = m_remote[from];
            w.a = Activity{};
            if (op == OP_ACTIVITY) {
                uint32_t block = r.U32();
                w.a.block = (int16_t)anim::BlockByKey(block);
                w.a.key = r.U32();
                w.a.flags = r.U16();
                w.a.time = r.F32();
                w.a.held = r.U8() != 0;
                w.a.speed = r.F32();
                // an IFP this game has not (a player's own file): the copy cannot show it and stands as it is
                if (r.Ok() && w.a.block < 0) LOGD("Remote player %d plays an animation of a file not here (%08X)", from, block);
                if (!r.Ok() || w.a.block < 0 || !(w.a.speed >= 0.0f && w.a.speed <= 10.0f)) w.a = Activity{};
            }
            w.recvMs = NowMs();
            ++w.seq;
            return;
        }
        RemotePlayer* rp = Players::Instance().Get(from);
        if (!rp || !rp->ped || !core::IsPlayerReady()) return;
        void* clump = rp->ped->RwObject();
        if (!clump) return;
        if (op == OP_PLAY) {
            // a rider's / passenger's own animations (a bike's lean and handlebars, the seat pose) are the game's: an idle or
            // phone animation that arrives after the player sat down would be blended over them
            if (rp->mode != RemotePlayer::Mode::OnFoot || rp->ped->InVehicle()) return;
            int group = r.I16();
            int id = r.I16();
            float delta = r.F32();
            if (!r.Ok() || !IsReplicated(group, id)) return;
            if (IsFlinch(group, id) && rp->animHeld) return;  // down: the activity shows it
            const char* block = BlockForGroup(group);
            if (block && !EnsureBlockLoaded(block)) return;
            uintptr_t grp = GroupInfo(group);
            // Android: group entry = table + group*0x20; +0x8 defs, +0x10 count (signed), +0x14 first id (GetAnimAssociation 0x5293804)
            int first = Ref<int32_t>(grp + 0x14), count = Ref<int32_t>(grp + 0x10);  // DE: m_IdOffset, m_NumAnims
            if (id < first || id >= first + count) return;  // from the network
            void* a = Call<void*>(DE(CAnimManager_BlendAnimation), clump, group, id, std::clamp(delta, 1.0f, 50.0f));
            if (a) anim::Flags(a) |= ANIMATION_IDLE_FLAG;
            LOGI("Remote player %d animation: group %d id %d (%s)", from, group, id, a ? "ok" : "failed");
        } else if (op == OP_STOP_IDLE) {
            for (void* a = anim::First(clump); a; a = anim::Next(a))
                if ((anim::Flags(a) & ANIMATION_IDLE_FLAG) && IsReplicated(anim::Group(a), anim::Id(a))) {
                    anim::BlendDelta(a) = -8.0f;
                    anim::Flags(a) |= anim::F_AUTO_REMOVE;  // deleted once out
                }
        }
    }

    void OnGameStarted() override {
        m_lastGroup = m_lastId = -1;
        m_sent = Activity{};
        m_remote.clear();
    }
    void OnSessionEnd() override { m_remote.clear(); }
    void OnPeerLeave(uint8_t id) override { m_remote.erase(id); }

    static Anims& Instance() {
        static Anims a;
        return a;
    }

private:
    struct Wanted {
        Activity a;
        uint64_t recvMs = 0;
        uint32_t seq = 0, appliedSeq = 0;
        void* applied = nullptr;  // the hierarchy blended on the copy
        bool overWalk = false;
    };

    static bool Holds(CPed* ped, const Wanted& w) {
        if (!ped || !w.applied || !w.a.held || ped->InVehicle() || !ped->RwObject()) return false;
        for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a))
            if (anim::Hierarchy(a) == w.applied) return anim::BlendDelta(a) >= 0.0f;
        return false;
    }

    void KeepPoses() {
        for (auto& [id, rp] : Players::Instance().All()) {
            CPed* ped = rp.ped;
            if (!ped || !ped->RwObject() || ped->InVehicle() || ped->Health() <= 0.0f || HasBodyPose(ped)) continue;
            uint64_t& at = m_poseFixMs[id];
            if (NowMs() - at < 1000) continue;
            bool first = at == 0;
            at = NowMs();
            if (first) LOGW("Remote player %d had no body animation:%s", id, DescribeAnims(ped).c_str());
            Call<void*>(DE(CAnimManager_BlendAnimation), ped->RwObject(), ped->AnimGroup(), 3 /* ANIM_ID_IDLE */, 4.0f);
        }
    }

    void SendHit(CPlayerPed* me) {
        for (void* a = anim::First(me->RwObject()); a; a = anim::Next(a)) {
            if (!IsFlinch(anim::Group(a), anim::Id(a)) || anim::BlendDelta(a) < 0.0f) continue;
            if (a == m_lastHit) return;
            m_lastHit = a;
            Writer w(proto::G_PLAYER_ANIM);
            w.U8(OP_PLAY);
            w.I16((int16_t)anim::Group(a));
            w.I16((int16_t)anim::Id(a));
            w.F32(8.0f);
            Net().Send(proto::CH_RELIABLE, w);
            LOGD("Hit animation %d sent", anim::Id(a));
            return;
        }
        m_lastHit = nullptr;
    }

    void SendIdle(CPlayerPed* me) {
        // the replicated animation currently playing on the local player (blending in or full)
        int group = -1, id = -1;
        for (void* a = anim::First(me->RwObject()); a; a = anim::Next(a)) {
            if (!IsReplicated(anim::Group(a), anim::Id(a)) || anim::BlendDelta(a) < 0.0f) continue;
            group = anim::Group(a);
            id = anim::Id(a);
            break;
        }
        if (group == m_lastGroup && id == m_lastId) return;
        Writer w(proto::G_PLAYER_ANIM);
        if (id >= 0) {
            w.U8(OP_PLAY);
            w.I16((int16_t)group);
            w.I16((int16_t)id);
            w.F32(8.0f);
        } else {
            w.U8(OP_STOP_IDLE);
        }
        Net().Send(proto::CH_RELIABLE, w);
        LOGI("Local animation %s: group %d id %d", id >= 0 ? "started" : "stopped", id >= 0 ? group : m_lastGroup,
             id >= 0 ? id : m_lastId);
        m_lastGroup = group;
        m_lastId = id;
    }

    void SendActivity(CPlayerPed* me) {
        Activity now;
        bool on = !me->InVehicle() && CurrentActivity(me, now);
        bool same = on && now.block == m_sent.block && now.key == m_sent.key && now.held == m_sent.held;
        bool paced = same && std::fabs(now.speed - m_sent.speed) > 0.1f && NowMs() - m_pacedMs > 250;
        if (paced) same = false, m_pacedMs = NowMs();
        bool restarted = same && !(now.flags & anim::F_LOOPED) && now.time + 0.25f < m_lastTime;
        m_lastTime = on ? now.time : 0.0f;
        if (on ? same && !restarted : m_sent.block < 0) return;
        Writer w(proto::G_PLAYER_ANIM);
        if (on) {
            w.U8(OP_ACTIVITY);
            w.U32(anim::BlockKey(now.block));
            w.U32(now.key);
            w.U16(now.flags);
            w.F32(now.time);
            w.U8(now.held);
            w.F32(now.speed);
            if (paced) LOGD("Activity animation %s/%08X at speed %.2f", (const char*)anim::Block(now.block), now.key, now.speed);
            else LOGI("Activity animation %s/%08X (%s)", (const char*)anim::Block(now.block), now.key, restarted ? "again" : "started");
        } else {
            w.U8(OP_ACTIVITY_END);
            LOGI("Activity animation ended");
        }
        Net().Send(proto::CH_RELIABLE, w);
        m_sent = on ? now : Activity{};
    }

    // the other players' activities on their copies, once each copy is on foot and the IFP is in memory
    void ApplyActivities() {
        for (auto& [id, w] : m_remote) {
            if (w.seq == w.appliedSeq) continue;
            RemotePlayer* rp = Players::Instance().Get(id);
            if (!rp || !rp->ped || rp->mode != RemotePlayer::Mode::OnFoot || !rp->ped->RwObject()) continue;
            void* clump = rp->ped->RwObject();
            void* h = nullptr;
            if (w.a.block >= 0 && !(h = anim::Find(w.a.block, w.a.key))) continue;  // its IFP is being loaded
            if (rp->ped->InVehicle()) {
                if (!h || !w.a.held) continue;
                const auto& p = rp->state.pos;
                Cmd(0x0362).I(rp->pedHandle).F(p.x).F(p.y).F(p.z - 1.0f).Run();
            }
            if (h && h == w.applied) {
                void* kept = nullptr;
                for (void* a = anim::First(clump); a; a = anim::Next(a))
                    if (anim::Hierarchy(a) == h && anim::BlendDelta(a) >= 0.0f) kept = a;
                float expected = w.a.time + (float)(NowMs() - w.recvMs) / 1000.0f * w.a.speed;
                if (kept && ((w.a.flags & anim::F_LOOPED) || std::fabs(anim::CurrentTime(kept) - expected) < 0.5f)) {
                    Field<float>(kept, 0x3C) = w.a.speed;
                    w.appliedSeq = w.seq;
                    continue;
                }
            }
            if (w.applied)
                for (void* a = anim::First(clump); a; a = anim::Next(a))
                    if (anim::Hierarchy(a) == w.applied && anim::BlendDelta(a) >= 0.0f) anim::FadeOut(a);
            if (h) {
                if (void* a = anim::Blend(clump, h, w.a.flags, 4.0f)) {
                    Field<float>(a, 0x3C) = w.a.speed;
                    float t = w.a.time + (float)(NowMs() - w.recvMs) / 1000.0f * w.a.speed, total = anim::TotalTime(h);
                    anim::SetCurrentTime(a, (w.a.flags & anim::F_LOOPED) && total > 0 ? std::fmod(t, total) : std::min(t, total));
                }
                LOGI("Remote player %d activity animation %s/%08X (flags %04X)", id, (const char*)anim::Block(w.a.block), w.a.key, w.a.flags);
            } else if (w.applied && !w.overWalk) {
                bool crouched = rp->ped->IsDucking();
                Call<void*>(DE(CAnimManager_BlendAnimation), clump, crouched ? 0 : rp->ped->AnimGroup(),
                            crouched ? 55 /* ANIM_ID_WEAPON_CROUCH */ : 3 /* ANIM_ID_IDLE */, 4.0f);
                LOGI("Remote player %d activity animation ended", id);
            }
            w.applied = h;
            w.overWalk = h && (w.a.flags & anim::F_PARTIAL) && !w.a.held;
            w.appliedSeq = w.seq;
        }
    }

    // E2E (tools/e2e/worldb2.py): SACOOP_E2E_WORLDB2=1 makes the server's host play one "playidles" animation, at 40 s the
    // story-progress reload of the partner (the phone-call mission's, which does not always pass a mission: the partner is far
    // from home then) and at 50 s a DANCING animation (an activity block) on its player; both games print what the player (host)
    // and its copy (partner) play.
    void E2e(CPlayerPed* me) {
        static const bool on = getenv("SACOOP_E2E_WORLDB2") != nullptr;
        if (!on || NowMs() - m_e2eMs < 1500) return;
        m_e2eMs = NowMs();
        const RemotePlayer* other = nullptr;
        for (auto& [id, rp] : Players::Instance().All())
            if (rp.ped && rp.mode == RemotePlayer::Mode::OnFoot) other = &rp;
        if (!other || me->InVehicle()) return;
        if (!m_e2eSeen) m_e2eSeen = NowMs();
        uint64_t t = NowMs() - m_e2eSeen;
        if (Net().IsHost() && t > 5000 && m_e2eStage == 0 && EnsureBlockLoaded("playidles")) {
            m_e2eStage = 1;
            uintptr_t grp = GroupInfo(ANIM_GROUP_PLAYIDLES);
            int id = Ref<int32_t>(grp + 0x14);
            void* a = Call<void*>(DE(CAnimManager_BlendAnimation), me->RwObject(), ANIM_GROUP_PLAYIDLES, id, 8.0f);
            if (a) anim::Flags(a) |= ANIMATION_IDLE_FLAG;
            LOGI("E2E anim: host plays idle group %d id %d (%s)", ANIM_GROUP_PLAYIDLES, id, a ? "ok" : "failed");
        }
        if (Net().IsHost() && t > 40000 && m_e2eStage == 1 && !m_e2eProgress) {
            m_e2eProgress = true;
            flow::WorldProgressed();
        }
        if (Net().IsHost() && t > 50000 && m_e2eStage == 1 && EnsureBlockLoaded("DANCING")) {
            m_e2eStage = 2;
            int block = BlockIndex("DANCING");
            void* h = (void*)(anim::Hierarchies() + (uintptr_t)Ref<int32_t>(anim::Block(block) + 0x14) * 0x28);  // its first animation
            void* a = h ? anim::Blend(me->RwObject(), h, anim::F_LOOPED | anim::F_PARTIAL, 4.0f) : nullptr;
            LOGI("E2E anim: host plays activity DANCING/0 (%s)", a ? "ok" : "failed");
        }
        // what the other player's copy plays now (group 49 anywhere, an activity block)
        bool idle = false;
        const char* act = "-";
        for (void* a = anim::First(other->ped->RwObject()); a; a = anim::Next(a)) {
            if (anim::BlendDelta(a) < 0.0f) continue;
            if (anim::Group(a) == ANIM_GROUP_PLAYIDLES) idle = true;
            int block, idx;
            if (anim::BlendAmount(a) >= 0.3f && anim::Locate(anim::Hierarchy(a), block, idx) && IsActivityBlock(block)) act = (const char*)anim::Block(block);
        }
        if (!Net().IsHost()) LOGI("E2E anim: partner copy idle %d activity %s", idle, act);
    }

    uint64_t m_e2eMs = 0, m_e2eSeen = 0;
    int m_e2eStage = 0;
    bool m_e2eProgress = false;
    bool m_hooked = false;
    int m_lastGroup = -1, m_lastId = -1;
    Activity m_sent;
    float m_lastTime = 0.0f;
    void* m_lastHit = nullptr;
    uint64_t m_pacedMs = 0;
    std::map<uint8_t, uint64_t> m_poseFixMs;
    std::map<uint8_t, Wanted> m_remote;
};

struct Reg {
    Reg() { core::RegisterModule(&Anims::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
