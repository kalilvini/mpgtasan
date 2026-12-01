#include "entities/player/Players.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

#include "common/api/protocol/Protocol.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/PadReplay.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/session/Flow.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Anim.h"
#include "shared/config/Config.h"
#include "shared/game/Script.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop {

using namespace game;
using game::script::Cmd;
using game::de::Id;

Players& Players::Instance() {
    static Players p;
    return p;
}

namespace {
struct Reg {
    Reg() { core::RegisterModule(&Players::Instance()); }
} g_reg;

constexpr int kRemoteSlot = 1;   // CWorld::Players index used for the remote players while each is processed
// A CPlayerPed keeps its data in its slot's CPlayerInfo (the constructor takes CWorld::Players[n].m_PlayerData), and every
// copy is made in the one slot: a third player's copy would share the wanted level, clothes and look pitch of the second's.
// Each has a block of its own by its player's id. What the constructor allocates there stays for its next copy, as in a
// slot: the game frees a slot's data only at its exit (CWorld::ShutDown).
constexpr size_t kPlayerDataSize = 0xD0;  // DE: sizeof(CPlayerPedData): Players+0x08..+0xD8 (highest field data+0xC8 at 0x14133B445; m_pRemoteVehicle follows at +0xD8)
alignas(8) uint8_t g_copyData[proto::kMaxPlayers][kPlayerDataSize];
void* SlotData() { return (uint8_t*)PlayerInfo(kRemoteSlot) + 8; }  // DE: CPlayerInfo::m_PlayerData
// A CPlayerPed takes one of the game's 8 ped groups and nothing gives it back when the ped goes: the copies share one (their
// group work runs in their own games, HookGroupBehaviour), or each new copy after a death held one more for good.
int g_copyGroup = -1;
constexpr int kLastWeapon = 46;  // eWeaponType: the parachute
constexpr float kTeleportDist = 5.0f;

// ------------------------------------------------------------------ context switching
// Everything the remote ped's ProcessControl reads or writes that belongs to this game's player is swapped for the
// call and put back after it: the stats (skills, stamina, fat: ints for ids 82..305, then the 82 floats), the camera
// (the aim and walk code read TheCamera: docs/de/map_camera.tsv), PlayerInFocus and the Gameface singleton's +0x110
// (ProcessControl resets it). Proven by the probe's G4 (remote aim/fire independent of the local camera).
constexpr int kStatInts = 224, kStatFloats = 82, kStatIntFirst = 82;  // DE: IncrementStat: id < 82 float stat, else int stat
constexpr size_t kStatsSize = (kStatInts + kStatFloats) * 4;          // 0x4C8
constexpr int kCamBase = 0x1B0, kCamStride = 0x1B8, kCamCount = 3;    // DE: map_camera.tsv TheCamera rows
constexpr int kCamFront = 0xE8, kCamSource = 0xF4, kCamUp = 0x10C;    // DE: CCam::m_vecFront/Source/Up (Android: see Game.h cam::Front)
#ifdef __ANDROID__  // CTaskSimpleDie: ctor stp w1,w2,[x0,#0x10]; StartAnim ldp w1,w2,[x20,#0x10] (group, anim)
constexpr int kDieGroup = 0x10, kDieAnim = 0x14;
#else
constexpr int kDieGroup = 0x1C, kDieAnim = 0x20;
#endif

uint8_t* CamPtr(int i) { return (uint8_t*)DE(TheCamera) + kCamBase + kCamStride * i; }
float& CamOrientation() { return Ref<float>(DE(TheCamera_m_fOrientation)); }  // DE: TheCamera+0x160 (Game.h's +0x150 is another field)
uint8_t* WeaponModePtr() { return (uint8_t*)DE(TheCamera_m_PlayerWeaponMode); }
CVector& AimingTarget() { return Ref<CVector>(DE(TheCamera_m_vecAimingTargetCoors)); }
uint32_t* StatInts() { return (uint32_t*)(DE(CStats_StatTypesInt) + kStatIntFirst * 4); }
float* StatFloats() { return (float*)DE(CStats_StatTypesFloat); }

struct LocalContext {
    uint8_t stats[kStatsSize];
    int8_t focus;
    CPlayerPed* slotPed;
    uint8_t singleton[8];
    uint8_t cams[kCamCount * kCamStride];
    uint8_t weaponMode[12];
    CVector aim;
    uint8_t mouse3rd, active;
    float shakeForce, orientation, fov;
    uint32_t shakeStart;
    void *aimAction, *hid;
    float aimHeld;
};

#ifdef __ANDROID__  // no Gameface, desktop aim action or HID table there (re_b.inc): nothing of them to swap
uint8_t* Singleton() { return nullptr; }
void* g_noHid = nullptr;
void*& HidSlot() { return g_noHid; }
#else
uint8_t* Singleton() { return Ref<uint8_t*>(DE(Gameface_Singleton)); }
void*& HidSlot() { return ((void**)DE(CPad_HidDevices))[Ref<int>(DE(CPad_HidDeviceIndex))]; }
#endif

void SaveLocal(LocalContext& c) {
    memcpy(c.stats, StatInts(), kStatInts * 4);
    memcpy(c.stats + kStatInts * 4, StatFloats(), kStatFloats * 4);
    c.focus = PlayerInFocus();
    c.slotPed = PlayerInfo(kRemoteSlot)->ped;
    memset(c.singleton, 0, 8);
    if (uint8_t* s = Singleton()) memcpy(c.singleton, s + 0x110, 8);
    memcpy(c.cams, CamPtr(0), sizeof c.cams);
    memcpy(c.weaponMode, WeaponModePtr(), 12);
    c.aim = AimingTarget();
    c.mouse3rd = cam::UseMouse3rdPerson();
    c.active = cam::ActiveCamIndex();
    c.shakeForce = Ref<float>(DE(TheCamera_m_fCamShakeForce));
    c.shakeStart = Ref<uint32_t>(DE(TheCamera_m_uiCamShakeStart));
    c.orientation = CamOrientation();
    c.fov = cam::Fov();
#ifndef __ANDROID__
    c.aimAction = Ref<void*>(DE(CPad_AimAction));
#endif
    c.hid = HidSlot();
#ifndef __ANDROID__
    c.aimHeld = Ref<float>(DE(CPad_AimHeldTimer));  // the task counts the aim button's hold here; the copy must not touch ours
#endif
}

void RestoreLocal(const LocalContext& c) {
    memcpy(StatInts(), c.stats, kStatInts * 4);
    memcpy(StatFloats(), c.stats + kStatInts * 4, kStatFloats * 4);
    PlayerInFocus() = c.focus;
    PlayerInfo(kRemoteSlot)->ped = c.slotPed;
    if (uint8_t* s = Singleton()) memcpy(s + 0x110, c.singleton, 8);
    memcpy(CamPtr(0), c.cams, sizeof c.cams);
    memcpy(WeaponModePtr(), c.weaponMode, 12);
    AimingTarget() = c.aim;
    cam::UseMouse3rdPerson() = c.mouse3rd;
    cam::ActiveCamIndex() = c.active;
    Ref<float>(DE(TheCamera_m_fCamShakeForce)) = c.shakeForce;
    Ref<uint32_t>(DE(TheCamera_m_uiCamShakeStart)) = c.shakeStart;
    CamOrientation() = c.orientation;
    cam::Fov() = c.fov;
#ifndef __ANDROID__
    Ref<void*>(DE(CPad_AimAction)) = c.aimAction;
#endif
    HidSlot() = c.hid;
#ifndef __ANDROID__
    Ref<float>(DE(CPad_AimHeldTimer)) = c.aimHeld;
#endif
}

// The aim button's UE action object as the copy sees it: "is down" (vtable +0x30, the only method the game calls on it)
// answers the owner's replayed aim. A null one kept the copy from reading our button, but the on-foot task's whole aim
// block (0x14135F18B: start AND end of the aim) is skipped for a null action: the copy raised its gun through the getters
// and held it until a weapon swap ended the gun task. Fields the task writes (+0x68 byte, +0x6C, +0x70 ints) are zeroed.
bool g_copyAimDown = false;
bool CopyAimIsDown(void*) { return g_copyAimDown; }
struct CopyAimAction {
    void* const* vtable;
    uint8_t fields[0xF8];
};
void* const g_copyAimVtable[8] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, (void*)&CopyAimIsDown, nullptr};
CopyAimAction g_copyAim{g_copyAimVtable, {}};
constexpr int kGetTarget = 37;  // PadReplay's CPad_GetTarget (the aim)

// What the remote's ProcessControl sees: the sender's camera (its real values) around the remote ped.
void ApplyRemote(RemotePlayer& rp) {
    if (rp.stats.size() == kStatsSize) {
        memcpy(StatInts(), rp.stats.data(), kStatInts * 4);
        memcpy(StatFloats(), rp.stats.data() + kStatInts * 4, kStatFloats * 4);
    }
    PlayerInFocus() = (int8_t)kRemoteSlot;
    PlayerInfo(kRemoteSlot)->ped = rp.ped;
    memcpy(SlotData(), rp.ped->PlayerData(), 16);  // DE: m_pWanted (+0), m_pPedClothesDesc (+8)
    Field<uint8_t>(PlayerInfo(kRemoteSlot), 0x187) = rp.canDriveBy;
    const CameraState& c = rp.state.cam;
    const CVector p = rp.ped->GetPosition();
    int a = cam::ActiveCamIndex() < kCamCount ? cam::ActiveCamIndex() : 0;
    for (int i : {a, 0}) {  // the weapon-fire code reads cam 0, the aim vector the active cam
        uint8_t* k = CamPtr(i);
        *(uint16_t*)k = c.mode;
        *(CVector*)(k + kCamFront) = c.front;
        *(CVector*)(k + kCamSource) = p + c.sourceOffset;
        *(CVector*)(k + kCamUp) = c.up;
    }
    memcpy(WeaponModePtr(), c.weaponMode, 12);
    AimingTarget() = p + c.aimOffset;
    cam::UseMouse3rdPerson() = c.useMouse3rd ? 1 : 0;
    cam::Fov() = c.fov;
    CamOrientation() = c.orientation;
    bool firstPerson = c.mode == 7 || c.mode == 8 || c.mode == 34 || c.mode == 46 || c.mode == 51;
    if (rp.ped->PlayerData())
        rp.ped->LookPitch() = firstPerson ? -std::atan2(c.front.z, std::hypot(c.front.x, c.front.y)) : c.lookPitch;
    // The on-foot player task reads the aim button itself (action object, HID table), outside the getters the replay covers:
    // the copy read OUR aim button and raised its gun. It sees no HID device and an aim action that is its owner's aim.
    g_copyAimDown = rp.state.input.Has(kGetTarget);
#ifndef __ANDROID__
    Ref<void*>(DE(CPad_AimAction)) = &g_copyAim;
#endif
    HidSlot() = nullptr;
}

// out of the copy's context: its lean-out clears CPlayerInfo::canDoDriveBy for that copy alone (HookGangDriveByProcess)
void LeaveRemote(RemotePlayer& rp, const LocalContext& saved) {
    rp.canDriveBy = Field<uint8_t>(PlayerInfo(kRemoteSlot), 0x187);
    RestoreLocal(saved);
}

