#include "entities/vehicle/Vehicles.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/lib/memory/Memory.h"
#include "shared/game/Script.h"

namespace coop {

using namespace game;
using game::script::Cmd;

Vehicles& Vehicles::Instance() {
    static Vehicles v;
    return v;
}

namespace {
struct Reg {
    Reg() { core::RegisterModule(&Vehicles::Instance()); }
} g_reg;

constexpr uint8_t STATUS_PHYSICS = 3, STATUS_WRECKED = 5;
constexpr uint8_t VEHICLE_CREATED_RANDOM = 1, VEHICLE_CREATED_MISSION = 2, VEHICLE_CREATED_PARKED = 3;
constexpr float kTrafficIn = 170.0f;   // owned vehicles closer than this to the partner are announced (> car spawn range)
constexpr float kTrafficOut = 220.0f;  // and dropped from the network beyond this
constexpr float kAirIn = 350.0f, kAirOut = 420.0f;
// The host's world loaded on a partner brings the host's saved cars (an Infernus in front of the house): both games had the
// same car, each networked its own and spawned the other's on top of it, and the two burned. For this long after the load
// the partner networks none of them on its own and the host's announcements adopt them, whatever made them.
constexpr uint64_t kWorldCarsMs = 8000;
bool Aircraft(CVehicle* v) {
    int type = v->VehicleSubClass();
    return type == VEHICLE_TYPE_HELI || type == VEHICLE_TYPE_PLANE || type == VEHICLE_TYPE_FHELI || type == VEHICLE_TYPE_FPLANE;
}

// DE: CVehicle::SetCreatedBy(v, by, raw = false) keeps the CCarCtrl counters right (map_vehicles.tsv)
#ifdef __ANDROID__  // inlined there (ProcessCommands400To499 0x53d246c): count out, set, count back in
void SetVehicleCreatedBy(CVehicle* v, uint8_t by) {
    Call<void>(DE(CCarCtrl_UpdateCarCount), v, (uint8_t)1);
    v->CreatedBy() = by;
    Call<void>(DE(CCarCtrl_UpdateCarCount), v, (uint8_t)0);
}
#else
void SetVehicleCreatedBy(CVehicle* v, uint8_t by) { Call<void>(DE(CVehicle_SetCreatedBy), v, (int)by, false); }
#endif

// A script of this game holds the car: its mission's list (CTheScripts::MissionCleanUp, 75 x {u8 type, i32 handle at +4},
// 1 a vehicle; DE: map_vehicles.tsv). Such a car stays a mission car here.
// Limitation: the car STORE_CAR_CHAR_IS_IN stored (1.0 StoreVehicleIndex) is not checked, no DE row yet.
bool ScriptHolds(CVehicle* v) {
    int h = GetVehicleRef(v);
    for (int i = 0; i < 75; ++i) {
        uintptr_t e = DE(CTheScripts_MissionCleanUp) + (uintptr_t)i * 8;
        if (Ref<uint8_t>(e) == 1 && Ref<int32_t>(e + 4) == h) return true;
    }
    return false;
}

bool HasPlayerInside(CVehicle* v) {
    if (v->Driver() && v->Driver()->IsPlayer()) return true;
    for (int i = 0; i < 8; ++i)
        if (v->Passengers()[i] && v->Passengers()[i]->IsPlayer()) return true;
    return false;
}

void SetVehicleMatrix(CVehicle* v, const CVector& pos, const Quat& q) {
    CMatrix* m = v->Matrix();
    if (!m) return;
    q.ToMatrix(*m);
    m->pos = pos;
    Call<void>(DE(CEntity_UpdateRwFrame), v);  // the matrix goes to the UE actor
}

constexpr int kDamageManager = 0x8A8, kBikeTyres = 0xB2C;  // CAutomobile::m_damageManager (float, then 20 bytes), CBike tyres (2 bytes)
constexpr int kTowing = 0x7A0, kBeingTowed = 0x7A8;           // CVehicle::m_pTowingVehicle, m_pVehicleBeingTowed

bool HasDamageManager(CVehicle* v) {  // CAutomobile and its subclasses
    int t = v->VehicleSubClass();
    return t <= VEHICLE_TYPE_PLANE || t == VEHICLE_TYPE_TRAILER;
}

// Shows the damage of the owner's vehicle: the parts are mended (vtable slot 57 Fix), then rebuilt from the damage state
// the way a loaded game does it (slot 58 SetupDamageAfterLoad: no debris flies off, the parts are gone or bent).
void ApplyDamage(CVehicle* v, const uint8_t (&damage)[20]) {
    uint8_t* dm = (uint8_t*)v + kDamageManager + 4;
    if (!memcmp(dm, damage, sizeof(damage))) return;
    CallVirtual<void>(v, 57);
    memcpy(dm, damage, sizeof(damage));
    CallVirtual<void>(v, 58);
}

// What a mod shop / pay'n'spray changes, and the body damage.
VehicleLook CaptureLook(CVehicle* v) {
    VehicleLook l;
    if (HasDamageManager(v)) memcpy(l.damage, (uint8_t*)v + kDamageManager + 4, sizeof(l.damage));
    if (v->VehicleSubClass() == VEHICLE_TYPE_BIKE) memcpy(l.bikeTyres, (uint8_t*)v + kBikeTyres, 2);
    memcpy(l.colors, v->Colors(), 4);
    memcpy(l.upgrades, v->Upgrades(), sizeof(l.upgrades));
    l.lock = (uint8_t)v->DoorLock();
    int pj = -1;
    Cmd(0x0988).I(GetVehicleRef(v)).Out(&pj).Run();  // GET_CURRENT_VEHICLE_PAINTJOB
    l.paintjob = (int8_t)pj;
    return l;
}

// DE: CAutomobile::PlaceOnRoadProperly (sub_141390280) reads the wheel lines of the car's collision model (CColModel +0x30
// data, +0x18 lines) and dereferences null while those are not streamed in (SanAndreas.exe+139031D: a far teleport, a partner
// reloaded far from home, any CREATE_CAR there, the game's own scripts and traffic too). Such a car stays where it was made.
using PlaceOnRoadFn = void (*)(void*);
PlaceOnRoadFn g_origPlaceOnRoad = nullptr;
void HookPlaceOnRoadProperly(void* car) {
    auto* col = Call<uint8_t*>(DE(CEntity_GetColModel), car);
    auto* data = col ? Field<uint8_t*>(col, 0x30) : nullptr;
    if (!data || !Field<void*>(data, 0x18)) {
        LOGD("PlaceOnRoadProperly skipped for model %d: collision lines not streamed", (int)Field<int16_t>(car, 0x3A));
        return;
    }
    g_origPlaceOnRoad(car);
}

// A mirror has the AI-driven status (STATUS_PHYSICS), so every physics step ran the AI's steering (it brakes and pulls the
// handbrake with no mission) against the network speed. Mirrors are driven by the network. (DE: CCarCtrl::SteerAICarWithPhysics
// is the call of the STATUS_PHYSICS case of ProcessControl.)
using SteerFn = int64_t (*)(CVehicle*);
SteerFn g_origSteerAI = nullptr;
int64_t HookSteerAICarWithPhysics(CVehicle* v) {
    if (Net().Online() && v)
        if (NetVehicle* nv = Vehicles::Instance().Find(v); nv && Vehicles::Instance().IsMirror(*nv)) return 0;
    return g_origSteerAI(v);
}

// The horn sounds for as long as the counter is up only in the player's own car; in any other car the audio plays a random
// honking pattern. A mirror honks while its owner's horn does, as the owner hears it: the tail of the original
// (PlayHorn) with "horn on" and the three state bytes it keeps (+266 on, +267 player, +268 pad).
using HornStateFn = char (*)(uint8_t*, void*);
HornStateFn g_origHornState = nullptr;
char HookGetHornState(uint8_t* audio, void* params) {
    if (Net().Online()) {
        auto* v = Field<CVehicle*>(params, 0x10);  // tVehicleParams::Vehicle
        if (NetVehicle* nv = Vehicles::Instance().Find(v);
            nv && Vehicles::Instance().IsMirror(*nv) && nv->hasState && (nv->state.flags & VehicleState::F_HORN)) {
            char r = Call<char>(DE(CAEVehicleAudioEntity_PlayHorn), audio, (uint8_t)1, (uint8_t)0, (uint8_t)0, params);
            audio[266] = 1;
            audio[267] = audio[268] = 0;
            return r;
        }
    }
    return g_origHornState(audio, params);
}
#ifdef __ANDROID__
// Android inlines GetHornState into ProcessVehicleSirenAlarmHorn (it has no caller of its own): a mirror's horn is played
// there the same way, the rest (siren, alarm) left to the original.
using SirenAlarmHornFn = void (*)(uint8_t*, void*);
SirenAlarmHornFn g_origSirenAlarmHorn = nullptr;
void HookSirenAlarmHorn(uint8_t* audio, void* params) {
    if (Net().Online()) {
        auto* v = Field<CVehicle*>(params, 0x10);  // cVehicleParams::Vehicle (GetHornState reads it there too)
        if (NetVehicle* nv = Vehicles::Instance().Find(v);
            nv && Vehicles::Instance().IsMirror(*nv) && nv->hasState && (nv->state.flags & VehicleState::F_HORN)) {
            Call<char>(DE(CAEVehicleAudioEntity_PlayHorn), audio, (uint8_t)1, (uint8_t)0, (uint8_t)0, params);
            audio[266] = 1;  // the state bytes the original stores after PlayHornOrSiren (+0x10A..+0x10C)
            audio[267] = audio[268] = 0;
            return;
        }
    }
    g_origSirenAlarmHorn(audio, params);
}
#endif

// A mirror's wheels are computed by this game's physics from a speed it is given each step, not driven: they read as spinning
// or locked and the car painted skidmarks all the time. A mirror's marks are its owner's wheels' (VehicleState::F_SKID).
// (DE: the id is vehicle + wheel index; CVehicle::AddSingleWheelParticles is the only caller.)
using SkidFn = int64_t (*)(int, float*, float, float, int, int64_t, float);
SkidFn g_origSkid = nullptr;
int64_t HookSkidmarkRegisterOne(int id, float* pos, float dirX, float dirY, int type, int64_t bloodState, float length) {
    if (Net().Online() && Vehicles::Instance().SkidmarkIsFake((uint32_t)id)) return 0;
    return g_origSkid(id, pos, dirX, dirY, type, bloodState, length);
}

// Every vehicle's sound (CAEVehicleAudioEntity::Service) takes a driver of ped type 0/1 for the player: the remote player's
// car turned this game's radio on and took over the player's engine sounds, and with both players driving the two cars
// fought over one radio. For its sound the remote driver is not a player.
using VehicleAudioFn = void (*)(uint8_t*);
VehicleAudioFn g_origVehicleAudio = nullptr;
void HookVehicleAudioService(uint8_t* audio) {
    auto* veh = Field<CVehicle*>(audio, 8);  // CAEAudioEntity::m_pEntity
    CPed* driver = veh ? veh->Driver() : nullptr;
    bool remote = driver && driver->PedType() <= PED_TYPE_PLAYER2 && driver != FindPlayerPed(0);
    int32_t saved = remote ? driver->PedType() : 0;
    if (remote) driver->PedType() = PED_TYPE_PLAYER_NETWORK;
    g_origVehicleAudio(audio);
    if (remote) driver->PedType() = saved;
}

// The parts a driver moves: tow hoist / forks (m_wMiscComponentAngle), the landing gear, a turret. Nothing ticks them on a
// vehicle without a player's status, so the owner's values stand here.
void ApplyParts(CVehicle* v, const VehicleState& st) {
    // only what this vehicle has as well (VehicleState::Capture's rules): a net id that meant another vehicle here wrote
    // a plane's gear or a tank's turret into a bike or a boat
    int type = v->VehicleSubClass(), model = v->ModelIndex();
    if ((st.extras & VehicleState::X_MISC) && HasDamageManager(v)) Field<uint16_t>(v, 0xBD4) = st.misc;
    if ((st.extras & VehicleState::X_GEAR) && type == VEHICLE_TYPE_PLANE) {
        v->PlaneGear() = st.gear;                          // CPlane gear position: 1 up, 0 down
        if (st.gear >= 1.0f) Field<uint8_t>(v, 0xD5C) = 1;         // gear state: 1 up, 2 down
        else if (st.gear == 0.0f) Field<uint8_t>(v, 0xD5C) = 2;
    }
    if ((st.extras & VehicleState::X_TURRET) && (model == 432 || model == 601 || model == 407)) {
        Field<float>(v, 0xCC8) = st.turretYaw;
        Field<float>(v, 0xCCC) = st.turretPitch;
    }
    if ((st.extras & VehicleState::X_BIKE) && (type == VEHICLE_TYPE_BIKE || type == VEHICLE_TYPE_BMX)) {
        Field<float>(v, 0x960) = Field<float>(v, 0x964) = st.lean;  // LeanAngle, DesiredLeanAngle (DE: 0x960, 0x964)
        Field<float>(v, 0x95C) = st.leanFwd;                          // LeanFwd (DE: 0x95C)
        if (type == VEHICLE_TYPE_BMX) Field<float>(v, 0xBB0) = (st.flags & VehicleState::F_SPRINT) ? 10.0f : 0.0f;  // DE: +0xBB0
    }
}
}  // namespace

bool VehicleLook::operator==(const VehicleLook& o) const {
    return !memcmp(colors, o.colors, 4) && !memcmp(upgrades, o.upgrades, sizeof(upgrades)) && paintjob == o.paintjob &&
           !memcmp(damage, o.damage, sizeof(damage)) && !memcmp(bikeTyres, o.bikeTyres, 2) && lock == o.lock;
}

bool IsSyncableVehicle(CVehicle* v) { return !v->IsTrain(); }

// Hydraulics of a car a remote player drives: its game keeps the wheel heights only while computing them from the right stick,
// so they are computed here from his stick (-128..128, as 1.0) the same way. A mirror has the mission-car status for which
// the hydraulic part of ProcessControl takes them from the special data (DE: 4 slots x 0x28 B, the 4 wheel heights at +0x18,
// slot index in the car at +0x6F7, flag bit 0x20000 at +0x5C0 = a hydraulic part is installed).
// Limitation: the stick-click "all wheels up" of 1.0 is not read (its DE getter is unknown).
void SetHydraulics(CVehicle* v, float lr, float ud) {
    if (!game::de::Has(game::de::Id::CVehicle_GetSpecialColModel) || !game::de::Has(game::de::Id::CVehicle_SpecialHydraulicWheels0)) return;
    if (v->VehicleSubClass() != VEHICLE_TYPE_AUTOMOBILE || !(Field<uint32_t>(v, 0x5C0) & 0x20000)) return;
    float jump = std::sqrt(ud * ud + lr * lr) * 1.5f / 128.0f, a = std::atan2(lr, ud) - 0.7853982f;
    float rr = std::cos(a) * jump, fr = std::sin(a) * jump;
    float wheel[4] = {std::max(0.0f, -rr), std::max(0.0f, -fr), std::max(0.0f, fr), std::max(0.0f, rr)};  // FL, RL, FR, RR
    int8_t slot = Field<int8_t>(v, 0x6F7);
    if (slot < 0 && jump > 0.0f && Call<char>(DE(CVehicle_GetSpecialColModel), v)) slot = Field<int8_t>(v, 0x6F7);
    if (slot >= 0 && slot < 4) memcpy(&Ref<float>(DE(CVehicle_SpecialHydraulicWheels0) + (uintptr_t)slot * 0x28), wheel, sizeof(wheel));
}

void Vehicles::OnInstallHooks() {
#ifdef __ANDROID__
    const game::de::Id need[] = {game::de::Id::CCarCtrl_UpdateCarCount, game::de::Id::CTheScripts_MissionCleanUp,
#else
    const game::de::Id need[] = {game::de::Id::CVehicle_SetCreatedBy, game::de::Id::CTheScripts_MissionCleanUp,
#endif
                                 game::de::Id::CEntity_UpdateRwFrame, game::de::Id::CWorld_FindGroundZFor3DCoord,
                                 game::de::Id::CCarCtrl_SteerAICarWithPhysics, game::de::Id::CAEVehicleAudioEntity_GetHornState,
                                 game::de::Id::CAEVehicleAudioEntity_PlayHorn, game::de::Id::CAEVehicleAudioEntity_Service,
                                 game::de::Id::CVehicle_GetSpecialColModel, game::de::Id::CVehicle_SpecialHydraulicWheels0,
                                 game::de::Id::CSkidmarks_RegisterOne, game::de::Id::CEntity_GetIsOnScreen,
                                 game::de::Id::CGarages_IsPointWithinHideOutGarage, game::de::Id::CPhysical_GetHasCollidedWith};
    for (auto id : need)
        if (!game::de::Has(id)) {
            LOGE("Vehicles: address row #%d unresolved: vehicle sync is off", (int)id);
            return;
        }
    if (game::de::Has(game::de::Id::CAutomobile_PlaceOnRoadProperly) && game::de::Has(game::de::Id::CEntity_GetColModel))
        mem::HookFn(DE(CAutomobile_PlaceOnRoadProperly), &HookPlaceOnRoadProperly, &g_origPlaceOnRoad, "CAutomobile::PlaceOnRoadProperly");
    m_hooked = true;
    mem::HookFn(DE(CCarCtrl_SteerAICarWithPhysics), &HookSteerAICarWithPhysics, &g_origSteerAI, "CCarCtrl::SteerAICarWithPhysics");
#ifdef __ANDROID__
    mem::HookFn(DE(CAEVehicleAudioEntity_ProcessVehicleSirenAlarmHorn), &HookSirenAlarmHorn, &g_origSirenAlarmHorn, "CAEVehicleAudioEntity::ProcessVehicleSirenAlarmHorn");
#else
    mem::HookFn(DE(CAEVehicleAudioEntity_GetHornState), &HookGetHornState, &g_origHornState, "CAEVehicleAudioEntity::GetHornState");
#endif
    mem::HookFn(DE(CAEVehicleAudioEntity_Service), &HookVehicleAudioService, &g_origVehicleAudio, "CAEVehicleAudioEntity::Service");
    mem::HookFn(DE(CSkidmarks_RegisterOne), &HookSkidmarkRegisterOne, &g_origSkid, "CSkidmarks::RegisterOne");
    Net().SetHandler(proto::G_VEH_CREATE, [](uint8_t from, Reader& r) { Instance().HandleCreate(from, r); });
    Net().SetHandler(proto::G_VEH_REMOVE, [](uint8_t from, Reader& r) { Instance().HandleRemove(from, r); });
    Net().SetHandler(proto::G_VEH_SYNC, [](uint8_t from, Reader& r) { Instance().HandleSync(from, r); });
    Net().SetHandler(proto::G_VEH_OWNER, [](uint8_t from, Reader& r) { Instance().HandleOwner(from, r); });
    Net().SetHandler(proto::G_VEH_STATUS, [](uint8_t from, Reader& r) { Instance().HandleStatus(from, r); });
    Net().SetHandler(proto::G_VEH_SCRIPT_FREE, [](uint8_t from, Reader& r) { Instance().HandleScriptFree(from, r); });
    Net().SetHandler(proto::G_VEH_CLEAR, [](uint8_t from, Reader& r) { Instance().HandleClear(from, r); });
    Net().SetHandler(proto::G_PLAYER_DRIVER, [](uint8_t from, Reader& r) { Instance().HandleDriver(from, r); });
    Net().SetHandler(proto::G_PLAYER_PASSENGER, [](uint8_t from, Reader& r) { Instance().HandlePassenger(from, r); });
}

NetVehicle* Vehicles::Find(uint16_t netId) {
    auto it = m_byId.find(netId);
    return it == m_byId.end() ? nullptr : &it->second;
}

NetVehicle* Vehicles::Find(CVehicle* v) {
    auto it = m_byPtr.find(v);
    return it == m_byPtr.end() ? nullptr : Find(it->second);
}

bool Vehicles::IsMirror(const NetVehicle& nv) const { return nv.owner != Net().MyId(); }

bool Vehicles::SkidmarkIsFake(uint32_t id) const {
    for (auto& [v, netId] : m_byPtr)
        if ((uint32_t)(id - (uint32_t)(uintptr_t)v) < 4) {  // 4 wheels at most
            auto it = m_byId.find(netId);
            return it != m_byId.end() && IsMirror(it->second) && !(it->second.hasState && (it->second.state.extras & VehicleState::X_SKID));
        }
    return false;
}

NetVehicle* Vehicles::EnsureNetworked(CVehicle* v) {
    // a train is the Trains module's (CREATE_CAR made a train off its rails in the other game)
    if (!m_hooked || !v || !IsVehicleValid(v) || !IsSyncableVehicle(v)) return nullptr;
    if (NetVehicle* nv = Find(v)) return nv;
    if (!Net().Online()) return nullptr;
    uint16_t id;
    do {
        id = (uint16_t)(((Net().MyId() + 1) << 12) | (m_nextId++ & 0x0FFF));
    } while (m_byId.count(id));
    NetVehicle& nv = m_byId[id];
    nv.netId = id;
    nv.veh = v;
    nv.handle = GetVehicleRef(v);
    nv.owner = Net().MyId();
    nv.model = v->ModelIndex();
    nv.lastChangeMs = NowMs();
    m_byPtr[v] = id;
    Announce(nv);
    LOGI("Vehicle %04X (model %d) is now networked", id, nv.model);
    return &nv;
}

VehicleSpawn Vehicles::SpawnOf(const NetVehicle& nv) const {
    CVehicle* v = nv.veh;
    VehicleSpawn sp;
    sp.netId = nv.netId;
    sp.model = nv.model;
    sp.owner = nv.owner;
    sp.pos = v->GetPosition();
    if (CMatrix* m = v->Matrix()) sp.rot = Quat::FromMatrix(*m);
    memcpy(sp.colors, v->Colors(), 4);
    sp.health = v->Health();
    sp.area = TrueArea(v);
    sp.lockState = (uint8_t)v->DoorLock();
    sp.script = nv.createdByUs ? nv.script : v->CreatedBy() == VEHICLE_CREATED_MISSION;
    sp.owned = (v->VehicleFlagsLo() & (1u << 17)) != 0;  // CVehicle::bHasBeenOwnedByPlayer (DE: bit 17 of VehicleFlagsLo)
    sp.extras[0] = Field<int8_t>(v, 0x680), sp.extras[1] = Field<int8_t>(v, 0x681);  // CVehicle::m_anExtras (DE: +0x680/+0x681)
    return sp;
}

void Vehicles::Announce(const NetVehicle& nv) {
    Writer w(proto::G_VEH_CREATE);
    SpawnOf(nv).Write(w);
    Net().Send(proto::CH_RELIABLE, w);
}

void Vehicles::Reannounce() {
    for (auto& [id, nv] : m_byId)
        if (!IsMirror(nv) && IsVehicleValid(nv.veh)) {
            Announce(nv);
            SendLook(nv);
        }
}

void Vehicles::SendLook(NetVehicle& nv) {
    nv.look = CaptureLook(nv.veh);
    nv.hasLook = true;
    Writer w(proto::G_VEH_STATUS);
    w.U16(nv.netId);
    w.Raw(nv.look.colors, 4);
    for (int16_t u : nv.look.upgrades) w.I16(u);
    w.I8(nv.look.paintjob);
    w.Raw(nv.look.damage, sizeof(nv.look.damage));
    w.Raw(nv.look.bikeTyres, 2);
    w.U8(nv.look.lock);
    Net().Send(proto::CH_RELIABLE, w);
}

void Vehicles::HandleStatus(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    VehicleLook l;
    r.Raw(l.colors, 4);
    for (int16_t& u : l.upgrades) u = r.I16();
    l.paintjob = r.I8();
    r.Raw(l.damage, sizeof(l.damage));
    r.Raw(l.bikeTyres, 2);
    l.lock = r.U8();
    NetVehicle* nv = Find(id);
    if (!r.Ok() || !nv || nv->owner != from) return;
    nv->look = l;
    nv->hasLook = true;
}

// mod shop work done in the owner's game: same parts (models streamed in first), paintjob, colours
void Vehicles::ApplyLook(NetVehicle& nv) {
    CVehicle* v = nv.veh;
    memcpy(v->Colors(), nv.look.colors, 4);
    int h = nv.handle;
    for (int slot = 0; slot < 15; ++slot) {
        int16_t want = nv.look.upgrades[slot], have = (int16_t)v->Upgrades()[slot];
        if (want == have) continue;
        if (have >= 0) Cmd(0x06E8).I(h).I(have).Run();  // REMOVE_VEHICLE_MOD
        // a part of a mod this game lacks crashes the streamer
        if (want < 0 || !IsValidModel(want)) continue;
        Cmd(0x06E9).I(want).Run();                  // REQUEST_VEHICLE_MOD
        if (!Cmd(0x06EA).I(want).Run()) continue;   // HAS_VEHICLE_MOD_LOADED: try again next frame
        int dummy = 0;
        Cmd(0x06E7).I(h).I(want).Out(&dummy).Run();  // ADD_VEHICLE_MOD
    }
    int pj = -1;
    Cmd(0x0988).I(h).Out(&pj).Run();  // GET_CURRENT_VEHICLE_PAINTJOB
    // CVehicle::SetRemap reads the model's four paintjobs at that index, unchecked
    if (nv.look.paintjob >= 0 && nv.look.paintjob < 4 && pj != nv.look.paintjob)
        Cmd(0x06ED).I(h).I(nv.look.paintjob).Run();  // GIVE_VEHICLE_PAINTJOB
    // the lock it had when it became known stayed: a mission car locked then held the partner who got in, after the
    // mission it was opened only in the owner's game; same rule as at the spawn
    // against the owner's damage last shown, not the live state: the rebuild itself rewrites some of it (a door that
    // cannot be damaged, CAutomobile::SetDoorDamage), and the copy was rebuilt twice a second with parts falling each time
    if (HasDamageManager(v) && (nv.damageOn != v || memcmp(nv.damageShown, nv.look.damage, sizeof(nv.damageShown)))) {
        ApplyDamage(v, nv.look.damage);
        memcpy(nv.damageShown, nv.look.damage, sizeof(nv.damageShown));
        nv.damageOn = v;
    } else if (v->VehicleSubClass() == VEHICLE_TYPE_BIKE) memcpy((uint8_t*)v + kBikeTyres, nv.look.bikeTyres, 2);
    v->DoorLock() = nv.look.lock == 2 && !nv.script ? 1 : nv.look.lock;
}

void Vehicles::TakeOwnership(NetVehicle& nv) {
    if (nv.owner == Net().MyId()) return;
    nv.owner = Net().MyId();
    nv.hasState = false;
    nv.lastChangeMs = NowMs();
    nv.damageOn = nullptr;  // a mirror again later: its owner's damage is rebuilt anew
    Release(nv);
    Writer w(proto::G_VEH_OWNER);
    w.U16(nv.netId);
    w.U8(nv.owner);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Took ownership of vehicle %04X", nv.netId);
}

CVehicle* Vehicles::FindAdoptable(uint16_t model, const CVector& pos) {
    CPoolHeader* pool = VehiclePool();
    if (!pool) return nullptr;
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* best = nullptr;
    float bestD = 3.0f;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        if (v->ModelIndex() != model || m_byPtr.count(v)) continue;
        if (me && me->InVehicle() && me->Vehicle() == v) continue;
        // only a car generator's (CCarGenerator::DoInternalProcessing makes them PARKED): both games have it at the same
        // spot. A script's car stays its own, and traffic/trainer (RANDOM) is only a look-alike. Just after a partner loaded
        // the host's world, any car of it (the save's) is the host's one too.
        bool worldCar = !Net().IsHost() && NowMs() - m_worldAt < kWorldCarsMs;
        if (v->CreatedBy() != VEHICLE_CREATED_PARKED && !worldCar) continue;
        // a parked car both games have (a car generator's): one with people in it or on the move is this game's traffic,
        // its driver kept driving it against the copy's states
        if (v->Driver() || v->NumPassengers() || v->MoveSpeed().Length() > 0.01f) continue;
        float d = (v->GetPosition() - pos).Length();
        if (d < bestD) {
            bestD = d;
            best = v;
        }
    }
    return best;
}
static bool FreeRandomCar() {
    CPoolHeader* pool = VehiclePool();
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* far = nullptr;
    float farD = 0.0f;
    for (int i = 0; pool && me && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        if (v->CreatedBy() != VEHICLE_CREATED_RANDOM || v->Driver() || v->NumPassengers() || Vehicles::Instance().Find(v) ||
            v->IsTrain() || Call<bool>(DE(CEntity_GetIsOnScreen), v))
            continue;
        if (float d = (v->GetPosition() - me->GetPosition()).Length(); d > farD) farD = d, far = v;
    }
    if (!far) return false;
    LOGD("Vehicle pool full: our empty car %.0f m away makes room for a copy", farD);
    Cmd(0x00A6).I(GetVehicleRef(far)).Run();  // DELETE_CAR
    return true;
}


CVehicle* Vehicles::SpawnMirror(const VehicleSpawn& sp) {
    static std::map<int, uint64_t> since;  // model -> when its mirror first waited for it
    if (!IsModelLoaded(sp.model)) {
        // streamed in the background, CreateMirror is retried every frame. DE: a big model (a Rhino) stays in load status 3
        // until the blocking loader finishes the read that is already in flight, so after 1 s it is finished that way.
        uint64_t& t = since.try_emplace(sp.model, NowMs()).first->second;
        if (NowMs() - t < 1000) {
            RequestCopyModel(sp.model, sp.script);
            return nullptr;
        }
        if (!LoadModelNow(sp.model)) return nullptr;
    }
    since.erase(sp.model);
    if (!HasRoom(VehiclePool(), kKeepVehicles, "vehicle") && !FreeRandomCar()) return nullptr;
    auto* comps = (int8_t*)DE(CVehicleModelInfo_ms_compsToUse);
    if (comps) {
        for (int i = 0; i < 2; ++i) comps[i] = sp.extras[i] >= -1 && sp.extras[i] <= 5 ? sp.extras[i] : -2;
    }
    std::vector<uint16_t> ours;
    for (auto& [id, nv] : m_byId)
        if (!IsMirror(nv) && Alive(nv)) ours.push_back(id);
    int handle = -1;
    Cmd(0x00A5).I(sp.model).F(sp.pos.x).F(sp.pos.y).F(sp.pos.z).Out(&handle).Run();  // CREATE_CAR
    if (comps) comps[0] = comps[1] = -2;
    for (uint16_t id : ours)
        if (NetVehicle* nv = Find(id); nv && !Alive(*nv)) nv->gaveWay = true;
    CVehicle* v = GetVehicle(handle);
    if (!v) return nullptr;
    // CREATE_CAR marks the car as held by a script (flag bit 3 of +0x670, cleared by MARK_CAR_AS_NO_LONGER_NEEDED, DE
    // sub_1410E6120), and a tow truck or a tractor never hooks such a car; a mission's car stays so, as in its owner's game
    if (!sp.script) v->VehicleFlagsLo() &= ~8u;
    if (!sp.script && !sp.owned) v->VehicleFlagsLo() &= ~(1u << 17);  // DE: bHasBeenOwnedByPlayer (bit 17 of +0x670)
    SetVehicleMatrix(v, sp.pos, sp.rot);
    memcpy(v->Colors(), sp.colors, 4);
    v->Health() = sp.health;
    v->AreaCode() = sp.area;
    // a random car locked there does not lock the other player out; a mission's locked car stays shut for him too
    v->DoorLock() = sp.lockState == 2 && !sp.script ? 1 : sp.lockState;
    static uint64_t toldMs = 0;
    if (CPlayerPed* me = FindPlayerPed(0); me && NowMs() - toldMs > 10000 && Call<bool>(DE(CEntity_GetIsOnScreen), v)) {
        if (float d = (sp.pos - me->GetPosition()).Length(); d < 25.0f) {
            toldMs = NowMs();
            LOGI("A copy of the other game's car (model %d) appeared %.0f m away in view", sp.model, d);
        }
    }
    return v;
}

void Vehicles::HandleCreate(uint8_t from, Reader& r) {
    VehicleSpawn sp;
    if (!sp.Read(r) || from == Net().MyId()) return;
    if (!core::IsPlayerReady()) return;
    if (NetVehicle* existing = Find(sp.netId)) {
        // announced again: its owner may have changed. Not a car of ours or another model: the id came twice (a game
        // that started over counts its ids from the start), and it handed our car to the other player.
        if (IsMirror(*existing) && existing->model == sp.model) existing->owner = sp.owner;
        return;
    }
    if (!IsVehicleModel(sp.model)) {
        LOGW("Vehicle %04X has an unknown model %d", sp.netId, sp.model);
        return;
    }
    if (CreateMirror(sp)) m_pending.erase(sp.netId);
    else m_pending[sp.netId] = sp;
}
// a player rides in it, or it is a script's (a mission's blips and gunners go by its copy): shown wherever it is
static bool ShownAnywhere(uint16_t netId, bool script) {
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.hasState && rp.mode != RemotePlayer::Mode::OnFoot && rp.vehNetId == netId) return true;
    return script;
}

