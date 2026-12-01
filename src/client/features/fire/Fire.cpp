// Fires, explosions, projectiles and water cannons both games share. Fires on the ground from explosions and molotovs start in each
// game by themselves (those are synced, see below), so only these travel: a fire on a player, a ped or a vehicle this game owns (shot with a molotov,
// a flamethrower, a burning car), and the host's mission fires (START_SCRIPT_FIRE). The other game lights the same
// fire on its copy of the entity, or at the spot: such a fire never spreads, never burns the copy (copies are
// fireproof, the proof is lifted only to light it) and goes out when the owner's fire does. A copy this game's player
// puts out (water, an extinguisher) puts the owner's fire out too: the partner helps with the host's firefighting.
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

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

constexpr int kFires = 60;
enum : uint8_t { FIRE_START = 1, FIRE_STOP = 2, FIRE_OUT = 3 };  // OUT: a copy was put out, to the owner
enum : uint8_t { ON_SPOT = 0, ON_VEHICLE = 1, ON_PED = 2, ON_PLAYER = 3 };

// DE: CFire m_aFires[60] (0x1453E3940), 0x108 bytes each: +0 flags (1 active, 2 by script, 4 noise), +4 pos, +0x10 target
// entity, +0x18 creator, +0x20 end time, +0x24 strength (StartFire 0x141141D70, StartEntityFire 0x141141F70, Extinguish 0x141143090)
uintptr_t Fire(int i) { return DE(CFireManager_m_aFires) + (uintptr_t)i * 0x108; }
bool Active(uintptr_t f) { return Ref<uint8_t>(f) & 1; }
CEntity* Target(uintptr_t f) { return Ref<CEntity*>(f + 0x10); }
void Extinguish(uintptr_t f) { Call<void>(DE(CFire_Extinguish), (void*)f); }

struct Sent {
    uint16_t id;
    CEntity* target;
};
std::map<uintptr_t, Sent> g_sent;         // our fires the other game copied
struct Copy {
    uintptr_t fire;
    uint8_t from;      // whose fire it copies
    CEntity* target;   // what it burns (nullptr: a spot)
    CVector at;        // a spot's place
    bool script = false;       // a script's fire on a car (Light): a script's here too
    uint16_t entityId = 0;     // the car's id (lit again with it)
    int relit = 0;
    uint64_t litMs = 0;
};
std::map<uint16_t, Copy> g_copies;    // fires lit here for the other game, by its id
struct Pending {
    uint8_t from, kind;
    uint16_t entityId;
    CVector pos;
    float strength;
    bool script;
    uint64_t untilMs;
};
std::map<uint16_t, Pending> g_pending;
uint16_t g_nextId = 1;
uint64_t g_scanMs = 0;
uintptr_t g_e2eSpot = 0, g_e2ePedFire = 0;  // E2E (SACOOP_E2E_WORLDB): the spot fire stands in for a mission's

// The copy's own fire still: the fire manager gives a slot that went out to the next fire (a molotov lights several),
// and a fire of this game taken for the copy was never sent, and the owner's FIRE_STOP put it out.
bool Burns(const Copy& c) {
    if (!Active(c.fire) || Target(c.fire) != c.target) return false;
    return c.target || (Ref<CVector>(c.fire + 0x04) - c.at).Length() < 0.5f;
}

bool IsCopy(uintptr_t f) {
    for (auto& [id, c] : g_copies)
        if (c.fire == f && Burns(c)) return true;
    return false;
}

// this game's player could have put it out: close, with water or an extinguisher (a fire truck's cannon, weapon 42)
bool PlayerFighting(const CVector& at) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || (me->GetPosition() - at).Length() > 30.0f) return false;
    if (me->InVehicle()) return me->Vehicle() && me->Vehicle()->ModelIndex() == 407;  // FIRETRUK
    return me->ActiveWeapon().type == 42;
}

// what the other game knows this burning entity as; false when it does not know it
bool Describe(CEntity* e, uint8_t& kind, uint16_t& id) {
    if (!e) return false;
    if (e->IsPed()) {
        if (e == (CEntity*)FindPlayerPed(0)) return kind = ON_PLAYER, id = Net().MyId(), true;
        NetPed* np = Peds::Instance().Find((CPed*)e);
        return np && np->owner == Net().MyId() && (kind = ON_PED, id = np->netId, true);
    }
    if (e->Type() == ENTITY_TYPE_VEHICLE) {
        NetVehicle* nv = Vehicles::Instance().Find((CVehicle*)e);
        return nv && !Vehicles::Instance().IsMirror(*nv) && (kind = ON_VEHICLE, id = nv->netId, true);
    }
    return false;
}