// ------------------------------------------------------------------ 1.0 polish: jetpack, phone, crouch, drive-by
constexpr int kCellphone = 330, kDriveByTask = 1022;  // MODEL_CELLPHONE, CTaskSimpleGangDriveBy
void* Intel(CPed* p) { return p->Intelligence(); }
bool HasJetpack(CPed* p) { void* i = Intel(p); return i && Call<void*>(DE(CPedIntelligence_GetTaskJetPack), i); }
// DE: the right-hand weapon model object at ped+0x700 (CPed::AddWeaponModel sub_141220B80, RemoveCellphone sub_1413023A0) has its model id at +0x220
bool HasPhone(CPed* p) { void* m = Field<void*>(p, 0x700); return m && Field<int32_t>(m, 0x220) == kCellphone; }
void* DriveByTask(CPed* p) { void* i = Intel(p); return i ? Call<void*>(DE(CTaskManager_FindActiveTaskByType), (uint8_t*)i + 8, kDriveByTask) : nullptr; }
// CTaskManager::FindActiveTaskByType (the manager is intelligence + 8 in DE): that task anywhere in the ped's chains
void* FindTask(CPed* p, int type) { void* i = Intel(p); return i ? Call<void*>(DE(CTaskManager_FindActiveTaskByType), (uint8_t*)i + 8, type) : nullptr; }
// TASK_ENTER_CAR_AS_PASSENGER / _AS_DRIVER and what the script commands give: their _TIMED ones
bool EnteringCar(CPed* p) {
    for (int t : {700, 701, 712, 713})
        if (FindTask(p, t)) return true;
    return false;
}
// A model in memory, else asked for (it comes in a few frames, and a later try uses it): LoadModelNow loads the whole
// streaming queue with it, and the other player's weapon or phone stood this game still for a second or more (issue #43)
bool ModelReady(int model) {
    if (IsModelLoaded(model)) return true;
    RequestModel(model, 0);
    return false;
}
// a colour for CHANGE_BLIP_COLOUR: the game's own (0 red, 1 green, 2 blue, 3 white, 4 yellow) or any other as RGBA (it takes
// a value over 8 as one); -1: none, or not one (64 bits: a red over 0x7F is an RGBA with the top bit set)
int64_t BlipColour(const std::string& name) {
    static const std::pair<const char*, int> kNamed[] = {{"red", 0}, {"green", 1}, {"blue", 2}, {"white", 3}, {"yellow", 4}};
    for (auto& [n, c] : kNamed)
        if (name == n) return c;
    if (name.size() != 6 || name.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return -1;
    return (int64_t)((uint32_t)strtoul(name.c_str(), nullptr, 16) << 8 | 0xFF);
}

// DE: warps and script tasks on the remote ped look a type 0/1 ped up in CWorld::Players (CONTEXT: remote seat code): slot 1 for the call
struct SlotScope {
    CPlayerInfo* slot = PlayerInfo(kRemoteSlot);
    CPlayerPed* saved = slot->ped;
    explicit SlotScope(CPlayerPed* ped) { slot->ped = ped; }
    ~SlotScope() { slot->ped = saved; }
};

// The driver's drive-by (CVehicle::DoDriveByShootings, called by the car's ProcessControl for STATUS_PLAYER only): ours is
// recorded as bits the copy replays; the copy's car is a mirror (not STATUS_PLAYER), so its drive-by is called here.
using DriveByFn = void (*)(CVehicle*);
DriveByFn g_origDriveBy = nullptr;
uint8_t g_localDrive = 0;
uint8_t g_e2eDrive = 0;
int g_driveCalls = 0, g_remoteDriveCalls = 0;  // test only (Players::E2e): look + fire forced for our driver
// DoDriveByShootings takes its side from the look getters only for the camera modes 1 and 49 (any other mode asks the camera
// controller's input action 94, which has no replay): a replayed call runs with the active cam in mode 1.
void CallDriveBy(CVehicle* v, uint8_t* replay) {
    uint16_t* mode = (uint16_t*)CamPtr(cam::ActiveCamIndex() < kCamCount ? cam::ActiveCamIndex() : 0);
    uint16_t saved = *mode;
    if (replay) *mode = 1;
    input::BeginDriveBy(replay);
    g_origDriveBy(v);
    *mode = saved;
}
void HookDriveBy(CVehicle* v) {
    if (Net().Online() && v->Driver() && v->Driver() == FindPlayerPed(0)) {
        ++g_driveCalls;
        CallDriveBy(v, g_e2eDrive ? &g_e2eDrive : nullptr);
        g_localDrive = input::EndDriveBy();
        if ((g_localDrive & input::D_FIRE) && !(g_localDrive & (input::D_LEFT | input::D_RIGHT))) {  // the camera's side (action 94)
            const float* right = Field<float*>(v, 0x18);
            const CVector f = cam::Front();
            g_localDrive |= right && f.x * right[0] + f.y * right[1] > 0 ? input::D_RIGHT : input::D_LEFT;
        }
    } else {
        g_origDriveBy(v);
    }
}

void RemoteDriveBy(RemotePlayer& rp) {
    CVehicle* v = rp.ped->VehicleIfIn();
    uint8_t bits = rp.state.driveBy & (input::D_LEFT | input::D_RIGHT | input::D_FIRE);
    if (!v || v->Driver() != rp.ped || rp.state.cam.driveByOff || (!bits && !rp.driveByOn)) {  // driveByOff: a mission's rule
        rp.driveByOn = false;
        return;
    }
    rp.driveByOn = bits != 0;
    ++g_remoteDriveCalls;
    CallDriveBy(v, &bits);
    input::EndDriveBy();
}

// The mod shop's camera is its driver's (CARMOD1-3 run in the driver's game only, HookScriptProcess): a passenger of the
// other player's car kept the car's own camera in the shop's small room, pushed into the car by its walls
// (02.11). Meanwhile the passenger sees what the driver does, its fixed camera (MODE_FIXED) in the shop's area.
bool g_shopCamera = false;
CVector g_shopSrc, g_shopLook;
void PassengerShopCamera(CPlayerPed* me) {
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    const RemotePlayer* rp = v && v->Driver() && v->Driver() != me ? Players::Instance().FindByPed(v->Driver()) : nullptr;
    if (rp && rp->hasState && rp->ped && rp->state.cam.mode == 15 && v->AreaCode() != 0 && !SceneWatched()) {
        CVector src = rp->ped->GetPosition() + rp->state.cam.sourceOffset, look = src + rp->state.cam.front * 10.0f;
        if (!g_shopCamera || (src - g_shopSrc).Length() > 0.02f || (look - g_shopLook).Length() > 0.02f) {
            Cmd(0x015F).F(src.x).F(src.y).F(src.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
            Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();                  // POINT_CAMERA_AT_POINT, a jump cut
            g_shopSrc = src, g_shopLook = look;
        }
        g_shopCamera = true;
    } else if (g_shopCamera) {
        g_shopCamera = false;
        Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
    }
}

using ProcessControlFn = void (*)(CPlayerPed*);
ProcessControlFn g_origProcessControl = nullptr;
bool g_inRemoteContext = false;

void HookPlayerProcessControl(CPlayerPed* self) {
    if (!Net().Online()) {
        g_origProcessControl(self);
        return;
    }
    if (!g_inRemoteContext && self == PlayerInfo(0)->ped) {  // our CJ: his getters are what the other game replays
        input::BeginLocal();
        g_origProcessControl(self);
        input::EndLocal();
        return;
    }
    RemotePlayer* rp = g_inRemoteContext ? nullptr : Players::Instance().FindByPed(self);
    if (!rp) {
        g_origProcessControl(self);
        return;
    }
    LocalContext saved;
    SaveLocal(saved);
    ApplyRemote(*rp);
    g_inRemoteContext = true;
    // its owner's activity holds it (a fall, a parachute, a script's animation): there its pad moves nothing either. Nor in
    // a script person's place: the owner's buttons play the second player's pool there, not this ped
    static const input::Table kNoInput;
    bool held = rp->animHeld || rp->avatar >= 0;
    // A task walks its owner (the walk-in through a shop's door, a script's go-to) while its pad is still: the copy slid
    // along standing and spun round. Its stick here walks it the same way: the game turns a player to atan2(-x, -y) of the
    // stick less the camera's orientation, a stick of 60 walks and of 120 runs. Not while the copy walks to a car door by
    // its own enter task (its owner's walks it there too).
    int16_t walk[2];
    bool walked = (rp->state.flags2 & OnFootState::F2_TASK_WALK) && !held && rp->mode == RemotePlayer::Mode::OnFoot && !EnteringCar(self);
    if (walked) {
        float speed = rp->state.vel.Length2D(), stick = speed > 2.6f ? 120.0f : speed > 0.3f ? 60.0f : 0.0f;
        float a = rp->state.rotation + rp->state.cam.orientation;
        walk[0] = (int16_t)(-std::sin(a) * stick);
        walk[1] = (int16_t)(-std::cos(a) * stick);
    }
    input::BeginReplay(held ? kNoInput : rp->state.input, rp->inputFresh, rp->state.driveBy, walked ? walk : nullptr);
    g_origProcessControl(self);
    input::EndReplay();
    RemoteDriveBy(*rp);  // still under its camera and in slot 1
    g_inRemoteContext = false;
    rp->inputFresh = false;
    LeaveRemote(*rp, saved);
    // The aim's end: the game's not-aiming check (0x14135EC57: getter 0x141159180, then ControlGun 0xF) asks a getter whose
    // "now" is one frame of its owner's: a press replayed once per packet that the copy missed whenever it came a frame early
    // or late, and the copy held its gun up until a weapon swap (partner screen). Its owner neither aims nor fires: ended
    // here as the game ends it, by the owner's state instead of that one frame.
    if (rp->mode == RemotePlayer::Mode::OnFoot && !held && !self->InVehicle() && !rp->state.input.Has(kGetTarget) &&
        !rp->state.input.Has(input::G_FIRE) && Field<int32_t>(self, 0x600) == 1)  // DE: the ped state the game's check wants
        if (void* intel = self->Intelligence())
            if (void* gun = Call<void*>(DE(CPedIntelligence_GetTaskUseGun), intel))
#ifdef __ANDROID__  // CTaskSimpleUseGun::ControlGun(CPed*, CEntity*, signed char) after `this`
                Call<void>(DE(CTaskSimpleUseGun_ControlGun), gun, (void*)self, Field<CEntity*>(self, 0xA18), (int8_t)0xF);
#else
                Call<void>(DE(CTaskSimpleUseGun_ControlGun), gun, Field<CEntity*>(self, 0xA18), (uint8_t)0xF);
#endif
    // That ends only an aim the copy stands still for: a copy whose owner walked on after aiming, or fought (punch, bat,
    // spray), kept the gun up or the fight stance until a weapon swap (PC and Android, partner screen; log: owner's aim
    // off, copy's TASK_SIMPLE_USE_GUN on for 30 s). Its owner has neither aimed nor fired for a second: the copy's gun
    // (1017) and fight (1016) tasks are aborted as the task manager aborts them, MakeAbortable with
    // ABORT_PRIORITY_IMMEDIATE (2: stance animations off, idle blended in, finished; PC vtable +0x30 as
    // CPedIntelligence::FlushImmediately calls it, map_players.tsv; Android slot 7 = VSLOT(6)).
    if (rp->state.input.Has(kGetTarget) || rp->state.input.Has(input::G_FIRE) || (rp->state.flags & OnFootState::F_AIMING))
        rp->armedMs = NowMs();
    else if (rp->mode == RemotePlayer::Mode::OnFoot && !held && !self->InVehicle() && !(rp->state.flags & OnFootState::F_DEAD) &&
             NowMs() - rp->armedMs > 1000)
        for (int type : {1017, 1016})  // TASK_SIMPLE_USE_GUN, TASK_SIMPLE_FIGHT
            if (void* task = FindTask(self, type)) CallVirtual<bool>(task, VSLOT(6), (CPed*)self, 2, (const void*)nullptr);
    // Aiming, the game turned the copy to where its owner's camera aims from where the copy stands: up to 7 degrees off. A
    // half turn on foot could also go round the other way. It faces as its owner.
    if (rp->mode == RemotePlayer::Mode::OnFoot && rp->hasState && !held && !self->InVehicle() && !(rp->state.flags & OnFootState::F_DEAD) &&
        ((rp->state.flags & OnFootState::F_AIMING) || std::fabs(WrapAngle(rp->state.rotation - self->CurrentRotation())) > 0.8f))
        self->CurrentRotation() = self->AimingRotation() = rp->state.rotation;
}

// A player's gun on foot fires after the frame's processing (CTaskSimpleUseGun::SetPedPosition, from the task manager's
// step), not in its ProcessControl, and only while the gun's info its task took is that of the skill read then
// (CPed::GetWeaponSkill: a player's comes from CStats). The copy's was taken with its owner's skills and met ours there:
// with their skills for that gun apart (poor, gangster, hitman) the copy aimed and never fired, and neither player saw the
// other's shots (Holder, 29.10). A shot due this frame fires in the copy's context: its skills, and where its owner aims
// instead of our camera.
using UseGunPositionFn = bool (*)(void*, CPed*);
UseGunPositionFn g_origUseGunPosition = nullptr;
bool HookUseGunPosition(void* task, CPed* ped) {
    // DE: the fire-this-frame bits of the right and left hand at task+0x15 (set in SetPedPosition 0x1412E3420)
    RemotePlayer* rp = g_inRemoteContext || !(Field<uint8_t>(task, 0x15) & 3) ? nullptr : Players::Instance().FindByPed(ped);
    if (!rp || !rp->ped) return g_origUseGunPosition(task, ped);
    LocalContext saved;
    SaveLocal(saved);
    ApplyRemote(*rp);
    g_inRemoteContext = true;
    bool r = g_origUseGunPosition(task, ped);
    g_inRemoteContext = false;
    LeaveRemote(*rp, saved);
    return r;
}

// The remote ped's walking, running and shooting advance this game's stats and put up its update boxes ("Stamina +"):
// its stats are its owner's.
using IncrementStatFn = void (*)(uint16_t, float);
IncrementStatFn g_origIncrementStat = nullptr;
void HookIncrementStat(uint16_t id, float amount) {
    if (!g_inRemoteContext) g_origIncrementStat(id, amount);
}


int WeaponModel(int weaponType) {
    int model = -1;
    Cmd(0x0781).I(weaponType).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    return model;
}

uint8_t ClampByte(float v) { return (uint8_t)std::clamp(v, 0.0f, 255.0f); }

uint8_t WantedLevel(CPlayerPed* me) {
    void* wanted = me->PlayerData() ? me->Wanted() : nullptr;
    return wanted ? (uint8_t)std::clamp(Field<int32_t>(wanted, 0x2C), 0, 6) : 0;  // DE: CWanted::m_nWantedLevel, CWanted update 0x141185B70 reads a1[11]
}

// The partner's game closed at its every respawn (Wasted -> hospital) with "pure virtual function call": the respawn's
// task flush (CPedIntelligence::FlushImmediately) called GetTaskType on the IK manager in secondary slot 3 (type 305,
// which it clones to keep), and that task was destroyed already: the respawn code itself had put it back between our
// respawn hook and the flush. At the flush's entry a slot is dropped whose task is destroyed (a pure entry in its vtable:
// a concrete task has none) or is also in a primary chain or another slot (the primary pass deletes it first).
// Limitation: drops the symptom where it crashed; the log names the slot for whoever destroys it.
bool IsPurecall(const uint8_t* fn) {
#ifdef __ANDROID__
    // Android: __cxa_pure_virtual is what a pure vtable slot holds (no x64 jmp thunk); null when unresolved, so the check is off
    static const void* pure = dlsym(RTLD_DEFAULT, "__cxa_pure_virtual");
    return pure && fn == pure;
#else
    static const void* pure = (const void*)GetProcAddress(GetModuleHandleA("vcruntime140.dll"), "_purecall");
    if (!pure || fn == pure) return fn == pure;
    if (fn[0] == 0x48) ++fn;  // rex.w jmp
    return fn[0] == 0xFF && fn[1] == 0x25 && *(const void* const*)(fn + 6 + *(const int32_t*)(fn + 2)) == pure;
#endif
}
bool TaskDead(void* t) {
    const uint8_t* const* vt = *(const uint8_t* const* const*)t;
    for (int k = 1; k < 8; ++k)
        if (IsPurecall(vt[k])) return true;
    return false;
}
using FlushFn = void (*)(void*, uint8_t);
FlushFn g_origFlush = nullptr;
void HookFlush(void* intel, uint8_t keep) {
    auto slot = [&](int i) -> void*& { return Field<void*>(intel, i < 5 ? 8 + i * 8 : 0x30 + (i - 5) * 8); };  // DE CTaskManager at intel + 8: 5 primary, 6 secondary at +0x28
    std::vector<void*> primary;  // every task of the primary chains (CTask::GetSubTask, vtable +0x10)
    for (int i = 0; i < 5; ++i)
        for (void* t = slot(i); t && primary.size() < 64 && !TaskDead(t); t = (*(void* (***)(void*))t)[VSLOT(2)](t)) primary.push_back(t);
    for (int i = 0; i < 11; ++i) {
        void*& t = slot(i);
        if (!t) continue;
        bool shared = false;
        if (i >= 5) {
            shared = std::find(primary.begin(), primary.end(), t) != primary.end();
            for (int j = 5; j < i && !shared; ++j) shared = slot(j) == t;
        }
        if (TaskDead(t) || shared) {
            LOGE("Task flush: %s task slot %d held a %s task, dropped", i < 5 ? "primary" : "secondary", i < 5 ? i : i - 5,
                 shared ? "shared" : "destroyed");
            t = nullptr;
        }
    }
    g_origFlush(intel, keep);
}

// Two players dead or busted at about the same time come back at the same hospital or police station door, one inside
// the other: the one whose game was done first stood stuck in the other, still in its respawn view, until that ended.
// Ours comes back 1.5 m to the right when the other player's copy is at that door already (both at once: KeepApart).
// DE: sub_14108AD70 (CPlayerPed*, CVector* = the caller's by-value copy, float heading in xmm2)
using RestoreFn = void (*)(CPlayerPed*, CVector*, float);
#ifdef __ANDROID__  // (CPlayerPed*, CVector, float): the position by value in s0..s2, the heading in s3
using RestoreAbi = void (*)(CPlayerPed*, CVector, float);
RestoreAbi g_origRestoreAbi = nullptr;
void OrigRestore(CPlayerPed* p, CVector* at, float h) { g_origRestoreAbi(p, *at, h); }
RestoreFn g_origRestore = &OrigRestore;
#else
RestoreFn g_origRestore = nullptr;
#endif
void HookRestorePlayer(CPlayerPed* player, CVector* where, float heading) {
    CVector pos = *where;
    // Killed or busted in the host's mission (its enemies go for every PLAYER1): back by the host, not at a hospital
    // across the map while the mission goes on. Only one who died near the host: where it was is still its place now.
    if (Net().Online() && !Net().IsHost() && player == FindPlayerPed(0) && HostMissionRecent(0))
        if (const RemotePlayer* host = Players::Instance().Get(Net().HostId());
            host && host->ped && host->hasState && host->mode == RemotePlayer::Mode::OnFoot && host->state.area == 0 &&
            !(host->state.flags & OnFootState::F_DEAD) && (player->GetPosition() - host->state.pos).Length() < 300.0f) {
            float h = host->state.rotation;
            pos = host->state.pos + PartnerSide(h, Net().MyId(), 2.0f);
            heading = h * 57.29578f;
            LOGI("Respawn by the host: its mission goes on");
        }
    if (Net().Online() && player == FindPlayerPed(0))
        for (auto& [id, rp] : Players::Instance().All()) {
            if (!rp.ped) continue;
            CVector d = rp.ped->GetPosition() - pos;
            if (d.Length2D() > 1.5f || std::fabs(d.z) > 3.0f) continue;
            float h = heading * 0.0174533f;  // degrees: 0 faces north, the right is (cos, sin)
            pos = pos + CVector{std::cos(h), std::sin(h), 0.0f} * 1.5f;
            LOGI("Respawn 1.5 m aside: player %d stands at the door", id);
            break;
        }
    // Limitation: 1.0's "the head is back" (a katana's bRemoveHead / m_nBodypartToRemove cleared at a respawn) is not ported:
    // DE's CPed::RemoveBodyPart and its flag are not located (a test of bit 15 of +0x634 is in six functions, none named)
    g_origRestore(player, &pos, heading);
}

// The game's recruit at the group key (CPlayerPed::ProcessGroupBehaviour) asks only for a Grove member's ped type, and a
// copy of the other game's has it: it joined our group before its hand-over, then joined again with it, or stayed in the
// group while its owner moved it (#33). Another game's person comes with its hand-over (Peds::AskForTheirs, after the
// copy is forgotten). DE has one MakeThisPedJoinOurGroup (sub_141255D50, one caller), 1.0 had two call sites.
using JoinGroupFn = void (*)(CPlayerPed*, CPed*);
JoinGroupFn g_origJoinGroup = nullptr;
void HookJoinGroup(CPlayerPed* self, CPed* ped) {
    NetPed* np = Net().Online() ? Peds::Instance().Find(ped) : nullptr;
    if (!np || np->owner == Net().MyId()) g_origJoinGroup(self, ped);
}

// The remote player's gang work (CPlayerPed::ProcessGroupBehaviour, called from its ProcessControl): recruiting this
// game's Grove members with its buttons, and the Grove gang's hate for cops from its wanted level here, which is not
// its real one. Its own game runs its gang.
using GroupBehaviourFn = void (*)(CPlayerPed*, void*);
GroupBehaviourFn g_origGroupBehaviour = nullptr;
void HookGroupBehaviour(CPlayerPed* self, void* pad) {
    if (!g_inRemoteContext) g_origGroupBehaviour(self, pad);
}

// Its photos are its game's (a snapshot it gets there comes over as a pickup): here CWeapon::Fire's camera flashed this
// screen, saved it to this player's gallery and paid this player for a snapshot in this view. Objects hooks the same call
// (RedirectCall chains: the second takes the first's relay as its original).
using TakePhotoFn = bool (*)(void*, CEntity*, CVector*);
TakePhotoFn g_origTakePhoto = nullptr;
bool HookTakePhotograph(void* weapon, CEntity* owner, CVector* point) {
    return !g_inRemoteContext && g_origTakePhoto(weapon, owner, point);
}
}  // namespace
using RemovePedFn = void (*)(CPed*);
RemovePedFn g_origRemoveThisPed = nullptr;
void HookDeleteChar(CPed* ped) {
    if (ped && ped->IsPlayer()) {
        int seat = -1;
        if (CVehicle* v = ped->InVehicle() ? ped->Vehicle() : nullptr) {
            if (ped == FindPlayerPed(0) && v->Driver() != ped)
                for (int s = std::min<int>(v->MaxPassengers(), 8) - 1; s >= 0 && seat < 0; --s)
                    if (!v->Passengers()[s]) seat = s;
            CVector p = ped->GetPosition();
            Cmd(0x0362).I(GetPedRef(ped)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
            if (seat >= 0) Cmd(0x0430).I(GetPedRef(ped)).I(GetVehicleRef(v)).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
        }
        LOGW("A script deleted a player (%s): %s", ped == FindPlayerPed(0) ? "ours" : "a copy",
             seat >= 0 ? "moved to a seat of its car instead" : "out of its car instead");
        return;
    }
    if (g_origRemoveThisPed) g_origRemoveThisPed(ped);
}

int ActivePrimaryTaskType(CPed* ped, void** taskOut) {
    if (taskOut) *taskOut = nullptr;
    if (!ped) return -1;
    void* intel = ped->Intelligence();
    if (!intel) return -1;
    void* task = nullptr;
    for (int i = 4; i >= 0 && !task; --i)
        task = Field<void*>(intel, 0x08 + i * 8);
    if (!task) return -1;
#ifdef __ANDROID__  // Android: Itanium vtables have two dtor slots, so CTask slot n is PC n + 1 (GetSubTask 3, GetTaskType 5)
    while (void* sub = CallVirtual<void*>(task, VSLOT(2))) task = sub;
#else
    while (void* sub = CallVirtual<void*>(task, VSLOT(2))) task = sub;
#endif
    if (taskOut) *taskOut = task;
#ifdef __ANDROID__
    return CallVirtual<int>(task, VSLOT(4));
#else
    return CallVirtual<int>(task, VSLOT(4));
#endif
}

int PassengerSeatOf(CVehicle* v, CPed* ped) {
    if (!v || !ped) return -2;
    if (v->Driver() == ped) return -1;
    for (int i = 0; i < 8; ++i)
        if (v->Passengers()[i] == ped) return i;
    return -2;
}

int SeatOfTargetDoor(int door) {
    switch (door) {
        case 11: return 1;  // rear left
        case 9: return 2;   // rear right
        default: return 0;  // front right (8) and anything else
    }
}

int SeatOrAny(CVehicle* v, int seat) { return v && seat >= 0 && seat < v->MaxPassengers() ? seat : -1; }

float RemoteDistance(const CVector& p, int8_t area, uint8_t* who) {
    float best = 1e9f;
    for (auto& [id, rp] : Players::Instance().All())
        if (float d = (rp.state.pos - p).Length(); rp.hasState && rp.state.area == area && d < best) {
            best = d;
            if (who) *who = id;
        }
    return best;
}

bool WeInherit(uint8_t leaving) {
    if (Net().HostId() != leaving) return Net().IsHost();
    for (auto& [id, peer] : Net().Peers())
        if (id != leaving && id < Net().MyId()) return false;
    return true;
}

int PartnerRank(uint8_t id) {
    if (id == Net().HostId()) return -1;
    int rank = Net().MyId() != Net().HostId() && Net().MyId() < id;
    for (auto& [other, peer] : Net().Peers()) rank += other != Net().HostId() && other < id;
    return rank;
}

CVector PartnerSide(float heading, uint8_t id, float apart) {
    static constexpr float kAngles[4] = {0.0f, 3.14159265f, -1.5707963f, 1.5707963f};
    int rank = std::max(PartnerRank(id), 0);
    float a = heading + kAngles[rank % 4];
    return CVector{std::cos(a), std::sin(a), 0.0f} * apart;
}

bool FarFromUs(const CVector& at, int8_t area, float within) {
    CPlayerPed* me = FindPlayerPed(0);
    // (a cutscene takes our player away for its length: the street stays as it is)
    if (Net().Peers().size() < 2 || !me || Ref<uint8_t>(DE(CCutsceneMgr_ms_running))) return false;
    CVehicle* toy = PlayerInfos()[0].remoteVehicle;
    return area != me->AreaCode() || ((at - me->GetPosition()).Length() > within && (!toy || (at - toy->GetPosition()).Length() > within));
}

float RemoteViewDistance(const CVector& p, int8_t area) {
    float best = RemoteDistance(p, area);
    for (auto& [id, rp] : Players::Instance().All())
        if (CVehicle* toy = rp.hasState && rp.state.area == area ? RemoteToy(rp) : nullptr)
            best = std::min(best, (toy->GetPosition() - p).Length());
    return best;
}

CVehicle* RemoteToy(const RemotePlayer& rp) {
    NetVehicle* nv = rp.toyNetId ? Vehicles::Instance().Find(rp.toyNetId) : nullptr;
    return nv && IsVehicleValid(nv->veh) ? nv->veh : nullptr;
}

bool OwnCarFrozen() {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = me && me->InVehicle() ? me->Vehicle() : nullptr;
    return v && (v->PhysicalFlags() & 0x2000);  // DE: CPhysical::PhysicalFlags() bit 0x2000 (FREEZE_CAR_POSITION)
}

// ------------------------------------------------------------------ module
void Players::OnInstallHooks() {
    const Id need[] = {Id::CPlayerPed_ProcessControl, Id::CStats_IncrementStat, Id::CStats_StatTypesInt, Id::CStats_StatTypesFloat,
                       Id::CPedGroups_ms_groups, Id::CPedGroups_ms_activeGroups,
#ifndef __ANDROID__
                       Id::Gameface_Singleton,
#endif
                       Id::CClothes_RebuildPlayer,
                       Id::CWorld_FindGroundZFor3DCoord, Id::TheCamera, Id::TheCamera_m_nActiveCam, Id::TheCamera_m_PlayerWeaponMode,
                       Id::TheCamera_m_vecAimingTargetCoors, Id::TheCamera_m_fOrientation, Id::TheCamera_m_bUseMouse3rdPerson,
                       Id::TheCamera_m_fCamShakeForce, Id::TheCamera_m_uiCamShakeStart, Id::CDraw_ms_fFOV,
                       Id::CPedIntelligence_SetTaskDuckSecondary, Id::CPedIntelligence_ClearTaskDuckSecondary, Id::CPedIntelligence_GetTaskJetPack,
                       Id::CVehicle_DoDriveByShootings, Id::CTaskManager_FindActiveTaskByType, Id::CTimer_ms_fTimeScale,
                       Id::CEntryExitManager_ms_exitEnterState, Id::CCutsceneMgr_ms_running, Id::CStreaming_RequestModel,
                       Id::CPedIntelligence_GetTaskUseGun, Id::CTaskSimpleUseGun_ControlGun};
    for (Id id : need)
        if (!game::de::Has(id)) {
            LOGE("Players: address row #%d unresolved: remote players are off", (int)id);
            return;
        }
    if (!input::Install()) return;
    m_hooked = mem::HookFn(DE(CPlayerPed_ProcessControl), &HookPlayerProcessControl, &g_origProcessControl, "CPlayerPed::ProcessControl") &&
               mem::HookFn(DE(CStats_IncrementStat), &HookIncrementStat, &g_origIncrementStat, "CStats::IncrementStat") &&
               mem::HookFn(DE(CVehicle_DoDriveByShootings), &HookDriveBy, &g_origDriveBy, "CVehicle::DoDriveByShootings");
    if (!m_hooked) return;
    if (game::de::Has(Id::CTaskSimpleUseGun_SetPedPosition))
        mem::HookFn(DE(CTaskSimpleUseGun_SetPedPosition), &HookUseGunPosition, &g_origUseGunPosition, "CTaskSimpleUseGun::SetPedPosition");
    if (game::de::Has(Id::CTheScripts_RemoveThisPed_call))
        mem::RedirectCallFn(DE(CTheScripts_RemoveThisPed_call), &HookDeleteChar, &g_origRemoveThisPed);
    if (game::de::Has(Id::CGameLogic_RestorePlayerStuffDuringResurrection))
#ifdef __ANDROID__
        mem::HookFn(DE(CGameLogic_RestorePlayerStuffDuringResurrection),
                    +[](CPlayerPed* p, CVector at, float h) { HookRestorePlayer(p, &at, h); }, &g_origRestoreAbi,
                    "CGameLogic::RestorePlayerStuffDuringResurrection");
#else
        mem::HookFn(DE(CGameLogic_RestorePlayerStuffDuringResurrection), &HookRestorePlayer, &g_origRestore,
                    "CGameLogic::RestorePlayerStuffDuringResurrection");
#endif
    if (game::de::Has(Id::CPedIntelligence_FlushImmediately))
        mem::HookFn(DE(CPedIntelligence_FlushImmediately), &HookFlush, &g_origFlush, "CPedIntelligence::FlushImmediately");
    if (game::de::Has(Id::CPlayerPed_ProcessGroupBehaviour))
        mem::HookFn(DE(CPlayerPed_ProcessGroupBehaviour), &HookGroupBehaviour, &g_origGroupBehaviour, "CPlayerPed::ProcessGroupBehaviour");
    if (game::de::Has(Id::CPlayerPed_MakeThisPedJoinOurGroup))
        mem::HookFn(DE(CPlayerPed_MakeThisPedJoinOurGroup), &HookJoinGroup, &g_origJoinGroup, "CPlayerPed::MakeThisPedJoinOurGroup");
    if (game::de::Has(Id::CWeapon_TakePhotograph_call))
        mem::RedirectCallFn(DE(CWeapon_TakePhotograph_call), &HookTakePhotograph, &g_origTakePhoto);  // CWeapon::Fire, the camera
    Net().SetHandler(proto::G_PLAYER_DEATH, [](uint8_t from, Reader& r) {
        int16_t anim = r.I16();
        if (!r.Ok()) return;
        RemotePlayer& rp = Instance().Touch(from);
        rp.dieAnim = anim;
        rp.dieMs = NowMs();
    });
    Net().SetHandler(proto::G_PLAYER_ONFOOT, [](uint8_t from, Reader& r) { Instance().HandleOnFoot(from, r); });
    Net().SetHandler(proto::G_TELEPORT, [](uint8_t from, Reader& r) { Instance().HandleTeleport(from, r); });
    // its owner is getting into a vehicle (id 0: gave up): StartEnter gives the copy its own enter task
    Net().SetHandler(proto::G_PLAYER_ENTER_CAR, [](uint8_t from, Reader& r) {
        uint16_t id = r.U16();
        int8_t seat = r.I8();
        if (!r.Ok() || from == Net().MyId()) return;
        RemotePlayer& rp = Instance().Touch(from);
        if (!id && rp.ped && IsPedValid(rp.ped) && !rp.ped->InVehicle() && EnteringCar(rp.ped)) {
            SlotScope slot(rp.ped);
            Cmd(0x0792).I(rp.pedHandle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: no more walk to a car its owner left
        }
        rp.enterNetId = id, rp.enterSeat = seat, rp.enterAskedMs = NowMs(), rp.enterTaskMs = 0;
    });
    // the colour a player chose for its own mark: its blip here (the host picked the partner's before)
    Net().SetHandler(proto::G_MARK_COLOUR, [](uint8_t from, Reader& r) {
        std::string colour = ToLower(r.Str(8));
        if (!r.Ok() || from == Net().MyId() || (!colour.empty() && BlipColour(colour) < 0)) return;
        RemotePlayer& rp = Instance().Touch(from);
        if (rp.markColour == colour) return;
        rp.markColour = colour;
        if (rp.blip) Cmd(0x0165).I(rp.blip).I(colour.empty() ? 2 : (int)BlipColour(colour)).Run();  // CHANGE_BLIP_COLOUR
        LOGI("Player %d's mark: %s", from, colour.empty() ? "default" : colour.c_str());
    });
}

RemotePlayer* Players::FindByPed(CPed* ped) {
    if (!ped) return nullptr;
    for (auto& [id, rp] : m_remote)
        if (rp.ped == ped) return &rp;
    return nullptr;
}

RemotePlayer* Players::Get(uint8_t id) {
    auto it = m_remote.find(id);
    return it == m_remote.end() ? nullptr : &it->second;
}

void Players::OnSessionEnd() {
    for (auto& [id, rp] : m_remote) DestroyRemote(rp);
    m_remote.clear();
    if (g_shopCamera && core::IsPlayerReady()) Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT: the shop's driver is gone
    g_shopCamera = false;
}

void Players::OnPeerLeave(uint8_t id) {
    auto it = m_remote.find(id);
    if (it == m_remote.end()) return;
    DestroyRemote(it->second);
    m_remote.erase(it);
    g_copyGroup = -1;
}

void Players::OnGameStarted() {
    if (!m_hooked) return;
    Cmd(0x0501).I(0).I(1).Run();  // SET_PLAYER_CAN_DO_DRIVE_BY: passengers may shoot from the window
    // world was (re)created: our peds are gone, they will be respawned from the next states
    for (auto& [id, rp] : m_remote) {
        rp.ped = nullptr;
        rp.pedHandle = -1;
        rp.blip = 0;
    }
    if (Net().Online() && !Net().IsHost()) m_outsideAt = NowMs() + 2000;  // StartOutside, once the load has settled
}

// A partner given the host's world saved indoors (the host in CJ's house) stood in the house and its door did nothing,
// even with the street door set on it as our teleports do; its game took it for the street (the car generators outside
// made the Infernus there, which fell through the street not loaded). A partner does not start indoors: it comes out
// of the building's street door, at the spot the game puts a player walking out (DE CEntryExit as 1.0: rect +8, exit
// position +0x20, exit heading +0x2C, area +0x32; AddOne 0x141085490 writes those floats), 1.5 m on, and walks in
// itself. Moved at the load's end it stood in the house's wall: 2 s later.
void Players::StartOutside() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    CVector p = me->GetPosition();
    int area = me->AreaCode();
    auto* pool = Ref<CPoolHeader*>(DE(CEntryExitManager_mp_poolEntryExits));
    for (int i = 0; area == 0 && p.z > 500.0f && pool && i < pool->size; ++i) {  // an area left 0 up there: the nearest inside door's
        uintptr_t e = (uintptr_t)pool->objects + (uintptr_t)i * 0x40;
        const float* r = &Ref<float>(e + 0x08);
        if (pool->byteMap[i] >= 0 && Ref<int8_t>(e + 0x32) != 0 &&
            (CVector{(r[0] + r[2]) * 0.5f, (r[1] + r[3]) * 0.5f, p.z} - p).Length() < 40.0f)
            area = Ref<int8_t>(e + 0x32);
    }
    void* door = area ? StreetDoorOf(area, p, p) : nullptr;
    if (!door) return;
    float heading = Ref<float>((uintptr_t)door + 0x2C), rad = heading * 0.0174533f;
    CVector out = Ref<CVector>((uintptr_t)door + 0x20) + CVector{-std::sin(rad), std::cos(rad), 0.0f} * 1.5f;  // off the door's trigger
    int h = GetPedRef(me);
    Cmd(0x04BB).I(0).Run();                                           // SET_AREA_VISIBLE
    Cmd(0x0860).I(h).I(0).Run();                                      // SET_CHAR_AREA_VISIBLE
    Cmd(0x03CB).F(out.x).F(out.y).F(out.z).Run();                     // LOAD_SCENE: the street's collision under it
    Cmd(0x00A1).I(h).F(out.x).F(out.y).F(out.z).Run();                // SET_CHAR_COORDINATES
    Cmd(0x0173).I(h).F(heading).Run();                                // SET_CHAR_HEADING
    me->AreaCode() = 0;
    LightArea(0, out);
    LOGI("Started outside area %d's street door (%.8s) at %.1f,%.1f,%.1f instead of indoors", area, (const char*)door, out.x, out.y, out.z);
}

void Players::OnGameShutdown() {
    if (!m_hooked) return;
    // the remote players go before the world is torn down (a world loaded in the game: the prologue's end)
    for (auto& [id, rp] : m_remote) {
        DestroyRemote(rp);
        rp.blip = 0;
    }
    PlayerInfo(kRemoteSlot)->ped = nullptr;
    g_copyGroup = -1;
}

void Players::SpawnRemote(RemotePlayer& rp) {
    if (rp.ped || !rp.hasState || !core::IsPlayerReady()) return;
    CPlayerInfo* slot = PlayerInfo(kRemoteSlot);
    if (slot->ped || rp.id >= proto::kMaxPlayers) return;  // slot busy (should not happen)
    if (!HasRoom(PedPool(), 2, "ped")) return;  // the other player above everything else, still not into the last slots
    const CVector p = rp.state.pos;
    // a CPlayerPed takes a ped group (its constructor) and does not check for none: with all 8 taken (gangs at their
    // hangouts, the scripts' groups) it wrote before the groups' array
    bool groupFree = false;
    for (int i = 0; i < 8; ++i) groupFree |= !Ref<uint8_t>(DE(CPedGroups_ms_activeGroups) + (uintptr_t)i);
    if (!groupFree) {
        static uint64_t warnedMs = 0;
        if (NowMs() - warnedMs > 10000) warnedMs = NowMs(), LOGW("No free ped group for the other player's copy: waiting");
        return;
    }
    // CREATE_PLAYER with id 1 overwrites the members of player group 0 (CJ's): restored from a snapshot (B1, G2). Only the
    // membership (DE: leader/flags +0x00, 7 followers +0x08, leader +0x40, separation +0x48): the group's intelligence after
    // it holds the tasks it gave the members, which the constructor deleted. Its whole 1184 bytes put those back: a
    // follower's group task took a destroyed one from it seconds later (host crash, pure call in 0x1412FFEFA).
    constexpr size_t kMembership = 0x50;
    uint8_t group[kMembership];
    memcpy(group, (void*)DE(CPedGroups_ms_groups), kMembership);
    uint8_t groupActive = Ref<uint8_t>(DE(CPedGroups_ms_activeGroups));
    int playerIndex = -1, handle = -1;
    // made high above its place: CREATE_PLAYER clears the space around itself of this game's random peds and cars
    // (the taxi the other player sits in), and it goes where it is right after
    // a CPlayerPed's constructor sets the game's speed back to normal (SetInitialState): a stunt jump's slow motion here
    // ended in mid-air whenever the copy was made again
    float timeScale = Ref<float>(DE(CTimer_ms_fTimeScale));
    memcpy(SlotData(), g_copyData[rp.id], kPlayerDataSize);
    Cmd(0x0053).I(kRemoteSlot).F(p.x).F(p.y).F(p.z + 300.0f).Out(&playerIndex).Run();  // CREATE_PLAYER
    Ref<float>(DE(CTimer_ms_fTimeScale)) = timeScale;
    Cmd(0x01F5).I(kRemoteSlot).Out(&handle).Run();                                   // GET_PLAYER_CHAR
    memcpy((void*)DE(CPedGroups_ms_groups), group, kMembership);
    Ref<uint8_t>(DE(CPedGroups_ms_activeGroups)) = groupActive;
    Cmd(0x0501).I(kRemoteSlot).I(1).Run();  // SET_PLAYER_CAN_DO_DRIVE_BY: its drive-bys show here
    auto* ped = (CPlayerPed*)GetPed(handle);
    if (!ped) {
        LOGE("Failed to create the remote player ped");
        slot->ped = nullptr;
        return;
    }
    // registered in CWorld::Players[1] only while processed (see HookPlayerProcessControl): two players there make
    // IsCoopGameGoingOn true
    Call<void>(DE(CClothes_RebuildPlayer), ped, 0);  // CJ's default clothes (G1: with the slot still set; a rebuild with it null crashed the world list walk, 0x14118DBC7)
    slot->ped = nullptr;
    memcpy(g_copyData[rp.id], SlotData(), kPlayerDataSize);
    ped->PlayerData() = g_copyData[rp.id];
    rp.canDriveBy = 1;
    uint32_t& grp = Field<uint32_t>(ped->PlayerData(), 0x4C);  // DE: CPlayerPedData::m_nPlayerGroup
    if (g_copyGroup < 0) g_copyGroup = (int)grp;
    else if ((int)grp != g_copyGroup && game::de::Has(Id::CPedGroups_RemoveGroup)) {
        Call<void>(DE(CPedGroups_RemoveGroup), (int)grp);
        grp = (uint32_t)g_copyGroup;
    }
    Cmd(0x00A1).I(handle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES (feet)
    Cmd(0x02AB).I(handle).I(1).I(1).I(1).I(1).I(1).Run();    // SET_CHAR_PROOFS: damage is decided by its owner
    ped->AreaCode() = rp.state.area;
    rp.ped = ped;
    rp.pedHandle = handle;
    rp.inputFresh = false;
    rp.lastClip = -1;
    // radar blip, unless the player hid them (partner_blip = 0: a shoot-out not knowing where the other is)
    int blip = 0;
    if (Cfg().partnerBlip) Cmd(0x0187).I(handle).Out(&blip).Run();  // ADD_BLIP_FOR_CHAR
    if (blip) {
        Cmd(0x07E0).I(blip).I(1).Run();       // SET_BLIP_AS_FRIENDLY
        Cmd(0x0168).I(blip).I(2).Run();       // CHANGE_BLIP_SCALE
        Cmd(0x018B).I(blip).I(2).Run();       // CHANGE_BLIP_DISPLAY: radar only, no 3D arrow
        if (int64_t colour = BlipColour(rp.markColour); colour >= 0) Cmd(0x0165).I(blip).I((int)colour).Run();  // CHANGE_BLIP_COLOUR
        rp.blip = blip;
    }
    LOGI("Remote player %d spawned (ped %p, handle %d, type %d, created by %d, actor %d, visible %d, in pool %d)", rp.id, (void*)ped, handle,
         ped->PedType(), ped->CreatedBy(), ped->RwObject() != nullptr, ped->IsVisible(), IsPedValid(ped));
}

void Players::DestroyRemote(RemotePlayer& rp) {
    if (rp.blip) {
        Cmd(0x0164).I(rp.blip).Run();  // REMOVE_BLIP
        rp.blip = 0;
    }
    if (rp.ped && IsPedValid(rp.ped)) {
        if (PlayerInfo(kRemoteSlot)->ped == rp.ped) PlayerInfo(kRemoteSlot)->ped = nullptr;
        // CTheScripts::RemoveThisPed (what DELETE_CHAR calls: out of its car, world, pool) past HookDeleteChar, which keeps
        // players from scripts: through the opcode the copy was never deleted, and an orphaned CPlayerPed took our pad (a
        // second CJ we controlled, after every respawn of the copy and every leave)
        int handle = GetPedRef(rp.ped);
        if (g_origRemoveThisPed) g_origRemoveThisPed(rp.ped);
        if (GetPed(handle) == rp.ped) LOGW("Remote player %d: still in the pool after RemoveThisPed (handle %d)", rp.id, handle);
        else LOGI("Remote player %d removed", rp.id);
    }
    rp.ped = nullptr;
    rp.pedHandle = -1;
}

void Players::HandleOnFoot(uint8_t from, Reader& r) {
    if (from == Net().MyId()) return;
    OnFootState st;
    if (!st.Read(r)) return;
    RemotePlayer& rp = Touch(from);
    // unreliable channel: ignore states older than the newest applied one
    if (rp.hasState && (int32_t)(st.time - rp.lastStateTime) < 0) return;
    rp.lastStateTime = st.time;
    if (rp.inputFresh) st.input.MergeEdgesFrom(rp.state.input);  // the last packet was not replayed yet: keep its presses
    rp.state = std::move(st);
    rp.hasState = true;
    rp.stateRecvMs = NowMs();
    rp.inputFresh = true;
    rp.mode = (rp.state.flags & OnFootState::F_IN_TRAIN) ? RemotePlayer::Mode::Passenger : RemotePlayer::Mode::OnFoot;  // a train rider: not on foot, but no networked vehicle (vehNetId 0), so the vehicles slice leaves it be
    rp.vehNetId = 0;
}

RemotePlayer& Players::Touch(uint8_t from) {
    RemotePlayer& rp = m_remote[from];
    rp.id = from;
    return rp;
}

void Players::HandleTeleport(uint8_t from, Reader& r) {
    uint8_t target = r.U8();
    CVector pos{r.F32(), r.F32(), r.F32()};
    int8_t area = r.I8();
    if (!r.Ok() || target != Net().MyId() || !core::IsPlayerReady()) return;
    CPlayerPed* me = FindPlayerPed(0);
    int handle = GetPedRef(me);
    CVector was = me->GetPosition();
    Cmd(0x04BB).I(area).Run();                               // SET_AREA_VISIBLE
    Cmd(0x0860).I(handle).I(area).Run();                     // SET_CHAR_AREA_VISIBLE
    Cmd(0x00A1).I(handle).F(pos.x).F(pos.y).F(pos.z).Run();  // SET_CHAR_COORDINATES
    LightArea(area, pos);
    if (const RemotePlayer* rp = Get(from)) UseStreetDoor(area, pos, rp->streetPos.x != 0.0f ? rp->streetPos : was);
    core::Notify(Format(TR("Игрок %s переместил вас к себе.", "%s brought you over."), Net().PeerName(from).c_str()));
}

// The copy in a script person's place (RemotePlayer::avatar): where that one stands and faces, and the animation it
// plays (anim::Main) at its time. False: no such person now, or the copy sits in a vehicle (its own sync goes on).
static bool FollowAvatar(RemotePlayer& rp) {
    CPed* av = GetPed(rp.avatar);
    CPlayerPed* ped = rp.ped;
    if (!av || !IsPedValid(av) || ped->InVehicle()) return false;
    ped->CurrentRotation() = ped->AimingRotation() = av->CurrentRotation();
    // frozen (SetAvatar), its matrix kept its old way while the angle turned: set through SET_CHAR_HEADING (degrees)
    Cmd(0x0173).I(rp.pedHandle).F(av->CurrentRotation() * 57.29578f).Run();
    SetEntityPosition(ped, av->GetPosition());
    ped->MoveSpeed() = CVector{};
    void* best = anim::Main(av->RwObject());
    void* clump = ped->RwObject();
    if (!best || !clump) return true;
    void* h = anim::Hierarchy(best);
    void* mine = nullptr;
    for (void* a = anim::First(clump); a; a = anim::Next(a))
        if (anim::Hierarchy(a) == h && anim::BlendDelta(a) >= 0.0f) mine = a;
    if (!mine) mine = anim::Blend(clump, h, anim::Flags(best), 8.0f);
    if (mine) {
        Field<float>(mine, 0x3C) = Field<float>(best, 0x3C);  // CAnimBlendAssociation::m_fSpeed [INFERENCE: after CurrentTime +0x38, as 1.0 +0x24 after +0x20]
        if (std::fabs(anim::CurrentTime(mine) - anim::CurrentTime(best)) > 0.1f) anim::SetCurrentTime(mine, anim::CurrentTime(best));
    }
    rp.avatarAnim = h;
    return true;
}

// Both dancing on one club spot (BAR_AMBIENCE starts DANCE at its marker, each game at the same place: a contest brings
// the second player there): the other one dances a step to our right instead of inside us, where it was hidden (27.10).
// Each game sees the other at its right hand.
static bool WeDance() {
    static uint64_t checkedMs = 0;
    static bool dancing = false;
    if (NowMs() - checkedMs < 250) return dancing;
    checkedMs = NowMs();
    dancing = false;
    for (void* s = Ref<void*>(DE(CTheScripts_pActiveScripts)); s && !dancing; s = Field<void*>(s, 0x00))  // next +0, name +0x10
        dancing = !_strnicmp((const char*)s + 0x10, "dance", 8);
    return dancing;
}
static CVector DanceSide(const OnFootState& st) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || me->InVehicle() || st.area != me->AreaCode() || !WeDance()) return {};
    CVector d = st.pos - me->GetPosition();
    if (d.x * d.x + d.y * d.y > 1.0f || std::fabs(d.z) > 1.5f) return {};
    float h = me->CurrentRotation();
    return CVector{std::cos(h) * 1.2f, std::sin(h) * 1.2f, 0.0f};
}

std::map<uint8_t, uint64_t> g_rideSince;
int g_rideAnimsTold = 0;
void NoteRideAnims(RemotePlayer& rp) {
    CVehicle* v = rp.ped->InVehicle() ? rp.ped->Vehicle() : nullptr;
    bool bike = v && (v->VehicleSubClass() == VEHICLE_TYPE_BIKE || v->VehicleSubClass() == VEHICLE_TYPE_QUAD);
    auto it = g_rideSince.find(rp.id);
    if (!bike) {
        if (it != g_rideSince.end()) g_rideSince.erase(it);
        return;
    }
    if (it == g_rideSince.end()) it = g_rideSince.emplace(rp.id, NowMs()).first;
    if (!it->second || NowMs() - it->second < 4000 || g_rideAnimsTold >= 20) return;
    it->second = 0;
    ++g_rideAnimsTold;
    std::string list;
    for (void* a = anim::First(rp.ped->RwObject()); a; a = anim::Next(a)) {
        int block = -1, idx = -1;
        anim::Locate(anim::Hierarchy(a), block, idx);
        list += Format(" %s/%d(group %d id %d, blend %.2f, flags %04X)", block >= 0 ? (const char*)anim::Block(block) : "?", idx,
                       (int)anim::Group(a), (int)anim::Id(a), anim::BlendAmount(a), (unsigned)anim::Flags(a));
    }
    LOGI("Player %d's copy on a bike (model %d, %s): animations%s", rp.id, (int)v->ModelIndex(),
         v->Driver() == rp.ped ? "driver" : "passenger", list.c_str());
}

void HoldWayfarerFace(CPed* ped, bool& held) {
    CVehicle* v = ped->InVehicle() ? ped->Vehicle() : nullptr;
    bool rides = v && v->ModelIndex() == 586 && v->Driver() != ped;
    if (!rides && !held) return;
    held = rides;
    void* clump = ped->RwObject();
    static uint32_t sitKey = 0;
    if (!sitKey && game::de::Has(Id::CKeyGen_GetUppercaseKey))
        sitKey = Call<uint32_t>(DE(CKeyGen_GetUppercaseKey), "CAR_sitp");
    void* sit = clump && sitKey ? anim::Find(0, sitKey) : nullptr;
    if (!sit) return;
    void* a = nullptr;
    for (void* i = anim::First(clump); i; i = anim::Next(i))
        if (anim::Hierarchy(i) == sit && (anim::Flags(i) & anim::F_SECONDARY)) a = i;
    if (!rides) {
        if (a) anim::FadeOut(a);
        return;
    }
    if (!a) a = anim::Blend(clump, sit, anim::F_LOOPED | anim::F_PARTIAL | anim::F_SECONDARY, 1000.0f);
    if (a) anim::BlendAmount(a) = 0.01f, anim::BlendDelta(a) = 0.0f;
}

void Players::ApplyState(RemotePlayer& rp) {
    CPlayerPed* ped = rp.ped;
    const OnFootState& st = rp.state;
    NoteRideAnims(rp);
    HoldWayfarerFace(ped, rp.faceHeld);

    // death is decided by the owner's game (the local ped has all proofs): play it once; after the
    // respawn a fresh ped replaces the dead one, which cannot be revived
    if (st.flags & OnFootState::F_DEAD) {
        if (!rp.deadShown) {
            rp.deadShown = true;
            LOGI("Remote player %d died", rp.id);
            Cmd(0x05BE).I(rp.pedHandle).Run();  // TASK_DIE
            if (rp.dieAnim >= 0) {
                void* task = nullptr;
                if (ActivePrimaryTaskType(ped, &task) == 217 && task) {
                    Field<int32_t>(task, kDieGroup) = 0;          // animGroup = 0 (ANIM_GROUP_DEFAULT)
                    Field<int32_t>(task, kDieAnim) = rp.dieAnim;  // animId
                }
            }
        }
        return;
    }
    if (rp.deadShown) {
        rp.deadShown = false;
        DestroyRemote(rp);  // SpawnRemote runs next frame
        return;
    }
    if (rp.avatar >= 0 && FollowAvatar(rp)) return;
    StartEnter(rp);

    ped->Health() = (float)st.health;
    ped->Armour() = (float)st.armour;
    if (st.area == 0) rp.streetPos = st.pos;
    // Through a shop's door the game's walk-in (CTaskComplexGotoDoorAndOpen) turns its player round after the push on the
    // door and walks it back to the street spot while its screen is dark: the other player saw it come back out. The copy
    // goes out of sight once it turns from the door, until its owner is inside (KeepApart hides it).
    if ((st.flags2 & OnFootState::F2_DOOR) && rp.mode == RemotePlayer::Mode::OnFoot) {
        // out on the other side (on its way out it comes out facing the street): the turn counts from there
        if (!rp.doorMs || st.area != rp.doorFromArea)
            rp.doorMs = NowMs(), rp.doorHeading = st.rotation, rp.doorFromArea = st.area, rp.goneInDoor = false;
        else if (std::fabs(WrapAngle(st.rotation - rp.doorHeading)) > 2.0f) rp.goneInDoor = true;
    } else {
        rp.doorMs = 0, rp.goneInDoor = false;
    }
    if (!Ref<uint8_t>(DE(CCutsceneMgr_ms_running))) ped->AreaCode() = st.area;  // the scene sets it (Missions)

    // weapon in hand
    CWeapon& active = ped->ActiveWeapon();
    int weapon = st.weapon <= kLastWeapon ? st.weapon : 0;  // from the network
    int model = weapon != 0 ? WeaponModel(weapon) : 0;
    if (active.type != weapon && NowMs() - rp.lastWeaponTry > 500 && (model <= 0 || ModelReady(model))) {
        rp.lastWeaponTry = NowMs();
        if (weapon != 0) Cmd(0x01B2).I(rp.pedHandle).I(weapon).I(std::max<int>(st.ammo, 1)).Run();  // GIVE_WEAPON_TO_CHAR
        Cmd(0x01B9).I(rp.pedHandle).I(weapon).Run();  // SET_CURRENT_CHAR_WEAPON
    } else if (weapon != 0 && active.type == weapon) {
        active.ammoTotal = std::max<int>(st.ammo, 1);  // never run dry locally: the owner decides
        if (active.ammoInClip <= 0) active.ammoInClip = 1;
    }

    // the copy on a bike that is not ours (it is the other game's) falls only when its game says so: knocked off here
    // by this game's impacts it ran riderless until the next warp. On our bike it stays knockable, else our own
    // driver never fell (CBike::DamageKnockOffRider returns when either rider can never be knocked off).
    // DE: PedFlags3 (+0x63C) bits 27-28 are SET_CHAR_CAN_BE_KNOCKED_OFF_BIKE's [INFERENCE: the mask 0xE7FFFFFF clears them in sub_14108AC20]
    CVehicle* rv = ped->InVehicle() ? ped->Vehicle() : nullptr;
    uint32_t never = rv && rv->IsBike() && rv->Driver() != FindPlayerPed(0) ? 1u << 27 : 0;
    ped->PedFlags3() = (ped->PedFlags3() & ~(3u << 27)) | never;

    // 1.0 corrections the owner's pad cannot carry: a train rider is seated in the train here, a passenger's drive-by task runs
    // by its flag, and crouch, phone and jetpack follow the owner's state when the replayed buttons missed them
    if (st.flags & OnFootState::F_IN_TRAIN) RideTrain(rp);
    else if (rp.mode == RemotePlayer::Mode::Passenger) ApplyOccupant(rp);
    if (rp.mode == RemotePlayer::Mode::OnFoot && !ped->InVehicle()) {
        void* intel = Intel(ped);
        bool duck = (st.flags & OnFootState::F_DUCKING) != 0;
        if (duck == ped->IsDucking()) {
            rp.duckOffMs = 0;
        } else if (!rp.duckOffMs) {
            rp.duckOffMs = NowMs();
        } else if (NowMs() - rp.duckOffMs > 400 && intel) {  // a press lost on the way: the owner's state put right
            if (duck) Call<void>(DE(CPedIntelligence_SetTaskDuckSecondary), intel, (uint16_t)0);
            else Call<void>(DE(CPedIntelligence_ClearTaskDuckSecondary), intel);
            rp.duckOffMs = 0;
            LOGD("Remote player %d: crouch %s to match its owner", rp.id, duck ? "on" : "off");
        }
        bool phone = (st.flags & OnFootState::F_PHONE) != 0;
        if (phone != HasPhone(ped) && NowMs() - rp.phoneMs > 1500 && (!phone || ModelReady(kCellphone))) {
            rp.phoneMs = NowMs();
            Cmd(0x0729).I(rp.pedHandle).I(phone ? 1 : 0).Run();  // TASK_USE_MOBILE_PHONE
            LOGI("Remote player %d: phone %s", rp.id, phone ? "out" : "away");
        }
        bool jetpack = (st.flags & OnFootState::F_JETPACK) != 0;
        if (jetpack != HasJetpack(ped) && NowMs() - rp.jetpackMs > 1000 && (!jetpack || ModelReady(370))) {  // 370: the jetpack
            rp.jetpackMs = NowMs();
            if (jetpack) {
                Cmd(0x07A7).I(rp.pedHandle).Run();  // TASK_JETPACK
            } else {
                Cmd(0x0792).I(rp.pedHandle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY
            }
            LOGI("Remote player %d: jetpack %s", rp.id, jetpack ? "on" : "off");
        }
    }

    // in a vehicle (or on its way): the vehicles slice seats it and moves it
    if (rp.mode != RemotePlayer::Mode::OnFoot || ped->InVehicle()) return;
    // its own enter task (StartEnter) walks it to the door and in: its owner's spot would hold it at the door
    if (rp.enterTaskMs && NowMs() - rp.enterTaskMs < kEnterGraceMs && EnteringCar(ped) && (st.pos - ped->GetPosition()).Length() < 12.0f) return;

    // position: predict, then correct smoothly (teleport on large errors)
    float age = std::min(0.25f, (float)(NowMs() - rp.stateRecvMs) / 1000.0f);
    CVector side = DanceSide(st);
    CVector target = st.pos + st.vel * age + side;
    CVector cur = ped->GetPosition();
    CVector err = target - cur;
    float dist2d = err.Length2D();
    // Where this game has no ground under it (one of you indoors: the other's map is unloaded; or far away), its
    // physics would drop it through the map, and the pull would hold it there, under the teleport distance.
    CPlayerPed* me = FindPlayerPed(0);
    bool found = false;
    float ground = Call<float>(DE(CWorld_FindGroundZFor3DCoord), target.x, target.y, target.z + 1.0f, &found, (CEntity**)nullptr, (void*)nullptr);  // 6 args: the last, a hit record, is written through when found (garbage there overwrote CJ's vtable)
    bool groundless = st.area != me->AreaCode() || !found || (target - me->GetPosition()).Length2D() > 150.0f;
    bool sunk = found && cur.z < ground + 0.3f && target.z > ground + 0.5f;  // a standing ped is ~1 m above its ground
    // A climb puts the copy on its wall's handholds by itself, a moment before or after its owner: pulled to its owner's
    // last spot meanwhile, it was dragged back over the edge it had just climbed and fell onto the top
    if (FindTask(ped, 254)) rp.climbMs = NowMs();  // TASK_SIMPLE_CLIMB
    bool climbing = NowMs() - rp.climbMs < 500 && dist2d < 2.0f && std::fabs(err.z) < 2.5f;
    if (climbing) {
        // left to its own climb and the half second after it
    } else if (dist2d > kTeleportDist || std::fabs(err.z) > kTeleportDist || sunk) {
        CVector p = st.pos + side;
        Cmd(0x00A1).I(rp.pedHandle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        ped->MoveSpeed() = st.vel * (1.0f / 50.0f);
    } else if (groundless) {
        SetEntityPosition(ped, target);
        ped->MoveSpeed() = CVector{};
    } else if (dist2d > 0.05f || std::fabs(err.z) > 1.0f) {
        float k = std::min(1.0f, TimeStep() * 0.25f);  // ~ 12 per second at 50 steps
        CVector corr{err.x * k, err.y * k, std::fabs(err.z) > 1.0f ? err.z * k : 0.0f};
        SetEntityPosition(ped, cur + corr);
        if (err.z > 1.0f && ped->MoveSpeed().z < 0.0f) ped->MoveSpeed().z = 0.0f;  // below its place: no falling on
    }
    // standing still: keep the facing in sync (movement sets it while active). Aiming, the owner's game turns its player
    // with its camera, and that camera exists only there: it faces as its owner, quickly.
    bool moving = st.vel.Length2D() > 0.5f;
    bool aiming = (st.flags & OnFootState::F_AIMING) != 0;
    if (aiming || !moving) {
        float r = LerpAngle(ped->CurrentRotation(), st.rotation, aiming ? 0.6f : 0.2f);
        ped->CurrentRotation() = ped->AimingRotation() = r;
    }
}

static std::string DumpAnims(CPed* ped) {
    std::string anims;
    for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a))
        anims += Format(" [grp=%d id=%d blend=%.2f/%.2f]", anim::Group(a), anim::Id(a), anim::BlendAmount(a), anim::BlendDelta(a));
    return anims.empty() ? " none" : anims;
}

// A ped seated as a passenger keeps the passenger pose: a bike's BIKEs_passenger (207) in the bike's own anim group (CBike
// +0x958 is a lean float, no group) with the rider's pose faded out, a car's CAR_sitp (64) / CAR_sitpLO (65).
static void HoldPassengerPose(CPed* ped) {
    CVehicle* v = ped->Vehicle();
    if (!v || !IsVehicleValid(v) || v->Driver() == ped) return;
    int grp = -1, animId = 64;
    void* rideAnim = nullptr;
    if (v->IsBike()) {
        animId = 207;
        for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
            int id = anim::Id(a), g = anim::Group(a);
            if (id == 207 && anim::BlendDelta(a) >= 0.0f) grp = g;
            if (id >= 196 && id <= 202 && g > 0 && g < 150) {
                grp = g;
                rideAnim = a;
            }
        }
        if (grp < 0) {
            if (void* bh = Field<void*>(v, 0x900)) grp = Field<int32_t>(bh, 0x38);
        }
        if (grp < 0 || grp >= 150) grp = 91;  // default sportbikeanims (NRG-500)
    } else {
        if (v->VehicleFlagsLo() & 0x40000000) animId = 65;
        grp = 0;
    }
    for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a))
        if (anim::Group(a) == grp && anim::Id(a) == animId && anim::BlendDelta(a) >= 0.0f) return;
    if (rideAnim) anim::FadeOut(rideAnim);
    Call<void*>(DE(CAnimManager_BlendAnimation), ped->RwObject(), grp, animId, 4.0f);
}

