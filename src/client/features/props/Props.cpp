// What people carry: an object a ped holds (CTaskSimpleHoldEntity: the tray a fast food server lifts, a phone) or one
// attached to it (ATTACH_OBJECT_TO_CHAR: the parachute's canopy). A script or a task of the owner's game makes them,
// so the other game showed the person without the thing. Each game reports such objects of its player and of the peds
// it shares (Peds): the model, how the object hangs on the person, size and visibility. The other
// game hangs the same object on its copy of that person, without collision. Let go (the canopy on landing), the object
// stays where the owner's is until that one is gone. The things a side activity leaves lying about (the pool balls, the
// shooting range's targets, the quarry's rocks) go over the same way, as loose objects, and so does a basketball shot.
// The targets of a joint range round are solid in the game of who joined: its shots at them go to the owner's game.
// (1.0 also copied an object's own animation, the parachute canopy's: DE objects'
// UE actors have no animation list at +0x300 as peds' do, it holds other data, see CONTEXT.md: not ported.)
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/ped/Peds.h"
#include "entities/player/Players.h"
#include "entities/vehicle/VehicleState.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;

// DE CObject (see WorldObjects.cpp): +0x1B8 object type, +0x1D8 scale. CPhysical attachment (AttachEntityToEntity 0x141169A80): +0x160 target,
// +0x168 offset, +0x174 angles, +0x180 quaternion. CTaskSimpleHoldEntity (clone 0x141366A50, SetPedPosition 0x14136E6C0): +0x10 entity, +0x18
// offset, +0x24 bone frame, +0x25 bone flags, +0x28 rotation. CPed::m_apBones +0x648 (8 B each, the frame's bone tag at +0x18)
constexpr int kType = 0x1B8, kScale = 0x1D8, kAttachOffset = 0x168, kAttachEuler = 0x174, kAttachQuat = 0x180, kBones = 0x648;
constexpr int TASK_SIMPLE_HOLD_ENTITY = 307, TASK_SIMPLE_PICKUP_ENTITY = 308, TASK_SIMPLE_PUTDOWN_ENTITY = 309;
constexpr uint8_t HOLD_ENTITY_UPDATE_TRANSLATION_ONLY = 0x10;
constexpr int kPedNodes = 19;
constexpr uint64_t kLooseKeepMs = 30000;  // a let-go object is followed this long at most
// The ball a basketball shot throws (basketb.scm: BBALL_col, with a velocity; BBALL_ingame is the one in the hands, an
// attachment): an external script's object, in no mission's list, so the other player saw the ball vanish from the copy's
// hands at every shot. It goes over while it flies and bounces, and goes when it lies still: the other game makes its
// own ball at a hoop for its player.
constexpr int kBallModel = 3065;
enum : uint8_t { OP_STATE = 1, OP_GONE = 2, OP_HIT = 3 };
enum : uint8_t { BY_PLAYER = 0, BY_PED = 1 };
enum : uint8_t { HANG_ATTACHED = 0, HANG_HELD = 1, HANG_LOOSE = 2 };

struct Prop {
    uint16_t model = 0;
    uint8_t by = BY_PLAYER;
    uint16_t holder = 0;  // BY_PED: the ped's net id
    uint8_t hang = HANG_ATTACHED;
    // ATTACHED: CPhysical::m_vecAttachOffset, m_vecAttachedEntityRotation, m_qAttachedEntityRotation (zero: the
    // angles count); HELD: the hold task's offset; LOOSE: the position and the rotation
    CVector offset, euler;
    Quat rot;
    uint8_t bone = 0, boneFlags = 0;  // HELD: ePedNode, eHoldEntityBoneFlags
    float turn = 0;                   // HELD: CTaskSimpleHoldEntity::m_fRotation
    int8_t area = 0;
    bool visible = true;
    float scale = 1.0f;
};

void Write(Writer& w, const Prop& p) {
    w.U16(p.model);
    w.U8(p.by);
    w.U16(p.holder);
    w.U8(p.hang);
    w.Vec({p.offset.x, p.offset.y, p.offset.z});
    w.Vec({p.euler.x, p.euler.y, p.euler.z});
    w.F32(p.rot.x);  // raw: an attachment's quaternion may be all zero
    w.F32(p.rot.y);
    w.F32(p.rot.z);
    w.F32(p.rot.w);
    w.U8(p.bone);
    w.U8(p.boneFlags);
    w.F32(p.turn);
    w.I8(p.area);
    w.U8(p.visible);
    w.F32(p.scale);
}

