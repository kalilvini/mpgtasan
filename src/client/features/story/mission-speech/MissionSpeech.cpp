// The speech of the host's missions (the lines people say outside cutscenes) in the partner's game too. A mission
// loads a line into one of the four mission audio slots, attaches it to whoever says it (or puts it at a place) and
// plays it; the subtitle comes with the texts (Missions.cpp). The host's game reports these calls of its mission
// scripts (CAudioEngine::PreloadMissionAudio, Attach..., SetMissionAudioPosition, PlayLoadedMissionAudio,
// ClearMissionAudio) and the partner's game makes the same ones: the line comes from the partner's copy of the speaker,
// so it is as loud as that person is near. A line said by nobody the partner's game has (a person far away, a phone
// call) is heard only near the host.
#include <cmath>
#include <cstring>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;
using game::de::Id;

constexpr int kSlots = 4;
constexpr float kNearHost = 50.0f;          // a line of nobody here is heard this near the host
constexpr uint64_t kLoadWaitMs = 5000;      // a line still loading this long after its play is dropped
// DE CRunningScript::m_bIsMission (map_scriptsave.tsv)
constexpr uintptr_t kScriptName = 0x10;
enum : uint8_t { OP_LOAD = 1, OP_ATTACH = 2, OP_POSITION = 3, OP_PLAY = 4, OP_CLEAR = 5 };
enum : uint8_t { TO_NOBODY = 0, TO_HOST = 1, TO_PARTNER = 2, TO_PED = 3, TO_VEHICLE = 4 };

// DE (map_missions.tsv): one function covers 1.0's SetMissionAudioPosition and AttachMissionAudioTo{Ped,Object,Physical}:
// an entity with the (-1000,-1000,-1000) sentinel as the position, or a position and no entity
using PreloadFn = void (*)(void*, uint8_t, int32_t);
using SlotFn = void (*)(void*, uint8_t);
using TargetFn = void (*)(void*, uint8_t, CVector*, CEntity*);
PreloadFn g_origPreload = nullptr;
SlotFn g_origPlay = nullptr, g_origClear = nullptr;
#ifdef __ANDROID__
// Android keeps 1.0's four functions (CAudioEngine::SetMissionAudioPosition, AttachMissionAudioTo{Ped,Object,Physical}):
// each is hooked, and g_origTarget is PC's merged call rebuilt from their originals
using PosFn = void (*)(void*, uint8_t, CVector*);
using AttachFn = void (*)(void*, uint8_t, CEntity*);
PosFn g_origPos = nullptr;
AttachFn g_origToPed = nullptr, g_origToObject = nullptr, g_origToPhysical = nullptr;
void TargetAndroid(void* ae, uint8_t slot, CVector* pos, CEntity* e) {
    if (!e) return (void)(pos ? g_origPos(ae, slot, pos) : void());
    (e->IsPed() ? g_origToPed : g_origToPhysical)(ae, slot, e);
}
TargetFn g_origTarget = &TargetAndroid;
#else
TargetFn g_origTarget = nullptr;
#endif

void* Engine() { return game::de::Has(Id::CAudioEngine) ? (void*)DE(CAudioEngine) : nullptr; }

// a script of the host's story mission (or a thread it started: AUDIOL says the lines of "Cesar Vialpando"'s scenes), or
// a story phone call between missions (main.scm's MOB_LA1, MOB_SF and the others raise the mission flag, no mission runs:
// the partner heard nothing of the call, Dr.BaldBall 28.10; MOB_RAN's are side calls, not replicated), with a partner to
// hear it
bool Sharing() {
    void* s = CurrentScript();
    return HostReplicating() && (MissionThread(s) || (s && !RunningMission() && !_strnicmp(Field<char[8]>(s, kScriptName), "mob_", 4)));
}

Writer Begin(uint8_t op, uint8_t slot) {
    Writer w(proto::G_MISSION_AUDIO);
    w.U8(op);
    w.U8(slot);
    return w;
}

