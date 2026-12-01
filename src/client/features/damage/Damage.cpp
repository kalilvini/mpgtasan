// Damage between the two games. Who decides a hit:
//  * NPCs and vehicles are damaged only by their owner's game: a hit of the local player on a mirror is
//    sent to the owner, which applies it with the game's own damage functions (the NPC then reacts to
//    the remote player as the attacker: flees, fights back, dies);
//  * shots of the remote player are only replayed here (pad emulation): their damage is dropped, the
//    shooter's game reports its hits itself. Vehicle collisions are the exception: they are simulated
//    by the victim's owner anyway, so they are never forwarded;
//  * everything else (NPC shots, explosions, fire) hurts whatever this game owns, the local player too;
//  * the other player's blasts go off here as well (Fire.cpp) and hurt the peds this game owns: its copies of them are
//    proof against blasts in the shooter's game. Cars take a blast there and the hit is forwarded, as a bullet's;
//  * an NPC's punch or blade on the remote player is sent to that player's game: the remote ped here has every proof,
//    and the NPC's mirror there only plays the animation (its gunfire needs nothing: the mirror there shoots for real);
//  * a ped killed by the other player drops its money and weapon in the killer's game, where the killer is;
//  * a crime is charged by the game of whoever committed it: the owner keeps its own player's wanted level when it
//    applies the other player's hit, and the hitter's game reports the crime itself;
//  * a kill counts (stats, respect, rampages) in the killer's game: the owner of the ped tells it. (1.0 also sent the
//    partner's kills of the enemy gangs to the host's gang wars: CGangWars::AddKillToProvocation is inlined in DE, see
//    CONTEXT.md, so that part is not ported);
//  * the players hurt each other only with friendly fire (the host's choice). The shooter's game reports its bullets
//    and blows on the other player (it sees them hit), the victim's game lets the other player's explosions, fire and
//    car hurt its player (the copy here is proof against them, so they never reach the shooter's game);
//  * during a scripted scene (the camera's wide screen) the other player's side hurts nothing here: its player keeps
//    playing while this one watches, and a mission failed when its people got hurt in the scene.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/session/Flow.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

constexpr int WEAPON_LAST_MELEE = 15, WEAPON_PISTOL = 22, WEAPON_SNIPERRIFLE = 34, WEAPON_MINIGUN = 38,
              WEAPON_SPRAYCAN = 41, WEAPON_EXTINGUISHER = 42, WEAPON_RAMMEDBYCAR = 49, WEAPON_RUNOVERBYCAR = 50,
              WEAPON_EXPLOSION = 51, WEAPON_UZI_DRIVEBY = 52;
// TARGET_PLAYER: an NPC hit the player (netId is the NPC), TARGET_PLAYER_BY_PLAYER: the sender hit the player itself,
// KILLED_BY_YOU: the receiver's hit killed the sender's ped (piece is the headshot), GANG_KILL: the partner killed an
// enemy gang member (weapon is its ped type) for the host's gang wars, TARGET_PED_BY_PED: the sender's ped hit the
// receiver's (a u16 of the attacker follows), TARGET_PED_BY_CAR: a car of the sender's game ran it down (a u16 of the car)
enum : uint8_t {
    TARGET_PED = 1, TARGET_VEHICLE = 2, TARGET_PLAYER = 3, TARGET_PLAYER_BY_PLAYER = 4, KILLED_BY_YOU = 5, GANG_KILL = 6,
    TARGET_PED_BY_PED = 7, TARGET_PED_BY_CAR = 8, SYNC_DIFFICULTY = 10
};
bool g_partnerDifficulty = true;
bool DifficultyOn() { return Net().IsHost() ? Cfg().dynamicDifficulty : g_partnerDifficulty; }
constexpr int CRIME_DAMAGED_PED = 2, CRIME_DAMAGED_COP = 3, CRIME_DAMAGE_CAR = 4, CRIME_DAMAGE_COP_CAR = 5,
              CRIME_KILL_PED_WITH_CAR = 10, CRIME_KILL_COP_PED_WITH_CAR = 11;

bool IsCollision(int weapon) { return weapon == WEAPON_RAMMEDBYCAR || weapon == WEAPON_RUNOVERBYCAR; }

void ChargeCrime(CPed* victim, int pedType, int weapon) {
    bool cop = pedType == PED_TYPE_COP;
    int crime;
    if (weapon <= 9) crime = cop ? CRIME_DAMAGED_COP : CRIME_DAMAGED_PED;  // up to the chainsaw
    else if (weapon <= 40 || weapon == WEAPON_SPRAYCAN) crime = cop ? CRIME_DAMAGE_COP_CAR : CRIME_DAMAGE_CAR;
    else if (IsCollision(weapon)) crime = cop ? CRIME_KILL_COP_PED_WITH_CAR : CRIME_KILL_PED_WITH_CAR;
    else return;
    Call<void>(DE(CCrime_ReportCrime), crime, (CEntity*)victim, (CPed*)FindPlayerPed(0));
}
// The engine charges a crime to the player in focus (CEventGroup::Add -> ReportCriminalEvent -> FindPlayerWanted):
// the other player's hits, applied here, raised this player's wanted level. It is put back as it was (CWanted up to
// its police scanner, an audio entity left alone).
// DE: CWanted is 0x3C8 bytes (CPlayerPed ctor 0x14124CB50 allocates 968), the scanner's audio entity starts at +0x308 (its vtable)
struct KeepWanted {
    uint8_t* wanted = nullptr;
    uint8_t saved[0x308];
    KeepWanted() {
        CPlayerPed* me = FindPlayerPed(0);
        if (me && me->PlayerData()) wanted = (uint8_t*)me->Wanted();
        if (wanted) memcpy(saved, wanted, sizeof saved);
    }
    ~KeepWanted() {
        if (wanted) memcpy(wanted, saved, sizeof saved);
    }
};