// A passenger's drive-by (CTaskSimpleGangDriveBy 1022): the owner's task is polled (D_TASK); here the script command makes the
// copy's, whose ProcessPed (a player-type ped) aims by the replayed camera and fires by the replayed fire bit. Ending it:
// next command 7 (its own way out, the lean-in animation).
void Players::ApplyOccupant(RemotePlayer& rp) {
    CPlayerPed* ped = rp.ped;
    if (!ped || !ped->InVehicle() || !ped->RwObject()) return;
    void* task = DriveByTask(ped);
    bool want = (rp.state.driveBy & input::D_TASK) != 0;
    if (want && !task && NowMs() - rp.driveTryMs > 1500) {
        rp.driveTryMs = NowMs();
        CVector t = ped->GetPosition() + rp.state.cam.front * 20.0f;
        SlotScope slot(ped);
        Cmd(0x0713).I(rp.pedHandle).I(-1).I(-1).F(t.x).F(t.y).F(t.z).F(50.0f).I(6).I(1).I(100).Run();  // TASK_DRIVE_BY (no target ped/car, point, range, style, right hand, rate)
        LOGI("Remote player %d: drive-by task %s", rp.id, DriveByTask(ped) ? "started" : "REFUSED");
    } else if (!want && task) {
        Field<int8_t>(task, 0x17) = 7;  // CTask next command (DE +0x17, 1.0 +0x0F): leave
    }
    if (!want && !task) HoldPassengerPose(ped);
    if (Cfg().verboseLog && NowMs() - rp.passAnimLogMs > 2000) {
        rp.passAnimLogMs = NowMs();
        LOGD("Remote passenger %d anims:%s", rp.id, DumpAnims(ped).c_str());
    }
}