void SendAttach(uint8_t slot, CEntity* e) {
    uint8_t to = TO_NOBODY;
    uint16_t id = 0;
    if (e && e->IsPed()) {
        if (e == FindPlayerPed(0)) to = TO_HOST;
        else if (Players::Instance().FindByPed((CPed*)e)) to = TO_PARTNER;
        else if (NetPed* np = Peds::Instance().Find((CPed*)e)) to = TO_PED, id = np->netId;
    } else if (e && e->IsVehicle()) {
        if (NetVehicle* nv = Vehicles::Instance().Find((CVehicle*)e)) to = TO_VEHICLE, id = nv->netId;
    }  // objects are not shared: heard near the host
    Writer w = Begin(OP_ATTACH, slot);
    w.U8(to);
    w.U16(id);
    Net().Send(proto::CH_RELIABLE, w);
}

void HookPreload(void* ae, uint8_t slot, int32_t sample) {
    g_origPreload(ae, slot, sample);
    if (!Sharing() || slot >= kSlots) return;
    Writer w = Begin(OP_LOAD, slot);
    w.I32(sample);
    Net().Send(proto::CH_RELIABLE, w);
}
void HookTarget(void* ae, uint8_t slot, CVector* pos, CEntity* e) {
    g_origTarget(ae, slot, pos, e);
    if (!Sharing() || slot >= kSlots) return;
    if (e) return SendAttach(slot, e);
    if (!pos) return;
    Writer w = Begin(OP_POSITION, slot);
    w.Vec({pos->x, pos->y, pos->z});
    Net().Send(proto::CH_RELIABLE, w);
}
#ifdef __ANDROID__
// The CAudioEngine wrappers are inlined into the script handlers there: the handlers' calls into CAEScriptAudioEntity are
// redirected (the same calls PC's hooks see from the scripts). SET_MISSION_AUDIO_POSITION and the attach commands are inlined
// whole: a phone host sends no position or speaker, so a partner hears its lines only near the host.
PreloadFn g_scriptPreload = nullptr;
SlotFn g_scriptPlay = nullptr, g_scriptClear = nullptr;
void ScriptPreload(void* entity, uint8_t slot, int32_t sample) {
    g_scriptPreload(entity, slot, sample);
    if (!Sharing() || slot >= kSlots) return;
    Writer w = Begin(OP_LOAD, slot);
    w.I32(sample);
    Net().Send(proto::CH_RELIABLE, w);
}
void ScriptPlay(void* entity, uint8_t slot) {
    g_scriptPlay(entity, slot);
    if (Sharing() && slot < kSlots) Net().Send(proto::CH_RELIABLE, Begin(OP_PLAY, slot));
}
void ScriptClear(void* entity, uint8_t slot) {
    g_scriptClear(entity, slot);
    if (Sharing() && slot < kSlots) Net().Send(proto::CH_RELIABLE, Begin(OP_CLEAR, slot));
}
#endif
void HookPlay(void* ae, uint8_t slot) {
    g_origPlay(ae, slot);
    if (Sharing() && slot < kSlots) Net().Send(proto::CH_RELIABLE, Begin(OP_PLAY, slot));
}
void HookClear(void* ae, uint8_t slot) {
    g_origClear(ae, slot);
    if (Sharing() && slot < kSlots) Net().Send(proto::CH_RELIABLE, Begin(OP_CLEAR, slot));
}

// ---------------------------------------------------------------- partner
struct Slot {
    bool loaded = false;  // a line of the host's is in it
    bool heard = false;   // attached to somebody here or put at a place
    bool playing = false; // its play came: started once it is in memory
    uint64_t playMs = 0;
};
Slot g_slots[kSlots];

bool NearHost() {
    const RemotePlayer* host = Players::Instance().Get(Net().HostId());
    CPlayerPed* me = FindPlayerPed(0);
    return host && host->hasState && me && host->state.area == me->AreaCode() &&
           (host->state.pos - me->GetPosition()).Length2D() < kNearHost;
}