// SET_CHAR_ONLY_DAMAGED_BY_PLAYER and SET_CAR_ONLY_DAMAGED_BY_PLAYER (a mission's target, a vigilante's criminals)
// let through only FindPlayerPed's hits (CEventDamage::AffectsPed, CVehicle::CanVehicleBeDamaged): the other
// player is a player too, so the flag is off while its hit is applied
struct AsPlayersHit {
    uint32_t& flags;
    bool had;
    explicit AsPlayersHit(CPhysical* e) : flags(e->PhysicalFlags()), had(flags & CPhysical::PF_INVULNERABLE) {
        flags &= ~CPhysical::PF_INVULNERABLE;
    }
    ~AsPlayersHit() {
        if (had) flags |= CPhysical::PF_INVULNERABLE;
    }
};

// a bullet or a blow: the shooter's game sees where it hits
bool IsDirect(int weapon) {
    return weapon <= WEAPON_LAST_MELEE || (weapon >= WEAPON_PISTOL && weapon <= WEAPON_SNIPERRIFLE) || weapon == WEAPON_MINIGUN ||
           weapon == WEAPON_UZI_DRIVEBY;
}
// a spray never reaches a mirror (mirrors are fire-proof and CShotInfo skips them): the owner applies the remote
// player's own spray on its peds
bool IsSpray(int weapon) { return weapon == WEAPON_SPRAYCAN || weapon == WEAPON_EXTINGUISHER; }

CPed* DriverOf(CEntity* e) { return e && e->IsVehicle() ? ((CVehicle*)e)->Driver() : nullptr; }

bool IsLocalPlayerEntity(CEntity* e) {
    CPlayerPed* me = FindPlayerPed(0);
    return e && me && (e == me || DriverOf(e) == me || e == (CEntity*)PlayerInfos()[0].remoteVehicle);  // its toy too
}

bool IsRemotePlayerEntity(CEntity* e) {
    if (!e) return false;
    CPed* ped = e->IsPed() ? (CPed*)e : DriverOf(e);
    return ped && Players::Instance().FindByPed(ped);
}

// the other player, its car, or a car or ped its game owns (a copy here)
bool FromOtherSide(CEntity* e) {
    if (!e) return false;
    if (IsRemotePlayerEntity(e)) return true;
    if (e->IsVehicle()) {
        NetVehicle* nv = Vehicles::Instance().Find((CVehicle*)e);
        return nv && Vehicles::Instance().IsMirror(*nv);
    }
    NetPed* np = e->IsPed() ? Peds::Instance().Find((CPed*)e) : nullptr;
    return np && np->owner != Net().MyId();
}

void SendDamage(uint8_t kind, uint8_t owner, uint16_t netId, int weapon, float damage, int piece, int dir, const CVector& pos,
                uint16_t attacker = 0, CEntity* hitter = nullptr) {
    Writer w(proto::G_DAMAGE);
    w.U8(kind);
    w.U8(owner);
    w.U16(netId);
    w.U8((uint8_t)weapon);
    w.F32(damage);
    w.U8((uint8_t)piece);
    w.U8((uint8_t)dir);
    w.Vec({pos.x, pos.y, pos.z});
    if (kind == TARGET_PED_BY_PED || kind == TARGET_PED_BY_CAR) w.U16(attacker);
    if (weapon <= WEAPON_LAST_MELEE) {
        w.U8(0xFF);
        w.U8(0xFF);
    }
    Net().Send(proto::CH_RELIABLE, w);
}

int SideHere(CEntity* hitter, int weapon, int dir) {
    CPlayerPed* me = FindPlayerPed(0);
    if (weapon > WEAPON_LAST_MELEE || !hitter || !me) return dir;
    CVector at = hitter->GetPosition();
    CVector d = at - me->GetPosition();
    if (d.Length() > 3.0f) return dir;
    float heading = me->GetHeading();
    float angle = std::atan2(-d.x, d.y) - heading;
    while (angle > 3.14159265f) angle -= 6.2831853f;
    while (angle < -3.14159265f) angle += 6.2831853f;
    if (angle >= -0.785398f && angle <= 0.785398f) return 0;
    if (angle > 0.785398f && angle < 2.356194f) return 1;
    if (angle < -0.785398f && angle > -2.356194f) return 3;
    return 2;
}

using GenerateDamageFn = bool (*)(CPed*, CEntity*, int, int, int, int);
GenerateDamageFn g_origGenerateDamage = nullptr;

bool OnCoopMission() {
    return Net().Online() && !Net().Peers().empty() && (Net().IsHost() ? HostReplicating() : HostMissionRecent(0));
}

bool CarriesAnyPlayer(CVehicle* v) {
    if (!v) return false;
    CPlayerPed* me = FindPlayerPed(0);
    if (v->Driver() && (v->Driver() == me || Players::Instance().FindByPed(v->Driver()))) return true;
    for (int i = 0; i < v->MaxPassengers() && i < 8; ++i)
        if (CPed* p = v->Passengers()[i]; p && (p == me || Players::Instance().FindByPed(p))) return true;
    return false;
}

