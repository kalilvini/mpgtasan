// Objects of the map (lamp posts, signs, fences, bins, hydrants, trees, boxes, windows) in both games. Each game makes
// them from the same map data, so an object is known by its model and the place its map entry (CDummyObject) holds.
// What a player does to one, the other game repeats: it breaks (CObject::ObjectDamage: smashed, in pieces, its damaged
// model), its window cracks or shatters, or it is knocked loose and moves. The game where it moves sends its pose until
// it lies still, and the other game's copy follows. A game that meets such an object later (it was not streamed in
// then, or it streamed out and in again) gets it as it was left, for a few minutes; after that the map puts it back as
// it always does.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/VehicleState.h"
#include "entities/vehicle/Vehicles.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

constexpr float kRange = 150.0f;               // objects this far from our player are looked at
constexpr uint64_t kKeepMs = 5 * 60 * 1000;    // a record still applies to objects made again this long
constexpr uint64_t kFollowMs = 1500;           // the other game's moves stop: it lies still (or the message got lost)
constexpr int kMaxSendsPerScan = 16;           // an explosion knocks dozens loose at once
enum : uint8_t { F_MOVED = 1, F_MOVING = 2 };  // not where the map put it; still moving

struct Thing {
    uint16_t model = 0;
    CVector origin;        // where its map entry puts it: the same in both games
    uint8_t stage = 0;     // 0 whole, 1 damaged (its damaged model, a cracked window), 2 broken (smashed, in pieces)
    bool moved = false, moving = false;
    CVector pos, speed, turn;
    Quat rot;
    uint8_t weapon = 0;    // what broke it (CObject::m_nLastWeaponDamage): the same proofs decide in the other game
    bool remote = false;   // the other game's: this one follows
    bool byCopy = false;   // its first change here was a copy's of the other game's car or person (CopyNear): not ours
    uint8_t from = 0;      // whose it is (remote): its ped here is what breaks the copy
    bool following = false;  // our copy plays the other game's moves
    uint64_t updatedMs = 0, sentMs = 0, appliedMs = 0;
    // Last met within our range: a record lasts while its object stays changed here. One that ran out with the post still
    // lying broken by our player made it a new change, sent every 5 minutes: the other game's post, whole again, burst
    // in front of its player by itself (31.10, the fourth test).
    uint64_t seenMs = 0;
};
std::vector<Thing> g_things;
uint64_t g_scanMs = 0, g_statsMs = 0;
int g_sent = 0, g_received = 0;  // messages since the last stats line

// DE CObject (0x248 B; 1.0 offset + 0x7C from the type on, flags and bits as 1.0): the CObject ctor 0x141216880 / init 0x141211710 and
// ObjectDamage 0x1412142F0 write +0x1A8 control code list, +0x1B8 object type, +0x1BC flags, +0x1C0 collision damage effect,
// +0x1C4 last weapon damage, +0x1D0 health, +0x1D8 scale, +0x1DC object info, +0x1E4 fire (StartEntityFire), +0x200 dummy object
// (the ctors 0x141216880/0x141210470/0x141210D60 zero +0x1A8 and +0x200 together; +0x1F8 is another pointer Init zeroes)
constexpr int kType = 0x1B8, kControlList = 0x1A8, kFlags = 0x1BC, kColEffect = 0x1C0, kLastWeapon = 0x1C4, kInfo = 0x1DC, kDummy = 0x200;
constexpr uint32_t kBrokenGlass = 0x10, kLampPost = 0x100, kRenderDamaged = 0x200;  // objectFlags / CEntity flags bits
constexpr uint32_t kGarageDoor = 0x4000000;  // objectFlags: a garage's door, its closed place kept (Android +0x210)
constexpr uintptr_t kDummySize = 0x78;  // DE: CPool<CDummy> element

uint8_t ObjectType(CObject* o) { return Field<uint8_t>(o, kType); }  // CObject::m_nObjectType: 1 the map's
CEntity* Dummy(CObject* o) {                                          // CObject::m_pDummyObject: its map entry
    auto* d = Field<CEntity*>(o, kDummy);
    auto* pool = Ref<CPoolHeader*>(DE(CPools_ms_pDummyPool));
    uintptr_t off = (uintptr_t)d - (pool ? (uintptr_t)pool->objects : 0);
    if (!d || !pool || (uintptr_t)d < (uintptr_t)pool->objects || off % kDummySize || off / kDummySize >= (uintptr_t)pool->size ||
        pool->byteMap[off / kDummySize] < 0)
        return nullptr;
    return d;
}