// the copy of what burns in the other game
CEntity* Resolve(uint8_t kind, uint16_t id) {
    if (kind == ON_VEHICLE) {
        NetVehicle* nv = Vehicles::Instance().Find(id);
        return nv && nv->veh && IsVehicleValid(nv->veh) ? (CEntity*)nv->veh : nullptr;
    }
    if (kind == ON_PED) return (CEntity*)GetPed(Peds::Instance().HandleOf(id));
    if (kind == ON_PLAYER) {
        RemotePlayer* rp = Players::Instance().Get((uint8_t)id);
        return rp ? (CEntity*)rp->ped : nullptr;
    }
    return nullptr;
}

void SendStop(uint16_t id) {
    Writer w(proto::G_FIRE);
    w.U8(FIRE_STOP);
    w.U16(id);
    Net().Send(proto::CH_RELIABLE, w);
}

void Scan() {
    for (int i = 0; i < kFires; ++i) {
        uintptr_t f = Fire(i);
        auto sent = g_sent.find(f);
        if (!Active(f) || IsCopy(f)) {
            if (sent != g_sent.end()) {
                SendStop(sent->second.id);
                g_sent.erase(sent);
            }
            continue;
        }
        CEntity* target = Target(f);
        if (sent != g_sent.end()) {
            if (sent->second.target == target) continue;
            SendStop(sent->second.id);  // the slot holds another fire now
            g_sent.erase(sent);
        }
        uint8_t kind = ON_SPOT;
        uint16_t entityId = 0;
        bool script = Ref<uint8_t>(f) & 2;  // bCreatedByScript
        if (target ? !Describe(target, kind, entityId) : !(script && ((Net().IsHost() && (HostReplicating() || f == g_e2eSpot)) || SideLeading()))) continue;
        // the owner in its top bits, as a vehicle's: the copies of two players' fires are kept by the id alone
        uint16_t id = (uint16_t)(((Net().MyId() + 1) << 12) | (g_nextId++ & 0x0FFF));
        g_sent[f] = {id, target};
        CVector pos = Ref<CVector>(f + 0x04);
        Writer w(proto::G_FIRE);
        w.U8(FIRE_START);
        w.U16(id);
        w.U8(kind);
        w.U16(entityId);
        w.Vec({pos.x, pos.y, pos.z});
        w.F32(Ref<float>(f + 0x24));  // m_fStrength
        w.U8(script && kind == ON_VEHICLE ? 1 : 0);  // START_CAR_FIRE (the fire job's burning car)
        Net().Send(proto::CH_RELIABLE, w);
        LOGD("Fire %04X sent (on %d %04X)", id, kind, entityId);
    }
}

void Light(uint8_t from, uint16_t id, uint8_t kind, uint16_t entityId, const CVector& pos, float strength, bool script = false) {
    uintptr_t fire = 0;
    if (kind == ON_SPOT) {
        // CFireManager::StartFire(this, CVector*, size, bool, creator, lifetime, generations): no spreading
        fire = Call<uintptr_t>(DE(CFireManager_StartFire), (void*)nullptr, &pos, 1.0f, (uint8_t)1, (CEntity*)nullptr, (uint32_t)600000, (int8_t)0);
        if (fire) Ref<float>(fire + 0x24) = strength;  // DE: one fx for every size (CreateFxSysForStrength ignores it)
    } else {
        CEntity* e = Resolve(kind, entityId);
        if (!e) {
            if (!g_pending.count(id)) LOGD("Fire %04X waits for its copy (on %d %04X)", id, kind, entityId);
            g_pending[id] = {from, kind, entityId, pos, strength, script, NowMs() + 10000};
            return;
        }
        auto* p = (CPhysical*)e;
        uint32_t flags = p->PhysicalFlags();
        p->PhysicalFlags() = flags & ~CPhysical::PF_FIRE_PROOF;
        // CFireManager::StartEntityFire(this, target, creator, size [xmm3], bool, lifetime, generations)
        fire = Call<uintptr_t>(DE(CFireManager_StartEntityFire), (void*)nullptr, e, (CEntity*)nullptr, 0.8f, (int)1, (uint32_t)600000, (int8_t)0);
        p->PhysicalFlags() = flags;
        if (fire && script && kind == ON_VEHICLE) Ref<uint8_t>(fire) |= 2;
    }
    if (!fire) return;
    bool scripts = script && kind == ON_VEHICLE;
    int relit = g_copies.count(id) ? g_copies[id].relit : 0;
    g_copies[id] = {fire, from, Target(fire), Ref<CVector>(fire + 0x04), scripts, entityId, relit, NowMs()};
    LOGD("Fire %04X lit (on %d %04X%s)", id, kind, entityId, scripts ? ", a script's" : "");
}

void Drop(const Copy& c) {
    if (Burns(c)) Extinguish(c.fire);
    if (c.script && !Active(c.fire)) Ref<uint8_t>(c.fire) &= ~2;
}

