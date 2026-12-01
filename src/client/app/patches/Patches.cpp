#include "app/patches/Patches.h"

#include <cstdlib>
#ifdef __ANDROID__
#include <dlfcn.h>
#endif

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/game/de/Addr.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

using namespace game;
using namespace game::script;

namespace coop::patches {

namespace {

// A mission may create a car of a model it requested a while before without checking that it is still there: OG Loc's
// chase asks for the Manana while loading its car recordings, lets it go later and creates three of them on a timer.
// A model not in memory crashed CVehicleModelInfo::CreateInstance in a host's game. It is loaded first.
#ifdef __ANDROID__
// Android: CCarCtrl::CreateCarForScript(int, CVector, u8) takes the position by value (AAPCS64: s0..s2); PC: a pointer
using CreateCarForScriptFn = game::CVehicle*(*)(int, game::CVector, uint8_t);
#else
using CreateCarForScriptFn = game::CVehicle*(*)(int, game::CVector*, uint8_t);
#endif
CreateCarForScriptFn g_origCreateCarForScript = nullptr;
void EnsureCarModel(int model) {
    if (!game::IsModelLoaded(model) && game::IsVehicleModel(model)) {
        LOGW("A script creates a car of model %d that is not in memory: loading it first", model);
        game::RequestModel(model, 0x10 /* PRIORITY_REQUEST: the car holds it, nothing keeps it after */);
        game::LoadAllRequestedModels(false);
    }
}
#ifdef __ANDROID__
game::CVehicle* HookCreateCarForScript(int model, game::CVector pos, uint8_t missionCleanup) {
    EnsureCarModel(model);
    return g_origCreateCarForScript(model, pos, missionCleanup);
}
#else
game::CVehicle* HookCreateCarForScript(int model, game::CVector* pos, uint8_t missionCleanup) {
    EnsureCarModel(model);
    return g_origCreateCarForScript(model, pos, missionCleanup);
}
#endif

// The commands that make and move script entities (CREATE_CAR, CREATE_CHAR, CREATE_OBJECT, SET_CHAR_COORDINATES,
// WARP_CHAR_FROM_CAR_TO_COORD) clear the spot of this game's random people and cars that collide with the entity, with
// whoever sits in them. Ours make and move the copies of another game's people and things: a copy deleted this game's
// taxi with its driver when the other player, riding in it here, snapped to its place or came back, and a prop in a
// hand cleared the people next to it. Those clear nothing. A copy of a car still clears its spot (two cars in one
// place threw each other away), and this game's own player does as the game's scripts do.
#ifdef __ANDROID__
// Android: ClearSpaceForMissionEntity(const CVector&, CEntity*, float radius)
using ClearSpaceFn = void (*)(const game::CVector*, game::CEntity*, float);
#else
using ClearSpaceFn = void (*)(const game::CVector*, game::CEntity*);
#endif
ClearSpaceFn g_origClearSpace = nullptr;
bool SkipClearSpace(game::CEntity* entity) {
    if (!(game::script::Running() && entity && !entity->IsVehicle() && entity != (game::CEntity*)game::FindPlayerPed(0))) return false;
    LOGD("ClearSpaceForMissionEntity skipped for a copy (type %d)", (int)entity->Type());
    return true;
}
#ifdef __ANDROID__
void HookClearSpace(const game::CVector* pos, game::CEntity* entity, float radius) {
    if (!SkipClearSpace(entity)) g_origClearSpace(pos, entity, radius);
}
#else
void HookClearSpace(const game::CVector* pos, game::CEntity* entity) {
    if (!SkipClearSpace(entity)) g_origClearSpace(pos, entity);
}
#endif

// E2E (tools/e2e/patches.py): SACOOP_E2E_PATCHES=1. Both games check IsCoopGameGoingOn with the remote player in
// Players[1] (its normal condition for true). The server's host then creates a car of a vehicle model that is not in memory
// and, with a random ped beside it, moves the partner's copy onto that ped by SET_CHAR_COORDINATES.
class Patches : public Module {
    uint64_t m_at = 0, m_log = 0;
    int m_stage = 0, m_ped = -1;
    bool m_coopChecked = false;