// Our own player in a seat of a bike (a mirror of the partner's): DE's CCarEnterExit::AddInCarAnim (0x141320EF0) blends the
// rider's BIKE_RIDE (196) for a passenger too, and the game's tasks never swap it for BIKE_PASSENGER (the drive task's
// CreateFirstSubTask skips it): a pillion sat with arms out on the handlebars. A car passenger's 64/65 is right already.
void Players::HoldLocalPassengerPose(CPlayerPed* me) {
    static uint64_t logMs = 0;
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    if (!v || !IsVehicleValid(v) || !v->IsBike() || v->Driver() == me || !me->RwObject()) return;
    if (!DriveByTask(me) && !FindTask(me, 704 /* TASK_LEAVE_CAR */) && !EnteringCar(me)) HoldPassengerPose(me);
    if (Cfg().verboseLog && NowMs() - logMs > 2000) {
        logMs = NowMs();
        LOGD("Local passenger anims:%s", DumpAnims(me).c_str());
    }
}


// Trains are not networked (features/trains copies them): the rider sits in the engine of the train here nearest to its place.
void Players::RideTrain(RemotePlayer& rp) {
    CPlayerPed* ped = rp.ped;
    CVehicle* train = rp.state.trainId ? TrainCarriage(rp.id, rp.state.trainId, rp.state.trainCar) : nullptr;  // exactly the owner's carriage
    if (!train) train = NearestTrainEngine(rp.state.pos, 30.0f);  // its train is not known here (yet)
    if (!train && NowMs() - rp.trainMs > 1500) LOGD("Remote player %d is in a train (id %u) but none is here", rp.id, rp.state.trainId);
    if (!train || (ped->InVehicle() && ped->Vehicle() == train) || NowMs() - rp.trainMs < 1500) return;
    rp.trainMs = NowMs();
    SlotScope slot(ped);
    if (ped->InVehicle()) {
        CVector p = ped->GetPosition();
        Cmd(0x0362).I(rp.pedHandle).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        return;
    }
    if (CPed* d = train->Driver(); d && d->IsPlayer()) return;  // taken here
    else if (d) Cmd(0x009B).I(GetPedRef(d)).Run();              // DELETE_CHAR: the copy's own driver
    train->VehicleFlagsLo() |= 1u << 17;                        // bHasBeenOwnedByPlayer (see VehicleSeats.cpp)
    if (rp.state.trainCar && SeatOrAny(train, 0) == 0) Cmd(0x0430).I(rp.pedHandle).I(GetVehicleRef(train)).I(0).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER: a carriage has no driver
    else Cmd(0x036A).I(rp.pedHandle).I(GetVehicleRef(train)).Run();                                                      // WARP_CHAR_INTO_CAR
    LOGI("Remote player %d rides the train (now in %d)", rp.id, ped->InVehicle());
}