void PutOut(uint16_t id) {
    g_pending.erase(id);
    auto it = g_copies.find(id);
    if (it == g_copies.end()) return;
    Drop(it->second);
    g_copies.erase(it);
}

// a player's fires are gone with its game (it left or started over): theirs here burned on for ten minutes
void PutOutCopiesOf(uint8_t from) {
    for (auto it = g_pending.begin(); it != g_pending.end();) it = it->second.from == from ? g_pending.erase(it) : std::next(it);
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        if (it->second.from != from) {
            ++it;
            continue;
        }
        Drop(it->second);
        it = g_copies.erase(it);
    }
}

void LightPending() {
    for (auto it = g_pending.begin(); it != g_pending.end();) {
        uint16_t id = it->first;
        Pending p = it->second;
        if (NowMs() > p.untilMs) {
            LOGD("Fire %04X: its copy never came", id);
            it = g_pending.erase(it);
        } else if (Resolve(p.kind, p.entityId)) {
            it = g_pending.erase(it);
            Light(p.from, id, p.kind, p.entityId, p.pos, p.strength, p.script);
        } else {
            ++it;
        }
    }
}

// the owner's side of FIRE_OUT: its fire goes out as the copy did
void PutOutOwn(uint16_t id) {
    for (auto it = g_sent.begin(); it != g_sent.end(); ++it)
        if (it->second.id == id) {
            if (Active(it->first)) Extinguish(it->first);
            g_sent.erase(it);
            SendStop(id);  // its copies in the other games
            LOGI("Fire %04X put out by the other player", id);
            return;
        }
}

// ---------------------------------------------------------------- explosions
// A blast (a grenade, a rocket, a Rhino's shell, a bomb, a mission's explosion) goes off in the game of whoever set it
// off, and the other game sets off the same one in the name of its copy of the creator: its damage there falls on
// what that game owns (Damage.cpp). A blast here of the other side's copy (a rocket or a grenade its copy of the other
// player fired) is left out, the real one comes. Cars, boats, planes and objects blow up in each game by their own
// sync, and a molotov's burst lights the fires each game has.
bool IsBlast(int type) {  // eExplosionType: GRENADE, ROCKET, WEAK_ROCKET, MINE, TANK_FIRE, SMALL
    return type == 0 || type == 2 || type == 3 || type == 8 || type == 10 || type == 11;
}

// the other player, its car, or a ped or a car of the other game (a copy here)
bool OtherSide(CEntity* e) {
    if (!e) return false;
    if (e->IsPed()) {
        NetPed* np = Peds::Instance().Find((CPed*)e);
        return Players::Instance().FindByPed((CPed*)e) || (np && np->owner != Net().MyId());
    }
    NetVehicle* nv = e->Type() == ENTITY_TYPE_VEHICLE ? Vehicles::Instance().Find((CVehicle*)e) : nullptr;
    return nv && Vehicles::Instance().IsMirror(*nv);
}

// DE: AddExplosion(victim, creator, type, CVector* pos, lifetime, sound, shake [float], visible) (0x1413E8210; the position
// travels by pointer on x64)
using AddExplosionFn = char (*)(CEntity*, CEntity*, int, const CVector*, uint32_t, uint8_t, float, uint8_t);
#ifdef __ANDROID__  // CExplosion::AddExplosion(CEntity*, CEntity*, eExplosionType, CVector, uint, uchar, float, uchar): position by value
using AddExplosionAbi = char (*)(CEntity*, CEntity*, int, CVector, uint32_t, uint8_t, float, uint8_t);
AddExplosionAbi g_origAddExplosionAbi = nullptr;
char OrigAddExplosion(CEntity* v, CEntity* c, int t, const CVector* p, uint32_t l, uint8_t s, float sh, uint8_t vis) {
    return g_origAddExplosionAbi(v, c, t, *p, l, s, sh, vis);
}
AddExplosionFn g_origAddExplosion = &OrigAddExplosion;
#else
AddExplosionFn g_origAddExplosion = nullptr;
#endif
bool g_settingOff = false;  // a blast of the other game

char HookAddExplosion(CEntity* victim, CEntity* creator, int type, const CVector* pos, uint32_t lifetime, uint8_t sound, float shake,
                      uint8_t visible) {
    if (pos && Net().Online() && core::IsPlayerReady() && IsBlast(type) && !g_settingOff) {
        if (OtherSide(creator)) return 0;
        uint8_t kind = ON_SPOT;
        uint16_t id = 0;
        if (!Describe(creator, kind, id)) kind = ON_SPOT, id = 0;  // nobody's, a SAM site's: on the spot
        Writer w(proto::G_EXPLOSION);
        w.U8(kind);
        w.U16(id);
        w.U8((uint8_t)type);
        w.Vec({pos->x, pos->y, pos->z});
        w.U32(lifetime);
        w.U8(sound);
        w.F32(shake);
        w.U8(visible);
        Net().Send(proto::CH_RELIABLE, w);
    }
    return g_origAddExplosion(victim, creator, type, pos, lifetime, sound, shake, visible);
}

