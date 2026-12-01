#pragma once
// Minimal SDK for GTA San Andreas Definitive Edition (x64, SanAndreas.exe SHA-256 ed7545eb... "current").
//
// Classes below are *views* over game memory: never constructed by us, only accessed through pointers obtained from
// the game. Field accessors use explicit offsets; every one carries `// DE: <evidence>`. Evidence tags:
//   handler = a script opcode handler (decompiled: group fn 0x1410B54E0 + 26 siblings, table 0x144306BB0) that reads or
//             writes the field with a known meaning; ctor = the field is initialised in CEntity/CPhysical/CPed/
//             CVehicle ctor (0x14112D410, 0x14115B460, 0x1412183D0, 0x1413C4830); probe = proven at runtime
//             (probe/SACoopProbe.cpp); [INFERENCE] = derived from the 1.0 order, not observed.
// Addresses are rows of docs/de/map_*.tsv reached through DE(Name) (shared/game/de/Addr.h); this file holds no raw VA.
//
// Dead in DE (removed, users must move): CPad state / CControllerState / NewKeyState (the CPad getters read UE input
// directly, so the remote player's input is a getter replay: PORTING.md §5), the D3D9 device (UE renders through
// D3D11/12; draw through the HUD pipeline: PORTING.md §6), gGameState and the menu manager (the main menu is a
// separate UE map: use InGame()), RsGlobal (use GameWindow() / ScreenWidth() / BackBufferSize()).
#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>

#include "shared/game/Types.h"
#include "shared/game/de/Addr.h"