void Players::OnPreProcess() {
    if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
    if (m_outsideAt && NowMs() >= m_outsideAt) m_outsideAt = 0, StartOutside();
    for (auto& [id, rp] : m_remote) {
        if ((rp.ped && !IsPedValid(rp.ped)) || (!rp.ped && rp.pedHandle >= 0)) {  // the engine deleted it
            LOGW("Remote player %d ped vanished, respawning", id);
            rp.ped = nullptr;
            rp.pedHandle = -1;
            rp.blip = 0;
        }
        // states older than 5 s mean the player is loading / in the menu
        bool active = rp.hasState && NowMs() - rp.stateRecvMs < 5000;
        if (!active) {
            if (rp.ped) DestroyRemote(rp);
            continue;
        }
        if (!rp.ped) SpawnRemote(rp);
        if (rp.ped) ApplyState(rp);
        if (rp.ped) KeepApart(rp);
    }
}

void Players::SendLocalState() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    uint64_t now = NowMs();
    if (!input::Changed() && now - m_lastSend < 33) return;  // ~30 Hz, at once on a button
    m_lastSend = now;
    OnFootState st;
    st.time = (uint32_t)now;
    st.pos = me->GetPosition();
    st.vel = me->MoveSpeed() * 50.0f;
    st.rotation = me->CurrentRotation();
    st.aimRotation = me->AimingRotation();
    st.health = ClampByte(me->Health());
    st.armour = ClampByte(me->Armour());
    CWeapon& w = me->ActiveWeapon();
    st.weapon = (uint8_t)w.type;
    st.ammo = (uint16_t)std::clamp(w.ammoTotal, 0, 65535);
    CameraState& c = st.cam;
    memcpy(c.weaponMode, WeaponModePtr(), 12);
    CVehicle* inVeh = me->VehicleIfIn();
    st.flags = (me->IsDucking() ? OnFootState::F_DUCKING : 0) | (me->IsInTheAir() ? OnFootState::F_IN_AIR : 0) |
               (me->Health() <= 0.0f ? OnFootState::F_DEAD : 0) | (c.WeaponMode() != 0 ? OnFootState::F_AIMING : 0) |
               (HasJetpack(me) ? OnFootState::F_JETPACK : 0) | (HasPhone(me) ? OnFootState::F_PHONE : 0) |
               (inVeh && inVeh->IsTrain() ? OnFootState::F_IN_TRAIN : 0);
    if (me->Health() <= 0.0f) {
        if (!m_deathSent) {
            m_deathSent = true;
            void* task = nullptr;
            int type = ActivePrimaryTaskType(me, &task);
            int16_t anim = (type == 217 && task) ? (int16_t)Field<int32_t>(task, kDieAnim) : (int16_t)-1;
            Writer dw(proto::G_PLAYER_DEATH);
            dw.I16(anim);
            Net().Send(proto::CH_RELIABLE, dw);
        }
    } else {
        m_deathSent = false;
    }
    CVehicle* bike = me->InVehicle() ? me->Vehicle() : nullptr;
    NetVehicle* bnv = bike && bike->IsBike() && bike->Driver() != me ? Vehicles::Instance().Find(bike) : nullptr;
    bool keepOn = bnv && Vehicles::Instance().IsMirror(*bnv);
    uint32_t& knock = me->PedFlags3();  // DE: +0x63C = 1.0 +0x474 (the flag dwords keep their order, shifted by 0x1C8); bits 27-28
    if (keepOn && m_knockOffSaved < 0) {
        m_knockOffSaved = (int8_t)((knock >> 27) & 3);
        knock = (knock & ~(3u << 27)) | (1u << 27);
    } else if (!keepOn && m_knockOffSaved >= 0) {
        knock = (knock & ~(3u << 27)) | ((uint32_t)m_knockOffSaved << 27);
        m_knockOffSaved = -1;
    }
    st.area = me->AreaCode();
    st.flags2 = (Ref<int32_t>(DE(CEntryExitManager_ms_exitEnterState)) != 0 ? OnFootState::F2_DOOR : 0) |  // going through an entrance's door
                (TaskWalks(me) ? OnFootState::F2_TASK_WALK : 0);
    st.moveState = (uint8_t)me->MoveState();
    st.wanted = WantedLevel(me);
    st.input = input::TakeSend();
    // an occupant sends no table: its drive-by comes as bits (the driver's recorded by the hook, a passenger's fire from the table)
    if (st.flags & OnFootState::F_IN_TRAIN) TrainOf(inVeh, st.trainId, st.trainCar);
    st.driveBy = g_localDrive | g_e2eDrive | (inVeh && inVeh->Driver() != me && st.input.Has(input::G_FIRE) ? input::D_FIRE : 0) |
                 (inVeh && DriveByTask(me) ? input::D_TASK : 0);
    g_localDrive = 0;
    if (me->InVehicle()) st.input.e.clear();  // the vehicles slice sends a driver's/passenger's state: here it only stands
    c.mode = cam::Mode();
    c.fov = cam::Fov();
    c.front = cam::Front();
    c.sourceOffset = cam::Source() - st.pos;
    c.up = cam::Up();
    c.aimOffset = AimingTarget() - st.pos;
    c.orientation = CamOrientation();
    c.lookPitch = me->PlayerData() ? me->LookPitch() : 0.0f;
    c.useMouse3rd = cam::UseMouse3rdPerson() != 0;
    c.lookLeft = (st.driveBy & input::D_LEFT) != 0, c.lookRight = (st.driveBy & input::D_RIGHT) != 0;
    c.driveByOff = !PlayerInfo(0)->canDoDriveBy;
    if (CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr; v && !v->IsTrain()) {  // a train is each game's own
        Vehicles::Instance().SendOccupant(st);
        return;
    }
    Writer wr(proto::G_PLAYER_ONFOOT);
    st.Write(wr);
    Net().Send(proto::CH_STATE, wr);
}