bool OwnSchool();


bool Vehicles::CreateMirror(const VehicleSpawn& sp) {
    if (Find(sp.netId)) return true;  // announced again meanwhile and made already
    if (!ShownAnywhere(sp.netId, sp.script) && FarFromUs(sp.pos, sp.area, kTrafficIn)) return false;  // waits in m_pending
    bool adopted = false;
    CVehicle* v = FindAdoptable(sp.model, sp.pos);
    if (v) {
        adopted = true;
        SetVehicleMatrix(v, sp.pos, sp.rot);
        memcpy(v->Colors(), sp.colors, 4);  // the same parked car can have other random colours here
        v->Health() = sp.health;
    } else {
        v = SpawnMirror(sp);
    }
    if (!v) return false;
    NetVehicle& nv = m_byId[sp.netId];
    nv.netId = sp.netId;
    nv.veh = v;
    nv.handle = GetVehicleRef(v);
    nv.owner = sp.owner;
    nv.model = sp.model;
    nv.createdByUs = !adopted;
    nv.script = sp.script;
    if (adopted) Protect(nv);
    SetApart(nv, nv.script && OwnSchool());  // now: a frame of it inside our lesson's car is enough
    m_byPtr[v] = sp.netId;
    LOGI("Vehicle %04X (model %d) %s for player %d", sp.netId, sp.model, adopted ? "adopted" : "created", sp.owner);
    return true;
}