// what is the players' to break and move: not what the game moves itself or what explodes in the breaker's name
bool Shared(CObject* o) {
    if (ObjectType(o) != 1 || !o->Matrix() || !Dummy(o)) return false;
    if (Field<void*>(o, kControlList)) return false;  // m_pControlCodeList: crossings, cranes, sam sites...
    // a garage's door (CObject::ProcessGarageDoorBehaviour sets this when it takes the door): its garage moves it, and a
    // record of it put it back each scan, so every door near the host flickered open and shut
    if (Field<uint32_t>(o, kFlags) & kGarageDoor) return false;
    void* info = Field<void*>(o, kInfo);  // m_pObjectInfo (the ctor takes the special response from it: info +0x1D)
    if (!info) return true;
    uint8_t special = Field<uint8_t>(info, 0x1D);  // m_nSpecialColResponseCase
    if (special >= 6 && special <= 9) return false;  // swinging and locked doors, hanging things, pool balls
    // pool tables (k_pooltablesm, k_pooltableb): POOL2 lowers its own by 10 cm for a game and raises it after, which no
    // record here follows (back where the map has it is no change): Pool.cpp moves the other game's
    if (o->ModelIndex() == 2964 || o->ModelIndex() == 3094) return false;
    return !Field<uint8_t>(info, 0x1F);  // m_bCausesExplosion: CObject::Explode names this game's player
}

uint8_t StageOf(CObject* o) {
    uint32_t f = o->Flags();
    if (!(f & 1) && !(f & 0x80)) return 2;  // no collision and not drawn: smashed, in pieces, shattered
    if ((f & kRenderDamaged) || (Field<uint32_t>(o, kFlags) & kBrokenGlass)) return 1;  // m_bRenderDamaged, bHasBrokenGlass
    return 0;
}
bool Moving(CObject* o) { return !(o->Flags() & 4); }  // CEntity::m_bIsStatic off: knocked loose

bool Turned(CObject* o, CEntity* d) {
    if (Field<uint32_t>(o, kFlags) & kLampPost) return false;  // bIsLampPost: poles and trees sway in the wind (their matrix)
    const CMatrix* m = o->Matrix();
    if (const CMatrix* dm = d->Matrix()) return m->up.Dot(dm->up) < 0.999f || m->forward.Dot(dm->forward) < 0.999f;
    float a = std::remainder(o->GetHeading() - d->GetHeading(), 6.2831853f);
    return m->up.z < 0.999f || std::fabs(a) > 0.045f;
}

Thing* Find(uint16_t model, const CVector& origin) {
    for (Thing& t : g_things)
        if (t.model == model && (t.origin - origin).Length() < 0.1f) return &t;
    return nullptr;
}

void Send(const Thing& t, bool reliable) {
    Writer w(proto::G_WORLD_OBJ);
    w.U16(t.model);
    w.Vec({t.origin.x, t.origin.y, t.origin.z});
    w.U8(t.stage);
    w.U8((t.moved ? F_MOVED : 0) | (t.moving ? F_MOVING : 0));
    w.U8(t.weapon);
    if (t.moved) {
        w.Vec({t.pos.x, t.pos.y, t.pos.z});
        t.rot.Write(w);
        w.Vec({t.speed.x, t.speed.y, t.speed.z});
        w.Vec({t.turn.x, t.turn.y, t.turn.z});
    }
    Net().Send(reliable ? proto::CH_RELIABLE : proto::CH_STATE, w);
    ++g_sent;
}

// to a pose: out of the world and back (the sector lists, and the moving list a loose object is on)
void Place(CObject* o, const CVector& pos, const Quat& rot, bool loose, const CVector& speed, const CVector& turn) {
    WorldRemove(o);
    if (bool(Moving(o)) != loose) Call<void>(DE(CObject_SetIsStatic), o, !loose);
    rot.ToMatrix(*o->Matrix());
    o->Matrix()->pos = pos;
    Call<void>(DE(CEntity_UpdateRwFrame), (CEntity*)o);
    ((CPhysical*)o)->MoveSpeed() = loose ? speed : CVector{};
    ((CPhysical*)o)->TurnSpeed() = loose ? turn : CVector{};
    WorldAdd(o);
}