// One line every half second under verbose_log: the E2E reads it (tools/e2e/players.py)
void Players::LogSummary() {
    if (!Cfg().verboseLog || NowMs() - m_lastSummary < 500) return;
    m_lastSummary = NowMs();
    CPlayerPed* me = FindPlayerPed(0);
    CVector p = me->GetPosition();
    CWeapon& w = me->ActiveWeapon();
    LOGD("PLAYERS me pos=%.2f,%.2f,%.2f rot=%.3f aim=%.3f weapon=%d clip=%d total=%d camfront=%.3f,%.3f camorient=%.3f wm=%d", p.x, p.y, p.z,
         me->CurrentRotation(), me->AimingRotation(), w.type, w.ammoInClip, w.ammoTotal, cam::Front().x, cam::Front().y, CamOrientation(),
         (int)*(uint16_t*)WeaponModePtr());
    for (auto& [id, rp] : m_remote) {
        if (!rp.ped) continue;
        CVector q = rp.ped->GetPosition();
        CWeapon& rw = rp.ped->ActiveWeapon();
        CVehicle* pv = rp.ped->VehicleIfIn();
        LOGD("PLAYERS peer %d pos=%.2f,%.2f,%.2f rot=%.3f aim=%.3f weapon=%d clip=%d total=%d shots=%d target=%.2f,%.2f,%.2f state_rot=%.3f in=%d "
             "duck=%d phone=%d jet=%d dby=%d veh=%d train=%d vd=%.2f type=%d ptarget=%d gun=%d",
             id, q.x, q.y, q.z, rp.ped->CurrentRotation(), rp.ped->AimingRotation(), rw.type, rw.ammoInClip, rw.ammoTotal, rp.shotsSeen,
             rp.state.pos.x, rp.state.pos.y, rp.state.pos.z, rp.state.rotation, (int)rp.state.input.e.size(), (int)rp.ped->IsDucking(),
             (int)HasPhone(rp.ped), (int)HasJetpack(rp.ped), DriveByTask(rp.ped) != nullptr, pv != nullptr, pv && pv->IsTrain(),
             pv ? (pv->GetPosition() - q).Length() : -1.0f, rp.ped->PedType(),
             // the aim (partner screen, stuck once): the sender's aim getter vs the copy's gun task
             (int)rp.state.input.Has(kGetTarget), FindTask(rp.ped, 1017 /* TASK_SIMPLE_USE_GUN */) != nullptr);
    }
    CVehicle* mv = me->VehicleIfIn();
    LOGD("PLAYERS me2 duck=%d phone=%d jet=%d dby=%d veh=%d drv=%d train=%d status=%d calls=%d rcalls=%d can=%d cam=%d", (int)me->IsDucking(), (int)HasPhone(me), (int)HasJetpack(me),
         DriveByTask(me) != nullptr, mv != nullptr, mv && mv->Driver() == me, mv && mv->IsTrain(), mv ? mv->Status() : -1, g_driveCalls, g_remoteDriveCalls, PlayerInfo(0)->canDoDriveBy, (int)cam::Mode());
}

// The E2E (tools/e2e/players.py) has no script channel into the game: SACOOP_E2E_WEAPON=<eWeaponType> arms our player once
// the first remote copy exists.
void Players::GiveTestWeapon() {
    static const int type = [] { const char* e = getenv("SACOOP_E2E_WEAPON"); return e ? atoi(e) : 0; }();
    if (!type || m_armed || std::none_of(m_remote.begin(), m_remote.end(), [](auto& kv) { return kv.second.ped != nullptr; })) return;
    m_armed = true;
    int handle = GetPedRef(FindPlayerPed(0)), model = WeaponModel(type);
    if (model > 0 && !IsModelLoaded(model)) LoadModelNow(model);
    Cmd(0x01B2).I(handle).I(type).I(500).Run();  // GIVE_WEAPON_TO_CHAR
    Cmd(0x01B9).I(handle).I(type).Run();          // SET_CURRENT_CHAR_WEAPON
    LOGI("E2E: armed with weapon %d", type);
}

// The E2E (tools/e2e/players_polish.py) has no script channel: SACOOP_E2E_PLAYERS=1 makes the server's host, once a copy exists, go
// through crouch, phone, jetpack, a driver drive-by (look left + fire forced) and a passenger drive-by (task + fire forced) in
// a car it makes beside itself; the stage is the second since the first copy.
void Players::E2e() {
    static const bool on = getenv("SACOOP_E2E_PLAYERS") != nullptr;
    if (!on || !Net().IsHost() || !core::IsPlayerReady() || std::none_of(m_remote.begin(), m_remote.end(), [](auto& kv) { return kv.second.ped != nullptr; })) return;
    if (!m_e2eSeen) m_e2eSeen = NowMs();
    uint64_t t = (NowMs() - m_e2eSeen) / 1000;
    CPlayerPed* me = FindPlayerPed(0);
    int h = GetPedRef(me);
    auto at = [&](int s) {
        if (t < (uint64_t)s || m_e2eStage >= s) return false;
        m_e2eStage = s;
        LOGI("E2E players: stage %d", s);
        return true;
    };
    CVector p = me->GetPosition();
    if (at(6)) Call<void>(DE(CPedIntelligence_SetTaskDuckSecondary), Intel(me), (uint16_t)0);
    if (at(12)) Call<void>(DE(CPedIntelligence_ClearTaskDuckSecondary), Intel(me));
    if (at(14)) LoadModelNow(kCellphone), Cmd(0x0729).I(h).I(1).Run();
    if (at(20)) Cmd(0x0729).I(h).I(0).Run();
    if (at(22)) LoadModelNow(370), Cmd(0x07A7).I(h).Run();
    if (at(30)) Cmd(0x0792).I(h).Run();
    if (at(33)) {
        LoadModelNow(496);
        Cmd(0x00A5).I(496).F(p.x + 4.0f).F(p.y).F(p.z + 1.0f).Out(&m_e2eCar).Run();  // CREATE_CAR
        Cmd(0x036A).I(h).I(m_e2eCar).Run();                                            // WARP_CHAR_INTO_CAR
    }
    if (at(38)) g_e2eDrive = input::D_LEFT | input::D_FIRE;
    if (at(46)) g_e2eDrive = 0;
    if (at(48)) Cmd(0x0362).I(h).F(p.x + 8.0f).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    if (at(50)) Cmd(0x0430).I(h).I(m_e2eCar).I(0).Run();            // WARP_CHAR_INTO_CAR_AS_PASSENGER
    if (at(52)) {
        Cmd(0x0713).I(h).I(-1).I(-1).F(p.x + 20.0f).F(p.y).F(p.z).F(50.0f).I(6).I(1).I(100).Run();  // TASK_DRIVE_BY
        g_e2eDrive = input::D_FIRE;
    }
    if (at(62)) {
        g_e2eDrive = 0;
        if (void* task = DriveByTask(me)) Field<int8_t>(task, 0x17) = 7;
    }
    if (at(65)) Cmd(0x0362).I(h).F(p.x + 8.0f).F(p.y).F(p.z).Run();
}

void Players::OnPostProcess() {
    if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
    for (auto& [id, rp] : m_remote) {  // rounds its gun fired here: the clip going down (it is only refilled by a reload)
        if (!rp.ped) continue;
        const CWeapon& w = rp.ped->ActiveWeapon();
        if (rp.lastWeapon == w.type && rp.lastClip >= 0 && w.ammoInClip < rp.lastClip) rp.shotsSeen += rp.lastClip - w.ammoInClip;
        rp.lastClip = w.ammoInClip;
        rp.lastWeapon = w.type;
    }
    if (NowMs() - m_markSentMs > 15000) {  // again now and then: a player who came later or loaded a world has it too
        m_markSentMs = NowMs();
        Writer w(proto::G_MARK_COLOUR);
        w.Str(Cfg().markColour, 8);
        Net().Send(proto::CH_RELIABLE, w);
    }
    if (CPlayerPed* me = FindPlayerPed(0)) {
        static bool faceHeld = false;
        HoldWayfarerFace(me, faceHeld);
        PassengerShopCamera(me);
        if (me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me) m_lastCar = GetVehicleRef(me->Vehicle());
        PutAwayStuckPhone(me);
        SendEnter(me);
        GroupRides(me);
        YieldClaimedSeat(me);
        HoldLocalPassengerPose(me);
    }
    FollowHost();
    for (auto& [id, rp] : m_remote) {
        if (rp.ped) KeepWalkSet(rp);
        if (rp.ped && rp.mode == RemotePlayer::Mode::Passenger) ApplyOccupant(rp);
    }
    GiveTestWeapon();
    E2e();
    SendLocalState();
    LogSummary();
}