void DropCharges(CEntity* creator, const CVector& at, float within);

void HandleExplosion(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    uint16_t id = r.U16();
    int type = r.U8();
    Vec3 p = r.Vec();
    uint32_t lifetime = r.U32();
    uint8_t sound = r.U8();
    float shake = r.F32();
    uint8_t visible = r.U8();
    if (!r.Ok() || !core::IsPlayerReady() || !IsBlast(type)) return;
    CEntity* creator = Resolve(kind, id);
    if (kind != ON_SPOT && !creator) return;  // its creator is not here: far away, in another interior
    g_settingOff = true;
    CVector at{p.x, p.y, p.z};
    g_origAddExplosion(nullptr, creator, type, &at, lifetime, sound, shake, visible);
    g_settingOff = false;
    if (type == 0 && creator) DropCharges(creator, CVector{p.x, p.y, p.z}, 3.0f);
    LOGI("Explosion of player %d set off (type %d at %.1f %.1f %.1f, by %d %04X)", from, type, p.x, p.y, p.z, kind, id);
}

// ---------------------------------------------------------------- projectiles
// A grenade, a molotov, tear gas, a rocket, a bomb or a flare flies in the game that threw or fired it, and the other
// game throws the same one from the same spot at the same speed in the name of its copy of the thrower, to be seen:
// it goes off there without harm (a blast of the other side is left out, above) and the real blast comes. A projectile
// here of the other side's copy (its copy of the other player throwing) is left out the same way. Satchel charges
// stay in the game that planted them, the other one gets their blasts.
// DE: gaProjectileInfo[32], 0x38 bytes each, active byte at +0x24 (the row points at entry 0's); ms_apProjectile[32] pointers
constexpr int WEAPON_SATCHEL = 39;
bool Thrown(int weapon) { return (weapon >= 16 && weapon <= 21) || weapon == WEAPON_SATCHEL || weapon == 58; }  // GRENADE..FREEFALL_BOMB, SATCHEL, FLARE

void DropCharges(CEntity* creator, const CVector& at, float within) {
    if (!game::de::Has(game::de::Id::CProjectileInfo_gaProjectileInfo) || !game::de::Has(game::de::Id::CProjectileInfo_ms_apProjectile)) return;
    for (int i = 0; i < 32; ++i) {
        uintptr_t info = (DE(CProjectileInfo_gaProjectileInfo) - 0x1C) + (uintptr_t)i * 0x38;
        auto* obj = Ref<CPhysical*>(DE(CProjectileInfo_ms_apProjectile) + (uintptr_t)i * 8);
        if (obj && Ref<int32_t>(info) == WEAPON_SATCHEL && Ref<uint8_t>(info + 0x1C) &&
            (!creator || Ref<CEntity*>(info + 8) == creator) &&
            (obj->GetPosition() - at).Length() <= within) {
            Ref<uint8_t>(info + 0x1C) = 0;
            WorldRemove(obj);
        }
    }
}

uint32_t ActiveProjectiles() {
    uint32_t mask = 0;
    for (int i = 0; i < 32; ++i)
        if (Ref<uint8_t>(DE(CProjectileInfo_gaProjectileInfo) + (uintptr_t)i * 0x38)) mask |= 1u << i;
    return mask;
}
CPhysical* NewProjectile(uint32_t before) {
    uint32_t added = ActiveProjectiles() & ~before;
    for (int i = 0; i < 32; ++i)
        if (added & (1u << i)) return Ref<CPhysical*>(DE(CProjectileInfo_ms_apProjectile) + (uintptr_t)i * 8);
    return nullptr;
}

// a target both games know (the other player, a copy), unlike Describe: a heat-seeking rocket's
bool DescribeAny(CEntity* e, uint8_t& kind, uint16_t& id) {
    if (!e || Describe(e, kind, id)) return e != nullptr;
    if (e->IsPed()) {
        if (RemotePlayer* rp = Players::Instance().FindByPed((CPed*)e)) return kind = ON_PLAYER, id = rp->id, true;
        NetPed* np = Peds::Instance().Find((CPed*)e);
        return np && (kind = ON_PED, id = np->netId, true);
    }
    NetVehicle* nv = e->Type() == ENTITY_TYPE_VEHICLE ? Vehicles::Instance().Find((CVehicle*)e) : nullptr;
    return nv && (kind = ON_VEHICLE, id = nv->netId, true);
}