void Read(Reader& r, Prop& p) {
    p.model = r.U16();
    p.by = r.U8();
    p.holder = r.U16();
    p.hang = r.U8();
    Vec3 o = r.Vec(), e = r.Vec();
    p.offset = {o.x, o.y, o.z};
    p.euler = {e.x, e.y, e.z};
    p.rot.x = r.F32();
    p.rot.y = r.F32();
    p.rot.z = r.F32();
    p.rot.w = r.F32();
    p.bone = r.U8();
    p.boneFlags = r.U8();
    p.turn = r.F32();
    p.area = r.I8();
    p.visible = r.U8() != 0;
    p.scale = r.F32();
}

bool Alive(CObject* o, int h) { return o && IsObjectValid(o) && GetObjectRef(o) == h; }
bool Near(const CVector& a, const CVector& b, float d) { return (a - b).Length() <= d; }

bool Differs(const Prop& a, const Prop& b) {
    if (a.model != b.model || a.by != b.by || a.holder != b.holder || a.hang != b.hang || a.bone != b.bone ||
        a.boneFlags != b.boneFlags || a.area != b.area || a.visible != b.visible)
        return true;
    float turned = std::fabs(a.rot.x - b.rot.x) + std::fabs(a.rot.y - b.rot.y) + std::fabs(a.rot.z - b.rot.z) +
                   std::fabs(a.rot.w - b.rot.w);
    return std::fabs(a.scale - b.scale) > 0.01f || !Near(a.offset, b.offset, a.hang == HANG_LOOSE ? 0.02f : 0.001f) ||
           !Near(a.euler, b.euler, 0.001f) || turned > 0.002f || std::fabs(a.turn - b.turn) > 0.001f;
}

// ---------------------------------------------------------------- ours
struct Owned {
    CObject* obj = nullptr;
    int handle = -1;
    Prop sent;
    uint64_t looseMs = 0;  // let go at
    bool ball = false;     // a basketball shot: gone once it lies still
};
std::map<uint16_t, Owned> g_owned;
uint16_t g_nextId = 1;
uint64_t g_scanMs = 0;
bool g_resend = false;  // a peer (re)started its game: everything again
bool IsCopy(CObject* o);  // one of the other game's things here

// the host's mission objects go over as such (mission-objects), with their moves
bool MissionObject(int handle) {
    for (int i = 0; i < 75; ++i) {
        uintptr_t e = DE(CTheScripts_MissionCleanUp) + (uintptr_t)i * 8;  // 75 x {uint8 type, int32 handle}
        if (Ref<uint8_t>(e) == 3 && Ref<int32_t>(e + 4) == handle) return true;  // MISSION_CLEANUP_ENTITY_TYPE_OBJECT
    }
    return false;
}

// what a ped holds: every CTaskSimpleHoldEntity, or the pick up or put down that carries a thing. The gym's dumbbells
// are two (TASK_PICK_UP_OBJECT and TASK_PICK_UP_SECOND_OBJECT, a hold task each in a slot of its own), and only the first
// one CTaskManager::FindActiveTaskByType gives went over: the copy lifted one dumbbell. Looked for as it does:
// the active primary task's chain, then every secondary slot's (DE CTaskManager = intelligence + 8: 5 primary pointers,
// then 6 secondary ones at +0x28, map_peds.tsv).
std::vector<void*> HoldTasks(CPed* ped) {
    std::vector<void*> out;
    void* intel = ped->Intelligence();
    if (!intel) return out;
    auto** slots = (void**)((uint8_t*)intel + 8);
    auto walk = [&](void* task) {
        for (; task; task = CallVirtual<void*>(task, VSLOT(2))) {  // CTask::GetSubTask
            int type = CallVirtual<int>(task, VSLOT(4));           // CTask::GetTaskType
            if (type == TASK_SIMPLE_HOLD_ENTITY || type == TASK_SIMPLE_PICKUP_ENTITY || type == TASK_SIMPLE_PUTDOWN_ENTITY)
                out.push_back(task);
        }
    };
    for (int i = 0; i < 5; ++i)
        if (slots[i]) {
            walk(slots[i]);
            break;
        }
    for (int i = 5; i < 11; ++i) walk(slots[i]);
    return out;
}

// how it looks: visibility and size
void ReadLook(CObject* o, Prop& p) {
    p.model = o->ModelIndex();
    p.area = o->AreaCode();
    p.visible = o->IsVisible();
    p.scale = Field<float>(o, kScale);  // CObject::m_fScale
}