namespace game {

// The game's text (CText, CMessages, FString, CFont, save names) is UTF-16. wchar_t is 16-bit on Windows but 32-bit on
// Android, so text that crosses into the game uses GxtChar, and GXT("...") for its literals.
#ifdef __ANDROID__
using GxtChar = char16_t;
#define GXT(s) u##s
#else
using GxtChar = wchar_t;
#define GXT(s) L##s
#endif
using GxtString = std::basic_string<GxtChar>;
inline size_t GxtLen(const GxtChar* s) { return std::char_traits<GxtChar>::length(s); }
inline GxtString ToGxt(std::wstring_view s) { return GxtString(s.begin(), s.end()); }  // BMP only, as the game's fonts
inline std::wstring FromGxt(const GxtChar* s) { return s ? std::wstring(s, s + GxtLen(s)) : std::wstring(); }

template <typename T>
inline T& Ref(uintptr_t addr) {
    return *reinterpret_cast<T*>(addr);
}
template <typename T>
inline T& Field(const void* base, int off) {
    return *reinterpret_cast<T*>((uint8_t*)base + off);
}

// =====================================================================================
//  Enumerations
// =====================================================================================
enum eEntityType : uint8_t {
    ENTITY_TYPE_NOTHING = 0,
    ENTITY_TYPE_BUILDING = 1,
    ENTITY_TYPE_VEHICLE = 2,
    ENTITY_TYPE_PED = 3,
    ENTITY_TYPE_OBJECT = 4,
    ENTITY_TYPE_DUMMY = 5,
};

enum ePedType : int32_t {
    PED_TYPE_PLAYER1 = 0,
    PED_TYPE_PLAYER2 = 1,
    PED_TYPE_PLAYER_NETWORK = 2,
    PED_TYPE_PLAYER_UNUSED = 3,
    PED_TYPE_CIVMALE = 4,
    PED_TYPE_CIVFEMALE = 5,
    PED_TYPE_COP = 6,
    PED_TYPE_GANG1 = 7,  // Ballas
    PED_TYPE_GANG2 = 8,  // Grove
    PED_TYPE_GANG3 = 9,  // Vagos
    PED_TYPE_GANG4 = 10,
    PED_TYPE_GANG5 = 11,
    PED_TYPE_GANG6 = 12,
    PED_TYPE_GANG7 = 13,
    PED_TYPE_GANG8 = 14,
    PED_TYPE_GANG9 = 15,
    PED_TYPE_GANG10 = 16,
    PED_TYPE_DEALER = 17,
    PED_TYPE_MEDIC = 18,
    PED_TYPE_FIREMAN = 19,
    PED_TYPE_CRIMINAL = 20,
    PED_TYPE_BUM = 21,
    PED_TYPE_PROSTITUTE = 22,
    PED_TYPE_SPECIAL = 23,
    PED_TYPE_MISSION1 = 24,
};

enum ePedCreatedBy : uint8_t {
    PED_UNKNOWN = 0,
    PED_GAME = 1,  // DE: CPed ctor sets +0x5F8 = 1
    PED_MISSION = 2,
    PED_GAME_MISSION = 3,
};

enum eMoveState : int32_t {
    PEDMOVE_NONE = 0,
    PEDMOVE_STILL = 1,
    PEDMOVE_TURN_L = 2,
    PEDMOVE_TURN_R = 3,
    PEDMOVE_WALK = 4,
    PEDMOVE_JOG = 5,
    PEDMOVE_RUN = 6,
    PEDMOVE_SPRINT = 7,
};

// CVehicle::VehicleSubClass (+0x894)
enum eVehicleType : int32_t {
    VEHICLE_TYPE_AUTOMOBILE = 0,
    VEHICLE_TYPE_MTRUCK = 1,
    VEHICLE_TYPE_QUAD = 2,
    VEHICLE_TYPE_HELI = 3,
    VEHICLE_TYPE_PLANE = 4,
    VEHICLE_TYPE_BOAT = 5,
    VEHICLE_TYPE_TRAIN = 6,
    VEHICLE_TYPE_FHELI = 7,
    VEHICLE_TYPE_FPLANE = 8,
    VEHICLE_TYPE_BIKE = 9,
    VEHICLE_TYPE_BMX = 10,
    VEHICLE_TYPE_TRAILER = 11,
};

constexpr int NUM_WEAPON_SLOTS = 13;

// =====================================================================================
//  Engine structures (views)
// =====================================================================================
// DE: 0x28 bytes per slot (GET_CURRENT_CHAR_WEAPON 0x470 handler: type at weapons + slot*0x28; probe shot counting
// reads clip +8 and total +0xC of the active slot).
struct CWeapon {
    int32_t type;        // 0x00 eWeaponType
    int32_t state;       // 0x04 [INFERENCE: as 1.0]
    int32_t ammoInClip;  // 0x08
    int32_t ammoTotal;   // 0x0C
    uint8_t _pad10[0x28 - 0x10];
};
static_assert(sizeof(CWeapon) == 0x28);

// DE: allocated as 0xE8 bytes (CPlayerPed ctor 0x14124CB50 passes 232 to the allocator), cleared as 29 qwords
// (0x141037B70). CClothes::RebuildPlayer (0x141039940) writes fat to +0xE0 and muscle to +0xE4, so the 10 + 18 keys of
// 1.0 are 8 bytes each now (28 * 8 = 0xE0). The key content is a name-derived value (init 0x141037C20 registers the
// default names "head", "torso", "jeans", ...): treat as opaque; SelfTest logs CJ's.
struct CPedClothesDesc {
    uint64_t modelKeys[10];    // 0x00
    uint64_t textureKeys[18];  // 0x50
    float fatStat;             // 0xE0
    float muscleStat;          // 0xE4
};
static_assert(sizeof(CPedClothesDesc) == 0xE8);

// The clothes builder takes the fat from a description but the muscle from this game's stats: while another player's
// body is built, the stat holds that player's muscle.
// DE: RebuildPlayer reads StatTypesFloat[23] (0x14522BB1C = 0x14522BAC0 + 4*23, STAT_MUSCLE as 1.0 0xB793DC) and
// [21] (fat); StatTypesFloat is the CStats::StatTypesFloat row (map_camera.tsv).
struct MuscleFrom {
    float saved;
    static float& Stat() { return Ref<float>(DE(CStats_StatTypesFloat) + 23 * 4); }
    explicit MuscleFrom(const CPedClothesDesc* d) : saved(Stat()) {
        if (d) Stat() = d->muscleStat;
    }
    ~MuscleFrom() { Stat() = saved; }
};

struct CEntity {
    // CPlaceable
    // DE: CEntity ctor 0x14112D410 zeroes +0x08/+0x10/+0x18; CREATE_OBJECT (handler 0x107) writes pos to +0x08..+0x10
    // when the matrix pointer (+0x18) is null, else to matrix +0x30..; SET_CHAR_HEADING writes the heading to +0x14.
    void* vtable;  // 0x00
    CSimpleTransform& Placement() { return Field<CSimpleTransform>(this, 0x08); }
    CMatrix*& Matrix() { return Field<CMatrix*>(this, 0x18); }
    // CEntity
    // DE: the CreateRwObject result (UE actor, AGTASKActor) is at +0x20 (CClothes::RebuildPlayer, probe G1), no RwObject.
    void*& RwObject() { return Field<void*>(this, 0x20); }
    // DE: flags dword +0x30: ctor |= 1 (uses collision), SET_CHAR_COLLISION (handler 0x619) toggles bit 0,
    // SET_CHAR_VISIBLE (0x337) toggles bit 7 (0x80).
    uint32_t& Flags() { return Field<uint32_t>(this, 0x30); }
    uint16_t& ModelIndex() { return Field<uint16_t>(this, 0x3A); }  // DE: GET_CHAR_MODEL handler 0x665, probe
    int8_t& AreaCode() { return Field<int8_t>(this, 0x57); }        // DE: SET_CHAR_AREA_VISIBLE handler 0x860 writes +0x57
    // DE: type = low 3 bits, status = high 5 bits of +0x6A (ctor writes 0x20 = status 4; CPed ctor ORs type 3, CVehicle 2)
    uint8_t Type() { return Field<uint8_t>(this, 0x6A) & 7; }
    uint8_t Status() { return Field<uint8_t>(this, 0x6A) >> 3; }
    void SetStatus(uint8_t s) { Field<uint8_t>(this, 0x6A) = (uint8_t)((Field<uint8_t>(this, 0x6A) & 7) | (s << 3)); }