// as the other game broke it: the same damage path shows the same pieces
void Break(CObject* o, uint8_t stage, uint8_t weapon, CEntity* damager) {
    if (!damager || (damager->IsPed() && !((CPed*)damager)->InVehicle()))
        damager = (CEntity*)o;
    else if (damager->IsPed() && ((CPed*)damager)->InVehicle())
        damager = (CEntity*)((CPed*)damager)->Vehicle();
    CVector p = o->GetPosition();
    if (Call<bool>(DE(CGlass_IsObjectGlass), (CEntity*)o)) {  // windows break in CGlass, not in ObjectDamage
        const CVector still{};
#ifdef __ANDROID__  // (CEntity*, float, CVector, CVector, bool): by value
        if (stage >= 2) Call<void>(DE(CGlass_WindowRespondsToCollision), (CEntity*)o, 1000.0f, still, p, false);
#else
        if (stage >= 2) Call<void>(DE(CGlass_WindowRespondsToCollision), (CEntity*)o, 1000.0f, &still, &p, false);
#endif
        else Field<uint32_t>(o, kFlags) |= kBrokenGlass;  // cracked
        return;
    }
    CVector up{0, 0, 1};
    for (int i = 0; i < 2 && StageOf(o) < stage; ++i)  // a model that changes first and then smashes takes two
        ObjectDamageOriginal(o, 10000.0f, &p, &up, damager, (int)weapon);  // past Objects' hook: it drops the other game's car as damager
    if (stage >= 2 && StageOf(o) < 2) o->Flags() &= ~(1u | 0x80u);  // nothing to break into (or proof here): just gone
}

// a copy here in the state the record has (it was made after the change, or the change is the other game's); while
// the other game moves it, our physics carries it on between its poses
void CatchUp(CObject* o, Thing& t, bool driven) {
    // Made again (streamed out and back in) long after it broke: gone as it was left, without breaking once more. The
    // replayed ObjectDamage burst it again, and posts broken minutes before fell to pieces in front of a car (30.10).
    if (StageOf(o) < t.stage && t.stage >= 2 && NowMs() - t.updatedMs > 2000) o->Flags() &= ~(1u | 0x80u);
    else if (StageOf(o) < t.stage) {
        const RemotePlayer* rp = t.remote ? Players::Instance().Get(t.from) : nullptr;  // the breaker's copy, so no stats/wanted/mission credit lands on our player
        CEntity* damager = (rp && rp->ped && rp->ped->InVehicle()) ? (CEntity*)rp->ped->Vehicle() : (CEntity*)o;
        Break(o, t.stage, t.weapon, damager);
    }
    if (!t.moved || StageOf(o) >= 2) return;
    if (driven) {
        if (t.appliedMs != t.updatedMs || !t.following) Place(o, t.pos, t.rot, true, t.speed, t.turn);
    } else if (t.following || Moving(o) || (o->GetPosition() - t.pos).Length() > 0.1f) {
        Place(o, t.pos, t.rot, false, {}, {});  // where it lies
    }
    t.appliedMs = t.updatedMs;
    t.following = driven;
}

// What touched a thing at its first change here: the nearest car within 8 m or person on foot within 2 m, a copy of the
// other game's one or this game's own (its player, its cars and people, the ones it took over)
bool CopyNear(const CVector& at) {
    float best = 1e9f;
    bool copy = false;
    uint8_t my = Net().MyId();
    if (CPoolHeader* pool = VehiclePool())
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
            float d = (v->GetPosition() - at).Length();
            if (d >= 8.0f || d >= best) continue;
            best = d;
            NetVehicle* nv = Vehicles::Instance().Find(v);
            copy = nv && nv->owner != my;
        }
    if (CPoolHeader* pool = PedPool())
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* p = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
            float d = (p->GetPosition() - at).Length();
            if (p->InVehicle() || d >= 2.0f || d >= best) continue;
            best = d;
            NetPed* np = Peds::Instance().Find(p);
            copy = Players::Instance().FindByPed(p) || (np && np->owner != my);
        }
    return copy;
}