// DE: AddProjectile(creator, weapon, CVector* pos, float force [xmm3], const CVector* dir, target) (0x1413E9960)
using AddProjectileFn = bool (*)(CEntity*, int, const CVector*, float, const CVector*, CEntity*);
#ifdef __ANDROID__  // CProjectileInfo::AddProjectile(CEntity*, eWeaponType, CVector, float, CVector*, CEntity*)
using AddProjectileAbi = bool (*)(CEntity*, int, CVector, float, const CVector*, CEntity*);
AddProjectileAbi g_origAddProjectileAbi = nullptr;
bool OrigAddProjectile(CEntity* c, int w, const CVector* p, float f, const CVector* d, CEntity* t) { return g_origAddProjectileAbi(c, w, *p, f, d, t); }
AddProjectileFn g_origAddProjectile = &OrigAddProjectile;
#else
AddProjectileFn g_origAddProjectile = nullptr;
#endif
bool g_throwing = false;  // a projectile of the other game

bool HookAddProjectile(CEntity* creator, int weapon, const CVector* pos, float force, const CVector* dir, CEntity* target) {
    bool shared = Net().Online() && core::IsPlayerReady() && !g_throwing;
    if (shared && OtherSide(creator)) return false;
    uint32_t before = ActiveProjectiles();
    bool ok = g_origAddProjectile(creator, weapon, pos, force, dir, target);
    CPhysical* obj = ok && shared && Thrown(weapon) ? NewProjectile(before) : nullptr;
    if (!obj) return ok;
    uint8_t kind = ON_SPOT, targetKind = ON_SPOT;
    uint16_t id = 0, targetId = 0;
    if (!Describe(creator, kind, id)) kind = ON_SPOT, id = 0;
    if (!DescribeAny(target, targetKind, targetId)) targetKind = ON_SPOT, targetId = 0;
    CVector at = obj->GetPosition(), speed = obj->MoveSpeed();
    Writer w(proto::G_PROJECTILE);
    w.U8(kind);
    w.U16(id);
    w.U8((uint8_t)weapon);
    w.F32(force);
    w.Vec({at.x, at.y, at.z});
    w.Vec({speed.x, speed.y, speed.z});
    w.U8(targetKind);
    w.U16(targetId);
    Net().Send(proto::CH_RELIABLE, w);
    return ok;
}

void HandleProjectile(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    uint16_t id = r.U16();
    int weapon = r.U8();
    float force = r.F32();
    Vec3 p = r.Vec(), v = r.Vec();
    uint8_t targetKind = r.U8();
    uint16_t targetId = r.U16();
    if (!r.Ok() || !core::IsPlayerReady() || !Thrown(weapon)) return;
    CEntity* creator = Resolve(kind, id);
    if (kind == ON_SPOT) {  // a SAM site's: in the sender's name, so that it goes off here without harm
        RemotePlayer* rp = Players::Instance().Get(from);
        creator = rp ? (CEntity*)rp->ped : nullptr;
    }
    if (!creator) return;  // far away, in another interior
    CEntity* target = targetKind == ON_PLAYER && targetId == Net().MyId() ? (CEntity*)FindPlayerPed(0)
                      : targetKind == ON_SPOT                             ? nullptr
                                                                          : Resolve(targetKind, targetId);
    CVector at{p.x, p.y, p.z}, speed{v.x, v.y, v.z}, dir = speed;
    float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (len > 0.001f) dir = {dir.x / len, dir.y / len, dir.z / len};
    uint32_t before = ActiveProjectiles();
    g_throwing = true;
    bool ok = g_origAddProjectile(creator, weapon, &at, force, &dir, target);
    g_throwing = false;
    CPhysical* obj = ok ? NewProjectile(before) : nullptr;
    if (!obj) return;
    obj->SetPositionRaw(at);  // where and how fast it left the other game, whatever the copy's aim here
    obj->MoveSpeed() = speed;
    if (weapon == WEAPON_SATCHEL && game::de::Has(game::de::Id::CProjectileInfo_gaProjectileInfo) && game::de::Has(game::de::Id::CProjectileInfo_ms_apProjectile)) {
        for (int i = 0; i < 32; ++i)
            if (Ref<CPhysical*>(DE(CProjectileInfo_ms_apProjectile) + (uintptr_t)i * 8) == obj)
                Ref<uint32_t>(DE(CProjectileInfo_gaProjectileInfo) - 0x1C + (uintptr_t)i * 0x38 + 0x18) = 0;
    }
    LOGI("Projectile of player %d thrown (weapon %d at %.1f %.1f %.1f, by %d %04X)", from, weapon, p.x, p.y, p.z, kind, id);
}