    bool IsVisible() { return (Flags() >> 7) & 1; }
    // DE: bit 10 [INFERENCE: as 1.0; bits 0 and 7 of the same dword are verified]
    void SetStreamingDontDelete(bool v) {
        if (v) Flags() |= (1u << 10);
        else Flags() &= ~(1u << 10);
    }

    CVector GetPosition() {
        CMatrix* m = Matrix();
        return m ? m->pos : Placement().pos;
    }
    // DE: GET_CHAR_HEADING (handler 0x172): atan2(-matrix.forward.x, matrix.forward.y), else placement heading
    float GetHeading() {
        CMatrix* m = Matrix();
        if (m) return std::atan2(-m->forward.x, m->forward.y);
        return Placement().heading;
    }
    void SetPositionRaw(const CVector& p) {
        if (CMatrix* m = Matrix()) m->pos = p;
        else Placement().pos = p;
    }
    bool IsPed() { return Type() == ENTITY_TYPE_PED; }
    bool IsVehicle() { return Type() == ENTITY_TYPE_VEHICLE; }
    bool IsObject() { return Type() == ENTITY_TYPE_OBJECT; }
};

struct CPhysical : CEntity {
    // DE: physical flags dword +0x78 (CPhysical ctor writes 2 = apply gravity; FREEZE_CHAR_POSITION 0x4D7 toggles 0x2000;
    // SET_CAR_PROOFS 0x2AC toggles 0x40000 bullet, 0x80000 fire, 0x800000 explosion; collision 0x100000 and melee
    // 0x200000 as VehDeformDE uses them)
#ifdef __ANDROID__  // CPhysical is 4 bytes shorter there before its first pointer: CPhysical::ApplyMoveSpeed reads the flags
    // at +0x74 (bit 0x2000 skips) and the move speed at +0x78, ApplyTurnSpeed the turn speed at +0x84; the ctor writes the
    // flags (2) at +0x74 and mass/turn mass at +0xC0/+0xC4; +0x160 (attached to) is as on PC
    uint32_t& PhysicalFlags() { return Field<uint32_t>(this, 0x74); }
    CVector& MoveSpeed() { return Field<CVector>(this, 0x78); }
    CVector& TurnSpeed() { return Field<CVector>(this, 0x84); }
    float& Mass() { return Field<float>(this, 0xC0); }
#else
    uint32_t& PhysicalFlags() { return Field<uint32_t>(this, 0x78); }
    CVector& MoveSpeed() { return Field<CVector>(this, 0x7C); }  // DE: SET_CAR_FORWARD_SPEED handler 0x4BA writes +0x7C
    CVector& TurnSpeed() { return Field<CVector>(this, 0x88); }  // DE: ctor zeroes +0x88/+0x90 after moveSpeed; 1.0 order
    float& Mass() { return Field<float>(this, 0xC4); }           // DE: ctor 1.0; VehDeformDE Mass = 0xC4
#endif
    // DE: IS_VEHICLE_ATTACHED / IS_OBJECT_ATTACHED (handler 0x686/0x685) test the pointer at +0x160 (ctor zeroes it)
    CPhysical*& AttachedTo() { return Field<CPhysical*>(this, 0x160); }