void Scan() {
    CPlayerPed* me = FindPlayerPed(0);
    CPoolHeader* pool = ObjectPool();
    if (!me || !pool) return;
    CVector mp = me->GetPosition();
    uint64_t now = NowMs();
    int sends = 0;
    for (int i = 0; i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
        if (!Shared(o) || (o->GetPosition() - mp).Length2D() > kRange) continue;
        CEntity* d = Dummy(o);
        CVector at = o->GetPosition(), origin = d->GetPosition();
        Thing* t = Find(o->ModelIndex(), origin);
        if (t) t->seenMs = now;
        if (t && t->remote) {
            // the other game moves it right now, or this copy is behind its last word: as there
            bool driven = t->moving && now - t->updatedMs < kFollowMs;
            if (driven || (StageOf(o) <= t->stage && (!Moving(o) || t->following))) {
                CatchUp(o, *t, driven);
                continue;
            }
        } else if (t && !Moving(o) && (StageOf(o) < t->stage || (t->moved && !t->moving && (at - t->pos).Length() > 0.1f))) {
            CatchUp(o, *t, false);  // ours, made again since (streamed out and in): as it was left
            continue;
        }
        uint8_t stage = StageOf(o);
        bool moving = Moving(o) && stage < 2, moved = moving || (at - origin).Length() > 0.05f || Turned(o, d);
        if (stage == 0 && !moved) continue;  // as the map made it
        if (!t) {
            g_things.push_back({});
            t = &g_things.back();
            t->model = o->ModelIndex();
            t->origin = origin;
        }
        bool changed = t->remote || stage != t->stage || moved != t->moved || moving != t->moving ||
                       (moved && !moving && (at - t->pos).Length() > 0.1f);
        // A copy of the other game's car or person at it at its first change here: the copy clipped it off its owner's
        // way (it runs a little off the real one), and the other game tells its own change if there was one there. Sent,
        // posts and traffic lights fell in the other game by themselves (28.10). It stays as it is here.
        if (!t->remote && !t->byCopy && t->stage == 0 && !t->moved && changed && CopyNear(at)) {
            t->byCopy = true;
            LOGD("World object %d at %.1f,%.1f: changed here by a copy of the other game's, not sent", t->model, origin.x, origin.y);
        }
        if (t->byCopy && !t->remote) {
            t->stage = stage, t->moved = moved, t->moving = moving, t->pos = at, t->updatedMs = now;
            continue;
        }
        // A loose one that hardly moves (rocking on a slope, bobbing in the water: the game never makes it static again)
        // went out ten times a second, and then once a second for as long as it lay there: 170 messages in 10 s from 21
        // objects (#18). On the move it goes ten times a second; turning on the spot by a few degrees, once a second;
        // within 5 cm and those degrees of what went last, it lies there and goes no more.
        Quat rot = Quat::FromMatrix(*o->Matrix());
        float dot = std::fabs(rot.x * t->rot.x + rot.y * t->rot.y + rot.z * t->rot.z + rot.w * t->rot.w);
        bool stirring = moving && (at - t->pos).Length() > 0.05f, rocking = moving && !stirring && dot < 0.9995f;  // ~3.6 degrees
        if (!changed && !(stirring && now - t->sentMs >= 100u) && !(rocking && now - t->sentMs >= 1000u)) continue;
        if (sends >= kMaxSendsPerScan) continue;
        ++sends;
        if (t->remote) LOGD("World object %d at %.1f,%.1f: ours now", t->model, origin.x, origin.y);
        t->remote = t->following = false;
        t->stage = stage;
        t->moved = moved;
        t->moving = moving;
        t->pos = at;
        t->rot = rot;
        t->speed = ((CPhysical*)o)->MoveSpeed();
        t->turn = ((CPhysical*)o)->TurnSpeed();
        t->weapon = Field<uint8_t>(o, kLastWeapon);  // m_nLastWeaponDamage
        t->updatedMs = t->sentMs = now;
        Send(*t, changed);
        if (changed && !moving) LOGD("World object %d at %.1f,%.1f: stage %d%s", t->model, origin.x, origin.y, stage, moved ? ", moved" : "");
    }
    // records nobody needs any more
    g_things.erase(std::remove_if(g_things.begin(), g_things.end(),
                                  [&](const Thing& t) { return now - std::max(t.updatedMs, t.seenMs) > kKeepMs; }),
                   g_things.end());
}

// Each game has a copy of the other player, and that copy pushes things too (a mirror car runs a little ahead of the
// real one): the game of the player nearer to it moves it, the host's when both are about as near
bool OursToMove(const CVector& at, uint8_t from) {
    CPlayerPed* me = FindPlayerPed(0);
    const RemotePlayer* rp = Players::Instance().Get(from);
    if (!me || !rp || !rp->hasState) return false;
    float mine = (me->GetPosition() - at).Length(), theirs = (rp->state.pos - at).Length();
    return mine + 5.0f < theirs || (std::fabs(mine - theirs) <= 5.0f && Net().IsHost());
}