void SendState(uint16_t id, const Prop& p) {
    Writer w(proto::G_PROP);
    w.U8(OP_STATE);
    w.U16(id);
    Write(w, p);
    Net().Send(proto::CH_RELIABLE, w);
}

void SendGone(uint16_t id) {
    Writer w(proto::G_PROP);
    w.U8(OP_GONE);
    w.U16(id);
    Net().Send(proto::CH_RELIABLE, w);
}

void Update(uint16_t id, Owned& ow, const Prop& p) {
    if (!g_resend && !Differs(p, ow.sent)) return;
    SendState(id, p);
    ow.sent = p;
}

void Scan() {
    CPlayerPed* me = FindPlayerPed(0);
    uint8_t my = Net().MyId();
    // the people the other game has copies of: our player and our shared peds
    std::map<CPhysical*, std::pair<uint8_t, uint16_t>> holders;
    if (me) holders[me] = {BY_PLAYER, 0};
    if (CPoolHeader* pool = PedPool())
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* ped = (CPed*)(pool->objects + (size_t)i * kPedPoolElemSize);
            NetPed* np = ped != me ? Peds::Instance().Find(ped) : nullptr;
            if (np && np->owner == my) holders[ped] = {BY_PED, np->netId};
        }

    // our side activity's objects (its mission script's list): the host's story mission's go with Objects.cpp
    std::vector<int32_t> activity;
    if (!(Net().IsHost() && HostReplicating()))
        for (int i = 0; i < 75; ++i)
            if (uintptr_t e = DE(CTheScripts_MissionCleanUp) + (uintptr_t)i * 8; Ref<uint8_t>(e) == 3) activity.push_back(Ref<int32_t>(e + 4));

    std::vector<std::pair<CObject*, Prop>> found;
    for (auto& [ped, who] : holders)
        for (void* t : HoldTasks((CPed*)ped)) {
            auto* e = Field<CEntity*>(t, 0x10);  // m_pEntityToHold
            // the host's crate in our hands: Objects carries it; the owner's cue at a pool table for two: Pool
            if (!e || !e->IsObject() || MissionObjectCopy(e) || PoolTableCopy(e)) continue;
            if (std::any_of(found.begin(), found.end(), [e](const auto& x) { return x.first == (CObject*)e; })) continue;
            Prop p;
            p.by = who.first;
            p.holder = who.second;
            p.hang = HANG_HELD;
            p.offset = Field<CVector>(t, 0x18);     // m_vecPosition
            p.bone = Field<uint8_t>(t, 0x24);       // m_nBoneFrameId
            p.boneFlags = Field<uint8_t>(t, 0x25);  // m_bBoneFlags
            p.turn = Field<float>(t, 0x28);         // m_fRotation
            found.push_back({(CObject*)e, p});
        }
    if (CPoolHeader* pool = ObjectPool())
        for (int i = 0; i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
            auto h = holders.find(o->AttachedTo());
            if (h == holders.end() && me && o->ModelIndex() == kBallModel && !IsCopy(o) &&
                o->MoveSpeed().Length() * 50.0f > 0.5f && (o->GetPosition() - me->GetPosition()).Length() < 40.0f) {
                Prop p;
                p.by = BY_PLAYER;
                p.hang = HANG_LOOSE;
                p.offset = o->GetPosition();
                if (CMatrix* m = o->Matrix()) p.rot = Quat::FromMatrix(*m);
                found.push_back({o, p});
                continue;
            }
            if (h == holders.end()) {
                // A police roadblock's barriers and burnt-out cars (CRoadBlocks::CreateRoadBlockBetween2Points: temporary
                // objects of two models) are made by the wanted player's game only: the other one had the police cars
                // and the SWAT team standing behind nothing. Seen there where they stand here, knocked over here too.
                int model = o->ModelIndex();
                bool roadblock = Field<uint8_t>(o, kType) == 3 &&  // OBJECT_TEMPORARY (our copies are 6)
                                 (model == Ref<int16_t>(DE(CModelInfo_MI_ROADWORKBARRIER1)) || model == Ref<int16_t>(DE(CModelInfo_MI_ROADBLOCKFUCKEDCAR1)));  // DYN_ROADBARRIER_6, la_fuckcar1
                // A side activity's things lying about: its script made them in this game only, and the other player
                // saw the pool played on an empty table. Not the one in a hand (the cue): found above.
                bool ours = !roadblock && !activity.empty() &&
                            std::find(activity.begin(), activity.end(), GetObjectRef(o)) != activity.end() &&
                            std::none_of(found.begin(), found.end(), [o](const auto& x) { return x.first == o; });
                // 13: seen in every area (the roadblock's are). A joint range round's targets have it too (SHRANGE sets
                // none): measured in the street, they never went to the other player in the range's room, who shot at
                // an empty booth (#92, 30.10). Those are where our player is.
                int8_t area = o->AreaCode() == 13 ? (me && RangeTarget(o) ? me->AreaCode() : 0) : o->AreaCode();
                if (!(roadblock || ours) || RemoteDistance(o->GetPosition(), area) > 150.0f) continue;
                Prop p;
                p.by = BY_PLAYER;
                p.hang = HANG_LOOSE;
                p.offset = o->GetPosition();
                if (CMatrix* m = o->Matrix()) p.rot = Quat::FromMatrix(*m);
                found.push_back({o, p});
                continue;
            }
            Prop p;
            p.by = h->second.first;
            p.holder = h->second.second;
            p.hang = HANG_ATTACHED;
            p.offset = Field<CVector>(o, kAttachOffset);  // CPhysical::m_vecAttachOffset
            p.euler = Field<CVector>(o, kAttachEuler);    // m_vecAttachedEntityRotation
            p.rot = Field<Quat>(o, kAttachQuat);          // m_qAttachedEntityRotation
            found.push_back({o, p});
        }

    uint64_t now = NowMs();
    std::vector<uint16_t> gone;
    for (auto& [id, ow] : g_owned) {
        if (!Alive(ow.obj, ow.handle)) {
            gone.push_back(id);
            continue;
        }
        auto f = std::find_if(found.begin(), found.end(), [&](const auto& x) { return x.first == ow.obj; });
        Prop p;
        if (f != found.end()) {
            p = f->second;
            found.erase(f);
            ow.looseMs = 0;
        } else {  // let go: where it is now
            if (!ow.looseMs) ow.looseMs = now;
            if (now - ow.looseMs > kLooseKeepMs || ow.ball) {
                gone.push_back(id);
                continue;
            }
            p.by = ow.sent.by;
            p.holder = ow.sent.holder;
            p.hang = HANG_LOOSE;
            p.offset = ow.obj->GetPosition();
            if (CMatrix* m = ow.obj->Matrix()) p.rot = Quat::FromMatrix(*m);
        }
        ReadLook(ow.obj, p);
        Update(id, ow, p);
    }
    for (uint16_t id : gone) {
        SendGone(id);
        g_owned.erase(id);
        LOGI("Prop %04X gone", id);
    }
    for (auto& [o, p] : found) {
        int h = GetObjectRef(o);
        // the host's story mission objects go with Objects.cpp; a side activity's (the pool cue) and the partner's only here
        if (h < 0 || (MissionObject(h) && HostReplicating())) continue;
        uint16_t id = g_nextId++;
        if (!g_nextId) g_nextId = 1;
        Owned& ow = g_owned[id];
        ow.obj = o;
        ow.handle = h;
        ow.ball = o->ModelIndex() == kBallModel && p.hang == HANG_LOOSE;
        ReadLook(o, p);
        ow.sent = p;
        SendState(id, p);
        LOGI("Prop %04X: model %d %s by %s %04X", id, p.model,
             p.hang == HANG_HELD ? "held" : p.hang == HANG_ATTACHED ? "attached" : "standing in the street",
             p.by == BY_PLAYER ? "our player" : "ped", p.holder);
    }
    g_resend = false;
}