void Vehicles::Forget(uint16_t netId, bool deleteVehicle) {
    auto it = m_byId.find(netId);
    if (it == m_byId.end()) return;
    NetVehicle& nv = it->second;
    if (deleteVehicle && nv.veh && IsVehicleValid(nv.veh)) {
        // a deleted car takes its occupants along: the other player's character gets out first
        for (auto& [id, rp] : Players::Instance().All())
            if (rp.ped && IsPedValid(rp.ped) && rp.ped->InVehicle() && rp.ped->Vehicle() == nv.veh) {
                WarpRemoteFromCar(rp, rp.ped->GetPosition());
            }
        Cmd(0x00A6).I(GetVehicleRef(nv.veh)).Run();  // DELETE_CAR
    }
    m_byPtr.erase(nv.veh);
    m_byId.erase(it);
}

// A mirror is the other game's car: this game's population and scripts leave it alone (a car of the population taken
// over by the other player was deleted here as soon as this player got far, with the other player's character in it).
void Vehicles::Protect(NetVehicle& nv) {
    CVehicle* v = nv.veh;
    if (!IsVehicleValid(v) || v->CreatedBy() == VEHICLE_CREATED_MISSION) return;
    if (!nv.createdByUs && !nv.origBy) nv.origBy = v->CreatedBy();
    SetVehicleCreatedBy(v, VEHICLE_CREATED_MISSION);
}