void Handle(uint8_t from, Reader& r) {
    uint16_t model = r.U16();
    Vec3 o = r.Vec();
    uint8_t stage = r.U8(), flags = r.U8(), weapon = r.U8();
    Vec3 p{}, s{}, tn{};
    Quat q;
    if (flags & F_MOVED) {
        p = r.Vec();
        q.Read(r);
        s = r.Vec();
        tn = r.Vec();
    }
    if (!r.Ok() || from == Net().MyId() || !core::IsPlayerReady() || stage > 2 || !IsValidModel(model)) return;
    ++g_received;
    CVector origin{o.x, o.y, o.z};
    Thing* t = Find(model, origin);
    if ((flags & F_MOVING) && OursToMove(origin, from)) return;  // our physics moves it; where it lies still comes
    if (!t) {
        g_things.push_back({});
        t = &g_things.back();
        t->model = model;
        t->origin = origin;
    }
    t->remote = true;
    t->from = from;
    t->stage = std::max(t->stage, stage);
    t->moved = (flags & F_MOVED) != 0;
    t->moving = (flags & F_MOVING) != 0;
    t->pos = {p.x, p.y, p.z};
    t->rot = q;
    t->speed = {s.x, s.y, s.z};
    t->turn = {tn.x, tn.y, tn.z};
    t->weapon = weapon;
    t->updatedMs = NowMs();
}

class WorldObjects : public Module {
    bool m_hooked = false;
    int m_e2eStage = 0;
    bool m_e2eMoved = false;
    uint64_t m_e2eAt = 0, m_e2eLog = 0;
    uintptr_t m_e2eBroken = 0;  // the object the E2E host broke
    CVector m_e2eBrokenOrigin, m_e2eMovedOrigin;
    int m_e2eBrokenModel = 0, m_e2eMovedModel = 0;

    // E2E (tools/e2e/worldb1.py): SACOOP_E2E_WORLDB=1. The server's host smashes the nearest breakable object (ObjectDamage, as a
    // hit would) and moves the nearest other one 2 m; both games print "E2E wobj: ..." lines for those two (found by model and map
    // entry), the partner's from its records.
    void E2e() {
        static const bool on = getenv("SACOOP_E2E_WORLDB") != nullptr;
        CPlayerPed* me = FindPlayerPed(0);
        if (!m_hooked || !on || !me || !Net().Online() || !core::IsPlayerReady() || NowMs() - m_e2eLog < 1000) return;
        m_e2eLog = NowMs();
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (!partner) m_e2eAt = 0;
        else if (!m_e2eAt) m_e2eAt = NowMs();
        if (!partner || NowMs() - m_e2eAt < 22000) return;
        if (!m_e2eMoved) {  // both players to Grove Street, where the map has lamp posts, fences and bins (the start spot has none)
            m_e2eMoved = true;
            Cmd(0x00A1).I(GetPedRef(me)).F(2495.0f).F(-1666.0f).F(14.3f).Run();  // SET_CHAR_COORDINATES
            LOGI("E2E wobj: %s moved to Grove Street", Net().IsHost() ? "host" : "partner");
        }
        CPoolHeader* pool = ObjectPool();
        if (!pool) return;
        if (Net().IsHost() && m_e2eStage < 2 && NowMs() - m_e2eAt > (m_e2eStage ? 44000u : 38000u)) {
            CObject* best = nullptr;
            float bestDist = 60.0f;
            int used = 0, game = 0, mat = 0, dummy = 0, shared = 0, near = 0;
            for (int i = 0; i < pool->size; ++i) {
                if (pool->byteMap[i] < 0) continue;
                auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
                ++used, game += ObjectType(o) == 1, mat += o->Matrix() != nullptr, dummy += Dummy(o) != nullptr, shared += Shared(o);
                near += (o->GetPosition() - me->GetPosition()).Length() < 60.0f;
                if (!Shared(o) || StageOf(o) || Moving(o) || (uintptr_t)o == m_e2eBroken || Call<bool>(DE(CGlass_IsObjectGlass), (CEntity*)o)) continue;
                if (!m_e2eStage && !Field<uint8_t>(o, kColEffect)) continue;  // the first one must be breakable
                float d = (o->GetPosition() - me->GetPosition()).Length();
                if (d < bestDist) best = o, bestDist = d;
            }
            if (!best) {
                LOGI("E2E wobj: host sees no %s object (%d objects, %d map, %d matrix, %d dummy, %d shared, %d near)", m_e2eStage ? "movable" : "breakable", used, game, mat,
                     dummy, shared, near);
            } else {
                CVector at = best->GetPosition(), origin = Dummy(best)->GetPosition(), up{0, 0, 1};
                if (!m_e2eStage) {
                    m_e2eBroken = (uintptr_t)best;
                    m_e2eBrokenOrigin = origin;
                    m_e2eBrokenModel = best->ModelIndex();
                    Call<void>(DE(CObject_ObjectDamage), best, 10000.0f, &at, &up, (CEntity*)best, (int)0);
                    LOGI("E2E wobj: host broke model %d origin %.1f %.1f %.1f stage %d", m_e2eBrokenModel, origin.x, origin.y, origin.z, StageOf(best));
                } else {
                    m_e2eMovedOrigin = origin;
                    m_e2eMovedModel = best->ModelIndex();
                    Place(best, at + CVector{2.0f, 0, 0}, Quat::FromMatrix(*best->Matrix()), false, {}, {});
                    CVector now = best->GetPosition();
                    LOGI("E2E wobj: host moved model %d origin %.1f %.1f %.1f to %.1f %.1f %.1f", m_e2eMovedModel, origin.x, origin.y, origin.z, now.x, now.y, now.z);
                }
                ++m_e2eStage;
            }
        }
        // the host: its two objects as they are now; the partner: the live object of every record it holds from the host (by model and map entry)
        struct Pick { int model; CVector origin; bool remote; };
        std::vector<Pick> picks;
        if (Net().IsHost()) {
            if (m_e2eBrokenModel) picks.push_back({m_e2eBrokenModel, m_e2eBrokenOrigin, false});
            if (m_e2eMovedModel) picks.push_back({m_e2eMovedModel, m_e2eMovedOrigin, false});
        } else {
            for (const Thing& t : g_things)
                if (t.remote && picks.size() < 8) picks.push_back({t.model, t.origin, true});
        }
        for (const Pick& k : picks) {
            for (int i = 0; i < pool->size; ++i) {
                if (pool->byteMap[i] < 0) continue;
                auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
                CEntity* d = o->ModelIndex() == k.model && ObjectType(o) == 1 ? Dummy(o) : nullptr;
                if (!d || (d->GetPosition() - k.origin).Length() > 0.1f) continue;
                CVector at = o->GetPosition();
                LOGI("E2E wobj: %s object model %d origin %.1f %.1f %.1f stage %d at %.1f %.1f %.1f", k.remote ? "partner" : "host", k.model, k.origin.x, k.origin.y,
                     k.origin.z, StageOf(o), at.x, at.y, at.z);
                break;
            }
        }
    }