CEntity* Speaker(uint8_t to, uint16_t id) {
    switch (to) {
        case TO_HOST: {
            const RemotePlayer* host = Players::Instance().Get(Net().HostId());
            return host ? (CEntity*)host->ped : nullptr;
        }
        case TO_PARTNER: return FindPlayerPed(0);
        case TO_PED: {
            int h = Peds::Instance().HandleOf(id);
            return h >= 0 ? (CEntity*)GetPed(h) : nullptr;
        }
        case TO_VEHICLE: {
            NetVehicle* nv = Vehicles::Instance().Find(id);
            return nv && IsVehicleValid(nv->veh) ? (CEntity*)nv->veh : nullptr;
        }
        default: return nullptr;
    }
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), slot = r.U8();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || slot >= kSlots) return;
    Slot& s = g_slots[slot];
    switch (op) {
        case OP_LOAD: {
            int32_t sample = r.I32();
            if (!r.Ok() || sample < 0) return;
            // our own player on the phone: its call's lines are in these slots (the host's line is not played here)
            if (void* intel = FindPlayerPed(0) ? FindPlayerPed(0)->Intelligence() : nullptr;
                intel && game::de::Has(Id::CTaskManager_FindActiveTaskByType) &&
                Call<void*>(DE(CTaskManager_FindActiveTaskByType), (uint8_t*)intel + 8, 1600)) {
                s = Slot{};
                return;
            }
            // The host's last line in this slot still plays here (it started here later): CAudioEngine::PreloadMissionAudio
            // leaves a playing slot as it is, and the host's next play of it said the old line again, a car talk going
            // round in circles (30.10)
            if (s.loaded && game::de::Has(Id::CAudioEngine_IsMissionAudioSampleFinished) &&
                !Call<bool>(DE(CAudioEngine_IsMissionAudioSampleFinished), Engine(), (uint8_t)slot)) {
                LOGD("Mission speech: slot %d still says its last line: cut for %d", slot, sample);
                g_origClear(Engine(), slot);
            }
            g_origPreload(Engine(), slot, sample);
            s = Slot{};
            s.loaded = true;
            LOGD("Mission speech: slot %d loads %d", slot, sample);
            break;
        }
        case OP_ATTACH: {
            uint8_t to = r.U8();
            uint16_t id = r.U16();
            if (!r.Ok() || !s.loaded) return;
            if (CEntity* e = Speaker(to, id)) {
                CVector sentinel{-1000.0f, -1000.0f, -1000.0f};
                g_origTarget(Engine(), slot, &sentinel, e);
                s.heard = true;
            }
            break;
        }
        case OP_POSITION: {
            Vec3 p = r.Vec();
            if (!r.Ok() || !s.loaded) return;
            CVector at{p.x, p.y, p.z};
            g_origTarget(Engine(), slot, &at, nullptr);
            s.heard = true;
            break;
        }
        case OP_PLAY:
            if (!s.loaded) return;
            if (!s.heard && !NearHost()) {  // nobody here says it: far from the host it is not heard
                LOGD("Mission speech: slot %d is not heard here", slot);
                return;
            }
            s.playing = true;
            s.playMs = NowMs();
            break;
        case OP_CLEAR:
            if (s.loaded) g_origClear(Engine(), slot);
            s = Slot{};
            break;
        default: break;
    }
}

// a line plays once it is in memory here (it may still be loading when the host's started)
void PlayLoaded() {
    if (!game::de::Has(Id::CAudioEngine_GetMissionAudioLoadingStatus) || !Engine()) return;
    for (int i = 0; i < kSlots; ++i) {
        Slot& s = g_slots[i];
        if (!s.playing) continue;
        if (Call<int8_t>(DE(CAudioEngine_GetMissionAudioLoadingStatus), Engine(), (uint8_t)i) == 1) {  // loaded
            g_origPlay(Engine(), (uint8_t)i);
            s.playing = false;
        } else if (NowMs() - s.playMs > kLoadWaitMs) {
            s.playing = false;
        }
    }
}