    // physical flag bits
    enum : uint32_t {
        PF_BULLET_PROOF = 1u << 18,
        PF_FIRE_PROOF = 1u << 19,
        PF_COLLISION_PROOF = 1u << 20,
        PF_MELEE_PROOF = 1u << 21,
        PF_INVULNERABLE = 1u << 22,  // [INFERENCE: 1.0 bit]
        PF_EXPLOSION_PROOF = 1u << 23,
    };
    void SetProofs(bool bullet, bool fire, bool explosion, bool collision, bool melee) {
        uint32_t& f = PhysicalFlags();
        auto set = [&](uint32_t bit, bool on) { f = on ? (f | bit) : (f & ~bit); };
        set(PF_BULLET_PROOF, bullet);
        set(PF_FIRE_PROOF, fire);
        set(PF_EXPLOSION_PROOF, explosion);
        set(PF_COLLISION_PROOF, collision);
        set(PF_MELEE_PROOF, melee);
    }
};

struct CVehicle;

struct CPed : CPhysical {
    // DE: ped flag dwords +0x634..+0x640 (IS_CHAR_IN_ANY_CAR 0xDF tests +0x634 & 0x100 together with the vehicle at
    // +0x7C8, IS_CHAR_DUCKING 0x597 tests 0x4000000, IS_CHAR_IN_AIR 0x818 tests 0x200; VehDeformDE sets bit 7 of +0x640)
    uint32_t& PedFlags() { return Field<uint32_t>(this, 0x634); }
    uint32_t& PedFlags2() { return Field<uint32_t>(this, 0x638); }
    uint32_t& PedFlags3() { return Field<uint32_t>(this, 0x63C); }
    uint32_t& PedFlags4() { return Field<uint32_t>(this, 0x640); }
    void*& Intelligence() { return Field<void*>(this, 0x5E8); }  // DE: CPedIntelligence*; probe, handlers (+0x5E8)
    // DE: CPlayerPed ctor 0x14124CB50 stores &Players[id]+8 (CPlayerInfo::m_PlayerData embedded); null for non-players
    void*& PlayerData() { return Field<void*>(this, 0x5F0); }
    uint8_t& CreatedBy() { return Field<uint8_t>(this, 0x5F8); }  // DE: ctor writes 1 (PED_GAME); VehDeformDE PedCreatedBy
    // DE: IS_CHAR_DEAD (handler 0x118) tests ped+0x5FC - 54 <= 2 (1.0 PEDSTATE_DEAD range); ctor writes 1 to +0x5FC/+0x600
    int32_t& PedState() { return Field<int32_t>(this, 0x5FC); }
    int32_t& MoveState() { return Field<int32_t>(this, 0x600); }  // DE: ctor (+0x600 = 1 = PEDMOVE_STILL); 1.0 order
    float& Health() { return Field<float>(this, 0x76C); }         // DE: SET_CHAR_HEALTH handler 0x223
    float& Armour() { return Field<float>(this, 0x774); }         // DE: ADD_ARMOUR_TO_CHAR 0x35F, GET_CHAR_ARMOUR 0x4DD
    // DE: SET_CHAR_HEADING handler 0x173 writes both (+0x784, +0x788); GET_CHAR_HEADING reads the vehicle's matrix
    float& CurrentRotation() { return Field<float>(this, 0x784); }
    float& AimingRotation() { return Field<float>(this, 0x788); }
    CVehicle*& Vehicle() { return Field<CVehicle*>(this, 0x7C8); }  // DE: handlers 0xDF, 0x811; VehDeformDE PedVehicle
    int32_t& PedType() { return Field<int32_t>(this, 0x7E0); }     // DE: ctor stores the arg; handlers test <= 1 for players
    CWeapon* Weapons() { return &Field<CWeapon>(this, 0x7F0); }    // DE: probe, GET_CURRENT_CHAR_WEAPON handler 0x470
    int8_t& ActiveWeaponSlot() { return Field<int8_t>(this, 0xA10); }  // DE: handler 0x470 (signed char at +0xA10), probe
    uint8_t& FightingStyle() { return Field<uint8_t>(this, 0xA2D); }   // DE: GIVE_MELEE_ATTACK_TO_CHAR handler 0x7FE writes +0xA2D
    int16_t& Money() { return Field<int16_t>(this, 0xA62); }           // DE: SET_CHAR_MONEY handler 0x3FE writes +0xA62
    // DE: CPed::SetModelIndex 0x1412194C0 stores the model info's anim group (+0x70) in dword +0x6E0 and blends its idle (id 3) from it;
    // CPed::SetMoveAnim 0x14121AD40 blends the walk/run of that group by the move state
    int32_t& AnimGroup() { return Field<int32_t>(this, 0x6E0); }