    // E2E (tools/e2e/mirror_ride.py): SACOOP_E2E_RIDE=1. Both players go to Grove Street. The host picks a lamp post with flat
    // ground on a 45 m run in front of it, puts a Blista there aimed at it and sits in; the partner warps into that car's
    // copy as the passenger. Both games log each lamp post near Grove Street when its state changes ("E2E ride pole ...").
    struct RidePole {
        int model;
        CVector origin;
        int down;  // 0 standing, 1 loose / changed / tilted, 2 gone from the object pool (smashed away)
        uint64_t seen;
    };
    std::vector<RidePole> m_ridePoles;
    int m_rideStage = 0;
    uint64_t m_rideAt = 0, m_rideTick = 0, m_rideNote = 0;

    void RideE2e() {
        static const bool on = getenv("SACOOP_E2E_RIDE") != nullptr;
        CPlayerPed* me = FindPlayerPed(0);
        CPoolHeader* pool = ObjectPool();
        if (!m_hooked || !on || !me || !pool || !Net().Online() || !core::IsPlayerReady() || NowMs() - m_rideTick < 250) return;
        uint64_t now = NowMs();
        m_rideTick = now;
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (!partner) m_rideAt = 0;
        else if (!m_rideAt) m_rideAt = now;
        if (!partner) return;
        uint64_t t = now - m_rideAt;
        const CVector grove{2495.0f, -1666.0f, 14.3f};
        bool host = Net().IsHost();
        if (m_rideStage == 0 && t > 15000) {
            m_rideStage = 1;
            Cmd(0x00A1).I(GetPedRef(me)).F(grove.x + (host ? 0.0f : 2.0f)).F(grove.y).F(grove.z).Run();  // SET_CHAR_COORDINATES
            Cmd(0x04BB).I(0).Run();  // SET_AREA_VISIBLE: the host starts in a house; its street's objects are not here otherwise
            Cmd(0x03CB).F(grove.x).F(grove.y).F(grove.z).Run();  // LOAD_SCENE
            LOGI("E2E ride: %s moved to Grove Street", host ? "host" : "partner");
        }
        if (m_rideStage < 1) return;
        // every lamp post within 120 m of Grove Street: logged when it first shows and whenever it goes down or comes back
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
            if (ObjectType(o) != 1 || !o->Matrix() || !Dummy(o) || !(Field<uint32_t>(o, kFlags) & kLampPost)) continue;
            CVector origin = Dummy(o)->GetPosition();
            if ((origin - grove).Length2D() > 120.0f) continue;
            int down = StageOf(o) >= 1 || Moving(o) || o->Matrix()->up.z < 0.9f;
            RidePole* rp = nullptr;
            for (RidePole& p : m_ridePoles)
                if (p.model == o->ModelIndex() && (p.origin - origin).Length() < 0.1f) rp = &p;
            if (rp) rp->seen = now;
            if (rp && rp->down == down) continue;
            if (!rp) rp = &m_ridePoles.emplace_back(RidePole{o->ModelIndex(), origin, -1, now});
            rp->seen = now;
            rp->down = down;
            LOGD("E2E ride pole model=%d origin=%.1f,%.1f,%.1f down=%d stage=%d", rp->model, origin.x, origin.y, origin.z, down, StageOf(o));
        }
        for (RidePole& p : m_ridePoles)  // a smashed pole is deleted from the pool: it goes missing
            if (p.seen != now && p.down != 2) {
                p.down = 2;
                LOGD("E2E ride pole model=%d origin=%.1f,%.1f,%.1f down=2 stage=gone", p.model, p.origin.x, p.origin.y, p.origin.z);
            }
        if (m_rideStage != 1 || t < 35000) return;
        constexpr int kModel = 496;  // Blista Compact
        if (!host) {  // the copy of the host's car: sit in as its passenger
            CPoolHeader* vp = VehiclePool();
            for (int i = 0; vp && i < vp->size; ++i) {
                if (vp->byteMap[i] < 0) continue;
                auto* v = (CVehicle*)(vp->objects + (size_t)i * kVehiclePoolElemSize);
                NetVehicle* nv = Vehicles::Instance().Find(v);
                if (v->ModelIndex() != kModel || !nv || !Vehicles::Instance().IsMirror(*nv)) continue;
                Cmd(0x0430).I(GetPedRef(me)).I(GetVehicleRef(v)).I(0).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
                m_rideStage = 2;
                LOGI("E2E ride: partner warped into the host's car as passenger at %.1f,%.1f", v->GetPosition().x, v->GetPosition().y);
                return;
            }
            if (now - m_rideNote > 5000) m_rideNote = now, LOGI("E2E ride: partner sees no copy of the host's car yet");
            return;
        }
        if (!game::de::Has(game::de::Id::CWorld_FindGroundZFor3DCoord) || (!IsModelLoaded(kModel) && !LoadModelNow(kModel))) return;
        auto groundZ = [](float x, float y, float z, bool& ok) {
            ok = false;
            return Call<float>(DE(CWorld_FindGroundZFor3DCoord), x, y, z, &ok, (CEntity**)nullptr, (void*)nullptr);
        };
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
            if (ObjectType(o) != 1 || !o->Matrix() || !Dummy(o) || !(Field<uint32_t>(o, kFlags) & kLampPost) || StageOf(o) || Moving(o)) continue;
            CVector pole = o->GetPosition();
            if ((pole - grove).Length2D() > 80.0f) continue;
            bool ok0;
            float pz = groundZ(pole.x, pole.y, pole.z + 3.0f, ok0);
            if (!ok0) continue;
            for (int k = 0; k < 16; ++k) {  // a flat 45 m run to the pole along direction k
                float a = k * 0.3926991f, dx = std::cos(a), dy = std::sin(a);
                bool flat = true;
                for (int s = 1; s <= 9 && flat; ++s) {
                    bool ok;
                    float z = groundZ(pole.x - dx * s * 5.0f, pole.y - dy * s * 5.0f, pz + 3.0f, ok);
                    flat = ok && std::fabs(z - pz) < 0.8f;
                }
                if (!flat) continue;
                float sx = pole.x - dx * 45.0f, sy = pole.y - dy * 45.0f;
                int car = -1;
                Cmd(0x00A5).I(kModel).F(sx).F(sy).F(pz + 1.0f).Out(&car).Run();  // CREATE_CAR
                Cmd(0x0175).I(car).F(std::atan2(-dx, dy) * 57.29578f).Run();       // SET_CAR_HEADING
                Cmd(0x036A).I(GetPedRef(me)).I(car).Run();                         // WARP_CHAR_INTO_CAR
                m_rideStage = 2;
                LOGI("E2E ride: host's car at %.1f,%.1f aimed at the pole (model %d) at %.1f,%.1f, 45 m away", sx, sy, o->ModelIndex(), pole.x, pole.y);
                return;
            }
        }
        if (now - m_rideNote > 5000) m_rideNote = now, LOGI("E2E ride: host finds no pole with a flat run yet");
    }