// Ours again: what it was in this game before, and a mirror spawned here an ordinary car (a script's car of the other
// game stays a mission car: dropping it here would make the owner drop it in the middle of its mission)
void Vehicles::Release(NetVehicle& nv) {
    CVehicle* v = nv.veh;
    if (IsVehicleValid(v)) {
        SetApart(nv, false);
        if (nv.noCollision || nv.rideNoCollision) v->Flags() |= 1u;  // CEntity::m_bUsesCollision
    }
    nv.noCollision = nv.rideNoCollision = false;
    if (nv.crashProofHere && IsVehicleValid(v)) v->PhysicalFlags() &= ~CPhysical::PF_COLLISION_PROOF;
    nv.crashProofHere = false;
    uint8_t by = nv.createdByUs ? (nv.script ? VEHICLE_CREATED_MISSION : VEHICLE_CREATED_RANDOM) : nv.origBy;
    if (IsVehicleValid(v) && by && v->CreatedBy() != by && !ScriptHolds(v)) SetVehicleCreatedBy(v, by);
    nv.origBy = 0;
}

// Both players at one school: each game's script puts its lesson's car on one spot, and the copy of the other game's
// stood inside it. The two threw each other about, burnt or blew up, or the lesson failed. While our player
// is at a school a car the other game's script holds is not here: not drawn and touched by nothing, so its cones stay up
// for the lesson here too. With no collision it has no gravity either (CPhysical::ApplyGravity): the states carry it.
void Vehicles::SetApart(NetVehicle& nv, bool on) {
    if (on == nv.apart) return;
    nv.apart = on;
    if (on) nv.veh->Flags() &= ~0x81u;  // CEntity: m_bUsesCollision, m_bIsVisible
    else nv.veh->Flags() |= nv.noCollision ? 0x80u : 0x81u;
    LOGI("Vehicle %04X (model %d) of the other game's school: %s", nv.netId, nv.model, on ? "not here for our lesson" : "back");
}