// Dynamic co-op mission difficulty scaling based on online player count (2..5):
//  * Mission enemy peds take reduced damage from players (+50% effective HP per extra player; +25% on headshots)
//  * Mission enemy vehicles take reduced damage from players (+45% effective HP per extra player)
//  * Mission NPCs deal increased damage to players (+15% per extra player)
int ScaleMissionPedDamage(CPed* victim, bool byPlayer, int damage, int piece) {
    if (damage <= 0 || !victim || !DifficultyOn() || !OnCoopMission()) return damage;
    int extra = (int)Net().Peers().size();
    if (extra <= 0) return damage;
    if (byPlayer && !victim->IsPlayer() && (victim->CreatedBy() == PED_MISSION || victim->CreatedBy() == PED_GAME_MISSION)) {
        float div = 1.0f + (piece == 9 ? 0.25f : 0.50f) * (float)extra;
        return std::max(1, (int)std::lround((float)damage / div));
    }
    if (!byPlayer && victim == FindPlayerPed(0)) {
        float mult = 1.0f + 0.15f * (float)extra;
        return std::max(1, (int)std::lround((float)damage * mult));
    }
    return damage;
}

float ScaleMissionVehicleDamage(CVehicle* v, bool byPlayer, float damage) {
    if (damage <= 0.0f || !v || !byPlayer || !DifficultyOn() || !OnCoopMission()) return damage;
    int extra = (int)Net().Peers().size();
    if (extra <= 0) return damage;
    if (v->CreatedBy() == 2 /* VEHICLE_CREATED_MISSION */ && !CarriesAnyPlayer(v)) {
        float div = 1.0f + 0.45f * (float)extra;
        return std::max(1.0f, damage / div);
    }
    return damage;
}

// CWeapon::GenerateDamageEvent(victim, creator, weapon, damage, bodyPart, direction): every ped damage
// (bullets, melee, explosions, fire, vehicle hits) goes through it. It tells whether the hit counts (blood, a fight
// hit): one decided in the other game still does here.
bool HookGenerateDamageEvent(CPed* victim, CEntity* creator, int weapon, int damage, int piece, int dir) {
    if (Net().Online() && victim && core::IsPlayerReady()) {
        // a copy dies of the hit that killed it in its owner's game: the game picks its fall (Peds::ApplyMirror)
        if (NetPed* dn = Peds::Instance().Find(victim); dn && dn->dying)
            return g_origGenerateDamage(victim, creator, weapon, damage, piece, dir);
        if (cam::WideScreenOn() && FromOtherSide(creator)) return true;  // see the top of the file
        bool fromRemote = IsRemotePlayerEntity(creator);
        if (fromRemote && victim == FindPlayerPed(0))  // see the top of the file
            return Net().FriendlyFire() && !IsDirect(weapon) ? g_origGenerateDamage(victim, creator, weapon, damage, piece, dir) : true;
        // A mirrored ped's blow is its owner's to tell (TARGET_PLAYER from there). A mirror fighting here too
        // hit our player a second time out of step, and its blows on the copy went there as this game's
        if (weapon <= WEAPON_LAST_MELEE && !fromRemote && creator && creator->IsPed() &&
            (victim == FindPlayerPed(0) || Players::Instance().FindByPed(victim)))
            if (NetPed* np = Peds::Instance().Find((CPed*)creator); np && np->owner != Net().MyId()) return true;
        if (fromRemote && weapon == WEAPON_EXPLOSION) {  // see the top of the file
            NetPed* np = Peds::Instance().Find(victim);
            if ((np && np->owner != Net().MyId()) || Players::Instance().FindByPed(victim)) return true;
            KeepWanted keep;
            return g_origGenerateDamage(victim, creator, weapon, damage, piece, dir);
        }
        if (!IsCollision(weapon) && fromRemote && !IsSpray(weapon)) return true;
        if (RemotePlayer* rp = Players::Instance().FindByPed(victim)) {
            if (weapon <= WEAPON_LAST_MELEE && creator && creator->IsPed() && !IsLocalPlayerEntity(creator)) {
                NetPed* attacker = Peds::Instance().Find((CPed*)creator);
                SendDamage(TARGET_PLAYER, rp->id, attacker ? attacker->netId : 0, weapon, (float)damage, piece, dir,
                           victim->GetPosition(), 0, creator);
                LOGD("NPC %04X hit player %d: weapon %d, damage %d", attacker ? attacker->netId : 0, rp->id, weapon, damage);
                return true;
            }
            if (Net().FriendlyFire() && IsDirect(weapon) && IsLocalPlayerEntity(creator)) {
                SendDamage(TARGET_PLAYER_BY_PLAYER, rp->id, 0, weapon, (float)damage, piece, dir, victim->GetPosition(), 0, creator);
                LOGI("Hit player %d: weapon %d, damage %d", rp->id, weapon, damage);
                return true;
            }
        }
        if (NetPed* np = Peds::Instance().Find(victim); np && np->owner != Net().MyId()) {
            if (!IsCollision(weapon) && IsLocalPlayerEntity(creator) && !np->deadApplied) {
                SendDamage(TARGET_PED, np->owner, np->netId, weapon, (float)damage, piece, dir, victim->GetPosition(), 0, creator);
                np->lastHitMs = NowMs();
                np->hitWeapon = (uint8_t)weapon, np->hitPiece = (uint8_t)piece, np->hitDir = (uint8_t)dir;
                ChargeCrime(victim, np->pedType, weapon);
                LOGI("Hit ped %04X of player %d: weapon %d, damage %d", np->netId, np->owner, weapon, damage);
            } else if (!IsCollision(weapon) && creator && creator->IsPed() && !((CPed*)creator)->IsPlayer() && !np->deadApplied) {
                NetPed* by = Peds::Instance().Find((CPed*)creator);
                if (!by || by->owner == Net().MyId()) {
                    SendDamage(TARGET_PED_BY_PED, np->owner, np->netId, weapon, (float)damage, piece, dir, victim->GetPosition(),
                               by ? by->netId : 0, creator);
                    LOGD("Our ped %04X hit ped %04X of player %d: weapon %d, damage %d", by ? by->netId : 0, np->netId, np->owner,
                         weapon, damage);
                }
            }
            return true;
        }
        damage = ScaleMissionPedDamage(victim, IsLocalPlayerEntity(creator) || fromRemote, damage, piece);
    }
    return g_origGenerateDamage(victim, creator, weapon, damage, piece, dir);
}