// ---------------------------------------------------------------- the other game's
struct Copy {
    uint8_t from = 0;
    Prop p;
    uint64_t recvMs = 0;
    CObject* obj = nullptr;
    int handle = -1;
    int8_t shown = -1;              // the visibility set on it
    int8_t solid = -1;              // the collision set on it (a joint range's target takes our shots: RangeCopy)
    bool placed = false;            // LOOSE: put where p says
    CVector vel;                    // LOOSE: its speed from the owner's last two places (a ball in flight), per second
};
std::map<uint32_t, Copy> g_copies;  // (from << 16) | id

bool IsCopy(CObject* o) {
    return std::any_of(g_copies.begin(), g_copies.end(), [o](const auto& kv) { return kv.second.obj == o; });
}

uint32_t Key(uint8_t from, uint16_t id) { return ((uint32_t)from << 16) | id; }

// our copy of the person who has it, nullptr while there is none
CPed* HolderOf(const Copy& c) {
    if (c.p.by == BY_PLAYER) {
        RemotePlayer* rp = Players::Instance().Get(c.from);
        return rp ? rp->ped : nullptr;
    }
    int h = Peds::Instance().HandleOf(c.p.holder);
    CPed* ped = h >= 0 ? GetPed(h) : nullptr;
    NetPed* np = ped ? Peds::Instance().Find(ped) : nullptr;
    return np && np->owner != Net().MyId() ? ped : nullptr;
}
// The gym's weights are made by each game on its own bench and rack as its player comes near (the object brains GYMBENC
// and GYMDUMB: CREATE_OBJECT, ATTACH_OBJECT_TO_OBJECT, then TASK_PICK_UP_OBJECT for the lift). The copy of the other
// player's bar or dumbbells in its copy's hands and ours on the rack were two of each (08.11). Ours on the rack is hidden
// while such a copy shows near it (HideOwnWeights), and a copy put back on the rack hides by ours there (Apply).
constexpr int kGymWeights[] = {2913, 3071, 3072};  // KMB_BPRESS, KMB_DUMBBELL_R, KMB_DUMBBELL_L
std::map<int, CObject*> g_hiddenOwn;               // our weights hidden for a copy: handle -> object