// A car of the other game this player took, left by the door that player went in at: that game keeps its own instance for
// its player's way out (KeepCarWhileInside). Let go here it was two cars: that game announced its instance on top of ours as
// soon as we stood by it (found 04.11).
static bool ByTheirDoor(CVehicle* v) {
    CVector p = v->GetPosition();
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.hasState && rp.state.area != 0 && rp.streetPos.x != 0.0f && TrueArea(v) == 0 && (rp.streetPos - p).Length() < kTrafficOut)
            return true;
    return false;
}

// The owner let the vehicle go: a mirror spawned here goes too (unless this player sits in it), an instance this game had
// before (adopted, or ours until the other player took it) is this game's again, a script's car its script's.
void Vehicles::Drop(uint16_t netId) {
    NetVehicle* nv = Find(netId);
    if (!nv) return;
    CPlayerPed* me = FindPlayerPed(0);
    bool inside = me && me->InVehicle() && me->Vehicle() == nv->veh;
    bool gone = nv->createdByUs && !inside;
    if (!gone) Release(*nv);
    Forget(netId, gone);
}

std::vector<uint16_t> Vehicles::ClearMirrors(const CVector& at, float radius) {
    std::vector<uint16_t> ids;
    radius = std::min(radius, 60.0f);
    for (auto& [id, nv] : m_byId) {
        CVehicle* v = nv.veh;
        if (!IsMirror(nv) || nv.script || !IsVehicleValid(v) || v->Driver() || ScriptHolds(v)) continue;
        bool empty = true;
        for (int i = 0; i < 8; ++i) empty = empty && !v->Passengers()[i];
        CVector p = v->GetPosition(), d = p - at;
        if (empty && d.x * d.x + d.y * d.y < radius * radius && !Call<bool>(DE(CGarages_IsPointWithinHideOutGarage), &p))
            ids.push_back(id);
    }
    for (uint16_t id : ids) Forget(id, true);
    return ids;
}

// the owner's side of ClearMirrors: what the host's copy no longer has goes here too, as the area's ordinary cars went
void Vehicles::HandleClear(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    for (uint8_t i = 0; i < n && r.Ok() && from == Net().HostId(); ++i) {
        uint16_t id = r.U16();
        NetVehicle* nv = r.Ok() ? Find(id) : nullptr;
        if (!nv || IsMirror(*nv) || !IsVehicleValid(nv->veh)) continue;
        if (nv->veh->Driver() || HasPlayerInside(nv->veh)) {  // got in meanwhile: the host gets its copy back
            Announce(*nv);
            continue;
        }
        LOGI("Vehicle %04X (model %d) cleared away by the host's mission", id, nv->model);
        Cmd(0x00A6).I(nv->handle).Run();  // DELETE_CAR: its removal goes out with the other vanished ones (Update)
    }
}

void Vehicles::ForgetOwnedBy(uint8_t owner) {
    std::vector<uint16_t> ids;
    for (auto& [vid, nv] : m_byId)
        if (nv.owner == owner) ids.push_back(vid);
    for (auto it = m_pending.begin(); it != m_pending.end();) it = it->second.owner == owner ? m_pending.erase(it) : std::next(it);
    for (uint16_t vid : ids) Drop(vid);
}
bool Vehicles::KeepsWhenDeleted(const NetVehicle& nv) const {
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = nv.veh;
    if (!me || !IsMirror(nv) || !IsVehicleValid(v) || nv.script || v->Status() == STATUS_WRECKED || ScriptHolds(v)) return false;
    if (!Net().IsHost() && HostMissionRecent(0)) return false;
    int type = v->VehicleSubClass();
    bool aircraft = type == VEHICLE_TYPE_HELI || type == VEHICLE_TYPE_PLANE || type == VEHICLE_TYPE_FHELI || type == VEHICLE_TYPE_FPLANE;
    constexpr float kNear = 80.0f;
    if (aircraft || type == VEHICLE_TYPE_TRAIN || v->AreaCode() != me->AreaCode() || (v->GetPosition() - me->GetPosition()).Length() >= kNear)
        return false;
    // One game keeps it: the host's if its player is by it, between the others the lowest id's (as HandleOwner), the rest
    // get its announcement. Each of three games by a car kept it and announced it as its own, their copies on one spot (08.11).
    for (auto& [id, rp] : Players::Instance().All())
        if (id != nv.owner && !Net().IsHost() && (id == Net().HostId() || id < Net().MyId()) && rp.hasState &&
            NowMs() - rp.stateRecvMs < 1500 && rp.state.area == v->AreaCode() && (rp.state.pos - v->GetPosition()).Length() < kNear)
            return false;
    return true;
}

void Vehicles::TakeOver(NetVehicle& nv, uint8_t from) {
    CVehicle* v = nv.veh;
    int h = nv.handle;
    uint16_t id = nv.netId;
    Release(nv);
    if (!ScriptHolds(v)) SetVehicleCreatedBy(v, VEHICLE_CREATED_RANDOM);
    if (CPed* driver = v->Driver(); driver && !driver->IsPlayer() && !Players::Instance().FindByPed(driver)) {
        Cmd(0x00A8).I(h).Run();           // CAR_WANDER_RANDOMLY
        Cmd(0x00AE).I(h).F(16.0f).Run();  // SET_CAR_CRUISE_SPEED
    }
    Writer w(proto::G_VEH_OWNER);
    w.U16(id);
    w.U8(Net().MyId());
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Vehicle %04X (model %d): taken over from %s", id, nv.model, Net().PeerName(from).c_str());
}


void Vehicles::HandleRemove(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    bool gaveWay = r.U8() != 0;  // the copy of another game's car took its spot there (SpawnMirror): that car stands here
    if (!r.Ok()) return;
    m_pending.erase(id);
    NetVehicle* nv = Find(id);
    if (!nv || nv->owner != from) return;
    CPlayerPed* me = FindPlayerPed(0);
    if (CVehicle* v = nv->veh; IsVehicleValid(v) && !(me && me->InVehicle() && me->Vehicle() == v) && !ScriptHolds(v)) {
        CVector p = v->GetPosition();
        if (Call<bool>(DE(CGarages_IsPointWithinHideOutGarage), &p)) {
            LOGI("Vehicle %04X (model %d): its owner put it away in a garage: gone here too", id, nv->model);
            return Forget(id, true);
        }
    }
    if (gaveWay) LOGI("Vehicle %04X (model %d): it gave way to the copy of another player's car there: gone", id, nv->model);
    else if (KeepsWhenDeleted(*nv)) {
        LOGI("Vehicle %04X (model %d): its owner deleted it by us: kept", id, nv->model);
        return TakeOver(*nv, from);
    }
    if (me && IsVehicleValid(nv->veh) && me->InVehicle() && me->Vehicle() == nv->veh && nv->veh->Driver() != me) {
        CVector p = nv->veh->GetPosition();
        if (const RemotePlayer* rp = Players::Instance().Get(from); rp && rp->hasState && (rp->state.pos - p).Length() < 100.0f)
            p = rp->state.pos + CVector{1.0f, 0.0f, 0.0f};
        Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD (feet)
        LOGI("Vehicle %04X: its owner deleted it with us inside: out by its player", id);
    }
    Drop(id);
}
void Vehicles::HandleSync(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    VehicleState st;
    if (!st.Read(r)) return;
    ApplyDriverState(from, id, st);
}

void Vehicles::ApplyDriverState(uint8_t from, uint16_t netId, const VehicleState& st) {
    NetVehicle* nv = Find(netId);
    if (auto it = nv ? m_pending.end() : m_pending.find(netId); it != m_pending.end() && it->second.owner == from)
        it->second.pos = st.pos, it->second.rot = st.rot;  // held back by FarFromUs: it comes where it is then
    if (!nv || nv->owner != from) return;
    if (nv->hasState && (int32_t)(st.time - nv->lastTime) < 0) return;
    nv->lastTime = st.time;
    nv->state = st;
    nv->hasState = true;
    nv->recvMs = NowMs();
}

// Our player out of the driver's seat of a vehicle another player drives: beside him if there is room.
void Vehicles::GiveWay(NetVehicle& nv) {
    CPlayerPed* me = FindPlayerPed(0);
    int h = GetPedRef(me);
    CVector p = me->GetPosition();
    Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    if (SeatOrAny(nv.veh, 0) == 0 && !nv.veh->Passengers()[0])
        Cmd(0x0430).I(h).I(nv.handle).I(0).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
}

void Vehicles::HandleOwner(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t owner = r.U8();
    if (!r.Ok()) return;
    NetVehicle* nv = Find(id);
    if (auto it = nv ? m_pending.end() : m_pending.find(id); it != m_pending.end()) it->second.owner = owner;
    if (!nv) return;
    CPlayerPed* me = FindPlayerPed(0);
    bool iDrive = me && nv->veh && me->InVehicle() && me->Vehicle() == nv->veh && nv->veh->Driver() == me;
    if (iDrive && owner != Net().MyId()) {
        bool theyKeep = from == owner && !Net().IsHost() && (owner == Net().HostId() || owner < Net().MyId());
        if (!theyKeep) {
            // we are driving it right now: keep ownership, tell the others again
            Writer w(proto::G_VEH_OWNER);
            w.U16(id);
            w.U8(Net().MyId());
            Net().Send(proto::CH_RELIABLE, w);
            return;
        }
        // It drives it too, in its game (both took the seat at once, or it pulled us out and our game never saw it).
        // The lower id keeps it (the host); our player gives way and sits beside it if there is room.
        GiveWay(*nv);
        LOGI("Vehicle %04X: player %d drives it as well, ours gives way", id, owner);
    }
    bool wasMine = nv->owner == Net().MyId();
    nv->owner = owner;
    nv->hasState = false;
    if (owner == Net().MyId()) {
        Release(*nv);
    } else if (wasMine) {
        nv->heldHere = IsVehicleValid(nv->veh) && ScriptHolds(nv->veh);
        Protect(*nv);
    }
}