// CPed::KillPedWithCar(car, impulse, ...): a car knocks a ped down. The driver's game decides it: a mirror that the
// local player's car hits is sent to its owner (a mirror is collision-proof and would stand like a stone), and the
// remote player's car here hits nobody by itself, but this game's player with friendly fire.
using KillWithCarFn = char (*)(CPed*, CVehicle*, float, bool);
KillWithCarFn g_origKillWithCar = nullptr;
char HookKillPedWithCar(CPed* ped, CVehicle* car, float impulse, bool flag) {
    if (Net().Online() && car && core::IsPlayerReady()) {
        if (cam::WideScreenOn() && FromOtherSide(car)) return 0;
        CPed* driver = car->Driver();
        if (driver && Players::Instance().FindByPed(driver)) {
            auto busy = [&](int type) {
                void* intel = ped->Intelligence();
                return intel && game::de::Has(game::de::Id::CTaskManager_FindActiveTaskByType) &&
                       Call<void*>(DE(CTaskManager_FindActiveTaskByType), (uint8_t*)intel + 8, type) != nullptr;
            };
            bool down = ped->Intelligence() && (busy(823) || busy(824) || busy(825) || busy(818) || busy(821) ||  // be dragged out
                                                busy(205) || busy(208));                                          // get up
            if (Net().FriendlyFire() && ped == FindPlayerPed(0) && !down) return g_origKillWithCar(ped, car, impulse, flag);
            return 0;
        }
        if (NetPed* np = Peds::Instance().Find(ped); np && np->owner != Net().MyId()) {
            NetVehicle* nv = Vehicles::Instance().Find(car);
            bool byUs = driver == FindPlayerPed(0);
            bool ourCar = !byUs && nv && !Vehicles::Instance().IsMirror(*nv) && !(driver && driver->IsPlayer());
            if ((byUs || ourCar) && !np->deadApplied && NowMs() - np->lastRamMs > 500) {
                np->lastRamMs = NowMs();
                float hit = std::clamp(impulse, 1.0f, 5000.0f);
                if (byUs) {
                    np->lastHitMs = NowMs();
                    np->hitWeapon = WEAPON_RAMMEDBYCAR;
                    SendDamage(TARGET_PED, np->owner, np->netId, WEAPON_RAMMEDBYCAR, hit, 0, 0, ped->GetPosition());
                    ChargeCrime(ped, np->pedType, WEAPON_RAMMEDBYCAR);
                } else {
                    SendDamage(TARGET_PED_BY_CAR, np->owner, np->netId, WEAPON_RAMMEDBYCAR, hit, 0, 0, ped->GetPosition(), nv ? nv->netId : 0);
                }
                LOGI("Rammed ped %04X of player %d (impulse %.0f, %s)", np->netId, np->owner, impulse, byUs ? "our player" : "our car");
                int h = GetPedRef(ped);
                float health = ped->Health();
                Cmd(0x02AB).I(h).I(1).I(1).I(1).I(0).I(1).Run();  // SET_CHAR_PROOFS: collision off
                ped->Health() = 1000.0f;
                {
                    KeepWanted keep;
                    g_origKillWithCar(ped, car, impulse, flag);
                }
                ped->Health() = health;
                Cmd(0x02AB).I(h).I(1).I(1).I(1).I(1).I(1).Run();  // SET_CHAR_PROOFS: all again
            }
            return 0;
        }
    }
    return g_origKillWithCar(ped, car, impulse, flag);
}

bool CarriesOtherPlayer(CVehicle* v) {
    if (v->Driver() && Players::Instance().FindByPed(v->Driver())) return true;
    for (int i = 0; i < v->MaxPassengers() && i < 8; ++i)
        if (CPed* p = v->Passengers()[i]; p && Players::Instance().FindByPed(p)) return true;
    if (NetVehicle* nv = Vehicles::Instance().Find(v))  // or it is the toy the other player drives (RcToys)
        for (auto& [id, rp] : Players::Instance().All())
            if (rp.toyNetId && rp.toyNetId == nv->netId) return true;
    return false;
}