    bool InVehicle() { return (PedFlags() >> 8) & 1; }
    bool IsDucking() { return (PedFlags() >> 26) & 1; }
    bool IsInTheAir() { return (PedFlags() >> 9) & 1; }
    CVehicle* VehicleIfIn() { return InVehicle() ? Vehicle() : nullptr; }
    CWeapon& ActiveWeapon() { return Weapons()[ActiveWeaponSlot()]; }
    bool IsPlayer() { return PedType() == PED_TYPE_PLAYER1 || PedType() == PED_TYPE_PLAYER2; }
};

struct CPlayerPed : CPed {
    // DE: PlayerData = &Players[id]+8: +0x00 CWanted* (lazily allocated by the CPlayerPed ctor), +0x08
    // CPedClothesDesc* (ctor allocates 232 B), +0x48 flags, +0x4C player group (ctor), +0x68 look pitch
    // (CameraAim: `-tan(pitch)` is the shot Z slope in 0x1413F1E10, map_camera.tsv).
    CPedClothesDesc* ClothesDesc() {
        void* pd = PlayerData();
        return pd ? Field<CPedClothesDesc*>(pd, 0x08) : nullptr;
    }
    float& LookPitch() { return Field<float>(PlayerData(), 0x68); }
    void*& Wanted() { return Field<void*>(PlayerData(), 0x00); }
};

struct CVehicle : CPhysical {
    // DE: vehicle flag dwords +0x670/+0x674 (ctor writes 0x670 = 0x200030; SET_CAR_ENGINE_ON 0x918 toggles bit 4 of
    // +0x670, SET_CAR_LIGHTS_ON 0x919 bit 6, SWITCH_CAR_SIREN 0x397 bit 7 of byte +0x675 = bit 15 of +0x674)
    uint32_t& VehicleFlagsLo() { return Field<uint32_t>(this, 0x670); }
    uint32_t& VehicleFlagsHi() { return Field<uint32_t>(this, 0x674); }
    uint8_t* Colors() { return &Field<uint8_t>(this, 0x67C); }  // DE: CHANGE_CAR_COLOUR handler 0x229 writes +0x67C/+0x67D
    uint16_t* Upgrades() { return &Field<uint16_t>(this, 0x682); }  // DE: ctor fills +0x682..+0x6A0 with -1 (15 x int16)
    CPed*& Driver() { return Field<CPed*>(this, 0x6A8); }           // DE: ctor, VehDeformDE Driver
    CPed** Passengers() { return &Field<CPed*>(this, 0x6B0); }      // DE: ctor zeroes 8 pointers from +0x6B0
    uint8_t& NumPassengers() { return Field<uint8_t>(this, 0x6F0); }  // DE: ctor zeroes +0x6F0
    uint8_t& MaxPassengers() { return Field<uint8_t>(this, 0x6F4); }  // DE: ctor writes 8 at +0x6F4
    // DE: ctor zeroes +0x708 (steer + second steer) and +0x710 (gas + brake) as qwords; order as 1.0 (steer, steer2, gas, brake)
    float& SteerAngle() { return Field<float>(this, 0x708); }
    float& GasPedal() { return Field<float>(this, 0x710); }
    float& BrakePedal() { return Field<float>(this, 0x714); }
    uint8_t& CreatedBy() { return Field<uint8_t>(this, 0x780); }  // DE: CVehicle ctor stores its createdBy arg at +0x780
    float& Health() { return Field<float>(this, 0x79C); }         // DE: SET_CAR_HEALTH handler 0x224; ctor 1000.0
    // DE: ctor zeroes the towing/being-towed pointers at +0x7A0/+0x7A8 [INFERENCE: 1.0 order, tow then trailer]
    CVehicle*& Trailer() { return Field<CVehicle*>(this, 0x7A8); }
#ifdef __ANDROID__  // CPlane landing gear position (1 up, 0 down): ManageLandingGear / SetGearDown / PreRender use +0xD54 (+0xD20 is another float)
    float& PlaneGear() { return Field<float>(this, 0xD54); }
#else
    float& PlaneGear() { return Field<float>(this, 0xD20); }
#endif
    int32_t& DoorLock() { return Field<int32_t>(this, 0x7EC); }  // DE: LOCK_CAR_DOORS handler 0x20A; ctor 1
    // DE: CAutomobile ctor zeroes the class/subclass pair (+0x890); VehDeformDE SubType = 0x894
    int32_t& VehicleClass() { return Field<int32_t>(this, 0x890); }
    int32_t& VehicleSubClass() { return Field<int32_t>(this, 0x894); }
    int16_t& RemapTxd() { return Field<int16_t>(this, 0x89A); }  // DE: [INFERENCE: previous remap int16 +0x898, remap +0x89A, texture ptr +0x8A0 (ctor zeroes +0x898/+0x8A0)]