bool GymWeight(int model) { return std::find(std::begin(kGymWeights), std::end(kGymWeights), model) != std::end(kGymWeights); }

// our objects of this model within 3 m of `at`; resting: only those on their bench or rack (attached to an object)
std::vector<int> OwnWeights(int model, const CVector& at, bool resting) {
    std::vector<int> out;
    CPoolHeader* pool = ObjectPool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
        CPhysical* on = o->AttachedTo();
        if (o->ModelIndex() == model && !IsCopy(o) && Near(o->GetPosition(), at, 3.0f) && (!resting || (on && on->IsObject())))
            out.push_back(GetObjectRef(o));
    }
    return out;
}

void HideOwnWeights() {
    std::vector<int> want;
    for (auto& [k, c] : g_copies)
        if (c.shown == 1 && GymWeight(c.p.model) && Alive(c.obj, c.handle))
            for (int h : OwnWeights(c.p.model, c.obj->GetPosition(), true)) want.push_back(h);
    for (int h : want)
        if (CObject* o = GetObject(h); o && !g_hiddenOwn.count(h) && o->IsVisible()) {
            Cmd(0x0750).I(h).I(0).Run();  // SET_OBJECT_VISIBLE
            g_hiddenOwn[h] = o;
        }
    // shown again once no copy needs it, or off its rack: our player takes it (the script detaches it first)
    for (auto it = g_hiddenOwn.begin(); it != g_hiddenOwn.end();) {
        if (std::find(want.begin(), want.end(), it->first) != want.end()) {
            ++it;
            continue;
        }
        if (Alive(it->second, it->first)) Cmd(0x0750).I(it->first).I(1).Run();
        it = g_hiddenOwn.erase(it);
    }
}


void Detach(Copy& c) { Cmd(0x0682).I(c.handle).F(0.0f).F(0.0f).F(0.0f).I(0).Run(); }  // DETACH_OBJECT

void Delete(Copy& c) {
    if (Alive(c.obj, c.handle)) {
        if (c.obj->AttachedTo()) Detach(c);
        Cmd(0x0108).I(c.handle).Run();  // DELETE_OBJECT
    }
    c.obj = nullptr;
    c.handle = -1;
}

bool Create(Copy& c, CPed* holder) {
    c.obj = nullptr;
    if (!IsObjectModel(c.p.model)) return false;
    if (!IsModelLoaded(c.p.model)) {
        RequestModel(c.p.model);
        return false;
    }
    if (!HasRoom(ObjectPool(), kKeepObjects, "object")) return false;
    CVector at = holder ? holder->GetPosition() : c.p.offset;
    int h = -1;
    Cmd(0x029B).I(c.p.model).F(at.x).F(at.y).F(at.z).Out(&h).Run();  // CREATE_OBJECT_NO_OFFSET
    CObject* o = h >= 0 ? GetObject(h) : nullptr;
    if (!o) return false;
    // OBJECT_MISSION2 (an external script's object): a mission object to the game, but CPools::SaveObjectPool keeps only
    // OBJECT_MISSION ones, and the host's saves and world snapshots kept the copies floating where they were
    Field<uint8_t>(o, kType) = 6;
    Cmd(0x0382).I(h).I(0).Run();  // SET_OBJECT_COLLISION: only to be seen
    c.solid = 0;
    Cmd(0x0550).I(h).I(1).Run();  // FREEZE_OBJECT_POSITION: it goes where this module or its attachment puts it
    MarkModelNotNeeded(c.p.model);
    c.obj = o;
    c.handle = h;
    c.shown = -1;
    c.placed = false;
    LOGI("Player %d's prop (model %d) copied", c.from, c.p.model);
    return true;
}