// DE: InflictDamage(this, damager, weapon, float damage [xmm3], const CVector* pos)
using InflictDamageFn = void (*)(CVehicle*, CEntity*, int, float, const CVector*);
#ifdef __ANDROID__  // CVehicle::InflictDamage(CEntity*, eWeaponType, float, CVector): the position by value (s1..s3)
using InflictDamageAbi = void (*)(CVehicle*, CEntity*, int, float, CVector);
InflictDamageAbi g_origInflictDamageAbi = nullptr;
void OrigInflictDamage(CVehicle* v, CEntity* d, int w, float dmg, const CVector* p) { g_origInflictDamageAbi(v, d, w, dmg, *p); }
InflictDamageFn g_origInflictDamage = &OrigInflictDamage;
#else
InflictDamageFn g_origInflictDamage = nullptr;
#endif

// CVehicle::InflictDamage(damager, weapon, damage, position): bullets, explosions and fire on vehicles
void HookInflictDamage(CVehicle* v, CEntity* damager, int weapon, float damage, const CVector* pos) {
    if (Net().Online() && v && core::IsPlayerReady()) {
        if (!IsCollision(weapon) && IsRemotePlayerEntity(damager)) return;
        if (cam::WideScreenOn() && FromOtherSide(damager)) return;
        if (NetVehicle* nv = Vehicles::Instance().Find(v); nv && Vehicles::Instance().IsMirror(*nv)) {
            bool toyRound = !damager && weapon == 28 && PlayerInfos()[0].remoteVehicle;
            if (!IsCollision(weapon) && (IsLocalPlayerEntity(damager) || toyRound) && (Net().FriendlyFire() || !CarriesOtherPlayer(v)))
                SendDamage(TARGET_VEHICLE, nv->owner, nv->netId, weapon, damage, 0, 0, pos ? *pos : v->GetPosition());
            return;
        }
        damage = ScaleMissionVehicleDamage(v, IsLocalPlayerEntity(damager) || IsRemotePlayerEntity(damager), damage);
    }
    g_origInflictDamage(v, damager, weapon, damage, pos);
}

using RegisterKillFn = void (*)(CPed*, CEntity*, int, bool);
RegisterKillFn g_origRegisterKill = nullptr;

// CEventHandler::RegisterKill(ped, killer, weapon, headshot): a ped died of a hit. This game's ped killed by the other
// player is credited to that player's game and counts here as killed by somebody else (see the top of the file).
void HookRegisterKill(CPed* ped, CEntity* killer, int weapon, bool headshot) {
    if (Net().Online() && ped && killer && killer->IsPed() && core::IsPlayerReady()) {
        if (RemotePlayer* rp = Players::Instance().FindByPed((CPed*)killer)) {
            if (NetPed* np = Peds::Instance().Find(ped); np && np->owner == Net().MyId())
                SendDamage(KILLED_BY_YOU, rp->id, np->netId, weapon, 1.0f, headshot, 0, ped->GetPosition());
            killer = nullptr;
        }
    }
    g_origRegisterKill(ped, killer, weapon, headshot);
}