public:
    const char* Name() const override { return "WorldObjects"; }
    bool Hooked() const { return m_hooked; }
    void OnInstallHooks() override {
        const game::de::Id need[] = {game::de::Id::CPools_ms_pDummyPool, game::de::Id::CObject_ObjectDamage, game::de::Id::CObject_SetIsStatic,
                                     game::de::Id::CGlass_IsObjectGlass, game::de::Id::CGlass_WindowRespondsToCollision, game::de::Id::CEntity_UpdateRwFrame};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("WorldObjects: address row #%d unresolved: world object sync is off", (int)id);
                return;
            }
        m_hooked = true;
        if (!game::de::Has(game::de::Id::CTheScripts_MissionCleanUp))  // Objects' ObjectDamage hook calls us; without it, the scan alone
            LOGW("WorldObjects: no ObjectDamage hook (Objects off): smashes are seen by the scan only");
        Net().SetHandler(proto::G_WORLD_OBJ, &Handle);
    }
    void OnSessionEnd() override { g_things.clear(); }
    void OnGameStarted() override {  // a new world: what was broken came back
        for (Thing& t : g_things) t.following = false;
    }
    void OnPeerResync(uint8_t) override {  // its world is new: what both games know goes again
        for (const Thing& t : g_things)
            if (!t.moving) Send(t, true);
    }
    void OnPostProcess() override {
        if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
        E2e();
        RideE2e();
        if (NowMs() - g_scanMs < 100) return;
        g_scanMs = NowMs();
        Scan();
        if ((g_sent || g_received) && NowMs() - g_statsMs >= 10000) {
            g_statsMs = NowMs();
            LOGI("World objects: %d messages sent, %d received, %zu known", g_sent, g_received, g_things.size());
            g_sent = g_received = 0;
        }
    }
};

