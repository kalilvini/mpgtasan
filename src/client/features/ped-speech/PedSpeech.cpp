// What people say outside missions and cutscenes: a passer-by's remark, two peds chatting, a cop's shout, a scream
// when shots ring out, CJ's own lines. A ped picks a line of its voice at random, and only within 40 m of its game's
// camera, so each game had its own lines and the other's copies stayed silent. The game of the ped's owner reports the
// line its ped starts (sound bank and sound, CAEPedSpeechAudioEntity::LoadAndPlaySpeech), and the other game plays that
// very line on its copy of the ped or of the player. The copies say nothing of their own: what makes the real one
// talk happens in its owner's game.
#include <algorithm>
#include <cstdlib>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop {

namespace {
using namespace game;

// DE CAEPedSpeechAudioEntity (map_worldb.tsv, 1.0 offsets +0x50..+0x54): entity +8, initialised +0xE0, playing +0xE8,
// frontend +0xEB, forced audible +0xEC, sound +0xF8, bank +0xFA, slot +0xFC, volume +0x100, context +0x104. A slot is 0x28 B
// ({i16 status, ..., entity*, ...}); 6 of them, the last the player's.
constexpr int kPedSlots = 5;
constexpr int kSpeechOffset = 0x3A0;        // CPed::m_pedSpeech (every AddSayEvent caller passes ped+0x3A0)
constexpr float kHeardWithin = 40.0f;       // CAEPedSpeechAudioEntity::AddSayEvent: no farther from the camera
enum : uint8_t { BY_PLAYER = 0, BY_PED = 1 };
enum : int16_t { SLOT_FREE = 0, SLOT_RESERVED = 4 };

int16_t SlotStatus(int slot) { return Ref<int16_t>(DE(CAEPedSpeechAudioEntity_s_PedSpeechSlots) + (uintptr_t)slot * 0x28); }

// the copy here of another game's ped or player
bool IsCopy(CEntity* e) {
    if (!e || !e->IsPed()) return false;
    if (Players::Instance().FindByPed((CPed*)e)) return true;
    NetPed* np = Peds::Instance().Find((CPed*)e);
    return np && np->owner != Net().MyId();
}

bool g_injecting = false;  // this module starts a line on a copy
int g_e2eSent = 0;         // lines reported to the other game (E2E)
const RemotePlayer* HearerOf(const CVector& p, int8_t area) {
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.hasState && NowMs() - rp.stateRecvMs < 1500 && rp.state.area == area &&
            (p - (rp.state.pos + rp.state.cam.sourceOffset)).Length() < kHeardWithin)
            return &rp;
    return nullptr;
}


using SayFn = int32_t (*)(void*, int, int16_t, int32_t, float, uint8_t, uint8_t, uint8_t);
SayFn g_origSay = nullptr;
int32_t HookAddSayEvent(void* s, int event, int16_t ctx, int32_t delay, float probability, uint8_t overrideSilence,
                        uint8_t forceAudible, uint8_t frontEnd) {
    auto* e = Field<CEntity*>(s, 0x08);  // CAEAudioEntity::m_pEntity
    if (Net().Online() && IsCopy(e)) return -1;
    auto* matrix = Field<CMatrix*>((void*)DE(TheCamera), 0x18);
    CVector& camera = matrix ? matrix->pos : Ref<CVector>(DE(TheCamera) + 0x08);
    if (Net().Online() && e && e->IsPed() && e != FindPlayerPed(0) && !frontEnd && (e->GetPosition() - camera).Length() >= kHeardWithin)
        if (NetPed* np = Peds::Instance().Find((CPed*)e); np && np->owner == Net().MyId())
            if (const RemotePlayer* rp = HearerOf(e->GetPosition(), ((CPed*)e)->AreaCode())) {
                CVector ours = camera;
                camera = rp->state.pos + rp->state.cam.sourceOffset;
                int32_t r = g_origSay(s, event, ctx, delay, probability, overrideSilence, forceAudible, frontEnd);
                camera = ours;
                static uint64_t refusedMs = 0;
                if (r >= 0 || NowMs() - refusedMs > 1000) {
                    if (r < 0) refusedMs = NowMs();
                    LOGD("Ped %04X speaks by player %d (context %d): %d", np->netId, rp->id, ctx, r);
                }
                return r;
            }
    return g_origSay(s, event, ctx, delay, probability, overrideSilence, forceAudible, frontEnd);
}