void HandleDamage(uint8_t from, Reader& r) {
    uint8_t kind = r.U8(), owner = r.U8();
    if (kind == SYNC_DIFFICULTY) {
        if (r.Ok() && from == Net().HostId() && !Net().IsHost()) {
            bool on = owner != 0;
            bool announce = r.Remaining() >= 1 && r.U8() != 0;
            if (g_partnerDifficulty != on || announce) {
                g_partnerDifficulty = on;
                if (announce)
                    ui::TheChat().AddSystem(on ? TR("Динамическая сложность миссий: ВКЛ", "Dynamic mission difficulty: ON")
                                               : TR("Динамическая сложность миссий: ВЫКЛ", "Dynamic mission difficulty: OFF"));
            }
        }
        return;
    }
    uint16_t netId = r.U16();
    int weapon = r.U8();
    float damage = r.F32();
    int piece = r.U8(), dir = r.U8();
    Vec3 p = r.Vec();
    uint16_t by = (kind == TARGET_PED_BY_PED || kind == TARGET_PED_BY_CAR) ? r.U16() : 0;
    if (weapon <= WEAPON_LAST_MELEE && r.Remaining() >= 2) {
        r.U8(); r.U8();  // fightSet, fightMove
    }
    if (!r.Ok() || owner != Net().MyId() || !core::IsPlayerReady() || damage <= 0.0f || damage > 10000.0f) return;
    // the weapon info (80 entries), the ped pieces (to the head, 9) and the four hit directions are read at these unchecked
    if (weapon > 58 /* WEAPON_FLARE */ || piece > 9 || dir > 3) return;
    if (cam::WideScreenOn()) return;  // a scripted scene: the other game's hits are dropped (see the top of the file)
    const RemotePlayer* rp = Players::Instance().Get(from);
    CEntity* attacker = rp ? rp->ped : nullptr;
    if (kind == TARGET_PED) {
        if (CPed* ped = Peds::Instance().FindOwned(netId)) {
            {
                KeepWanted keep;
                AsPlayersHit player(ped);
                CVehicle* car = rp && rp->ped && rp->ped->InVehicle() ? rp->ped->Vehicle() : nullptr;
                CEntity* byEnt = attacker;
                if (weapon == WEAPON_RAMMEDBYCAR && car) g_origKillWithCar(ped, car, damage, false);
                else if (weapon != WEAPON_RAMMEDBYCAR)
                    g_origGenerateDamage(ped, byEnt, weapon, ScaleMissionPedDamage(ped, true, (int)damage, piece), piece, dir);
            }
            LOGI("Player %d hit our ped %04X: weapon %d, damage %.0f, health now %.0f", from, netId, weapon, damage, ped->Health());
            if (ped->Health() <= 0.0f) {  // the loot falls in the killer's game
                Cmd(0x087E).I(GetPedRef(ped)).I(0).Run();  // SET_CHAR_DROPS_WEAPONS_WHEN_DEAD false
                ped->Money() = 0;
            }
        }
    } else if (kind == TARGET_PLAYER_BY_PLAYER) {
        if (!Net().FriendlyFire()) return;
        {
            KeepWanted keep;
            g_origGenerateDamage(FindPlayerPed(0), attacker, weapon, (int)damage, piece, SideHere(attacker, weapon, dir));
        }
        LOGI("Player %d hit us: weapon %d, damage %.0f, health now %.0f", from, weapon, damage, FindPlayerPed(0)->Health());
    } else if (kind == TARGET_PLAYER) {
        int h = Peds::Instance().HandleOf(netId);
        CPed* npc = h >= 0 ? GetPed(h) : nullptr;
        int dmg = ScaleMissionPedDamage(FindPlayerPed(0), false, (int)damage, piece);
        g_origGenerateDamage(FindPlayerPed(0), npc, weapon, dmg, piece, SideHere(npc, weapon, dir));
        LOGI("An NPC %04X of player %d hit us: weapon %d, damage %.0f", netId, from, weapon, damage);
    } else if (kind == TARGET_PED_BY_CAR) {
        NetVehicle* nv = Vehicles::Instance().Find(by);
        if (CPed* ped = Peds::Instance().FindOwned(netId); ped && nv && Vehicles::Alive(*nv)) {
            KeepWanted keep;
            g_origKillWithCar(ped, nv->veh, damage, false);
            LOGI("A car of player %d hit our ped %04X (impulse %.0f)", from, netId, damage);
        }
    } else if (kind == TARGET_PED_BY_PED) {
        if (CPed* ped = Peds::Instance().FindOwned(netId)) {
            int h = by ? Peds::Instance().HandleOf(by) : -1;
            CPed* hitter = h >= 0 ? GetPed(h) : nullptr;
            KeepWanted keep;
            g_origGenerateDamage(ped, hitter, weapon, (int)damage, piece, dir);
            LOGD("Ped %04X of player %d hit our ped %04X: weapon %d, damage %.0f", by, from, netId, weapon, damage);
        }
    } else if (kind == TARGET_VEHICLE) {
        NetVehicle* nv = Vehicles::Instance().Find(netId);
        if (nv && !Vehicles::Instance().IsMirror(*nv) && IsVehicleValid(nv->veh)) {
            LOGD("Our vehicle %04X hit by player %d (weapon %d, %.0f damage, health %.0f)", nv->netId, from, weapon, damage,
                 nv->veh->Health());
            KeepWanted keep;
            AsPlayersHit player(nv->veh);
            const CVector at{p.x, p.y, p.z};
            g_origInflictDamage(nv->veh, attacker, weapon, ScaleMissionVehicleDamage(nv->veh, true, damage), &at);
        }
    } else if (kind == KILLED_BY_YOU) {
        int h = Peds::Instance().HandleOf(netId);  // its copy here: a civilian, it counts as what its owner has
        if (CPed* ped = h >= 0 ? GetPed(h) : nullptr) {
            NetPed* np = Peds::Instance().Find(ped);
            int32_t type = ped->PedType();
            if (np) ped->PedType() = np->pedType;
            HookRegisterKill(ped, FindPlayerPed(0), weapon, piece != 0);
            ped->PedType() = type;
        }
        LOGI("We killed ped %04X of player %d: weapon %d", netId, from, weapon);
    }
}
bool ByCopy(CEntity* e) { return Net().Online() && IsRemotePlayerEntity(e); }

bool OtherPlayerIn(CVehicle* v) {
    if (v->Driver() && Players::Instance().FindByPed(v->Driver())) return true;
    for (int i = 0; i < 8; ++i)
        if (v->Passengers()[i] && Players::Instance().FindByPed(v->Passengers()[i])) return true;
    return false;
}

using ReportCrimeFn = void (*)(int, CEntity*, CPed*);
ReportCrimeFn g_origReportCrime = nullptr;
void HookReportCrime(int type, CEntity* victim, CPed* by) {  // CCrime::ReportCrime
    if (ByCopy(by)) return;
    // A car's theft is reported on FindPlayerPed(-1) whoever got in (CTaskSimpleCarSetPedInAsDriver and AsPassenger, 0x64BBBA,
    // 0x64B697, m_pVehicle set before it): the partner's copy taking a car under a cop's nose gave the host the star, its
    // own game charges it (#92). And getting in with the other player is no theft.
    if (type == 6 /* CRIME_CAR_STEAL */ && Net().Online() && victim) {
        CPlayerPed* me = FindPlayerPed(0);
        if (!me || me->Vehicle() != victim || OtherPlayerIn((CVehicle*)victim)) return;
    }
    // Our own crime before the other game's police: their copies here are civilians (no police tasks run on them), and
    // CWanted::WorkOutPolicePresence saw no police: a car stolen under a cop's nose gave our player no star (#92, 30.10).
    // For the report they are cops.
    std::vector<std::pair<CPed*, int32_t>> cops;  // and the type each copy had
    if (CPoolHeader* pool = Net().Online() && by && by == FindPlayerPed(0) ? PedPool() : nullptr)
        for (int i = 0; i < pool->size; ++i) {
            auto* p = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
            if (pool->byteMap[i] < 0 || p->PedType() == PED_TYPE_COP) continue;
            if (NetPed* np = Peds::Instance().Find(p); np && np->owner != Net().MyId() && np->pedType == PED_TYPE_COP)
                cops.push_back({p, p->PedType()}), p->PedType() = PED_TYPE_COP;
        }
    g_origReportCrime(type, victim, by);
    for (auto& [p, was] : cops) p->PedType() = was;
}

