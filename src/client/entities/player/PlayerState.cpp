#include "entities/player/PlayerState.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace coop {

static Vec3 V(const game::CVector& v) { return {v.x, v.y, v.z}; }
static game::CVector G(const Vec3& v) { return {v.x, v.y, v.z}; }

void CameraState::Write(Writer& w) const {
    w.U16(mode);
    w.Raw(weaponMode, sizeof weaponMode);
    w.F32(fov);
    w.VecQ(V(front), 1.0f);
    w.VecQ(V(sourceOffset), 64.0f);
    w.VecQ(V(up), 1.0f);
    w.VecQ(V(aimOffset), 2000.0f);
    w.Angle(orientation);
    w.I16(Writer::Quant(lookPitch, 3.2f));
    w.U8((useMouse3rd ? 1 : 0) | (lookLeft ? 2 : 0) | (lookRight ? 4 : 0) | (driveByOff ? 8 : 0));
}

void CameraState::Read(Reader& r) {
    mode = r.U16();
    r.Raw(weaponMode, sizeof weaponMode);
    fov = r.F32();
    front = G(r.VecQ(1.0f));
    sourceOffset = G(r.VecQ(64.0f));
    up = G(r.VecQ(1.0f));
    aimOffset = G(r.VecQ(2000.0f));
    orientation = game::WrapAngle(r.Angle());
    lookPitch = r.I16() / 32767.0f * 3.2f;
    uint8_t bits = r.U8();
    useMouse3rd = bits & 1, lookLeft = bits & 2, lookRight = bits & 4, driveByOff = bits & 8;
}

void OnFootState::Write(Writer& w) const {
    w.U32(time);
    w.Vec(V(pos));
    w.VecQ(V(vel), 40.0f);
    w.Angle(rotation);
    w.Angle(aimRotation);
    w.U8(health);
    w.U8(armour);
    w.U8(weapon);
    w.U16(ammo);
    w.U8(flags);
    w.U8(flags2);
    w.I8(area);
    w.U8(moveState);
    w.U8(wanted);
    w.U8(driveBy);
    w.U16(trainId);
    w.U8(trainCar);
    input.Write(w);
    cam.Write(w);
}

bool OnFootState::Read(Reader& r) {
    time = r.U32();
    pos = G(r.Vec());
    vel = G(r.VecQ(40.0f));
    rotation = game::WrapAngle(r.Angle());
    aimRotation = game::WrapAngle(r.Angle());
    health = r.U8();
    armour = r.U8();
    weapon = r.U8();
    ammo = r.U16();
    flags = r.U8();
    flags2 = r.U8();
    area = r.I8();
    moveState = r.U8();
    wanted = r.U8();
    driveBy = r.U8();
    trainId = r.U16();
    trainCar = r.U8();
    if (!input.Read(r)) return false;
    cam.Read(r);
    return r.Ok();
}

}  // namespace coop
