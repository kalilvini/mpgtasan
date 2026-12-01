#pragma once
// Serialisable snapshots of a player (shared by the sender and the receiver).
#include <cstdint>

#include "common/lib/buffer/Buffer.h"
#include "entities/player/PadReplay.h"
#include "shared/game/Game.h"

namespace coop {

// The camera as the game's aim and walk code sees it (DE: docs/de/map_camera.tsv): the active cam and cam 0
// {mode, Front, Source, Up}, PlayerWeaponMode (12 B), AimingTargetCoors, mouse-3rd flag, global FOV, TheCamera+0x160.
struct CameraState {
    uint16_t mode = 0;
    uint8_t weaponMode[12] = {};  // CCamera::m_PlayerWeaponMode raw: u16 mode, f32 duration, i16 min/max zoom
    float fov = 70.0f;
    game::CVector front{0, 1, 0};
    game::CVector sourceOffset{0, -3, 1};  // camera position relative to the ped
    game::CVector up{0, 0, 1};
    game::CVector aimOffset{0, 0, 0};      // CCamera::m_vecAimingTargetCoors relative to the ped
    float orientation = 0;                 // TheCamera+0x160 = -(camera heading): the player task turns the ped by it
    float lookPitch = 0;
    bool useMouse3rd = true;
    // in a car: its camera looks aside (the drive-by's side), and its player may not shoot from it (CPlayerInfo drive-by
    // flag off: a mission's rule)
    bool lookLeft = false, lookRight = false, driveByOff = false;

    uint16_t WeaponMode() const { return (uint16_t)(weaponMode[0] | weaponMode[1] << 8); }
    void Write(Writer& w) const;
    void Read(Reader& r);
};

struct OnFootState {
    uint32_t time = 0;  // sender clock (ms)
    game::CVector pos, vel;
    float rotation = 0, aimRotation = 0;
    uint8_t health = 100, armour = 0;
    uint8_t weapon = 0;
    uint16_t ammo = 0;
    uint8_t flags = 0;   // F_*
    uint8_t flags2 = 0;  // F2_*
    int8_t area = 0;
    uint8_t moveState = 0;
    uint8_t wanted = 0;  // stars, shown on the name tag
    uint16_t trainId = 0;  // F_IN_TRAIN: the id Trains gave the rider's train (0 = unknown) and its carriage index
    uint8_t trainCar = 0;
    uint8_t driveBy = 0; // D_*: what an occupant's drive-by reads (look/fire buttons) and whether its drive-by task runs
    input::Table input;  // the sender's CPad getter results (replayed by the copy)
    CameraState cam;

    enum : uint8_t { F_DUCKING = 1, F_IN_AIR = 2, F_DEAD = 4, F_SWIMMING = 8, F_JETPACK = 16, F_IN_TRAIN = 32, F_PHONE = 64, F_AIMING = 128 };
    // F2_DOOR: going through a door of an entrance (CEntryExitManager::ms_exitEnterState). F2_TASK_WALK: a task walks it,
    // not its pad (a door's walk-in, a script's go-to); 1.0 has it as bit 128 of flags, which DE's F_AIMING holds
    enum : uint8_t { F2_DOOR = 1, F2_TASK_WALK = 2 };

    void Write(Writer& w) const;
    bool Read(Reader& r);
};

}  // namespace coop