// as CTaskSimpleHoldEntity::SetPedPosition: on the bone (its orientation too), or upright and turned with the person
void InHand(CObject* o, CPed* ped, const Prop& p) {
    void* actor = ped->RwObject();
    CMatrix *m = o->Matrix(), *pm = ped->Matrix();
    if (!actor || !m || !pm || p.bone >= kPedNodes) return;
    void* frame = Field<void*>(ped, kBones + p.bone * 8);
#ifdef __ANDROID__  // actor+0x308 (CTaskSimpleHoldEntity::SetPedPosition 0x57c9f84); GetGTABoneMatrix returns by value
    void* skeleton = Field<void*>(actor, 0x308);
    if (!frame || !skeleton) return;
    CMatrix b = reinterpret_cast<CMatrix (*)(void*, int, bool)>(DE(CAnimSkeleton_GetBoneMatrix))(skeleton, Field<int32_t>(frame, 0x18), false);
#else
    void* skeleton = Field<void*>(actor, 0x300);
    if (!frame || !skeleton) return;
    CMatrix b;  // the bone's world matrix (DE: the UE skeleton's, 0x140FFB940)
    Call<void>(DE(CAnimSkeleton_GetBoneMatrix), skeleton, &b, Field<int32_t>(frame, 0x18), (uint8_t)0);
#endif
    WorldRemove(o);
    if (p.boneFlags & HOLD_ENTITY_UPDATE_TRANSLATION_ONLY) {
        m->right = b.right;
        m->forward = b.forward;
        m->up = b.up;
        m->pos = b.pos + b.right * p.offset.x + b.forward * p.offset.y + b.up * p.offset.z;
    } else {
        float c = std::cos(p.turn), s = std::sin(p.turn);
        auto turn = [&](const CVector& v) { return CVector{c * v.x - s * v.y, s * v.x + c * v.y, v.z}; };
        m->right = turn(pm->right);
        m->forward = turn(pm->forward);
        m->up = turn(pm->up);
        m->pos = b.pos + pm->right * p.offset.x + pm->forward * p.offset.y + pm->up * p.offset.z;
    }
    Call<void>(DE(CEntity_UpdateRwFrame), (CEntity*)o);
    WorldAdd(o);
}

void Place(CObject* o, const CVector& pos, const Quat& rot) {
    CMatrix* m = o->Matrix();
    if (!m) return;
    WorldRemove(o);
    rot.ToMatrix(*m);
    m->pos = pos;
    Call<void>(DE(CEntity_UpdateRwFrame), (CEntity*)o);
    WorldAdd(o);
}

void Apply(Copy& c) {
    CPed* holder = c.p.hang == HANG_LOOSE ? nullptr : HolderOf(c);
    if (c.p.hang != HANG_LOOSE && !holder) {  // its person is not here (out of range, not made yet): nor is the thing
        Delete(c);
        return;
    }
    if (!Alive(c.obj, c.handle) && !Create(c, holder)) return;
    CObject* o = c.obj;
    o->AreaCode() = holder ? holder->AreaCode() : c.p.area;
    if (c.p.hang == HANG_ATTACHED) {
        if (o->AttachedTo() != holder) {
            if (o->AttachedTo()) Detach(c);
            const CVector none{};
#ifdef __ANDROID__  // AttachEntityToEntity(CEntity*, CVector, CVector): by value in s0..s5
            Call<void>(DE(CPhysical_AttachEntityToEntity), (CPhysical*)o, (CPhysical*)holder, c.p.offset, none);
#else
            Call<void>(DE(CPhysical_AttachEntityToEntity), (CPhysical*)o, (CPhysical*)holder, &c.p.offset, &none);
#endif
        }
        // the owner's hang as it is: PositionAttachedEntity (CWorld::ProcessAttachedEntities) takes the quaternion
        // when it has an imaginary part, the angles otherwise
        Field<CVector>(o, kAttachOffset) = c.p.offset;
        Field<CVector>(o, kAttachEuler) = c.p.euler;
        Field<Quat>(o, kAttachQuat) = c.p.rot;
    } else {
        if (o->AttachedTo()) Detach(c);
        if (c.p.hang == HANG_HELD) {
            InHand(o, holder, c.p);
        } else if (c.vel.Length() > 0.1f) {  // flying: on along its way until the next state (they come 10 times a second)
            float ahead = std::min(0.2f, (float)(NowMs() - c.recvMs) / 1000.0f);
            Place(o, c.p.offset + c.vel * ahead, c.p.rot);
        } else if (!c.placed) {
            Place(o, c.p.offset, c.p.rot);
            c.placed = true;
        }
    }
    bool show = c.p.visible && (!holder || holder->IsVisible());  // a held one shows with its holder, as the task does
    if (show && c.p.hang == HANG_LOOSE && GymWeight(c.p.model) && !OwnWeights(c.p.model, o->GetPosition(), false).empty())
        show = false;  // put back on the rack: ours is there
    if (c.shown != (int8_t)show) {
        Cmd(0x0750).I(c.handle).I(show ? 1 : 0).Run();  // SET_OBJECT_VISIBLE
        c.shown = (int8_t)show;
    }
    bool solid = show && c.p.hang == HANG_LOOSE && RangeCopy(c.from, c.p.model);
    if (c.solid != (int8_t)solid) {
        Cmd(0x0382).I(c.handle).I(solid ? 1 : 0).Run();  // SET_OBJECT_COLLISION
        c.solid = (int8_t)solid;
    }
    Field<float>(o, kScale) = c.p.scale;  // CObject::m_fScale (CObject::PreRender scales it)
}