WorldObjects g_worldObjects;
struct Reg {
    Reg() { core::RegisterModule(&g_worldObjects); }
} g_reg;
}  // namespace

WorldDamage WorldObjectBefore(void* object, void* damager) {
    WorldDamage w;
    auto* o = (CObject*)object;
    if (!g_worldObjects.Hooked() || !Net().Online() || !Shared(o)) return w;
    CVector origin = Dummy(o)->GetPosition();
    if (!damager && CopyNear(o->GetPosition())) return w;  // the other game's copy did it: that game tells its own
    w.watch = true;
    w.model = (uint16_t)o->ModelIndex();
    w.origin[0] = origin.x, w.origin[1] = origin.y, w.origin[2] = origin.z;
    w.stage = StageOf(o);
    return w;
}

void WorldObjectAfter(void* object, const WorldDamage& before, int weapon) {
    if (!before.watch) return;
    auto* o = (CObject*)object;
    uint8_t stage = StageOf(o);
    if (stage <= before.stage) return;
    CVector origin{before.origin[0], before.origin[1], before.origin[2]};
    Thing* t = Find(before.model, origin);
    if (t && t->remote && t->stage >= stage) return;  // the other game's break, replayed here
    if (!t) {
        g_things.push_back({});
        t = &g_things.back();
        t->model = before.model;
        t->origin = origin;
    }
    uint64_t now = NowMs();
    t->remote = t->following = t->byCopy = false;
    t->stage = stage;
    t->moved = t->moving = false;
    t->pos = o->GetPosition();
    t->rot = Quat::FromMatrix(*o->Matrix());
    t->weapon = (uint8_t)weapon;
    t->updatedMs = t->sentMs = t->seenMs = now;
    Send(*t, true);
    LOGD("World object %d at %.1f,%.1f: stage %d (on its damage)", t->model, origin.x, origin.y, stage);
}

}  // namespace coop