// ---------------------------------------------------------------- water cannons
// A fire truck's or a SWAT van's water jet (CVehicle::FireTruckControl each frame it shoots) shoots from the other game's
// copy of the vehicle too, and puts out and knocks down there what it reaches.
// DE: CWaterCannons::UpdateOne is inlined in FireTruckControl (0x14128F7A0): 3 cannons x 0x740 B at aCannons, +0 the vehicle
// (low dword of its pointer), +4 i16 head, +8 ms, section k (head+1) of 64: point at k*12 and speed at 0x300 + k*12 (CVector),
// the section's active byte at 0x60C + head. A jet here is made the way that code makes one.
constexpr uintptr_t kCannonSize = 0x740;
constexpr int kCannons = 3;
struct Jet {
    CVector offset, speed;  // where it leaves the vehicle, how fast
    uint64_t ms;
};
std::map<uint16_t, Jet> g_jets;          // the other game's, by vehicle
std::map<uint16_t, uint64_t> g_jetSent;  // ours: when each was sent

uintptr_t CannonOf(uint32_t id) {
    for (int i = 0; i < kCannons; ++i)
        if (Ref<uint32_t>(DE(CWaterCannons_aCannons) + i * kCannonSize) == id) return DE(CWaterCannons_aCannons) + i * kCannonSize;
    return 0;
}

void ShootJet(CVehicle* veh, const CVector& start, const CVector& speed) {
    uint32_t id = (uint32_t)(uintptr_t)veh;
    uintptr_t c = CannonOf(id);
    if (!c) {
        if (!(c = CannonOf(0))) return;  // all three busy
        Ref<uint32_t>(c + 8) = TimeMs();
        Ref<int16_t>(c + 4) = 0;
        memset((void*)(c + 0x60C), 0, 64);
        Ref<uintptr_t>(c + 0x658) = c;
        Ref<int16_t>(c + 0x708) = 1;
        memset((void*)(c + 0x70C), 0, 12);
        Ref<uint32_t>(c) = id;
    }
    int head = Ref<int16_t>(c + 4);
    Ref<CVector>(c + (head + 1) * 12) = start;
    Ref<CVector>(c + 0x300 + (head + 1) * 12) = speed;
    Ref<uint8_t>(c + 0x60C + head) = 1;
}

using FireTruckFn = void (*)(void*, void*);
FireTruckFn g_origFireTruck = nullptr;
void HookFireTruck(void* veh, void* a2) {
    g_origFireTruck(veh, a2);
    if (!Net().Online() || !core::IsPlayerReady()) return;
    uintptr_t c = CannonOf((uint32_t)(uintptr_t)veh);
    NetVehicle* nv = c ? Vehicles::Instance().Find((CVehicle*)veh) : nullptr;
    if (!nv || Vehicles::Instance().IsMirror(*nv) || !IsVehicleValid(nv->veh) || NowMs() - g_jetSent[nv->netId] < 66) return;
    g_jetSent[nv->netId] = NowMs();
    int head = Ref<int16_t>(c + 4);
    CVector at = Ref<CVector>(c + (head + 1) * 12) - nv->veh->GetPosition(), speed = Ref<CVector>(c + 0x300 + (head + 1) * 12);
    Writer w(proto::G_WATER_CANNON);
    w.U16(nv->netId);
    w.Vec({at.x, at.y, at.z});
    w.Vec({speed.x, speed.y, speed.z});
    Net().Send(proto::CH_STATE, w);
}

void ShootJets() {
    for (auto it = g_jets.begin(); it != g_jets.end();) {
        NetVehicle* nv = Vehicles::Instance().Find(it->first);
        if (NowMs() - it->second.ms > 200 || !nv || !IsVehicleValid(nv->veh)) {  // it stopped shooting
            it = g_jets.erase(it);
            continue;
        }
        ShootJet(nv->veh, nv->veh->GetPosition() + it->second.offset, it->second.speed);
        ++it;
    }
}

class Fires : public Module {
public:
    const char* Name() const override { return "Fires"; }