// Ramming a police car or bike gives a star in CBike and CAutomobile::VehicleDamage (DE: 0x141395AD0, 0x14137C7C0), past their test
// for collision proof: the other game's police are copies here, they have it, and the biker our car knocked off cost nothing
// (found 04.11). The same test, for a copy with its police driver. A mission that gives no stars gives none here.
void RammedPoliceCopy(CVehicle* v) {
    if (Field<float>(v, 0x134) <= 25.0f) return;  // m_fDamageIntensity (DE: +0x134)
    NetVehicle* nv = Vehicles::Instance().Find(v);
    CPlayerPed* me = FindPlayerPed(0);
    if (!nv || !Vehicles::Instance().IsMirror(*nv) || !me || !me->InVehicle() || v->Status() == 5 /* STATUS_WRECKED */) return;
    CVehicle* mine = me->Vehicle();
    NetPed* driver = v->Driver() ? Peds::Instance().Find(v->Driver()) : nullptr;
    if (!mine || mine->Driver() != me || !driver || driver->pedType != PED_TYPE_COP || Field<CEntity*>(v, 0x138) != mine) return;  // m_pDamageEntity (DE: +0x138)
    float speed = mine->MoveSpeed().Length();
    void* wanted = me->PlayerData() ? me->Wanted() : nullptr;
    if (speed < v->MoveSpeed().Length() || speed <= 0.1f || !wanted || Field<float>(wanted, 0x14) <= 0.0f) return;  // m_fMultiplier
    int m = v->ModelIndex();
    bool copVeh = (m == 596 || m == 597 || m == 598 || m == 599 || m == 523 || m == 427 || m == 490 || m == 528 || m == 432 || m == 433 || m == 470 || m == 430);
    if (!copVeh) return;
    Call<void>(DE(CPlayerPed_SetWantedLevelNoDrop), me, 1);
    LOGI("Rammed the other game's police vehicle (model %d): a star", (int)v->ModelIndex());
}

using VehicleDamageFn = void (*)(CVehicle*, float, int, CEntity*, CVector*, CVector*, int);
VehicleDamageFn g_origBikeDamage = nullptr, g_origCarDamage = nullptr;
void HookBikeDamage(CVehicle* v, float force, int part, CEntity* by, CVector* at, CVector* dir, int weapon) {
    if (force == 0.0f && Net().Online()) RammedPoliceCopy(v);  // 0: the collision's own values
    g_origBikeDamage(v, force, part, by, at, dir, weapon);
}
void HookCarDamage(CVehicle* v, float force, int part, CEntity* by, CVector* at, CVector* dir, int weapon) {
    if (force == 0.0f && Net().Online()) RammedPoliceCopy(v);
    g_origCarDamage(v, force, part, by, at, dir, weapon);
}


class Damage : public Module {
    bool m_hooked = false;
    int m_e2eStage = 0, m_e2eHandle = -1;
    uint64_t m_e2eAt = 0, m_e2eLog = 0, m_e2eSeen = 0;