using PlayFn = int64_t (*)(void*, uint32_t);
PlayFn g_origPlay = nullptr;
int64_t HookLoadAndPlaySpeech(void* s, uint32_t delay) {
    int16_t slot = Field<int16_t>(s, 0xFC);  // m_PedSpeechSlotID
    // it loads only into a free or reserved slot
    bool starts = slot >= 0 && slot <= kPedSlots && (SlotStatus(slot) == SLOT_FREE || SlotStatus(slot) == SLOT_RESERVED);
    int64_t r = g_origPlay(s, delay);
    if (g_injecting || !starts || !Net().Online() || !core::IsPlayerReady()) return r;
    auto* e = Field<CEntity*>(s, 0x08);  // CAEAudioEntity::m_pEntity
    if (!e || !e->IsPed()) return r;     // the pedless speech of police boats and helicopters
    uint8_t by;
    uint16_t id = 0;
    if (e == FindPlayerPed(0)) {
        by = BY_PLAYER;
    } else if (NetPed* np = Peds::Instance().Find((CPed*)e); np && np->owner == Net().MyId()) {
        by = BY_PED;
        id = np->netId;
    } else {
        return r;  // a ped the other game has no copy of
    }
    Writer w(proto::G_PED_SPEECH);
    w.U8(by);
    w.U16(id);
    w.I16(Field<int16_t>(s, 0x104));  // m_LastGCtx
    w.I16(Field<int16_t>(s, 0xFA));   // m_BankID
    w.I16(Field<int16_t>(s, 0xF8));   // m_SoundID
    w.U32(delay);
    w.F32(Field<float>(s, 0x100));    // m_EventVolume
    w.U8(Field<uint8_t>(s, 0xEC));    // m_IsForcedAudible
    Net().Send(proto::CH_RELIABLE, w);
    ++g_e2eSent;
    LOGD("Speech sent: %s %04X context %d, bank %d, sound %d", by == BY_PLAYER ? "player" : "ped", id, Field<int16_t>(s, 0x104),
         Field<int16_t>(s, 0xFA), Field<int16_t>(s, 0xF8));
    return r;
}

// a free slot of the peds' ones, in turn as CAEPedSpeechAudioEntity::CanWePlayGlobalSpeechContext takes them, without
// its pause after a line of the same context: the owner's game already kept that
int16_t FreeSlot() {
    int16_t& next = Ref<int16_t>(DE(CAEPedSpeechAudioEntity_s_NextSpeechSlot));
    for (int i = 0; i < kPedSlots; ++i) {
        int slot = (next + i) % kPedSlots;
        if (SlotStatus(slot) != SLOT_FREE) continue;
        next = (int16_t)((slot + 1) % kPedSlots);
        return (int16_t)slot;
    }
    return -1;
}

// the end of CAEPedSpeechAudioEntity::AddSayEvent (sub_14100C9E0) with the owner's line in place of a random one
bool Say(CPed* ped, int16_t ctx, int16_t bank, int16_t sound, uint32_t delay, float volume, bool forced) {
    void* s = (uint8_t*)ped + kSpeechOffset;
    if (!Field<uint8_t>(s, 0xE0) || Ref<uint8_t>(DE(CAEPedSpeechAudioEntity_s_bAllSpeechDisabled)) || cam::WideScreenOn())
        return false;  // m_IsInitialized, s_bAllSpeechDisabled
    if ((ped->GetPosition() - cam::Source()).Length() >= kHeardWithin) return false;
    if (Field<uint8_t>(s, 0xE8)) Call<void>(DE(CAEPedSpeechAudioEntity_StopCurrentSpeech), s);  // m_IsPlayingSpeech: its owner's moved on
    int16_t slot = FreeSlot();
    if (slot < 0) return false;
    Call<void>(DE(CAEPedSpeechAudioEntity_SetNextPlayTime), s, (uint16_t)ctx);  // our peds pause after it as after a line of their own
    CVehicle* v = ped->VehicleIfIn();
    Field<uint8_t>(s, 0xEC) = forced;                          // m_IsForcedAudible
    Field<uint8_t>(s, 0xEB) = v && v == FindPlayerVehicle(0);  // m_IsFrontend: in our car, as the game does
    Field<float>(s, 0x100) = volume;                           // m_EventVolume
    Field<uint8_t>(s, 0xE8) = 1;                               // m_IsPlayingSpeech
    Field<int16_t>(s, 0x104) = ctx;                            // m_LastGCtx
    Field<int16_t>(s, 0xFC) = slot;                            // m_PedSpeechSlotID
    Field<int16_t>(s, 0xF8) = sound;                           // m_SoundID
    Field<int16_t>(s, 0xFA) = bank;                            // m_BankID
    g_injecting = true;
    Call<int64_t>(DE(CAEPedSpeechAudioEntity_LoadAndPlaySpeech), s, delay);
    g_injecting = false;
    return true;
}