    void OnInstallHooks() override {
        const game::de::Id need[] = {game::de::Id::CFireManager_m_aFires, game::de::Id::CFireManager_StartFire, game::de::Id::CFireManager_StartEntityFire,
                                     game::de::Id::CFire_Extinguish, game::de::Id::CExplosion_AddExplosion, game::de::Id::CProjectileInfo_AddProjectile,
                                     game::de::Id::CProjectileInfo_gaProjectileInfo, game::de::Id::CProjectileInfo_ms_apProjectile,
                                     game::de::Id::CVehicle_FireTruckControl, game::de::Id::CWaterCannons_aCannons};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("Fires: address row #%d unresolved: fire, explosion and projectile sync is off", (int)id);
                return;
            }
        m_hooked = true;
#ifdef __ANDROID__
        mem::HookFn(DE(CExplosion_AddExplosion),
                    +[](CEntity* v, CEntity* c, int t, CVector p, uint32_t l, uint8_t s, float sh, uint8_t vis) { return HookAddExplosion(v, c, t, &p, l, s, sh, vis); },
                    &g_origAddExplosionAbi, "CExplosion::AddExplosion");
#else
        mem::HookFn(DE(CExplosion_AddExplosion), &HookAddExplosion, &g_origAddExplosion, "CExplosion::AddExplosion");
#endif
        Net().SetHandler(proto::G_EXPLOSION, &HandleExplosion);
#ifdef __ANDROID__
        mem::HookFn(DE(CProjectileInfo_AddProjectile),
                    +[](CEntity* c, int w, CVector p, float f, const CVector* d, CEntity* t) { return HookAddProjectile(c, w, &p, f, d, t); },
                    &g_origAddProjectileAbi, "CProjectileInfo::AddProjectile");
#else
        mem::HookFn(DE(CProjectileInfo_AddProjectile), &HookAddProjectile, &g_origAddProjectile, "CProjectileInfo::AddProjectile");
#endif
        Net().SetHandler(proto::G_PROJECTILE, &HandleProjectile);
        mem::HookFn(DE(CVehicle_FireTruckControl), &HookFireTruck, &g_origFireTruck, "CVehicle::FireTruckControl");
        Net().SetHandler(proto::G_WATER_CANNON, [](uint8_t, Reader& r) {
            uint16_t id = r.U16();
            Vec3 at = r.Vec(), v = r.Vec();
            if (!r.Ok() || !core::IsPlayerReady()) return;
            if (!g_jets.count(id)) LOGD("Water cannon of vehicle %04X shoots here", id);
            g_jets[id] = {{at.x, at.y, at.z}, {v.x, v.y, v.z}, NowMs()};
        });
        Net().SetHandler(proto::G_FIRE, [](uint8_t from, Reader& r) {
            uint8_t op = r.U8();
            uint16_t id = r.U16();
            if (!r.Ok() || !core::IsPlayerReady()) return;
            if (op == FIRE_STOP) return PutOut(id);
            if (op == FIRE_OUT) return PutOutOwn(id);
            uint8_t kind = r.U8();
            uint16_t entityId = r.U16();
            Vec3 p = r.Vec();
            float strength = r.F32();
            bool script = r.Remaining() > 0 ? (r.U8() != 0) : false;
            if (!r.Ok()) return;
            PutOut(id);
            Light(from, id, kind, entityId, {p.x, p.y, p.z}, strength, script);
        });
    }
    void OnSessionEnd() override {
        for (auto& [id, c] : g_copies)
            if (c.script) Drop(c);
        Forget();
    }
    void OnGameStarted() override { Forget(); }
    void OnPreProcess() override {
        if (m_hooked && Net().Online() && core::IsPlayerReady()) ShootJets();
    }
    void OnPeerResync(uint8_t id) override {
        g_sent.clear();  // sent again by the next scan
        PutOutCopiesOf(id);
    }
    void OnPeerLeave(uint8_t id) override { PutOutCopiesOf(id); }

    void OnPostProcess() override {
        E2e();
        if (!m_hooked || !Net().Online() || !core::IsPlayerReady() || NowMs() - g_scanMs < 200) return;
        g_scanMs = NowMs();
        DropCharges(nullptr, CVector{}, 1e9f);
        std::vector<std::pair<uint16_t, Copy>> relight;
        for (auto it = g_copies.begin(); it != g_copies.end();) {
            if (Burns(it->second)) {
                ++it;
                continue;
            }
            if (PlayerFighting(Ref<CVector>(it->second.fire + 0x04))) {
                Writer w(proto::G_FIRE);
                w.U8(FIRE_OUT);
                w.U16(it->first);
                Net().Send(proto::CH_RELIABLE, w);
                LOGI("Fire %04X of player %d put out here", it->first, it->second.from);
            } else if (it->second.script && it->second.relit < 20) {
                relight.emplace_back(it->first, it->second);
            }
            Drop(it->second);
            it = g_copies.erase(it);
        }
        for (auto& [id, c] : relight) {
            CEntity* car = Resolve(ON_VEHICLE, c.entityId);
            LOGI("Fire %04X (a script's on %04X) went out here by itself after %llu ms (%s)%s", id, c.entityId,
                 (unsigned long long)(NowMs() - c.litMs), Active(c.fire) ? "its slot burns another" : "out",
                 car ? ", lit again" : ", its car is gone");
            if (!car) continue;
            Light(c.from, id, ON_VEHICLE, c.entityId, car->GetPosition(), 1.0f, true);
            if (auto it = g_copies.find(id); it != g_copies.end()) it->second.relit = c.relit + 1;
        }
        Scan();
        LightPending();
    }

    static Fires& Instance() {
        static Fires m;
        return m;
    }