void Handle(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    uint16_t id = r.U16();
    // not in the game yet: the owner sends everything again once we are (resync)
    if (!r.Ok() || !core::IsPlayerReady()) return;
    uint32_t k = Key(from, id);
    if (op == OP_HIT) {  // the other player's shot at its copy of our thing (a joint range's target)
        uint8_t to = r.U8();
        float damage = r.F32();
        uint8_t weapon = r.U8();
        auto it = g_owned.find(id);
        if (r.Ok() && to == Net().MyId() && it != g_owned.end() && Alive(it->second.obj, it->second.handle))
            RangeHit(from, it->second.obj, damage, weapon);
        return;
    }
    if (op == OP_GONE) {
        if (auto it = g_copies.find(k); it != g_copies.end()) {
            Delete(it->second);
            g_copies.erase(it);
        }
        return;
    }
    Prop p;
    Read(r, p);
    if (!r.Ok() || op != OP_STATE) return;
    Copy& c = g_copies[k];
    bool remake = c.obj && c.p.model != p.model;
    uint64_t now = NowMs();
    float dt = (float)(now - c.recvMs) / 1000.0f;
    c.vel = c.obj && c.p.hang == HANG_LOOSE && p.hang == HANG_LOOSE && dt > 0.03f && dt < 0.5f ? (p.offset - c.p.offset) * (1.0f / dt)
                                                                                                : CVector{};
    c.from = from;
    c.p = p;
    c.recvMs = now;
    c.placed = false;
    if (remake) Delete(c);
}

void DeleteCopies(int from) {
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        if (from >= 0 && it->second.from != from) {
            ++it;
            continue;
        }
        Delete(it->second);
        it = g_copies.erase(it);
    }
}

class Props : public Module {
    bool m_hooked = false;
    int m_e2eStage = 0, m_e2eHandle = -1;
    uint64_t m_e2eAt = 0, m_e2eLog = 0;