// The script that held this car here let go (its mission ended): the owner's copy, kept a mission car for it, is an
// ordinary car again (else it never went away and stood twice when announced again)
void Vehicles::HandleScriptFree(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    NetVehicle* nv = r.Ok() ? Find(id) : nullptr;
    if (!nv || IsMirror(*nv) || !IsVehicleValid(nv->veh)) return;
    nv->script = false;
    if (nv->createdByUs && nv->veh->CreatedBy() == VEHICLE_CREATED_MISSION && !ScriptHolds(nv->veh))
        SetVehicleCreatedBy(nv->veh, VEHICLE_CREATED_RANDOM);
}

void Vehicles::ApplyMirror(NetVehicle& nv, float dt) {
    if (!nv.hasState) return;
    CVehicle* v = nv.veh;
    const VehicleState& st = nv.state;
    CPlayerPed* me = FindPlayerPed(0);

    if (nv.heldHere && !ScriptHolds(v)) {  // the script here let go of it (its mission ended): the owner may drop it
        nv.heldHere = false;
        Writer w(proto::G_VEH_SCRIPT_FREE);
        w.U16(nv.netId);
        Net().Send(proto::CH_RELIABLE, w);
    }
    if (v->CreatedBy() != VEHICLE_CREATED_MISSION) Protect(nv);  // a script let it go meanwhile (its mission ended)
    // A crash dents and burns a car in its owner's game. Here one heavy hit blew the copy up at once, its people died
    // here with it, and the wreck stayed while the car drove on.
    if (!(v->PhysicalFlags() & CPhysical::PF_COLLISION_PROOF)) {
        v->PhysicalFlags() |= CPhysical::PF_COLLISION_PROOF;
        nv.crashProofHere = true;
    }
    // burnt out: only where it lies is followed. Each game's blast throws the wreck its own way
    bool wreck = v->Status() == STATUS_WRECKED;
    if (!wreck && (st.flags & VehicleState::F_WRECKED)) {
        Cmd(0x020B).I(nv.handle).Run();  // EXPLODE_CAR: it blew up in the owner's game
        return;
    }
    // "Robbing Uncle Sam" loads its van through a hollow object in the van's place, the van's collision off and the van
    // frozen (FAKE_MULE_COL). The object's copy stood solid inside a copy that still collided and pushed it away, the boxes
    // on it left in the air where the van really was (04.11).
    if (bool off = (st.flags & VehicleState::F_NO_COLLISION) != 0; off != nv.noCollision) {
        nv.noCollision = off;
        if (off) v->Flags() &= ~1u;  // CEntity::m_bUsesCollision
        else if (!nv.apart && !nv.rideNoCollision) v->Flags() |= 1u;
    }
    // towed in its owner's game: hooked here to the copy of its tower too. A tow truck or a tractor hooks a car only by
    // its driver's pad; linked, the two stop colliding and the hoist holds it up
    CVehicle* tower = nullptr;
    if (!wreck && (st.extras & VehicleState::X_TOW))
        if (NetVehicle* tn = Find(st.tower); tn && tn->veh != v && IsVehicleValid(tn->veh)) tower = tn->veh;
#ifdef __ANDROID__
    constexpr int kSetTowLink = 68;  // Android _ZTV11CAutomobile: 67 GetTowBarPos, 68 SetTowLink, 69 BreakTowLink
#else
    constexpr int kSetTowLink = 69;
#endif
    if (tower && !Field<CVehicle*>(v, kTowing) && !Field<CVehicle*>(tower, kBeingTowed))
        if (CallVirtual<bool>(v, kSetTowLink, tower, false))  // CVehicle::SetTowLink (CAutomobile vtable)
            LOGD("Vehicle %04X hooked to %04X here", nv.netId, st.tower);
    // a remote player (or nobody) drives it: no local pad input must reach this vehicle. A trailer keeps its own
    // status: an abandoned one looks for a cab to hitch (CTrailer::ScanForTowLink), whoever's game that cab is in.
    // A towed one keeps STATUS_IS_TOWED
    bool mePassenger = me && me->InVehicle() && me->Vehicle() == v && v->Driver() != me;
    if (!wreck && v->Driver() != me && v->VehicleSubClass() != VEHICLE_TYPE_TRAILER && !tower) v->SetStatus(STATUS_PHYSICS);
    if (CVehicle* mine = me && me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me ? me->Vehicle() : nullptr;
        mine && mine != v && !HasPlayerInside(v) && !Aircraft(v) &&
        (Call<bool>(DE(CPhysical_GetHasCollidedWith), v, mine) || Call<bool>(DE(CPhysical_GetHasCollidedWith), mine, v)))
        nv.bumpMs = NowMs();
    uint64_t sinceBump = NowMs() - nv.bumpMs;


    float age = std::min(0.3f, (float)(NowMs() - nv.recvMs) / 1000.0f);
    CVector target = st.pos + st.vel * age;
    Quat targetRot = Quat::Turned(st.rot, st.turn, age);
    CVector cur = v->GetPosition();
    CVector err = target - cur;
    float dist = err.Length();
    bool resting = st.vel.Length() < 0.05f && dist < 0.15f;
    // no ground under it in this game (its collision is not loaded here): physics would drop it through the map,
    // so it stands exactly where its owner has it
    if (NowMs() - nv.groundCheckMs > 250) {
        nv.groundCheckMs = NowMs();
        bool found = false;
        Call<float>(DE(CWorld_FindGroundZFor3DCoord), target.x, target.y, target.z + 2.0f, &found, (CEntity**)nullptr, (void*)nullptr);  // 6 args (hit record, written through when found)
        nv.groundless = !found;
    }
    // Our player rides in it: the owner's game has done the driving and the crashes, this game only replays them. A copy that
    // collides here is thrown about by poles and fences the owner's car broke or never touched, and the speed set to follow
    // the position error (vel + err * 8) jumped by metres per second from frame to frame: the radar zooms by the speed of the
    // vehicle the player sits in, and it zoomed in and out (E2E mirror_ride.py). So no collision of its own (poles and fences
    // fall from WorldObjects' messages), the network's speed as is, and the position error eased out by moving the car.
    if (mePassenger != nv.rideNoCollision) {
        nv.rideNoCollision = mePassenger;
        if (mePassenger) v->Flags() &= ~1u;  // CEntity::m_bUsesCollision
        else if (!nv.noCollision && !nv.apart) v->Flags() |= 1u;
    }
    if (nv.groundless) {
        SetVehicleMatrix(v, target, targetRot);
        v->MoveSpeed() = CVector{};
        v->TurnSpeed() = CVector{};
    } else if (dist > (mePassenger ? 25.0f : 10.0f)) {
        SetVehicleMatrix(v, target, targetRot);
        v->MoveSpeed() = st.vel * (1.0f / 50.0f);
        v->TurnSpeed() = st.turn * (1.0f / 50.0f);
    } else if (mePassenger) {
        SetVehicleMatrix(v, cur + err * std::min(1.0f, dt * 12.0f), v->Matrix() ? Quat::Slerp(Quat::FromMatrix(*v->Matrix()), targetRot, std::min(1.0f, dt * 20.0f)) : targetRot);
        v->MoveSpeed() = st.vel * (1.0f / 50.0f);
        v->TurnSpeed() = st.turn * (1.0f / 50.0f);
    } else if (sinceBump < 600) {
        // the hit's own motion, this game's physics
    } else if (!resting) {
        bool easing = sinceBump < 2000;  // back from a hit: slowly
        CVector cmd = st.vel + err * (easing ? 1.5f : 4.0f);  // converge smoothly
        v->MoveSpeed() = cmd * (1.0f / 50.0f);
        v->TurnSpeed() = st.turn * (1.0f / 50.0f);
        if (CMatrix* m = v->Matrix()) {
            Quat q = Quat::Slerp(Quat::FromMatrix(*m), targetRot, std::min(1.0f, dt * (easing ? 3.0f : 12.0f)));
            q.ToMatrix(*m);
            Call<void>(DE(CEntity_UpdateRwFrame), v);
        }
    }
    int type = v->VehicleSubClass();
    if (type == VEHICLE_TYPE_BIKE || type == VEHICLE_TYPE_BMX)
        Field<float>(v, 0xB3C) = std::min(Field<float>(v, 0xB3C), 4000.0f);  // CBike::m_BlowUpTimer (DE: +0xB3C)
    else if (type != VEHICLE_TYPE_BOAT && type != VEHICLE_TYPE_TRAIN)
        Field<float>(v, 0xC4C) = std::min(Field<float>(v, 0xC4C), 4000.0f);  // CAutomobile::m_fBurnTimer (DE: +0xC4C)
    if (wreck) return;
    if (nv.hasLook && NowMs() - nv.lookCheckMs >= 500) {
        nv.lookCheckMs = NowMs();
        ApplyLook(nv);
    }
    v->SteerAngle() = st.steer;
    v->GasPedal() = st.gas;
    v->BrakePedal() = st.brake;
    v->Health() = st.health;
    v->SetEngineOn((st.flags & VehicleState::F_ENGINE) != 0);
    v->SetSiren((st.flags & VehicleState::F_SIREN) != 0);
    bool playerDrives = v->Driver() && Players::Instance().FindByPed(v->Driver());
    bool still = st.vel.x * st.vel.x + st.vel.y * st.vel.y + st.vel.z * st.vel.z < 1.0f;  // under 1 m/s
    if ((st.flags & VehicleState::F_HANDBRAKE) && (playerDrives || still)) v->VehicleFlagsLo() |= 0x20u;
    else v->VehicleFlagsLo() &= ~0x20u;
    int16_t alarm = Field<int16_t>(v, 0x6A4);  // CVehicle::m_nAlarmState: a car alarm keeps its time in the horn counter
    if (alarm == 0 || alarm == -1) Field<uint32_t>(v, 0x80C) = (st.flags & VehicleState::F_HORN) ? 1 : 0;  // m_HornCounter
    ApplyParts(v, st);
    // a remote driver's right stick (CPad getters 0x141155F00 / 0x141155FF0: car gun left-right / up-down) lifts the wheels
    if (RemotePlayer* rp = v->Driver() ? Players::Instance().FindByPed(v->Driver()) : nullptr) {
        const input::Entry* lr = rp->state.input.Find(2, 0);
        const input::Entry* ud = rp->state.input.Find(3, 0);
        SetHydraulics(v, lr ? (float)lr->val : 0.0f, ud ? (float)ud->val : 0.0f);
    }
}