    void E2e() {
        static const bool on = getenv("SACOOP_E2E_PATCHES") != nullptr;
        CPlayerPed* me = FindPlayerPed(0);
        const RemotePlayer* rp = nullptr;
        for (auto& [id, r] : Players::Instance().All()) rp = r.ped ? &r : rp;
        if (!on || !me || !rp || !Net().Online() || !core::IsPlayerReady() || NowMs() - m_log < 1000) return;
        m_log = NowMs();
        if (!m_at) m_at = NowMs();
        if (NowMs() - m_at < 30000) return;  // after the partner's world reload
        if (!m_coopChecked) {
            CPlayerInfo* slot = PlayerInfo(1);
            slot->ped = rp->ped;
            bool both = PlayerInfo(0)->ped && slot->ped;
            bool fn = Call<bool>(DE(CGameLogic_IsCoopGameGoingOn));
            slot->ped = nullptr;
            m_coopChecked = true;
            LOGI("E2E patches: Players[1] set %d, IsCoopGameGoingOn %d", both, fn);
        }
        if (!Net().IsHost()) return;
        if (m_stage == 0) {
            static const int models[] = {411, 451, 502, 541, 504, 495, 596, 522};
            int model = 0;
            for (int m : models)
                if (!IsModelLoaded(m)) { model = m; break; }
            if (!model) { LOGI("E2E patches: every candidate car model is loaded"); m_stage = 1; return; }
            CVector p = me->GetPosition();
            int car = -1;
            Cmd(0x00A5).I(model).F(p.x + 6.0f).F(p.y + 6.0f).F(p.z + 1.0f).Out(&car).Run();  // CREATE_CAR
            CVehicle* v = GetVehicle(car);
            LOGI("E2E patches: CREATE_CAR model %d was unloaded: handle %d car %d loaded now %d", model, car, v != nullptr, IsModelLoaded(model));
            if (v) Cmd(0x00A6).I(car).Run();  // DELETE_CAR
            m_stage = 1;
        } else if (m_stage == 1) {
            if (!LoadModelNow(7)) return;
            CVector at = me->GetPosition() + CVector{0, 5.0f, 0};
            Cmd(0x009A).I(PED_TYPE_CIVMALE).I(7).F(at.x).F(at.y).F(at.z).Out(&m_ped).Run();  // CREATE_CHAR
            CPed* ped = GetPed(m_ped);
            if (!ped) return;
            Cmd(0x01C2).I(m_ped).Run();  // MARK_CHAR_AS_NO_LONGER_NEEDED: a random ped as the game sees it
            CVector pp = ped->GetPosition();
            Cmd(0x00A1).I(rp->pedHandle).F(pp.x).F(pp.y).F(pp.z).Run();  // SET_CHAR_COORDINATES: the copy onto it
            LOGI("E2E patches: copy %d moved onto random ped %d", rp->pedHandle, m_ped);
            m_stage = 2;
            m_at = NowMs();
        } else if (m_stage == 2 && NowMs() - m_at > 2000) {
            LOGI("E2E patches: random ped alive %d", GetPed(m_ped) != nullptr);
            m_stage = 3;
        }
    }

public:
    const char* Name() const override { return "Patches"; }
    void OnPostProcess() override { E2e(); }
    void OnGameStarted() override { m_at = 0, m_stage = 0, m_coopChecked = false; }
};

Patches g_patches;
struct Reg {
    Reg() { core::RegisterModule(&g_patches); }
} g_reg;

#ifdef __ANDROID__
// Android inlines CGameLogic::IsCoopGameGoingOn (`Players[0].ped && Players[1].ped`) at every caller: patching the function
// changes nothing, and while the remote player sits in Players[1] the game ran its two-player code (two-player controls in
// CTaskSimpleCarDrive and IsPlayerUse2PlayerControls, the coop pickups, the duck and fight controls...). Each site whose
// Players[1].ped load is only tested against null loads null instead (`mov xN, xzr`). Found by tools/android/coop_sites.py
// (all 55 loads of Players[1].ped; the 15 that use the pointer itself are left alone); the expected word guards each one.
struct CoopSite {
    const char* sym;
    uint32_t off, word;  // the `ldr xN, [xB, #0x1c0]` there
};
const CoopSite kCoopSites[] = {
    {"_Z36DestroyVehicleAndDriverAndPassengersP8CVehicle", 0x28, 0xF940E289u},
    {"_ZN10CGameLogic17IsCoopGameGoingOnEv", 0xC, 0xF940E108u},
    {"_ZN10CGameLogic23HandleRespawnAtHospitalEv", 0x34, 0xF940E2C8u},
    {"_ZN10CGameLogic26IsPlayerUse2PlayerControlsEP10CPlayerPed", 0xC, 0xF940E10Au},
    {"_ZN10CGameLogic28HandleRespawnAtPoliceStationEv", 0x38, 0xF940E2C8u},
    {"_ZN10CGameLogic34IsPlayerAllowedToGoInThisDirectionEP10CPlayerPed7CVectorf", 0x38, 0xF940E2C9u},
    {"_ZN10CPlayerPed21CanPlayerStartMissionEv", 0x2C, 0xF940E108u},
    {"_ZN10CPlayerPed22FindWeaponLockOnTargetEi", 0x714, 0xF940E108u},
    {"_ZN11CPlayerInfo21StreamParachuteWeaponEb", 0x20, 0xF940E108u},
    {"_ZN11CPlayerInfo23WorkOutEnergyFromHungerEv", 0xE8, 0xF940E12Au},
    {"_ZN14CRunningScript25ProcessCommands2000To2099Ei", 0xA30, 0xF940E108u},
    {"_ZN15CTaskSimpleSwim19ProcessControlInputEP10CPlayerPed", 0x134, 0xF940E109u},
    {"_ZN19CTaskSimpleCarDrive10ProcessPedEP4CPed", 0x65C, 0xF940E108u},
    {"_ZN22CTaskSimpleGangDriveBy12PlayerTargetEP4CPed", 0x1F4, 0xF940E10Au},
    {"_ZN23CTaskSimplePlayerOnFoot18PlayIdleAnimationsEP10CPlayerPed", 0x64, 0xF940E108u},
    {"_ZN23CTaskSimplePlayerOnFoot19PlayerControlDuckedEP10CPlayerPed", 0x170, 0xF940E109u},
    {"_ZN23CTaskSimplePlayerOnFoot19ProcessPlayerWeaponEP10CPlayerPed", 0x1F08, 0xF940E108u},
    {"_ZN23CTaskSimplePlayerOnFoot20PlayerControlFighterEP10CPlayerPed", 0x128, 0xF940E109u},
    {"_ZN23CTaskSimplePlayerOnFoot24PlayerControlZeldaWeaponEP10CPlayerPed", 0xA0, 0xF940E2C9u},
    {"_ZN24CWidgetButtonSwapWeapons6UpdateEv", 0x8, 0xF940E109u},
    {"_ZN4CHud13DrawSubtitlesEv", 0x74, 0xF940E129u},
    {"_ZN6CStats24UpdateStatsWhenWeaponHitEi", 0x78, 0xF940E10Bu},
    {"_ZN7CCamera18UpdateTargetEntityEv", 0x1A0, 0xF940E2EAu},
    {"_ZN7CDarkel6UpdateEv", 0x88, 0xF940E14Au},
    {"_ZN7CPickup23PickUpShouldBeInvisibleEv", 0x98, 0xF940E148u},
    {"_ZN8CGarages6UpdateEv", 0x1C, 0xF940E108u},
    {"_ZN8CPickups6UpdateEv", 0x3FC, 0xF940E288u},
    {"_ZN9CGangWars6UpdateEv", 0x10C, 0xF940E2C8u},
};
void PatchCoopChecks() {
    void* ue = dlopen("libUE4.so", RTLD_NOW | RTLD_NOLOAD);
    int done = 0;
    for (const CoopSite& c : kCoopSites) {
        auto* fn = ue ? (uint8_t*)dlsym(ue, c.sym) : nullptr;
        uintptr_t at = fn ? (uintptr_t)fn + c.off : 0;
        if (!at || *(const uint32_t*)at != c.word) {
            LOGW("Coop check %s+0x%X not as expected: left alone", c.sym, c.off);
            continue;
        }
        uint32_t mov = 0xAA1F03E0u | (c.word & 31);  // mov xN, xzr
        mem::Write(at, &mov, 4);
        ++done;
    }
    LOGI("Two-player checks patched: %d of %zu", done, sizeof kCoopSites / sizeof kCoopSites[0]);
}
#endif
}  // namespace

void Apply() {
    // Native 2-player (split screen) mode must never activate: our remote player is a CPlayerPed registered in
    // CWorld::Players[1] while it is processed. CGameLogic::IsCoopGameGoingOn -> false (xor al,al; ret)
#ifdef __ANDROID__
    PatchCoopChecks();
#else
    static const uint8_t retFalse[] = {0x32, 0xC0, 0xC3};
    if (game::de::Has(game::de::Id::CGameLogic_IsCoopGameGoingOn)) mem::Write(DE(CGameLogic_IsCoopGameGoingOn), retFalse, sizeof retFalse);
    else LOGW("CGameLogic::IsCoopGameGoingOn not found: the native split screen may start");
#endif
    if (game::de::Has(game::de::Id::CCarCtrl_CreateCarForScript))
        mem::HookFn(DE(CCarCtrl_CreateCarForScript), &HookCreateCarForScript, &g_origCreateCarForScript, "CCarCtrl::CreateCarForScript");
    else LOGW("CCarCtrl::CreateCarForScript not found: a script car of an unloaded model may crash");
    if (game::de::Has(game::de::Id::CTheScripts_ClearSpaceForMissionEntity))
        mem::HookFn(DE(CTheScripts_ClearSpaceForMissionEntity), &HookClearSpace, &g_origClearSpace, "CTheScripts::ClearSpaceForMissionEntity");
    else LOGW("CTheScripts::ClearSpaceForMissionEntity not found: copies delete this game's people and cars");
}

}  // namespace coop::patches