    // E2E (tools/e2e/worldb1.py): SACOOP_E2E_WORLDB=1. The server's host makes a briefcase (model 1210) and hangs it on its
    // player the way ATTACH_OBJECT_TO_CHAR does; both games print "E2E prop: ..." lines: the host's own, the partner's with
    // the copy it hangs on the other player.
    void E2e() {
        static const bool on = getenv("SACOOP_E2E_WORLDB") != nullptr;
        constexpr int model = 1210;
        CPlayerPed* me = FindPlayerPed(0);
        if (!m_hooked || !on || !me || !Net().Online() || !core::IsPlayerReady() || NowMs() - m_e2eLog < 1000) return;
        m_e2eLog = NowMs();
        bool partner = false;
        for (auto& [id, peer] : Net().Peers()) partner |= id != Net().MyId();
        if (!partner) m_e2eAt = 0;
        else if (!m_e2eAt) m_e2eAt = NowMs();
        if (!partner || NowMs() - m_e2eAt < 38000) return;
        if (Net().IsHost() && m_e2eStage == 0) {
            if (!IsModelLoaded(model) && !LoadModelNow(model)) return;
            CVector at = me->GetPosition();
            int h = -1;
            Cmd(0x029B).I(model).F(at.x).F(at.y).F(at.z).Out(&h).Run();  // CREATE_OBJECT_NO_OFFSET
            CObject* o = h >= 0 ? GetObject(h) : nullptr;
            if (!o) return;
            Cmd(0x0382).I(h).I(0).Run();  // SET_OBJECT_COLLISION off
            const CVector offset{0.0f, 0.5f, 0.25f}, none{};
#ifdef __ANDROID__
            Call<void>(DE(CPhysical_AttachEntityToEntity), (CPhysical*)o, (CPhysical*)me, offset, none);
#else
            Call<void>(DE(CPhysical_AttachEntityToEntity), (CPhysical*)o, (CPhysical*)me, &offset, &none);
#endif
            m_e2eHandle = h;
            m_e2eStage = 1;
            LOGI("E2E prop: host hung model %d on its player, offset %.2f %.2f %.2f", model, offset.x, offset.y, offset.z);
        }
        CPoolHeader* pool = ObjectPool();
        for (int i = 0; pool && i < pool->size; ++i) {
            if (pool->byteMap[i] < 0) continue;
            auto* o = (CObject*)(pool->objects + (size_t)i * kObjectPoolElemSize);
            CPhysical* to = o->ModelIndex() == model ? o->AttachedTo() : nullptr;
            RemotePlayer* rp = to ? Players::Instance().FindByPed((CPed*)to) : nullptr;
            if (!to || (!rp && to != (CPhysical*)me)) continue;
            CVector off = Field<CVector>(o, kAttachOffset);
            LOGI("E2E prop: %s has model %d on %s, offset %.2f %.2f %.2f", Net().IsHost() ? "host" : "partner", model, rp ? "the other player" : "its own player", off.x, off.y,
                 off.z);
        }
    }

public:
    const char* Name() const override { return "Props"; }

    void OnInstallHooks() override {
        const game::de::Id need[] = {game::de::Id::CTheScripts_MissionCleanUp, game::de::Id::CTaskManager_FindActiveTaskByType, game::de::Id::CPhysical_AttachEntityToEntity,
                                     game::de::Id::CAnimSkeleton_GetBoneMatrix, game::de::Id::CModelInfo_MI_ROADWORKBARRIER1,
                                     game::de::Id::CModelInfo_MI_ROADBLOCKFUCKEDCAR1, game::de::Id::CEntity_UpdateRwFrame};
        for (auto id : need)
            if (!game::de::Has(id)) {
                LOGE("Props: address row #%d unresolved: prop sync is off", (int)id);
                return;
            }
        m_hooked = true;
        Net().SetHandler(proto::G_PROP, [](uint8_t from, Reader& r) { Handle(from, r); });
    }

    void OnPostProcess() override {
        if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
        E2e();
        if (NowMs() - g_scanMs >= 100) {
            g_scanMs = NowMs();
            Scan();
        }
        for (auto& [k, c] : g_copies) Apply(c);
        HideOwnWeights();
    }

    void OnPeerResync(uint8_t id) override {  // its game started over: its props of before are gone there
        g_resend = true;
        DeleteCopies(id);
    }
    void OnPeerLeave(uint8_t id) override { DeleteCopies(id); }
    void OnSessionEnd() override {
        DeleteCopies(-1);
        HideOwnWeights();  // no copies: ours on the racks show again
        g_owned.clear();
    }
    void OnGameStarted() override {  // a new world: the objects of the old one are gone
        g_copies.clear();
        g_owned.clear();
        g_hiddenOwn.clear();
    }
    void OnGameShutdown() override { OnGameStarted(); }  // nothing to touch while the world loads

    static Props& Instance() {
        static Props m;
        return m;
    }
};

struct Reg {
    Reg() { core::RegisterModule(&Props::Instance()); }
} g_reg;
}  // namespace

bool PropCopyHit(void* object, void* damager, float damage, int weapon) {
    for (auto& [k, c] : g_copies) {
        if (c.obj != object || c.solid != 1) continue;
        if (damager && damager == game::FindPlayerPed(0)) {
            Writer w(proto::G_PROP);
            w.U8(OP_HIT), w.U16((uint16_t)k), w.U8(c.from), w.F32(damage), w.U8((uint8_t)weapon);
            Net().Send(proto::CH_RELIABLE, w);
        }
        return true;  // it breaks there, and that hides it here
    }
    return false;
}

}  // namespace coop