    bool EngineOn() { return (VehicleFlagsLo() >> 4) & 1; }
    void SetEngineOn(bool v) { v ? VehicleFlagsLo() |= (1u << 4) : VehicleFlagsLo() &= ~(1u << 4); }
    bool LightsOn() { return (VehicleFlagsLo() >> 6) & 1; }
    bool SirenOn() { return (VehicleFlagsHi() >> 15) & 1; }  // bit 47 overall
    void SetSiren(bool v) { v ? VehicleFlagsHi() |= (1u << 15) : VehicleFlagsHi() &= ~(1u << 15); }
    bool IsBike() { return VehicleSubClass() == VEHICLE_TYPE_BIKE || VehicleSubClass() == VEHICLE_TYPE_BMX; }
    bool IsTrain() { return VehicleSubClass() == VEHICLE_TYPE_TRAIN; }
};

struct CObject : CPhysical {};

// DE: stride 0x1C0 (Players 0x1453EA730..0x1453EAAB0). PlayerData is embedded at +8 (CPed+0x5F0 points to it).
struct CPlayerInfo {
    CPlayerPed* ped;  // 0x00 DE: CREATE_PLAYER writes it, probe
    uint8_t _pad08[0xD8 - 0x08];
    CVehicle* remoteVehicle;  // 0xD8: the remote-controlled toy the player drives (CRemote), or null
    uint8_t _padE0[0xE8 - 0xE0];
    int32_t money;         // 0xE8 DE: STORE_SCORE handler 0x10B reads dword 0x1453EA818 = Players + 0xE8
    int32_t displayMoney;  // 0xEC [INFERENCE: follows money as in 1.0]
    uint8_t _padF0[0x110 - 0xF0];
    uint8_t playerState;   // 0x110 DE: IS_PLAYER_PLAYING handler 0x256 tests byte 0x1453EA840 == 0
    uint8_t _pad111[0x180 - 0x111];
    // DE: 0x180..0x186 = 1.0 +0x14C..+0x152 (every 1.0 offset after CPlayerData is +0x34 here). SET_PLAYER_NEVER_GETS_TIRED
    // (handler 0x330) writes +0x180, SET_PLAYER_FAST_RELOAD (0x331) +0x181, ADD_ARMOUR_TO_CHAR (0x35F) clamps with the bytes
    // at 0x1453EA8B3 (max health, +0x183) and 0x1453EA8B4 (max armour, +0x184), SET_PLAYER_CAN_DO_DRIVE_BY (0x501) writes +0x187.
    uint8_t notTired;      // 0x180
    uint8_t fastReload;    // 0x181
    uint8_t fireProof;     // 0x182 [INFERENCE: 1.0 order]
    uint8_t maxHealth;     // 0x183
    uint8_t maxArmour;     // 0x184
    uint8_t reward5;       // 0x185 side-mission rewards, 1.0 +0x151/+0x152 (Progress.cpp keeps them in the profile)
    uint8_t reward6;       // 0x186
    uint8_t canDoDriveBy;  // 0x187
    uint8_t _pad188[0x1C0 - 0x188];
};
static_assert(sizeof(CPlayerInfo) == 0x1C0);
static_assert(offsetof(CPlayerInfo, canDoDriveBy) == 0x187);

// CPool<T> header
// DE: {objects*, flags*, int size (+0x10), int firstFree (+0x14)}; handlers index flags[idx] == handle & 0xFF.
struct CPoolHeader {
    uint8_t* objects;
    int8_t* byteMap;  // bit 7 set = slot free; low 7 bits = reference counter
    int32_t size;
    int32_t firstFree;
};

inline CPoolHeader* PedPool() { return Ref<CPoolHeader*>(DE(CPools_ms_pPedPool)); }
inline CPoolHeader* VehiclePool() { return Ref<CPoolHeader*>(DE(CPools_ms_pVehiclePool)); }
inline CPoolHeader* ObjectPool() { return Ref<CPoolHeader*>(DE(CPools_ms_pObjectPool)); }
constexpr int kPedPoolElemSize = 0xB10;      // DE: 2832, handlers
constexpr int kVehiclePoolElemSize = 0xDB8;  // DE: 3512, handlers
constexpr int kObjectPoolElemSize = 0x248;   // DE: 584, handlers

// =====================================================================================
//  Globals
// =====================================================================================
inline CPlayerInfo* PlayerInfos() { return &Ref<CPlayerInfo>(DE(CWorld_Players)); }  // CWorld::Players[2]
inline int8_t& PlayerInFocus() { return Ref<int8_t>(DE(CWorld_PlayerInFocus)); }
inline uint32_t TimeMs() { return Ref<uint32_t>(DE(CTimer_m_snTimeInMilliseconds)); }
inline float TimeStep() { return Ref<float>(DE(CTimer_ms_fTimeStep)); }
// CPlayerInfo of a player ped (handles our remote player outside CWorld::Players).
inline CPlayerInfo* PlayerInfo(int slot) { return PlayerInfos() + slot; }

// A game world is loaded and the local player exists (not main menu / loading).
bool InGame();

// The UE game window and its back buffer. The window is the process's top-level "UnrealWindow"; its client size is the
// swap chain size. ScreenWidth/Height are the coordinate space of WorldToScreen and of the game's own 2D drawing
// (DE: RsGlobal virtual screen, map_ui.tsv RsGlobal::VirtualScreenWidth), not the back buffer.
void* GameWindow();  // HWND, null until the window exists
void BackBufferSize(int& w, int& h);
int ScreenWidth();
int ScreenHeight();
bool IsForeground();  // the game window is the foreground window

// TheCamera (CCamera, row TheCamera) and its CCam entries. Offsets: docs/de/map_camera.tsv (CameraAim, verified).
namespace cam {
// DE: cam i = TheCamera + 0x1B0 + i * 0x1B8; active index = u8 +0x5B (GET_ACTIVE_CAMERA_COORDINATES reads byte
// 0x1453E143B and indexes qword_1453E13E0[55 * idx + ...], 55 qwords = 0x1B8)
inline uint8_t& ActiveCamIndex() { return Ref<uint8_t>(DE(TheCamera_m_nActiveCam)); }
inline uintptr_t Active() { return DE(TheCamera) + 0x1B0 + (uintptr_t)ActiveCamIndex() * 0x1B8; }
inline uint16_t& Mode() { return Ref<uint16_t>(Active() + 0x00); }      // DE: map_camera.tsv CCam::m_nMode
// Android: CCam::Process_Fixed / GetVectorsReadyForRW write +0x110/+0x11C/+0x134, but in play those stay zero (self-test:
// up 0, source 0); +0xE8/+0x10C hold the live unit front/up there too. Source in play is unknown (+0xF4 is 3 km off).
inline CVector& Front() { return Ref<CVector>(Active() + 0xE8); }       // DE: GET_ACTIVE_CAMERA_POINT_AT handler 0x68E
inline CVector& Source() { return Ref<CVector>(Active() + 0xF4); }      // DE: GET_ACTIVE_CAMERA_COORDINATES handler 0x68D
inline CVector& Up() { return Ref<CVector>(Active() + 0x10C); }         // DE: map_camera.tsv CCam::m_vecUp
inline float& Fov() { return Ref<float>(DE(CDraw_ms_fFOV)); }           // DE: global, not per cam (map_camera.tsv)
inline float& Orientation() { return Ref<float>(DE(TheCamera) + 0x160); }  // DE: -(camera heading); +0x150 is CCutsceneMgr's finished marker (1.0)
inline uint16_t& WeaponMode() { return Ref<uint16_t>(DE(TheCamera_m_PlayerWeaponMode)); }  // DE: m_PlayerWeaponMode.m_nMode
inline uint8_t& UseMouse3rdPerson() { return Ref<uint8_t>(DE(TheCamera_m_bUseMouse3rdPerson)); }
// DE: SWITCH_WIDESCREEN (handler 0x2A3) writes word 0x1453E1420 = 256 (byte +0x41 = 1) for on; its low byte (+0x40) mirrors
// the high byte when turned off [INFERENCE: the +0x41 byte is the "wide screen on" state].
inline bool WideScreenOn() { return Ref<uint8_t>(DE(TheCamera) + 0x41) != 0; }
// Gone in DE (CameraAim, map_camera.tsv): per-cam alpha/beta and the crosshair multipliers (the aim code uses
// constants), the camera's own FOV (global above).
}  // namespace cam

// =====================================================================================
//  Functions
// =====================================================================================
// DE: FindPlayerPed (0x14116EF00) is small and inlined elsewhere; id < 0 = PlayerInFocus.
inline CPlayerPed* FindPlayerPed(int id = -1) { return Call<CPlayerPed*>(DE(FindPlayerPed), id); }
// The vehicle the player's ped is in (null on foot). Done on the view: no DE fn needed.
CVehicle* FindPlayerVehicle(int id = -1);

// Pool handles: (index << 8) | flag byte, as the script commands pack them (DE: opcode handlers).
int GetPedRef(CPed* ped);
CPed* GetPed(int handle);
int GetVehicleRef(CVehicle* v);
CVehicle* GetVehicle(int handle);
int GetObjectRef(CObject* o);
CObject* GetObject(int handle);
// Checks that a pointer still refers to a live entity in the corresponding pool.
bool IsPedValid(CPed* ped);
bool IsVehicleValid(CVehicle* v);
bool IsObjectValid(CObject* o);
// The slots the copies leave to the game. A pool's new gives null when it is full and the script commands that create
// people, cars and objects crash on it, a mission's too; the game itself frees its own random people and cars below 8
// free slots, never the copies (they are script entities).
constexpr int kKeepPeds = 12, kKeepVehicles = 10, kKeepObjects = 20;
bool HasRoom(CPoolHeader* pool, int keep, const char* what);  // more than keep slots free, or a warning now and then

// Streaming flags as 1.0 (DE: REQUEST_MODEL passes 0xC = MISSION_REQUIRED | KEEP_IN_MEMORY; MarkNotNeeded clears 4).
void RequestModel(int model, int flags = 2 /* STREAMING_GAME_REQUIRED: MarkModelNotNeeded clears it */);
void RequestCopyModel(int model, bool mission);  // for a copy of the other game's person or car
void LoadAllRequestedModels(bool onlyPriority = false);
bool IsModelLoaded(int model);
int ModelLoadState(int model);  // 0 not asked for, 1 in memory, 2 asked for, 3 being read, 4 finishing; -1 no such model
bool LoadModelNow(int model);  // request + blocking load
int8_t TrueArea(CEntity* e);   // its area, with a door's fade seen through
void MarkModelNotNeeded(int model);
bool IsValidModel(int model);
bool IsVehicleModel(int model);
bool IsPedModel(int model);
bool IsObjectModel(int model);  // known here and neither a ped nor a vehicle: what CREATE_OBJECT and pickups can use

void WorldAdd(CEntity* e);
void WorldRemove(CEntity* e);

// Moves an entity without physics (matrix + UE actor).
void SetEntityPosition(CEntity* e, const CVector& pos);
// The light of an interior, as going through its door sets it (CEntryExit::TransitionFinished: the timecycle's extra
// colour of the interior's own entrance nearest to pos), or none outside. For players moved there by our code.
void LightArea(int area, const CVector& pos);
// The street door into interior `area` whose inside door is in the same building as `inside` (one area holds many: all
// the Bincos), the one nearest `hint` (where the player came from): a CEntryExit, or null. Going through it sets it on
// the ped (CPed::m_pEnex: the radar centres on it, a death inside comes back by the hospital nearest it, the interior
// manager starts the shop's scripts).
void* StreetDoorOf(int area, const CVector& inside, const CVector& hint);
CVector DoorSpot(void* enex);  // the middle of its entrance
// World -> screen (game screen space = ScreenWidth() x ScreenHeight()). Returns false when behind the camera.
bool WorldToScreen(const CVector& world, float& sx, float& sy, float& depth);

// Logs and checks every view above against the live game (CJ position vs matrix, health, model, pools, camera, clock...).
// Every line is `SELFTEST PASS|FAIL|SKIP <view>: <detail>`. Call once in a running game; call again a few frames later to
// check that the clock advances. `withVehicle` also spawns a car beside the player, checks the vehicle view and deletes it
// (diagnostics in a real session leave it off). True when every check passed.
bool SelfTest(bool withVehicle = false);

}  // namespace game