void Vehicles::OnPreProcess() {
    if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
    for (auto it = m_pending.begin(); it != m_pending.end();)
        it = CreateMirror(it->second) ? m_pending.erase(it) : std::next(it);
    float dt = TimeStep() / 50.0f;
    bool school = OwnSchool();
    CPlayerPed* me = FindPlayerPed(0);
    std::vector<uint16_t> dead, far;
    for (auto& [id, nv] : m_byId) {
        // A car deleted and another of its model made in its slot within one frame: the pointer still looks fine, the
        // handle finds nothing, and ApplyLook's GET_CURRENT_VEHICLE_PAINTJOB gave the game no car (#93, "Small Town
        // Bank": CVehicle::GetRemapIndex on null at 0x6D0B73)
        if (!nv.veh || !IsVehicleValid(nv.veh) || nv.veh->ModelIndex() != nv.model || GetVehicle(nv.handle) != nv.veh) {
            dead.push_back(id);
            continue;
        }
        if (IsMirror(nv)) {
            SetApart(nv, school && nv.script && !(me->InVehicle() && me->Vehicle() == nv.veh));
            ApplyMirror(nv, dt);
            if (nv.createdByUs && !HasPlayerInside(nv.veh) && !ShownAnywhere(id, nv.script) &&
                FarFromUs(nv.veh->GetPosition(), TrueArea(nv.veh), kTrafficOut))
                far.push_back(id);
        }
    }
    for (uint16_t id : far) {  // near a third player, no more near ours: it comes back from the states with the first one near
        VehicleSpawn sp = SpawnOf(*Find(id));
        Forget(id, true);
        m_pending[id] = sp;
    }
    for (uint16_t id : dead) {
        NetVehicle* nv = Find(id);
        if (nv && !IsMirror(*nv)) {
            Writer w(proto::G_VEH_REMOVE);
            w.U16(id);
            w.U8(nv->gaveWay);
            Net().Send(proto::CH_RELIABLE, w);
        }
        if (nv) m_byPtr.erase(nv->veh);
        m_byId.erase(id);
    }
    ApplySeats();
    RideLog(true);
}

// the other game hooks its copies of a towed vehicle and its tower too
void MarkTower(VehicleState& st, CVehicle* v) {
    if (CVehicle* t = Field<CVehicle*>(v, kTowing))
        if (NetVehicle* tn = Vehicles::Instance().Find(t)) {
            st.extras |= VehicleState::X_TOW;
            st.tower = tn->netId;
        }
}

void Vehicles::SendState(NetVehicle& nv) {
    VehicleState st = VehicleState::Capture(nv.veh);
    MarkTower(st, nv.veh);
    nv.sentHealth = st.health;
    st.time = (uint32_t)NowMs();
    Writer w(proto::G_VEH_SYNC);
    w.U16(nv.netId);
    st.Write(w);
    Net().Send(proto::CH_STATE, w);
}

bool Vehicles::SitsOnMirror(CVehicle* v) {  // on the ground plane: a copy fallen through an unloaded street counts as well
    for (auto& [id, nv] : m_byId)
        if (IsMirror(nv) && nv.veh != v && nv.model == v->ModelIndex() && IsVehicleValid(nv.veh) &&
            (nv.veh->GetPosition() - v->GetPosition()).Length2D() < 4.0f)
            return true;
    return false;
}

void Vehicles::ScanTraffic() {
    CPoolHeader* pool = VehiclePool();
    if (!pool) return;
    std::vector<uint16_t> gone;
    // our remote-controlled toy goes out wherever it flies: the other game learns from it where we look (RcToys)
    CVehicle* toy = PlayerInfos()[0].remoteVehicle;
    // and the one our player is a gunner on: the partner goes onto its copy from anywhere, and that copy went from under it
    // as the mission flew the helicopter 840 m off in one frame ("The Da Nang Thang", 04.11)
    CEntity* onVehicle = FindPlayerPed(0)->AttachedTo();
    for (auto& [id, nv] : m_byId)
        if (!IsMirror(nv) && IsVehicleValid(nv.veh) && !HasPlayerInside(nv.veh) && nv.veh != toy && (CEntity*)nv.veh != onVehicle &&
            RemoteViewDistance(nv.veh->GetPosition(), TrueArea(nv.veh)) > (Aircraft(nv.veh) ? kAirOut : kTrafficOut) &&
            !(nv.createdByUs && ByTheirDoor(nv.veh)))
            gone.push_back(id);
    for (uint16_t id : gone) {
        Writer w(proto::G_VEH_REMOVE);
        w.U16(id);
        w.U8(0);
        Net().Send(proto::CH_RELIABLE, w);
        // a copy of the other game's car this player took: off the network an ordinary car (a mission one stayed forever)
        if (NetVehicle* nv = Find(id); nv && nv->createdByUs && IsVehicleValid(nv->veh) &&
                                       nv->veh->CreatedBy() == VEHICLE_CREATED_MISSION && !ScriptHolds(nv->veh) &&
                                       GetVehicleRef(nv->veh) != m_kept)
            SetVehicleCreatedBy(nv->veh, VEHICLE_CREATED_RANDOM);
        Forget(id, false);
    }
    for (auto it = m_local.begin(); it != m_local.end();) it = GetVehicle(*it) ? std::next(it) : m_local.erase(it);
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        // a local car goes out once a player drives it (a mod's garbage truck with its own driver stays local)
        if (m_byPtr.count(v) || !IsSyncableVehicle(v) || (m_local.count(GetVehicleRef(v)) && !HasPlayerInside(v))) continue;
        if (!Net().IsHost() && NowMs() - m_worldAt < kWorldCarsMs && !HasPlayerInside(v)) continue;  // the host's (kWorldCarsMs)
        // a car generator's car on a copy of the same car (the other player parked the Infernus at CJ's door): the game
        // deletes ours for the collision and the generator makes it again every frame, each one networked and shown on
        // the other screen. It is the other game's car already.
        if (v->CreatedBy() == VEHICLE_CREATED_PARKED && SitsOnMirror(v)) continue;
        // A car generator's car far from its player: the game took it away out of the camera at once and made it again,
        // 37 burglary vans in 10 minutes 144 m from the host at the driving school (03.11), and each one went out and was
        // made and deleted in the other game. A parked car goes out once it has stood 5 s (CVehicle::m_nCreationTime).
        if (v->CreatedBy() == VEHICLE_CREATED_PARKED && !HasPlayerInside(v) && TimeMs() - Field<uint32_t>(v, 0x678) < 5000)
            continue;
        if (v == toy || RemoteViewDistance(v->GetPosition(), TrueArea(v)) < (Aircraft(v) ? kAirIn : kTrafficIn)) EnsureNetworked(v);
    }
}
void Vehicles::KeepLocal(CVehicle* v) {
    if (!v || !m_local.insert(GetVehicleRef(v)).second) return;
    LOGD("Vehicle %d (model %d) stays this game's", GetVehicleRef(v), (int)v->ModelIndex());
}


// The car the player came in waits outside while the player is in an interior. An interior lies kilometres from its
// door (CCarCtrl::PossiblyRemoveVehicle measures on the map), so the game dropped the car, or handed it to the other
// player's game as an ordinary car that went as soon as that player got far too: both found nothing outside.
void Vehicles::KeepCarWhileInside(CPlayerPed* me) {
    if (me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me) m_lastDriven = GetVehicleRef(me->Vehicle());
    int8_t area = me->AreaCode();
    if (area != 0 && m_lastArea == 0 && m_kept < 0) {
        CVehicle* v = GetVehicle(m_lastDriven);
        uint8_t by = v ? v->CreatedBy() : 0;
        if (v && v->AreaCode() == 0 && (by == VEHICLE_CREATED_RANDOM || by == VEHICLE_CREATED_PARKED)) {
            m_kept = m_lastDriven;
            m_keptBy = by;
            SetVehicleCreatedBy(v, VEHICLE_CREATED_MISSION);
            LOGI("The player's car (model %d) is kept outside while the player is in interior %d", v->ModelIndex(), area);
        }
    } else if (area == 0 && m_lastArea != 0) {
        ReleaseKeptCar();
    }
    m_lastArea = area;
}