private:
    bool m_hooked = false;
    int m_e2eStage = 0, m_e2eKey = -1;
    uint64_t m_e2eMs = 0, m_e2eSince = 0, m_e2eStageAt = 0;

    // E2E (tools/e2e/worldb1.py): SACOOP_E2E_WORLDB=1. The server's host lights a spot fire beside its player (flagged as a
    // script's so it travels without a mission), 4 s later its player's own fire, puts both out, sets off an explosion and
    // throws a grenade away from both players. Every game prints "E2E fire: ..." each second: the fire copies it has.
    void E2e() {
        static const bool on = getenv("SACOOP_E2E_WORLDB") != nullptr;
        CPlayerPed* me = FindPlayerPed(0);
        if (!m_hooked || !on || !me || !Net().Online() || !core::IsPlayerReady()) return;
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (!partner) m_e2eSince = 0;
        else if (!m_e2eSince) m_e2eSince = NowMs();
        if (!partner || NowMs() - m_e2eSince < 40000) return;  // the partner's world reload is over by then
        bool host = Net().IsHost();
        CVector p = me->GetPosition();
        if (host) {
            uint64_t t = NowMs() - m_e2eStageAt;
            if (m_e2eStage == 0) {
                CVector at = p + CVector{5.0f, 0, -0.9f};
                g_e2eSpot = Call<uintptr_t>(DE(CFireManager_StartFire), (void*)nullptr, &at, 1.0f, (uint8_t)1, (CEntity*)nullptr, (uint32_t)30000, (int8_t)0);
                if (g_e2eSpot) Ref<uint8_t>(g_e2eSpot) |= 2;
                LOGI("E2E fire: host spot fire at %.1f %.1f %.1f (fire %d)", at.x, at.y, at.z, g_e2eSpot != 0);
                m_e2eStage = 1, m_e2eStageAt = NowMs();
            } else if (m_e2eStage == 1 && t > 4000) {
                uint32_t pf = me->PhysicalFlags();  // the E2E player is fire-proof: the game refuses it a fire
                me->PhysicalFlags() = pf & ~CPhysical::PF_FIRE_PROOF;
                g_e2ePedFire = Call<uintptr_t>(DE(CFireManager_StartEntityFire), (void*)nullptr, (CEntity*)me, (CEntity*)nullptr, 0.8f, (int)1, (uint32_t)30000, (int8_t)0);
                me->PhysicalFlags() = pf;
                LOGI("E2E fire: host player fire (fire %d) physical %08X ped %08X state %d fire slot %p", g_e2ePedFire != 0, me->PhysicalFlags(), me->PedFlags(), me->PedState(),
                     (void*)Field<uintptr_t>(me, 0xA30));
                m_e2eStage = 2, m_e2eStageAt = NowMs();
            } else if (m_e2eStage == 2 && t > 6000) {
                if (g_e2eSpot && Active(g_e2eSpot)) Extinguish(g_e2eSpot);
                if (g_e2ePedFire && Active(g_e2ePedFire)) Extinguish(g_e2ePedFire);
                me->Health() = 100.0f;
                LOGI("E2E fire: host put both fires out");
                m_e2eStage = 3, m_e2eStageAt = NowMs();
            } else if (m_e2eStage == 3 && t > 6000) {
                CVector at = p + CVector{0, 25.0f, 0};
                Call<char>(DE(CExplosion_AddExplosion), (CEntity*)nullptr, (CEntity*)me, 0, &at, (uint32_t)0, (uint8_t)1, 0.5f, (uint8_t)0);
                LOGI("E2E fire: host explosion at %.1f %.1f %.1f", at.x, at.y, at.z);
                m_e2eStage = 4, m_e2eStageAt = NowMs();
            } else if (m_e2eStage == 4 && t > 5000) {
                CVector at = p + CVector{25.0f, 0, 2.0f}, dir{0, 0, -1.0f};
                bool ok = Call<bool>(DE(CProjectileInfo_AddProjectile), (CEntity*)me, 16, &at, 0.1f, &dir, (CEntity*)nullptr);
                LOGI("E2E fire: host projectile at %.1f %.1f %.1f (%d)", at.x, at.y, at.z, ok);
                m_e2eStage = 5, m_e2eStageAt = NowMs();
            }
        }
        int spots = 0, ents = 0;
        CVector sp{};
        for (auto& [id, c] : g_copies)
            if (Burns(c)) {
                if (c.target) ++ents;
                else ++spots, sp = c.at;
            }
        int key = spots * 16 + ents;  // printed when it changes and once a second
        if (key != m_e2eKey || NowMs() - m_e2eMs >= 1000) {
            m_e2eKey = key, m_e2eMs = NowMs();
            LOGI("E2E fire: %s copies: spot %d (at %.1f %.1f %.1f) entity %d, own sent %zu", host ? "host" : "partner", spots, sp.x, sp.y, sp.z, ents, g_sent.size());
        }
    }

    static void Forget() {
        g_sent.clear();
        g_copies.clear();
        g_pending.clear();
        g_jets.clear();
        g_jetSent.clear();
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Fires::Instance()); }
} g_reg;
}  // namespace

}  // namespace coop