// the point over rp's head the name tag hangs from (back buffer coordinates) and its fade with distance
bool Players::TagAnchor(RemotePlayer& rp, float& sx, float& sy, float& alpha) {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* toy = RemoteToy(rp);
    if (!rp.ped || !me || (toy ? toy->AreaCode() : rp.ped->AreaCode()) != me->AreaCode() || (!toy && rp.hiddenOnSpot) ||
        cam::WideScreenOn())
        return false;
    CVector head;
    bool gotHead = false;
    float range = toy ? 250.0f : 70.0f;
    if (toy) {
        head = toy->GetPosition() + CVector{0, 0, 0.7f};
        gotHead = true;
    } else if (game::de::Has(game::de::Id::CAnimSkeleton_GetBoneMatrix)) {
        if (void* actor = rp.ped->RwObject()) {
#ifdef __ANDROID__  // Android: the skeleton is read at the anim list head offset, 0x308 (CAnimManager::BlendAnimation)
            if (void* skeleton = Field<void*>(actor, anim::kAnimListHead)) {
#else
            if (void* skeleton = Field<void*>(actor, 0x300)) {
#endif
                if (void* frame = Field<void*>(rp.ped, 0x648 + 2 * 8)) {  // m_apBones[ePedNode]: 2 PED_NODE_HEAD (5 is the left hand)
                    CMatrix b;
#ifdef __ANDROID__  // CAnimBlendClumpData::GetGTABoneMatrix(int, bool) returns the CMatrix by value (x8)
                    b = reinterpret_cast<CMatrix (*)(void*, int, bool)>(DE(CAnimSkeleton_GetBoneMatrix))(skeleton, Field<int32_t>(frame, 0x18), false);
#else
                    Call<void>(DE(CAnimSkeleton_GetBoneMatrix), skeleton, &b, Field<int32_t>(frame, 0x18), (uint8_t)0);
#endif
                    head = b.pos + CVector{0, 0, 0.35f};
                    gotHead = true;
                }
            }
        }
    }
    if (!gotHead) {
        if (rp.ped->InVehicle() && rp.ped->Vehicle()) {
            head = rp.ped->Vehicle()->GetPosition() + CVector{0, 0, 1.2f};
        } else if (rp.hasState) {
            head = rp.state.pos + CVector{0, 0, 0.95f};
        } else {
            head = rp.ped->GetPosition() + CVector{0, 0, 0.95f};
        }
    }
    float dist = (head - cam::Source()).Length();
    if (dist > range) return false;
    float depth;
    if (!WorldToScreen(head, sx, sy, depth)) return false;
    auto& g = ui::Gfx();
    // game screen space -> back buffer
    sx *= g.Width() / (float)std::max(1, ScreenWidth());
    sy *= g.Height() / (float)std::max(1, ScreenHeight());
    alpha = dist > range - 20.0f ? 1.0f - (dist - (range - 20.0f)) / 20.0f : 1.0f;
    return true;
}

void Players::DrawNameTag(RemotePlayer& rp) {
    float sx, sy, alpha;
    if (!rp.hasState || !TagAnchor(rp, sx, sy, alpha)) return;
    auto& g = ui::Gfx();
    float s = g.Scale();
    std::string name = Net().PeerName(rp.id);
    if (NowMs() - rp.heardMs < 300) name = ui::TalkingMark() + name;  // talking right now
    bool host = rp.id == Net().HostId();
    uint32_t nameColor = host ? 0xFF64B4FF : 0xFF78DC78;
    float lh = g.LineHeight(ui::FONT_SMALL);
    g.Text(ui::FONT_SMALL, sx, sy - lh - 8 * s, name, ui::WithAlpha(nameColor, alpha), ui::TEXT_CENTER | ui::TEXT_OUTLINE);
    float bw = 64 * s, bh = 6 * s;
    float bx = sx - bw / 2, by = sy - 6 * s;
    float hp = std::clamp(rp.ped->Health() / 100.0f, 0.0f, 1.0f);
    g.Rect(bx - 1, by - 1, bw + 2, bh + 2, ui::WithAlpha(0xFF000000, alpha));
    g.Rect(bx, by, bw, bh, ui::WithAlpha(0xFF501414, alpha));
    g.Rect(bx, by, bw * hp, bh, ui::WithAlpha(0xFFDC3232, alpha));
    if (rp.ped->Armour() > 0) {
        float ar = std::clamp(rp.ped->Armour() / 100.0f, 0.0f, 1.0f);
        float ay = by - bh - 3 * s;
        g.Rect(bx - 1, ay - 1, bw + 2, bh + 2, ui::WithAlpha(0xFF000000, alpha));
        g.Rect(bx, ay, bw, bh, ui::WithAlpha(0xFF3C3C3C, alpha));
        g.Rect(bx, ay, bw * ar, bh, ui::WithAlpha(0xFFE6E6E6, alpha));
    }
    // its weapon icon right of the health bar, its wanted level (the HUD's gold stars) left of it
    float h = 26 * s;
    if (rp.state.weapon > 0 && rp.state.weapon <= kLastWeapon) g.WeaponIcon(rp.state.weapon, sx + 36 * s, sy - 3 * s - h / 2, h);
    if (rp.state.wanted > 0)
        g.GameText(ui::GAME_FONT_GOTHIC, sx - 36 * s - g.GameTextWidth(ui::GAME_FONT_GOTHIC, std::string(std::min<int>(rp.state.wanted, 6), ']'), 22 * s),
                   sy - 3 * s - 11 * s, std::string(std::min<int>(rp.state.wanted, 6), ']'), 22 * s, ui::WithAlpha(0xFFE6B450, alpha));
}

void Players::OnRender() {
    if (!m_hooked || !Net().Online() || !Cfg().nameTags) return;
    for (auto& [id, rp] : m_remote) DrawNameTag(rp);
}

void Players::SetMarkColour(const std::string& colour) {
    Cfg().markColour = colour;
    Ini ini;
    ini.Load(Cfg().iniPath);
    ini.Set("game", "mark_colour", colour);
    ini.Save(Cfg().iniPath);
    m_markSentMs = 0;  // goes out on the next frame
}

bool Players::OnCommand(const std::string& cmd, const std::vector<std::string>& args) {
    // our own mark on the other player's radar in a colour of our choice (the allies' blue was taken for a gang member's)
    if (cmd == "blip") {
        std::string colour = args.empty() ? "" : ToLower(args[0]);
        if (colour == "default" || colour == "off") colour.clear();
        if (!colour.empty() && BlipColour(colour) < 0) {
            core::Notify(TR("Цвет метки: white, red, green, blue, yellow, RRGGBB или default.",
                            "The mark's colour: white, red, green, blue, yellow, RRGGBB or default."),
                         0xFFFF6464);
            return true;
        }
        SetMarkColour(colour);
        core::Notify(colour.empty() ? TR("Ваша метка у напарника снова обычного цвета.", "Your mark has its usual colour for your partner again.")
                                    : Format(TR("Ваша метка у напарника теперь %s.", "Your mark is %s for your partner now."), colour.c_str()));
        return true;
    }
    return false;  // /tp and /tphere: requests (Teleport.cpp), carried out here once the other player says yes
}

bool Players::TeleportAllowed(const RemotePlayer& other, bool bring) {
    CPlayerPed* me = FindPlayerPed(0);
    // into a building only through its door: one teleported in skipped the game's entry (the interior's people, its
    // light, the door), and the two games saw that interior differently. The host's story mission is the exception: it
    // takes the host to places with no door at all (a plane's hold in "Stowaway"), and the partner belongs there.
    if (!bring && other.state.area != 0) {
        if (other.id != Net().HostId() || !HostMissionRecent(0)) {
            core::Notify(TR("Нельзя переместиться к напарнику, пока он в здании.", "You cannot go over to your partner while they are inside a building."), 0xFFFF6464);
            return false;
        }
        if (me->InVehicle()) {
            core::Notify(TR("Выйдите из машины, чтобы переместиться к напарнику в здание.", "Get out of the vehicle to go over to your partner inside a building."),
                         0xFFFF6464);
            return false;
        }
    }
    if (bring && me->AreaCode() != 0) {
        core::Notify(TR("Нельзя позвать напарника к себе, пока вы в здании.", "You cannot bring your partner over while you are inside a building."), 0xFFFF6464);
        return false;
    }
    if (bring && OwnCarFrozen()) {
        core::Notify(TR("Сейчас позвать напарника к себе нельзя: миссия держит вас на месте.",
                        "You cannot bring your partner over now: the mission holds you in place."), 0xFFFF6464);
        return false;
    }
    return true;
}

void Players::GoToPlayer(const RemotePlayer& other) {
    GoTo(other, other.state.pos + CVector{1.0f, Net().Peers().size() > 1 ? (float)Net().MyId() : 0.0f, 0});
    core::Notify(Format(TR("Вы переместились к %s.", "You went over to %s."), Net().PeerName(other.id).c_str()));
}

void Players::Bring(uint8_t id) {
    CPlayerPed* me = FindPlayerPed(0);
    CVector p = me->GetPosition() + CVector{1.0f, Net().Peers().size() > 1 ? (float)id : 0.0f, 0};
    Writer w(proto::G_TELEPORT);
    w.U8(id);
    w.F32(p.x);
    w.F32(p.y);
    w.F32(p.z - 1.0f);
    w.I8(me->AreaCode());
    Net().Send(proto::CH_RELIABLE, w);
    core::Notify(Format(TR("Игрок %s перемещён к вам.", "%s was brought over to you."), Net().PeerName(id).c_str()));
}

// a go-to task walks the player (900-939: TASK_SIMPLE_GO_TO_POINT .. TASK_COMPLEX_GOTO_DOOR_AND_OPEN 932 ..), not its pad; so
// does an entrance to the end of its walk-in (CEntryExitManager::ms_exitEnterState): the fade-out walks it on under
// TASK_SIMPLE_UNINTERRUPTABLE with its pad back on, and the copy ran off by that stick and the door's fixed camera.
// Limitation: FindActiveTaskByType 40 times (DE has no GetSimplestActiveTask row), which also finds a step under a script's sequence.
bool TaskWalks(CPed* ped) {
    if (!ped) return false;
    for (int t = 900; t < 940; ++t)
        if (FindTask(ped, t)) return true;
    return ped == FindPlayerPed(0) && Ref<int32_t>(DE(CEntryExitManager_ms_exitEnterState)) != 0;
}

bool EnteringVehicle(CPed* ped, CVehicle* v) {
    for (int t : {700, 701, 712, 713})
        if (void* task = FindTask(ped, t); task && Field<CVehicle*>(task, 0x18) == v) return true;  // DE: CTaskComplexEnterCar::m_Car, the timed ones' too
    return false;
}

// Our player begins to get into a vehicle, or gives up: the other game's copy of it gets the game's own enter task
// (G_PLAYER_ENTER_CAR: u16 netId or 0, i8 -1 at the wheel / -2 as a passenger), see StartEnter.
void Players::SendEnter(CPlayerPed* me) {
    uint16_t id = 0;
    int8_t seat = -2;
    if (!me->InVehicle())
        for (int t : {700, 701, 712, 713})
            if (void* task = FindTask(me, t)) {
                CVehicle* v = Field<CVehicle*>(task, 0x18);
                NetVehicle* nv = v && IsVehicleValid(v) && IsSyncableVehicle(v) ? Vehicles::Instance().EnsureNetworked(v) : nullptr;
                if (nv) id = nv->netId, seat = (t == 701 || t == 713) ? -1 : -2;
                break;
            }
    if (id == m_enterSent) return;
    if (!id && me->InVehicle()) {  // seated: its seated state says the rest
        m_enterSent = 0;
        return;
    }
    m_enterSent = id;
    Writer w(proto::G_PLAYER_ENTER_CAR);
    w.U16(id);
    w.I8(seat);
    Net().Send(proto::CH_RELIABLE, w);
}

// The owner began getting into a vehicle (G_PLAYER_ENTER_CAR): the copy gets TASK_ENTER_CAR_AS_DRIVER / _AS_PASSENGER
// (script 05CB / 05CA) at once, so it walks to the door, opens it and climbs in as its owner does; ApplySeats warps it
// only when the task fails or is late (kEnterGraceMs). One DBG line says which.
void Players::StartEnter(RemotePlayer& rp) {
    CPlayerPed* ped = rp.ped;
    if (!rp.enterNetId || rp.enterTaskMs) return;
    NetVehicle* nv = Vehicles::Instance().Find(rp.enterNetId);
    bool here = nv && Vehicles::Alive(*nv) && IsVehicleValid(nv->veh);
    const char* why = nullptr;
    if (!here && NowMs() - rp.enterAskedMs < 4000) return;  // its announcement / model still on its way
    if (!here) why = "its vehicle is not here";
    else if (ped->InVehicle()) why = "already in a vehicle";
    else if (rp.enterSeat == -1 && nv->veh->Driver() == FindPlayerPed(0)) why = "our player holds the wheel";
    else if (rp.animHeld || rp.avatar >= 0) why = "its activity holds it";
    if (!why) {
        SlotScope slot(ped);
        nv->veh->VehicleFlagsLo() |= 1u << 17;  // bHasBeenOwnedByPlayer, as ApplySeats sets it before a warp: a car theft would be reported against our player
        if (rp.enterSeat == -1) Cmd(0x05CB).I(rp.pedHandle).I(nv->handle).I(10000).Run();               // TASK_ENTER_CAR_AS_DRIVER
        else Cmd(0x05CA).I(rp.pedHandle).I(nv->handle).I(10000).I(-1).Run();                           // TASK_ENTER_CAR_AS_PASSENGER (any seat: the nearest door)
        if (!EnteringCar(ped)) why = "the game refused the task";
    }
    if (why) {
        LOGD("Remote player %d: enter of vehicle %04X: copy NOT given a task (%s), warped in when its owner sits", rp.id, rp.enterNetId, why);
        rp.enterNetId = 0;
        return;
    }
    rp.enterTaskMs = NowMs();
    LOGD("Remote player %d: enter of vehicle %04X: copy's own %s task started, %.1f m from the vehicle", rp.id, rp.enterNetId,
         rp.enterSeat == -1 ? "driver" : "passenger", (ped->GetPosition() - nv->veh->GetPosition()).Length());
}

void UseStreetDoor(int area, const CVector& inside, const CVector& from) {
    if (area == 0) return;
    CPlayerPed* me = FindPlayerPed(0);
    void* door = StreetDoorOf(area, inside, from);
    if (!me || !door) return;
    CVector at = DoorSpot(door);
    Cmd(0x08AD).I(GetPedRef(me)).F(at.x).F(at.y).F(3.0f).Run();  // SET_CHAR_HAS_USED_ENTRY_EXIT
    // it is in there all the same, whatever area the command took from the door
    if (me->AreaCode() != area) me->AreaCode() = (int8_t)area;
    Cmd(0x04BB).I(area).Run();  // SET_AREA_VISIBLE
    LOGI("Into area %d as through the door at %.1f,%.1f (%.8s)", area, at.x, at.y, (const char*)door);
}

void Players::GoTo(const RemotePlayer& by, const CVector& spot, bool onFoot) {
    CPlayerPed* me = FindPlayerPed(0);
    int handle = GetPedRef(me);
    CVector was = me->GetPosition();
    if (onFoot && me->InVehicle()) Cmd(0x0362).I(handle).F(spot.x).F(spot.y).F(spot.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    Cmd(0x04BB).I(by.state.area).Run();                                // SET_AREA_VISIBLE
    Cmd(0x0860).I(handle).I(by.state.area).Run();                      // SET_CHAR_AREA_VISIBLE
    Cmd(0x00A1).I(handle).F(spot.x).F(spot.y).F(spot.z - 1.0f).Run();  // SET_CHAR_COORDINATES
    LightArea(by.state.area, spot);
    UseStreetDoor(by.state.area, spot, by.streetPos.x != 0.0f ? by.streetPos : was);
}

// A spot with room and ground: right of us, left, behind, ahead, then the four between. At the right hand alone it came
// inside a wall or another car.
    // CWorld::ProcessLineOfSight checks line of sight between the player and candidate spot
int Players::VehicleBeside(int model) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!IsModelLoaded(model)) return RequestModel(model, 0), -1;  // in the background: a blocking load stalled the game
    if (!HasRoom(VehiclePool(), kKeepVehicles, "vehicle")) return -1;
    CVector mpos = me->GetPosition();
    float h = me->CurrentRotation();
    CVector p;
    bool found = false;
    for (float turn : {-1.5708f, 1.5708f, 3.1416f, 0.0f, -0.7854f, 0.7854f, -2.3562f, 2.3562f}) {
        p = mpos + CVector{std::cos(h + turn) * 3.5f, std::sin(h + turn) * 3.5f, 0.0f};
        bool ground = false;
        float z = Call<float>(DE(CWorld_FindGroundZFor3DCoord), p.x, p.y, mpos.z + 2.0f, &ground, (CEntity**)nullptr, (void*)nullptr);
        if (!ground || std::fabs(z - (mpos.z - 1.0f)) > 2.0f) continue;
        p.z = z + 0.5f;
        // no car or person on it (IS_AREA_OCCUPIED, 1 m around; the ground is a building, so buildings not)
        if (Cmd(0x0339).F(p.x - 1.0f).F(p.y - 1.0f).F(p.z - 0.3f).F(p.x + 1.0f).F(p.y + 1.0f).F(p.z + 2.0f).I(0).I(1).I(1).I(0).I(0).Run()) continue;
        if (game::de::Has(Id::CWorld_ProcessLineOfSight)) {
            uint8_t colPoint[0x80] = {};
            CEntity* hit = nullptr;
            CVector from = mpos;
            CVector to = p;
            if (game::Call<bool>(DE(CWorld_ProcessLineOfSight), &from, &to, (void*)colPoint, &hit, true, true, false, true, false, false, false, false, (void*)nullptr))
                continue;
        }
        found = true;
        break;
    }
    if (!found) return -2;
    int car = -1;
    Cmd(0x00A5).I(model).F(p.x).F(p.y).F(p.z).Out(&car).Run();  // CREATE_CAR
    if (car < 0) return -1;
    Cmd(0x0175).I(car).F(h * 57.29578f).Run();  // SET_CAR_HEADING
    if (int area = me->AreaCode()) Cmd(0x0840).I(car).I(area).Run();  // SET_VEHICLE_AREA_VISIBLE: a stadium's arena
    MarkModelNotNeeded(model);                  // the car holds it now (the request kept it in memory for good)
    return car;
}

void Players::SetAvatar(uint8_t id, int pedHandle) {
    RemotePlayer* rp = Get(id);
    if (!rp || rp->avatar == pedHandle) return;
    if (rp->avatar >= 0 && rp->ped && rp->ped->RwObject()) {
        void* clump = rp->ped->RwObject();
        for (void* a = anim::First(clump); a; a = anim::Next(a))
            if (anim::Hierarchy(a) == rp->avatarAnim && anim::BlendDelta(a) >= 0.0f) anim::FadeOut(a);
        // its stance under it: a ped left with no animation crashes the game (see Peds.cpp)
        Call<void*>(DE(CAnimManager_BlendAnimation), clump, (int)rp->ped->AnimGroup(), 3 /* ANIM_ID_IDLE */, 4.0f);
    }
    // FREEZE_CHAR_POSITION: placed where the person stands (with no collision, that one stands in the table's edge)
    if (rp->ped) Cmd(0x04D7).I(rp->pedHandle).I(pedHandle >= 0 ? 1 : 0).Run();
    rp->avatar = pedHandle, rp->avatarAnim = nullptr;
    LOGI("Remote player %d %s", id, pedHandle >= 0 ? "takes a script person's place" : "is itself again");
}

Players::Ride Players::RideWith(const RemotePlayer& leader, bool asSeat) {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* lv = leader.ped && leader.ped->InVehicle() ? leader.ped->Vehicle() : nullptr;
    if (!lv) return leader.mode == RemotePlayer::Mode::OnFoot ? Ride::None : Ride::Later;  // its copy not seated here yet
    if (me->InVehicle() && me->Vehicle() == lv) return Ride::Seat;
    int handle = GetPedRef(me);
    auto out = [&] {
        CVector p = me->GetPosition();
        if (me->InVehicle()) Cmd(0x0362).I(handle).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    };
    // a seat its game's people do not walk to (Peds' claims) and nobody holds
    for (int i = 0; asSeat && i < lv->MaxPassengers() && i < 8; ++i)
        if (!lv->Passengers()[i] && !Peds::Instance().SeatClaimed(lv, i)) {
            out();
            Cmd(0x0430).I(handle).I(GetVehicleRef(lv)).I(i).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
            LOGI("Seated in player %d's vehicle (model %d, seat %d)", leader.id, lv->ModelIndex(), i);
            return Ride::Seat;
        }
    int type = lv->VehicleSubClass();
    if (type != VEHICLE_TYPE_AUTOMOBILE && type != VEHICLE_TYPE_MTRUCK && type != VEHICLE_TYPE_QUAD && !lv->IsBike()) return Ride::None;
    CVehicle* mine = me->InVehicle() ? me->Vehicle() : nullptr;
    if (mine && mine->Driver() == me && mine->ModelIndex() == lv->ModelIndex()) return Ride::OwnVehicle;  // one like it already
    int car = VehicleBeside(lv->ModelIndex());
    if (car < 0) return Ride::Later;
    out();
    Cmd(0x036A).I(handle).I(car).Run();  // WARP_CHAR_INTO_CAR
    Cmd(0x01C3).I(car).Run();            // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary vehicle from now on
    LOGI("A vehicle like player %d's for us (model %d)", leader.id, lv->ModelIndex());
    return Ride::OwnVehicle;
}

// A script that puts this game's player on a spot (a changing room, a mission's) puts it inside the other player's ped
// when that one stands there: the two bodies stood in each other. The other one is hidden after a second of it, until
// they part; the same while it is gone in through a door (a cutscene shows the partner its own way, ScenePartner).
    // CPhysical::m_pEntityIgnoredCollision at +0x190 in DE