void Handle(uint8_t from, Reader& r) {
    uint8_t by = r.U8();
    uint16_t id = r.U16();
    int16_t ctx = r.I16(), bank = r.I16(), sound = r.I16();
    uint32_t delay = r.U32();
    float volume = r.F32();
    bool forced = r.U8() != 0;
    // DE: the bank lookup (sub_140FFFFF0) walks its bank table and gives up on a bank it lacks; a sound a bank holds is < 400
    if (!r.Ok() || !core::IsPlayerReady() || bank < 0 || sound < 0 || sound >= 400) return;
    CPed* ped = nullptr;
    if (by == BY_PLAYER) {
        RemotePlayer* rp = Players::Instance().Get(from);
        ped = rp ? rp->ped : nullptr;
    } else {
        int h = Peds::Instance().HandleOf(id);
        ped = h >= 0 ? GetPed(h) : nullptr;
    }
    if (!ped || !IsCopy(ped)) return;
    bool said = Say(ped, ctx, bank, sound, std::min<uint32_t>(delay, 2000), volume, forced);
    LOGD("Speech of player %d's %s %04X: context %d, bank %d, sound %d%s", from, by == BY_PLAYER ? "player" : "ped", id, ctx, bank,
         sound, said ? "" : " (not heard here)");
}

class PedSpeech : public Module {
public:
    const char* Name() const override { return "PedSpeech"; }

    void OnInstallHooks() override {
        using game::de::Id;
        for (Id id : {Id::CAEPedSpeechAudioEntity_AddSayEvent, Id::CAEPedSpeechAudioEntity_LoadAndPlaySpeech, Id::CAEPedSpeechAudioEntity_StopCurrentSpeech,
                      Id::CAEPedSpeechAudioEntity_SetNextPlayTime, Id::CAEPedSpeechAudioEntity_s_PedSpeechSlots,
                      Id::CAEPedSpeechAudioEntity_s_NextSpeechSlot, Id::CAEPedSpeechAudioEntity_s_bAllSpeechDisabled})
            if (!game::de::Has(id)) {
                LOGE("PedSpeech: address row #%d unresolved: speech sync is off", (int)id);
                return;
            }
        mem::HookFn(DE(CAEPedSpeechAudioEntity_AddSayEvent), &HookAddSayEvent, &g_origSay, "CAEPedSpeechAudioEntity::AddSayEvent");
        mem::HookFn(DE(CAEPedSpeechAudioEntity_LoadAndPlaySpeech), &HookLoadAndPlaySpeech, &g_origPlay, "CAEPedSpeechAudioEntity::LoadAndPlaySpeech");
        Net().SetHandler(proto::G_PED_SPEECH, [](uint8_t from, Reader& r) { Handle(from, r); });
        m_hooked = true;
    }

    // E2E (tools/e2e/worldb2.py): SACOOP_E2E_WORLDB2=1 makes the server's host say one of its player's lines (the first
    // context its audio entity accepts) once the partner's copy exists; the partner's game must play the same line.
    void OnPostProcess() override {
        static const bool on = getenv("SACOOP_E2E_WORLDB2") != nullptr;
        if (!on || !m_hooked || !Net().Online() || !Net().IsHost() || !core::IsPlayerReady() || m_e2eDone || NowMs() - m_e2eMs < 4000) return;
        m_e2eMs = NowMs();
        bool copy = false;
        for (auto& [id, rp] : Players::Instance().All()) copy |= rp.ped != nullptr;
        if (!copy) return;
        static const int16_t kContexts[] = {336, 0x26, 0x25, 0x45, 0x151, 0x2D, 0x0F};
        int16_t ctx = kContexts[m_e2eTry++ % (sizeof(kContexts) / sizeof(*kContexts))];
        void* s = (uint8_t*)FindPlayerPed(0) + kSpeechOffset;
        int sent = g_e2eSent;
        int32_t r = g_origSay(s, 0, ctx, 0, 1.0f, 1, 1, 0);
        m_e2eDone = g_e2eSent > sent;
        LOGI("E2E speech: host said context %d -> %d (%s)", ctx, r, m_e2eDone ? "sent" : "not played");
    }

    bool m_hooked = false, m_e2eDone = false;
    uint64_t m_e2eMs = 0;
    int m_e2eTry = 0;

    static PedSpeech& Instance() {
        static PedSpeech m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&PedSpeech::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