class MissionSpeech : public Module {
public:
    const char* Name() const override { return "MissionSpeech"; }
    void OnInstallHooks() override {
        const Id need[] = {Id::CAudioEngine,
                           Id::CAudioEngine_ClearMissionAudio,
                           Id::CAudioEngine_GetMissionAudioLoadingStatus,
                           Id::CAudioEngine_PlayLoadedMissionAudio,
                           Id::CAudioEngine_PreloadMissionAudio,
#ifdef __ANDROID__
                           Id::CAudioEngine_SetMissionAudioPosition, Id::CAudioEngine_AttachMissionAudioToPed,
                           Id::CAudioEngine_AttachMissionAudioToObject, Id::CAudioEngine_AttachMissionAudioToPhysical,
                           Id::Script_PreloadMissionAudio_call, Id::Script_PlayLoadedMissionAudio_call, Id::Script_ClearMissionAudio_call};
#else
                           Id::CAudioEngine_SetMissionAudioTarget};
#endif
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("MissionSpeech: address row #%d unresolved: mission audio sync is off", (int)id);
                return;
            }
        m_hooked = true;
#ifdef __ANDROID__  // the partner calls the wrappers; the host's script calls are redirected (above)
        g_origPreload = (PreloadFn)DE(CAudioEngine_PreloadMissionAudio);
        g_origPlay = (SlotFn)DE(CAudioEngine_PlayLoadedMissionAudio);
        g_origClear = (SlotFn)DE(CAudioEngine_ClearMissionAudio);
        g_origPos = (PosFn)DE(CAudioEngine_SetMissionAudioPosition);
        g_origToPed = (AttachFn)DE(CAudioEngine_AttachMissionAudioToPed);
        g_origToObject = (AttachFn)DE(CAudioEngine_AttachMissionAudioToObject);
        g_origToPhysical = (AttachFn)DE(CAudioEngine_AttachMissionAudioToPhysical);
        mem::RedirectCallFn(DE(Script_PreloadMissionAudio_call), &ScriptPreload, &g_scriptPreload);
        mem::RedirectCallFn(DE(Script_PlayLoadedMissionAudio_call), &ScriptPlay, &g_scriptPlay);
        mem::RedirectCallFn(DE(Script_ClearMissionAudio_call), &ScriptClear, &g_scriptClear);
#else
        mem::HookFn(DE(CAudioEngine_PreloadMissionAudio), &HookPreload, &g_origPreload, "CAudioEngine::PreloadMissionAudio");
        mem::HookFn(DE(CAudioEngine_PlayLoadedMissionAudio), &HookPlay, &g_origPlay, "CAudioEngine::PlayLoadedMissionAudio");
        mem::HookFn(DE(CAudioEngine_ClearMissionAudio), &HookClear, &g_origClear, "CAudioEngine::ClearMissionAudio");
        mem::HookFn(DE(CAudioEngine_SetMissionAudioTarget), &HookTarget, &g_origTarget, "CAudioEngine::SetMissionAudioTarget");
#endif
        Net().SetHandler(proto::G_MISSION_AUDIO, &Handle);
    }
    void OnPreProcess() override {
        if (!m_hooked || !Net().Online() || Net().IsHost() || !core::IsPlayerReady()) return;
        PlayLoaded();
    }
    void OnSessionEnd() override { Reset(); }
    void OnGameStarted() override { Reset(); }

private:
    static void Reset() {
        for (Slot& s : g_slots) s = Slot{};
    }
    bool m_hooked = false;
};

MissionSpeech g_module;
struct Reg {
    Reg() { core::RegisterModule(&g_module); }
} g_reg;
}  // namespace

}  // namespace coop