void Players::KeepApart(RemotePlayer& rp) {
    CPed* other = rp.ped;
    CPlayerPed* me = FindPlayerPed(0);
    CVector d = me ? other->GetPosition() - me->GetPosition() : CVector{};
    bool inside = me && !me->InVehicle() && !other->InVehicle() && d.x * d.x + d.y * d.y < 0.4f * 0.4f && std::fabs(d.z) < 1.5f;
    if (me && other) {
        Field<CEntity*>(me, 0x190) = (CEntity*)other;
        Field<CEntity*>(other, 0x190) = (CEntity*)me;
    }
    rp.overlapMs = inside ? (rp.overlapMs ? rp.overlapMs : NowMs()) : 0;
    bool lesson = other->InVehicle() && Vehicles::Instance().Apart(other->Vehicle());
    bool hide = ((inside && NowMs() - rp.overlapMs > 1000) || rp.goneInDoor || lesson) && !Ref<uint8_t>(DE(CCutsceneMgr_ms_running));
    if (hide == rp.hiddenOnSpot) return;
    rp.hiddenOnSpot = hide;
    if (hide) other->Flags() &= ~0x80u;  // CEntity::m_bIsVisible
    else other->Flags() |= 0x80u;
    LOGI("Remote player %d %s", rp.id, !hide ? "shown again" : rp.goneInDoor ? "gone in through the door" : lesson ? "at its own lesson" : "hidden on a shared spot");
}

// A call's phone goes away only as phone_out passes 1.57 s of its 2 (CTaskComplexUseMobilePhone, 1600): cut before that (a
// fight, a button), the phone stayed in the hand with no call. Put away as the E2E does (TASK_USE_MOBILE_PHONE off).
void Players::PutAwayStuckPhone(CPlayerPed* me) {
    if (!HasPhone(me) || FindTask(me, 1600)) {
        m_phoneStuckMs = 0;
        return;
    }
    if (!m_phoneStuckMs) m_phoneStuckMs = NowMs();
    if (NowMs() - m_phoneStuckMs < 1500) return;
    m_phoneStuckMs = 0;
    Cmd(0x0729).I(GetPedRef(me)).I(0).Run();  // TASK_USE_MOBILE_PHONE off
    LOGI("The phone stayed in hand after a call: put away");
}
void Players::TryEnterAsPassenger() {
    if (!core::IsPlayerReady()) return;
    CPlayerPed* me = FindPlayerPed(0);
    // aiming at someone, G is the gang's key (recruiting a Grove member): CJ went for the parked car beside him instead
    // DE: the player's target at +0xA18 (what ProcessGroupBehaviour reads)
    if (!me || me->InVehicle() || EnteringCar(me) || Field<void*>(me, 0xA18)) return;
    CPoolHeader* pool = VehiclePool();
    if (!pool) return;
    CVector mp = me->GetPosition();
    CVehicle* best = nullptr;
    int bestSeat = -1;
    float bestScore = 1e9f;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        float d = (v->GetPosition() - mp).Length();
        if (d > 10.0f || v->Status() == 5 /* STATUS_WRECKED */ || v->IsTrain()) continue;  // a train's copy is locked (Trains)
        int freeSeat = -1;
        for (int s = 0; s < v->MaxPassengers() && s < 8; ++s)
            if (!v->Passengers()[s] && !Peds::Instance().SeatClaimed(v, s)) {
                freeSeat = s;
                break;
            }
        if (freeSeat < 0) continue;
        bool partnerDrives = v->Driver() && FindByPed(v->Driver());
        float score = d - (partnerDrives ? 100.0f : 0.0f);
        if (score < bestScore) {
            bestScore = score;
            best = v;
            bestSeat = freeSeat;
        }
    }
    if (!best) return;
    Cmd(0x05CA).I(GetPedRef(me)).I(GetVehicleRef(best)).I(10000).I(bestSeat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
}

// Where the story moves the host by script, the partner keeps up: joining after a new game's prologue (in a new game of
// its own) it comes to the host, and when the host gets on a bike in a mission or just after one, the partner gets a
// bike too (the prologue's ride home, the bikes of "Big Smoke").
void Players::FollowHost() {
    RemotePlayer* host = Get(Net().HostId());
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || Net().IsHost() || Ref<uint8_t>(DE(CCutsceneMgr_ms_running)) || !host || !host->ped || !host->hasState ||
        me->InVehicle() || NowMs() - m_followAt < 1000 || SceneWatched())  // the scene holds the partner meanwhile
        return;
    CPed* hp = host->ped;
    CVector hpos = hp->GetPosition(), mpos = me->GetPosition();
    if (flow::IsFollower() && (hpos - mpos).Length() > 25.0f) {
        float h = hp->CurrentRotation();
        CVector p = hpos + PartnerSide(h, Net().MyId(), 1.5f);
        int handle = GetPedRef(me);
        Cmd(0x04BB).I(hp->AreaCode()).Run();                      // SET_AREA_VISIBLE
        Cmd(0x0860).I(handle).I(hp->AreaCode()).Run();            // SET_CHAR_AREA_VISIBLE
        Cmd(0x00A1).I(handle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        Cmd(0x0173).I(handle).F(h * 57.29578f).Run();             // SET_CHAR_HEADING
        LightArea(hp->AreaCode(), p);
        m_followAt = NowMs();
        LOGI("Joined after the prologue: next to the host");
        return;
    }
    bool flying = HostMissionRecent(0);
    bool hostJetpack = (host->state.flags & OnFootState::F_JETPACK) != 0;
    if (!hostJetpack) m_jetpackGiven = false;
    if (flying && hostJetpack && !m_jetpackGiven && !HasJetpack(me) && (hpos - mpos).Length() < 150.0f &&
        me->AreaCode() == hp->AreaCode()) {
        m_followAt = NowMs();
        if (!ModelReady(370)) return;  // the jetpack's model, in a frame or two
        m_jetpackGiven = true;
        Cmd(0x07A7).I(GetPedRef(me)).Run();  // TASK_JETPACK
        core::Notify(TR("У вас тоже реактивный ранец. Летите за хостом.", "You have a jetpack too. Fly after the host."), 0xFFFFC864);
        LOGI("The host flies with a jetpack: one for the partner too");
        return;
    }
    // No seat left for us in the host's vehicle: a bike, a forklift, Ryder's Picador with Ryder in it, Sweet's Greenwood
    // full of the gang, Smoke's bike with the host behind him. The partner gets one of its own to follow. A seat that a
    // copy of the host's people walks to is taken too: ours took Ryder's.
    CVehicle* hv = hp->InVehicle() ? hp->Vehicle() : nullptr;
    int model = hv ? hv->ModelIndex() : 0, type = hv ? hv->VehicleSubClass() : -1;
    bool land = type == VEHICLE_TYPE_AUTOMOBILE || type == VEHICLE_TYPE_MTRUCK || type == VEHICLE_TYPE_QUAD || (hv && hv->IsBike());
    bool rc = model == 441 || model == 464 || model == 465 || model == 501 || model == 564 || model == 594;
    bool air = flying && !rc && (type == VEHICLE_TYPE_PLANE || type == VEHICLE_TYPE_HELI) && hv->Driver() == hp;
    bool full = hv && hv->Driver();
    for (int i = 0; hv && i < hv->MaxPassengers() && i < 8; ++i) full = full && (hv->Passengers()[i] || Peds::Instance().SeatClaimed(hv, i));
    if (!hv || GetVehicleRef(hv) == m_bikeFor || !(land || air) || !full) return;
    // within reach of the host: a partner the mission left farther comes by its moves (CS_FOLLOW) or /tp first
    if ((!flow::IsFollower() && !HostMissionRecent(20000)) || (hpos - mpos).Length() > 150.0f || me->AreaCode() != 0) return;
    auto doing = [me](int t) { return FindTask(me, t) != nullptr; };
    if (me->Health() <= 0.0f || me->AttachedTo() || HasJetpack(me) || Ref<uint16_t>(DE(CPad_DisablePlayerControls_0)) != 0 || cam::WideScreenOn() ||
        doing(700) || doing(701) || doing(712) || doing(713))
        return;
    m_followAt = NowMs();  // a try every second until the model is in and there is room
    int car = VehicleBeside(model);
    static int noRoomFor = -1;
    if (car == -2 && noRoomFor != GetVehicleRef(hv))
        noRoomFor = GetVehicleRef(hv), LOGI("No room next to us for a vehicle like the host's (model %d) yet", model);
    if (car < 0) return;
    m_bikeFor = GetVehicleRef(hv);  // once it stands: a failed try (no room, the model loading) tries again
    Cmd(0x036A).I(GetPedRef(me)).I(car).Run();  // WARP_CHAR_INTO_CAR
    Cmd(0x01C3).I(car).Run();                   // MARK_CAR_AS_NO_LONGER_NEEDED: an ordinary vehicle from now on
    core::Notify(type == VEHICLE_TYPE_PLANE ? TR("У хоста нет места. Вот ваш самолёт.", "No seat with the host. Here is your plane.")
                 : type == VEHICLE_TYPE_HELI ? TR("У хоста нет места. Вот ваш вертолёт.", "No seat with the host. Here is your helicopter.")
                 : type == VEHICLE_TYPE_BMX ? TR("У хоста нет места. Вот ваш велосипед.", "No seat with the host. Here is your bicycle.")
                 : hv->IsBike()           ? TR("У хоста нет места. Вот ваш мотоцикл.", "No seat with the host. Here is your motorbike.")
                                          : TR("У хоста нет места. Вот ваша машина.", "No seat with the host. Here is your vehicle."),
                 0xFFFFC864);
    LOGI("The host is in a vehicle with no seat for us (model %d): one for the partner too, we sit in it", model);
}
// Our group (Denise in "Burning Desire", our recruits) gets into a car with us when we take its wheel: the game tells the
// followers so (CEventLeaderEnteredCarAsDriver), and nobody tells them anything when we sit beside the other player at
// the wheel of his car (27.10). They take its free seats then, and get out when we do. Only those that just follow us,
// a few seconds after we sat down: a mission that seats its people itself (Sweet's Girl) does it first.
void Players::GroupRides(CPlayerPed* me) {
    if (!me) return;
    uint64_t now = NowMs();
    if (now - m_groupRideMs < 500) return;
    m_groupRideMs = now;
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    bool ride = v && v->Driver() && v->Driver() != me && FindByPed(v->Driver());
    int car = ride ? GetVehicleRef(v) : -1;
    if (m_rideCar >= 0 && car != m_rideCar) {  // we got out (or into another car): ours get out too
        if (CVehicle* was = GetVehicle(m_rideCar))
            for (int h : m_riders)
                if (CPed* p = GetPed(h); p && p->InVehicle() && p->Vehicle() == was) Cmd(0x05CD).I(h).I(m_rideCar).Run();  // TASK_LEAVE_CAR
        m_riders.clear();
    }
    if (car != m_rideCar) m_rideSinceMs = now;
    m_rideCar = car;
    void* pd = ride && now - m_rideSinceMs >= 3000 ? me->PlayerData() : nullptr;
    // DE: player data +0x48 / +0x4C (1.0 +0x34 / +0x38) [INFERENCE for the m_bGroupNeverFollow bit 10: +0x48 bit 8 is
    // checked by ProcessGroupBehaviour]; group = ms_groups + 1184 * id, its 7 followers at +0x08 (the 8th slot, +0x40, is the
    // leader). Limitation: 1.0's CPedGroup::m_bMembersEnterLeadersVehicle is not located in DE: a script that forbids it
    // does not stop a follower here (only those on a follow task go in)
    if (!pd || (Field<uint32_t>(pd, 0x48) & (1u << 10))) return;
    uint32_t id = Field<uint32_t>(pd, 0x4C);
    if (id >= 8 || !Ref<uint8_t>(DE(CPedGroups_ms_activeGroups) + id)) return;
    uintptr_t group = DE(CPedGroups_ms_groups) + (uintptr_t)id * 1184;
    bool taken[8] = {};
    for (int i = 0; i < 7; ++i) {
        CPed* p = Ref<CPed*>(group + 0x08 + (uintptr_t)i * 8);
        if (!p || !IsPedValid(p) || p->IsPlayer() || p->Health() <= 0.0f || p->InVehicle() || EnteringCar(p) ||
            (p->GetPosition() - v->GetPosition()).Length() > 25.0f || !p->Intelligence())
            continue;
        bool follows = false;  // TASK_COMPLEX_FOLLOW_LEADER_IN_FORMATION, _ANY_MEANS, TASK_COMPLEX_GANG_FOLLOWER
        for (int type : {913, 923, 1207}) follows = follows || FindTask(p, type);
        if (!follows) continue;
        int seat = -1;
        for (int s = 0; s < v->MaxPassengers() && s < 8 && seat < 0; ++s)
            if (!taken[s] && !v->Passengers()[s] && !Peds::Instance().SeatClaimed(v, s)) seat = s;
        if (seat < 0) return;  // no seat left
        taken[seat] = true;
        int h = GetPedRef(p);
        Cmd(0x05CA).I(h).I(car).I(20000).I(seat).Run();  // TASK_ENTER_CAR_AS_PASSENGER
        if (std::find(m_riders.begin(), m_riders.end(), h) == m_riders.end()) m_riders.push_back(h);
        LOGI("Our follower %d gets in with us (seat %d): the other player drives", h, seat);
    }
}

// a person of this game on its way into that seat of v (a mission's TASK_ENTER_CAR_AS_PASSENGER with its seat)
static bool OwnPersonWants(CVehicle* v, int seat, CPed* me) {
    CPoolHeader* pool = PedPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* p = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
        if (p == me || p->IsPlayer() || !p->Intelligence()) continue;
        void* t = FindTask(p, 700);  // TASK_ENTER_CAR_AS_PASSENGER
        if (!t || Field<CVehicle*>(t, 0x18) != v) continue;  // CTaskComplexEnterCar::m_Car (DE +0x18)
        // m_TargetDoor (DE +0x24), else the door id the passenger ctor was given (+0x2C, a door only from 8: see Peds::Capture)
        int door = Field<int32_t>(t, 0x24) ? Field<int32_t>(t, 0x24) : Field<int32_t>(t, 0x2C) >= 8 ? Field<int32_t>(t, 0x2C) : 0;
        if (door && SeatOfTargetDoor(door) == seat) return true;
    }
    return false;
}

// A mission seats its people in the car of its CJ, and a player riding there beside the other one sat in one of those
// seats: "Sweet's Girl" puts the girl in seat 0 and Sweet in seat 1, "Drive-Thru" its three in 0, 1 and 2. The person
// could not get in, the mission waited (28.10: "нпс не садились, а выходили"). We move to a seat nobody claims, a person
// of the other game's mission (its copy) or of our own, or get out.
void Players::YieldClaimedSeat(CPlayerPed* me) {
    if (!me) return;
    uint64_t now = NowMs();
    if (now - m_yieldMs < 500) return;
    m_yieldMs = now;
    CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr;
    int mine = v && v->Driver() && FindByPed(v->Driver()) ? PassengerSeatOf(v, me) : -2;
    auto claimed = [&](int s) { return Peds::Instance().SeatClaimed(v, s) || OwnPersonWants(v, s, me); };
    if (mine < 0 || !claimed(mine)) return;
    int seat = -1;
    for (int s = std::min<int>(v->MaxPassengers(), 8) - 1; s >= 0 && seat < 0; --s)
        if (!v->Passengers()[s] && !claimed(s)) seat = s;
    CVector p = me->GetPosition();
    Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    if (seat >= 0) Cmd(0x0430).I(GetPedRef(me)).I(GetVehicleRef(v)).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
    LOGI("Our seat %d is the seat of the other game's person: %s", mine, seat >= 0 ? "moved over" : "out of the car");
}

void Players::KeepWalkSet(RemotePlayer& rp) {
    if (!rp.ped) return;
    uint64_t now = NowMs();
    if (now - rp.walkSetMs < 1000) return;
    rp.walkSetMs = now;
    // The copy walks with its owner's body (its stats, applied while it is processed), but only this game's player's walk
    // set is kept in memory: a fat or a muscular partner walked like a plain CJ on the other screen. Its set is asked for
    // too, once a second. DE: the float stats follow the 224 ints in the block (ids 21 STAT_FAT, 23 STAT_MUSCLE)
    if (rp.stats.size() == kStatsSize && game::de::Has(Id::CAnimManager_GetAnimationBlockIndex)) {
        constexpr size_t kFloats = kStatInts * 4;
        float fat = *(const float*)&rp.stats[kFloats + 21 * 4], muscle = *(const float*)&rp.stats[kFloats + 23 * 4];
        const char* block = fat > 500.0f && fat > muscle ? "fat" : muscle > 500.0f ? "muscular" : nullptr;
#ifdef __ANDROID__  // Android: GetAnimationBlockIndex returns the index, -1 when absent
        int b = block ? Call<int32_t>(DE(CAnimManager_GetAnimationBlockIndex), block) : -1;
        if (b >= 0) RequestModel(anim::kIfpBase + b, 2);
#else
        if (uintptr_t b = block ? Call<uintptr_t>(DE(CAnimManager_GetAnimationBlockIndex), block) : 0)
            RequestModel(anim::kIfpBase + (int)((b - anim::Blocks()) / 0x20), 2);
#endif
    }
    if (game::de::Has(Id::CPed_SetMoveAnim))
        game::Call<void>(DE(CPed_SetMoveAnim), rp.ped);
}


}  // namespace coop