    // E2E (tools/e2e/worldb1.py): SACOOP_E2E_WORLDB=1. The server's host makes a civilian beside its player (a script ped:
    // the partner gets a mirror); the partner shoots the mirror dead with the player's own pistol damage through the
    // game's GenerateDamageEvent (so the hook sends the hit to the owner). The owner's game kills it and tells the
    // killer's game, where the kill counts (HookRegisterKill). Both print "E2E damage: ..." lines.
    void E2e() {
        static const bool on = getenv("SACOOP_E2E_WORLDB") != nullptr;
        CPlayerPed* me = FindPlayerPed(0);
        if (!m_hooked || !on || !me || !Net().Online() || !core::IsPlayerReady() || NowMs() - m_e2eLog < 1000) return;
        m_e2eLog = NowMs();
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (!partner) m_e2eAt = 0;
        else if (!m_e2eAt) m_e2eAt = NowMs();
        if (!partner || NowMs() - m_e2eAt < 45000) return;  // after the partner's world reload and the fire test
        if (Net().IsHost()) {
            if (m_e2eStage == 0) {
                constexpr int model = 7;
                if (!IsModelLoaded(model) && !LoadModelNow(model)) return;
                CVector at = me->GetPosition() + CVector{0, 8.0f, -1.0f};
                int h = -1;
                Cmd(0x009A).I(PED_TYPE_CIVMALE).I(model).F(at.x).F(at.y).F(at.z).Out(&h).Run();  // CREATE_CHAR
                if (!GetPed(h)) return;
                m_e2eHandle = h;
                m_e2eStage = 1;
                LOGI("E2E damage: host ped %d made", h);
            }
            CPed* ped = GetPed(m_e2eHandle);
            if (ped) LOGI("E2E damage: host ped health %.0f", ped->Health());
            return;
        }
        CPoolHeader* pool = PedPool();
        for (int i = 0; pool && i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
            NetPed* np = ped != me ? Peds::Instance().Find(ped) : nullptr;
            if (!np || np->owner == Net().MyId() || np->ped != ped || np->model != 7) continue;
            if (m_e2eStage == 0) {
                m_e2eStage = 1;
                m_e2eSeen = NowMs();
                LOGI("E2E damage: partner sees mirror %04X (owner %d)", np->netId, np->owner);
            } else if (m_e2eStage == 1 && NowMs() - m_e2eSeen > 4000) {
                m_e2eStage = 2;
                bool ok = Call<bool>(DE(CWeapon_GenerateDamageEvent), ped, (CEntity*)me, WEAPON_PISTOL, 1000, 3, 0);
                LOGI("E2E damage: partner shot mirror %04X (%d)", np->netId, ok);
            }
            break;
        }
    }

public:
    const char* Name() const override { return "Damage"; }
    void OnInstallHooks() override {
        const game::de::Id need[] = {game::de::Id::CWeapon_GenerateDamageEvent, game::de::Id::CVehicle_InflictDamage, game::de::Id::CPed_KillPedWithCar,
                                     game::de::Id::CEventHandler_RegisterKill, game::de::Id::CCrime_ReportCrime};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("Damage: address row #%d unresolved: damage sync is off", (int)id);
                return;
            }
        m_hooked = true;
        mem::HookFn(DE(CWeapon_GenerateDamageEvent), &HookGenerateDamageEvent, &g_origGenerateDamage, "CWeapon::GenerateDamageEvent");
#ifdef __ANDROID__
        mem::HookFn(DE(CVehicle_InflictDamage), +[](CVehicle* v, CEntity* d, int w, float dmg, CVector p) { HookInflictDamage(v, d, w, dmg, &p); },
                    &g_origInflictDamageAbi, "CVehicle::InflictDamage");
#else
        mem::HookFn(DE(CVehicle_InflictDamage), &HookInflictDamage, &g_origInflictDamage, "CVehicle::InflictDamage");
#endif
        mem::HookFn(DE(CPed_KillPedWithCar), &HookKillPedWithCar, &g_origKillWithCar, "CPed::KillPedWithCar");
        mem::HookFn(DE(CEventHandler_RegisterKill), &HookRegisterKill, &g_origRegisterKill, "CEventHandler::RegisterKill");
        mem::HookFn(DE(CCrime_ReportCrime), &HookReportCrime, &g_origReportCrime, "CCrime::ReportCrime");
        if (game::de::Has(game::de::Id::CBike_VehicleDamage))
            mem::HookFn(DE(CBike_VehicleDamage), &HookBikeDamage, &g_origBikeDamage, "CBike::VehicleDamage");
        if (game::de::Has(game::de::Id::CAutomobile_VehicleDamage))
            mem::HookFn(DE(CAutomobile_VehicleDamage), &HookCarDamage, &g_origCarDamage, "CAutomobile::VehicleDamage");
        Net().SetHandler(proto::G_DAMAGE, &HandleDamage);
    }
    void OnPostProcess() override { E2e(); }
    void OnGameStarted() override { m_e2eStage = 0, m_e2eAt = 0; }
    void OnSessionEnd() override { g_partnerDifficulty = true; }
    void OnPeerJoin(uint8_t) override {
        if (Net().Online() && Net().IsHost()) SyncDynamicDifficulty(Cfg().dynamicDifficulty, false);
    }
    void OnPeerResync(uint8_t) override {
        if (Net().Online() && Net().IsHost()) SyncDynamicDifficulty(Cfg().dynamicDifficulty, false);
    }
    bool OnCommand(const std::string& cmd, const std::vector<std::string>& args) override {
        if (cmd != "difficulty" && cmd != "diff") return false;
        if (!Net().Online() || !Net().IsHost()) {
            ui::TheChat().AddSystem(TR("Только хост может менять сложность миссий.", "Only the host can change mission difficulty."));
            return true;
        }
        bool next = !Cfg().dynamicDifficulty;
        if (!args.empty()) {
            std::string a = ToLower(args[0]);
            if (a == "on" || a == "1" || a == "true") next = true;
            else if (a == "off" || a == "0" || a == "false") next = false;
        }
        Cfg().dynamicDifficulty = next;
        flow::SaveConnectSettings();
        SyncDynamicDifficulty(next, true);
        return true;
    }
};

Damage g_damage;
struct Reg {
    Reg() { core::RegisterModule(&g_damage); }
} g_reg;
}  // namespace

void SyncDynamicDifficulty(bool on, bool announce) {
    if (Net().Online() && Net().IsHost()) {
        Writer w(proto::G_DAMAGE);
        w.U8(SYNC_DIFFICULTY);
        w.U8(on ? 1 : 0);
        w.U8(announce ? 1 : 0);
        Net().Send(proto::CH_RELIABLE, w);
        if (announce)
            ui::TheChat().AddSystem(on ? TR("Динамическая сложность миссий: ВКЛ", "Dynamic mission difficulty: ON")
                                       : TR("Динамическая сложность миссий: ВЫКЛ", "Dynamic mission difficulty: OFF"));
    }
}

}  // namespace coop