void Vehicles::ReleaseKeptCar() {
    CVehicle* v = m_kept >= 0 ? GetVehicle(m_kept) : nullptr;
    if (v && v->CreatedBy() == VEHICLE_CREATED_MISSION && !ScriptHolds(v)) SetVehicleCreatedBy(v, m_keptBy);
    m_kept = -1;
}
// An empty car of ours where this game has no ground: its player went far or into an interior while the other player
// stays by the car. Parked, it stood; touched (the other player's copy opening its door here, a bump) it woke and fell
// through the map, and the other game's copy went down with it, the other player getting in too (03.11, 0.3.2:
// the partner in Binco, the host at the partner's Savanna; "на расстоянии у напарника часто такое"). It is held still
// here (FREEZE_CAR_POSITION's flag) till the ground is back, our player sits in it or it is not ours any more: whoever
// takes the wheel drives it in its own game, which has the ground. The other player's copy getting in as a passenger
// keeps it held (it would wake it). A car with somebody else of ours in it (traffic) is the game's own business (its
// ghost mode). The game holds its own mission entities so (m_bIsStaticWaitingForCollision).
void Vehicles::HoldCarsWithoutGround() {
    auto frozen = [](CVehicle* v) { return (v->PhysicalFlags() & 0x2000) != 0; };  // CPhysical::bDontApplySpeed (DE: +0x78 bit 0x2000)
    CPlayerPed* me = FindPlayerPed(0);
    auto oursInside = [me](CVehicle* v) { return me && me->InVehicle() && me->Vehicle() == v; };
    auto peopleInside = [](CVehicle* v) {  // anyone but the players (their copies included)
        if (v->Driver() && !v->Driver()->IsPlayer()) return true;
        for (int i = 0; i < 8; ++i)
            if (v->Passengers()[i] && !v->Passengers()[i]->IsPlayer()) return true;
        return false;
    };
    auto ground = [](CVehicle* v) {
        CVector p = v->GetPosition();
        bool found = false;
        Call<float>(DE(CWorld_FindGroundZFor3DCoord), p.x, p.y, p.z + 2.0f, &found, (CEntity**)nullptr, (void*)nullptr);
        return found;
    };
    // let go at once (our player just got in), held every half second
    for (auto it = m_heldNoGround.begin(); it != m_heldNoGround.end();) {
        CVehicle* v = GetVehicle(*it);
        NetVehicle* nv = v ? Find(v) : nullptr;
        if (nv && !IsMirror(*nv) && !oursInside(v) && !peopleInside(v) && !ground(v)) {
            ++it;
            continue;
        }
        if (v && frozen(v)) Cmd(0x0519).I(*it).I(0).Run();  // FREEZE_CAR_POSITION off
        LOGI("Vehicle %d: the ground is here again or the car is not ours: it moves again", *it);
        it = m_heldNoGround.erase(it);
    }
    if (NowMs() - m_groundCheckMs < 500) return;
    m_groundCheckMs = NowMs();
    for (auto& [id, nv] : m_byId) {
        CVehicle* v = nv.veh;
        if (IsMirror(nv) || !IsVehicleValid(v) || oursInside(v) || peopleInside(v) || ScriptHolds(v) || frozen(v) ||
            v->Status() == STATUS_WRECKED || Field<CVehicle*>(v, kTowing) || Field<CVehicle*>(v, kBeingTowed) || ground(v))
            continue;
        int h = GetVehicleRef(v);
        Cmd(0x0519).I(h).I(1).Run();  // FREEZE_CAR_POSITION
        m_heldNoGround.insert(h);
        LOGI("Vehicle %04X (model %d): no ground under it in this game, held still", id, nv.model);
    }
}


void Vehicles::OnPostProcess() {
    if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    uint64_t now = NowMs();
    KeepCarWhileInside(me);
    HoldCarsWithoutGround();
    SpawnTestVehicle();
    PolishTest(false);
    // a trailer or a car this player's vehicle tows is simulated here from now on
    if (CVehicle* mine = me->InVehicle() && me->Vehicle() && me->Vehicle()->Driver() == me ? me->Vehicle() : nullptr) {
        int n = 0;  // a baggage train: each trailer tows the next
        for (auto* towed = Field<CVehicle*>(mine, kBeingTowed); towed && n < 4; towed = Field<CVehicle*>(towed, kBeingTowed), ++n)
            if (NetVehicle* tn = Find(towed); tn && IsMirror(*tn)) TakeOwnership(*tn);
    }
    if (now - m_lastScan >= 250) {
        m_lastScan = now;
        ScanTraffic();
    }
    for (auto& [id, nv] : m_byId) {
        if (IsMirror(nv)) {
            // keep the visual controls after the physics step (wheels, brake lights)
            if (nv.hasState) {
                nv.veh->SteerAngle() = nv.state.steer;
                nv.veh->BrakePedal() = nv.state.brake;
                ApplyParts(nv.veh, nv.state);  // the step just leaned a bike again by its speed change
                // CHeli::ProcessControl just switched its searchlight off (no police AI, no player's horn here): as the owner's
                if (nv.veh->VehicleSubClass() == VEHICLE_TYPE_HELI) {
                    Field<uint8_t>(nv.veh, 0xDA1) = (nv.state.extras & VehicleState::X_LIGHT) != 0;  // enabled
                    Field<CVector>(nv.veh, 0xD7C) = nv.state.lightTarget;
                    Field<float>(nv.veh, 0xD88) = nv.state.lightPower;
                }
            }
            if (nv.veh->Driver() != me && nv.veh->VehicleSubClass() != VEHICLE_TYPE_TRAILER) {
                nv.veh->SetStatus(STATUS_PHYSICS);
            }
            continue;
        }
        // owned: mod shop changes; repeated every 10 s for mirrors that were still streaming their model
        if (now - nv.lookCheckMs >= 1000) {
            nv.lookCheckMs = now;
            if (!nv.hasLook || !(CaptureLook(nv.veh) == nv.look) || now - nv.lookSentMs > 10000) {
                SendLook(nv);
                nv.lookSentMs = now;
            }
        }
        // owned: the local driver's state goes in G_PLAYER_DRIVER (SendOccupant); here only unoccupied vehicles
        if (nv.veh->Driver() == me) {
            nv.lastChangeMs = now;
            continue;
        }
        // A car of the host's mission (its id has the host's prefix) the partner drove was the partner's game's from then
        // on, and the host's mission moving, freezing, mending or deleting it only touched its copy there, which the
        // owner's states undid. Left standing empty for 2 s, it goes back to the host.
        if (nv.script && !Net().IsHost() && (nv.netId >> 12) == Net().HostId() + 1 && !nv.veh->Driver() &&
            !HasPlayerInside(nv.veh) && now - nv.lastChangeMs > 2000) {
            nv.owner = Net().HostId();
            nv.hasState = false;
            Protect(nv);
            Writer w(proto::G_VEH_OWNER);
            w.U16(nv.netId);
            w.U8(nv.owner);
            Net().Send(proto::CH_RELIABLE, w);
            LOGI("Vehicle %04X of the host's mission goes back to the host", nv.netId);
            continue;
        }
        float speed = nv.veh->MoveSpeed().Length() * 50.0f;
        if (speed > 0.1f || std::fabs(nv.veh->Health() - nv.sentHealth) >= 1.0f) nv.lastChangeMs = now;
        bool active = now - nv.lastChangeMs < 3000;
        bool towed = Field<CVehicle*>(nv.veh, kTowing) != nullptr;  // CVehicle::m_pTowingVehicle
        uint64_t interval = towed ? 50 : active ? 100 : 2000;
        if (now - nv.lastSendMs >= interval) {
            nv.lastSendMs = now;
            SendState(nv);
        }
    }
    PolishTest(true);
    LogSummary();
    RideLog(false);
}

void Vehicles::OnSessionEnd() {
    ReleaseKeptCar();
    // mirrors stay in the world as this game's cars (the other game's scripts hold nothing here any more)
    for (auto& [id, nv] : m_byId)
        if (IsMirror(nv)) {
            nv.script = false;
            Release(nv);
        }
    m_byId.clear();
    m_byPtr.clear();
    m_pending.clear();
}

void Vehicles::OnPeerLeave(uint8_t id) {
    for (auto it = m_pending.begin(); it != m_pending.end();)
        it = it->second.owner == id ? m_pending.erase(it) : std::next(it);
    // With other games left only one keeps them (WeInherit), and it announces them.
    bool heir = WeInherit(id);
    CPlayerPed* me = FindPlayerPed(0);
    std::vector<uint16_t> ids, gone;
    for (auto& [vid, nv] : m_byId)
        if (nv.owner == id) {
            if (!heir && !(me && me->InVehicle() && me->Vehicle() == nv.veh)) {
                gone.push_back(vid);
                continue;
            }
            nv.owner = Net().MyId();
            nv.script = false;
            Release(nv);
            ids.push_back(vid);
        }
    for (uint16_t vid : ids) Forget(vid, false);
    for (uint16_t vid : gone) Forget(vid, true);
}

void Vehicles::OnSessionStart() {
    m_heldNoGround.clear();
    m_nextId = (uint16_t)NowMs();  // another start than the last process's: the other game may still know its ids
}

void Vehicles::OnGameStarted() {
    m_lastDriven = m_kept = -1;  // a new world: the old handles mean other cars
    m_lastArea = 0;
    m_byId.clear();
    m_byPtr.clear();
    m_pending.clear();
    m_retryMs.clear();
    m_local.clear();
    m_worldAt = NowMs();
}

void Vehicles::OnGameShutdown() { OnGameStarted(); }

}  // namespace coop
