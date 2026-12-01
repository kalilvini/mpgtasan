#include "shared/game/Game.h"

#ifdef __ANDROID__
#include <mod/amlmod.h>
extern IAML* aml;  // AML's global interface (android/mod/iaml.h)
#else
#include <windows.h>
#undef GetObject  // wingdi.h's GetObjectW macro renamed the definition of game::GetObject
#endif

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "common/lib/log/Log.h"
#include "shared/game/Script.h"

namespace game {

namespace {
bool IsInPool(CPoolHeader* pool, void* p, int elemSize) {
    if (!pool || !p) return false;
    uintptr_t base = (uintptr_t)pool->objects;
    uintptr_t addr = (uintptr_t)p;
    if (addr < base) return false;
    uintptr_t off = addr - base;
    if (off % (uintptr_t)elemSize) return false;
    uintptr_t idx = off / (uintptr_t)elemSize;
    if (idx >= (uintptr_t)pool->size) return false;
    return pool->byteMap[idx] >= 0;  // bit 7 clear = slot in use
}

// DE: handle = (index << 8) | flag byte (script handlers: flags[idx] == handle & 0xFF; GetPedRef 0x141172350 packs the same)
int PoolRef(CPoolHeader* pool, void* p, int elemSize) {
    if (!pool || !p) return -1;
    int idx = (int)(((uintptr_t)p - (uintptr_t)pool->objects) / (uintptr_t)elemSize);
    return (idx << 8) | (uint8_t)pool->byteMap[idx];
}
void* PoolGet(CPoolHeader* pool, int handle, int elemSize) {
    if (!pool || handle < 0) return nullptr;
    int idx = handle >> 8;
    if (idx >= pool->size || (uint8_t)pool->byteMap[idx] != (uint8_t)handle) return nullptr;
    return pool->objects + (size_t)idx * (size_t)elemSize;
}
}  // namespace

CVehicle* FindPlayerVehicle(int id) {
    CPlayerPed* ped = FindPlayerPed(id);
    return ped ? ped->VehicleIfIn() : nullptr;
}

int GetPedRef(CPed* ped) { return PoolRef(PedPool(), ped, kPedPoolElemSize); }
CPed* GetPed(int handle) { return (CPed*)PoolGet(PedPool(), handle, kPedPoolElemSize); }
int GetVehicleRef(CVehicle* v) { return PoolRef(VehiclePool(), v, kVehiclePoolElemSize); }
CVehicle* GetVehicle(int handle) { return (CVehicle*)PoolGet(VehiclePool(), handle, kVehiclePoolElemSize); }
int GetObjectRef(CObject* o) { return PoolRef(ObjectPool(), o, kObjectPoolElemSize); }
CObject* GetObject(int handle) { return (CObject*)PoolGet(ObjectPool(), handle, kObjectPoolElemSize); }

bool IsPedValid(CPed* ped) { return IsInPool(PedPool(), ped, kPedPoolElemSize); }
bool IsVehicleValid(CVehicle* v) { return IsInPool(VehiclePool(), v, kVehiclePoolElemSize); }
bool IsObjectValid(CObject* o) { return IsInPool(ObjectPool(), o, kObjectPoolElemSize); }

bool HasRoom(CPoolHeader* pool, int keep, const char* what) {
    if (!pool) return false;
    int free = 0;
    for (int i = 0; i < pool->size; ++i) free += pool->byteMap[i] < 0;
    if (free > keep) return true;
    static uint32_t warnedMs = 0;
    if (TimeMs() - warnedMs > 10000) {
        warnedMs = TimeMs();
        LOGW("The %s pool is nearly full (%d of %d free): copies wait", what, free, pool->size);
    }
    return false;
}

// DE: CStreaming::RequestModel(uint model, int16 flags, char) (REQUEST_MODEL handler passes flags 0xC)
void RequestModel(int model, int flags) { Call<void>(DE(CStreaming_RequestModel), (uint32_t)model, (int16_t)flags, (char)0); }
// DE: takes no argument (it always loads everything requested); the priority-only flag of 1.0 is gone
#ifdef __ANDROID__  // CStreaming::LoadAllRequestedModels(bool onlyPriority): false loads everything, as DE PC does
void LoadAllRequestedModels(bool) { Call<void>(DE(CStreaming_LoadAllRequestedModels), false); }
#else
void LoadAllRequestedModels(bool) { Call<void>(DE(CStreaming_LoadAllRequestedModels)); }
#endif
constexpr int kStreamingIds = 26316;  // models, then txds, cols, ipls, dats, ifps, rrrs and scms (as 1.0)
bool IsModelLoaded(int model) {
    // DE: ms_aInfoForModel stride 0x10, loadStatus byte +0xD == 1 (HAS_MODEL_LOADED handler 0x248)
    return model >= 0 && model < kStreamingIds && Ref<uint8_t>(DE(CStreaming_ms_aInfoForModel) + (uintptr_t)model * 0x10 + 0xD) == 1;
}
// DE: the same state byte IsModelLoaded tests (ms_aInfoForModel +0xD): 0 not asked for, 1 in memory, 2 asked for, 3 being read,
// 4 finishing [as 1.0's names; only 0/1 are confirmed by HAS_MODEL_LOADED]
int ModelLoadState(int model) {
    return model >= 0 && model < kStreamingIds ? Ref<uint8_t>(DE(CStreaming_ms_aInfoForModel) + (uintptr_t)model * 0x10 + 0xD) : -1;
}
bool LoadModelNow(int model) {
    if (!IsValidModel(model)) return false;
    if (IsModelLoaded(model)) return true;
    RequestModel(model, 2 | 0x10 /* GAME_REQUIRED | PRIORITY_REQUEST */);
    LoadAllRequestedModels(false);
    return IsModelLoaded(model);
}
// A copy's model. A plain request does not last here: each frame CStreaming::StreamVehiclesAndPeds lets go of the police, FBI
// and army models no wanted level of ours calls for, and that removes a model still only asked for (SetModelIsDeletable), a
// request's PRIORITY flag does not save it. In the other game they stand on a mission's request. The soldiers of "Robbing
// Uncle Sam" never came, their Patriots drove empty (found 04.11). KEEP_IN_MEMORY is what the game streams its own
// cars and people with: it survives that and PurgeRequestList, and once loaded the model is an ordinary one, nothing to let go.
void RequestCopyModel(int model, bool mission) { RequestModel(model, mission ? 0x8 | 0x10 /* first */ : 0x8); }

// A player going through a door: for the ~2 s of the fade the game parks up to 32 things around the door in area 13
// (CEntryExitManager::SetAreaCodeForVisibleObjects) and puts them back after it. Area 13 is a real interior too, so read
// plainly an empty car by the door stood where no player is: it left the network, the other game took its copy over, and
// after the fade both games had two (a car at Binco, found 04.11).
int8_t TrueArea(CEntity* e) {
    if (!game::de::Has(game::de::Id::CEntryExitManager_ms_visibleEntityList) ||
        !game::de::Has(game::de::Id::CEntryExitManager_ms_numVisibleEntities) ||
        !game::de::Has(game::de::Id::CEntryExitManager_ms_oldAreaCode)) {
        return e ? e->AreaCode() : 0;
    }
    auto* list = (CEntity**)DE(CEntryExitManager_ms_visibleEntityList);
    int n = std::min(Ref<int32_t>(DE(CEntryExitManager_ms_numVisibleEntities)), 32);
    for (int i = 0; i < n; ++i)
        if (list[i] == e) return (int8_t)Ref<uint8_t>(DE(CEntryExitManager_ms_oldAreaCode));
    return e ? e->AreaCode() : 0;
}
void MarkModelNotNeeded(int model) {
    if (!IsValidModel(model)) return;
    // DE: the script command clears flag 4 only; the game-required flag 2 (what RequestModel sets by default) is cleared
    // here, as 1.0's SetModelIsDeletable did, before the shared "make deletable" tail
    Ref<uint8_t>(DE(CStreaming_ms_aInfoForModel) + (uintptr_t)model * 0x10 + 0xC) &= ~2;
    Call<void>(DE(CStreaming_SetMissionDoesntRequireModel), model);
}

namespace {
void* ModelInfo(int model) {
    if (model < 0 || model >= 20000) return nullptr;
    return Ref<void*>(DE(CModelInfo_ms_modelInfoPtrs) + (uintptr_t)model * 8);
}
// DE: vtable slot 4 (+0x20) is the type getter, as 1.0: the Is*Model helpers 0x14120BD00/0x14120BD50/0x14120BDA0 test
// `[mi->vtbl+0x20]() == 6` (vehicle) before reading the vehicle class; 7 = ped; SelfTest checks model 0 and a car.
int ModelType(int model) {
    void* mi = ModelInfo(model);
    return mi ? CallVirtual<uint8_t>(mi, VSLOT(4)) : 0;
}
}  // namespace
bool IsValidModel(int model) { return ModelInfo(model) != nullptr; }
bool IsVehicleModel(int model) { return ModelType(model) == 6; }
bool IsPedModel(int model) { return ModelType(model) == 7; }
bool IsObjectModel(int model) { return IsValidModel(model) && !IsVehicleModel(model) && !IsPedModel(model); }

void WorldAdd(CEntity* e) { Call<void>(DE(CWorld_Add), e); }
void WorldRemove(CEntity* e) { Call<void>(DE(CWorld_Remove), e); }

void SetEntityPosition(CEntity* e, const CVector& pos) {
    if (!e) return;
    e->SetPositionRaw(pos);
    Call<void>(DE(CEntity_UpdateRwFrame), e);
}

// DE: CSprite::CalcScreenCoors (0x141275EE0) reads a view-matrix block (TheCamera+0x8D0) that nothing fills at game-thread
// time (all zero at the end of CGame::Process and in Render2dStuff: tools/e2e/out/game_views.log VIEWBLOCK), so it always fails
// ("Unimplemented MATH: CalcTheScreenCoors"). The projection is done here from the active CCam (front/up/source) and the FOV.
// Half-extents of the view plane at depth 1: horizontal tan(fov/2) (the game's frustum test, IS_POINT_ON_SCREEN, leaves the
// screen at exactly 40.5 deg = 81/2 sideways: SelfTest cam.frustum), vertical = that * height / width [INFERENCE: UE's
// horizontal-FOV convention; the game's frustum is a symmetric cone, no vertical ground truth].
void ProjectionScale(float& tanH, float& tanV) {
    float w = (float)std::max(1, ScreenWidth()), h = (float)std::max(1, ScreenHeight());
    float aspect = game::de::Has(game::de::Id::CDraw_ms_fAspectRatio) ? Ref<float>(DE(CDraw_ms_fAspectRatio)) : (w / h);
    if (aspect <= 0.01f) aspect = w / h;
    tanH = std::tan(cam::Fov() * 0.5f * 3.14159265f / 180.0f);
    tanV = tanH / aspect;
}

bool WorldToScreen(const CVector& world, float& sx, float& sy, float& depth) {
    CVector f = cam::Front(), u = cam::Up(), d = world - cam::Source();
    CVector r = f.Cross(u).Normalized();
    float z = d.Dot(f), x = d.Dot(r), y = d.Dot(u);
    depth = z;
    float tanH, tanV;
    ProjectionScale(tanH, tanV);
    if (z <= 1.0f) {
        sx = sy = 0;
        return false;
    }
    sx = ScreenWidth() * 0.5f * (1.0f + x / (z * tanH));
    sy = ScreenHeight() * 0.5f * (1.0f - y / (z * tanV));
    return z < 1000.0f;
}

CVector DoorSpot(void* enex) {
    const float* r = &Ref<float>((uintptr_t)enex + 0x08);  // CEntryExit::m_recEntrance
    return CVector{(r[0] + r[2]) * 0.5f, (r[1] + r[3]) * 0.5f, Ref<float>((uintptr_t)enex + 0x18)};  // m_fEntranceZ
}

void* StreetDoorOf(int area, const CVector& inside, const CVector& hint) {
    // DE: CEntryExit is 0x40 bytes: entranceZ +0x18, area +0x32, link* +0x38 (CEntryExitManager::AddOne 0x141085490 writes
    // them: movss [rbx+18h], mov [rbx+32h],al, mov [rbx+38h],rdi)
    auto* pool = Ref<CPoolHeader*>(DE(CEntryExitManager_mp_poolEntryExits));
    void* best = nullptr;
    float bestD = 1e30f;
    for (int i = 0; area != 0 && pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        uintptr_t e = (uintptr_t)pool->objects + (uintptr_t)i * 0x40;
        uintptr_t link = Ref<uintptr_t>(e + 0x38);  // m_pLink: the door on the other side
        if (Ref<int8_t>(e + 0x32) != 0 || !link || Ref<int8_t>(link + 0x32) != area) continue;  // m_nArea: on the street
        CVector in = DoorSpot((void*)link);
        if ((in - inside).Length2D() > 150.0f) continue;  // another building of that area
        float d = (DoorSpot((void*)e) - hint).Length2D();
        if (d < bestD) bestD = d, best = (void*)e;
    }
    return best;
}

void LightArea(int area, const CVector& pos) {
    int sky = 0;
    float best = 150.0f * 150.0f;
    // DE: pool of CEntryExit, element 0x40 (SWITCH_ENTRY_EXIT loops `<<6`); name[8] +0, rect +8, area +0x32, sky +0x33 [as 1.0]
    auto* pool = Ref<CPoolHeader*>(DE(CEntryExitManager_mp_poolEntryExits));
    for (int i = 0; area != 0 && pool && i < pool->size; ++i) {
        uintptr_t e = (uintptr_t)pool->objects + (uintptr_t)i * 0x40;
        if (pool->byteMap[i] < 0 || Ref<int8_t>(e + 0x32) != area) continue;  // m_nArea: the door is in this interior
        const float* r = &Ref<float>(e + 0x08);                                 // m_recEntrance
        float dx = (r[0] + r[2]) * 0.5f - pos.x, dy = (r[1] + r[3]) * 0.5f - pos.y;
        if (dx * dx + dy * dy < best) best = dx * dx + dy * dy, sky = Ref<uint8_t>(e + 0x33);  // m_nSkyColor
    }
    // DE: the timecycle's extra colour is inlined into the opcode handlers 0x4F9 / 0x4FA (no StartExtraColour fn): same effect
    if (sky) script::Cmd(0x04F9).I(sky).I(0).Run();  // SET_EXTRA_COLOURS(sky, no fade)
    else script::Cmd(0x04FA).I(0).Run();             // CLEAR_EXTRA_COLOURS(no fade)
}

// ---- window / screen ----
#ifdef __ANDROID__
// Android: the game has no HWND (touch and keys come from UiTouch), so GameWindow() is null.
void* GameWindow() { return nullptr; }
void BackBufferSize(int& w, int& h) {
    w = h = 0;
    if (aml) aml->GetDisplaySize(&w, &h);  // [INFERENCE]: display size stands in for the client rect
}
// DE: RsGlobal::VirtualScreenWidth (map_ui.tsv): int width, int height
int ScreenWidth() { return Ref<int32_t>(DE(RsGlobal_VirtualScreenWidth)); }
int ScreenHeight() { return Ref<int32_t>(DE(RsGlobal_VirtualScreenWidth) + 4); }
// Android: the game is the foreground app while it runs
bool IsForeground() { return true; }
#else
namespace {
BOOL CALLBACK FindGameWindow(HWND h, LPARAM out) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    char cls[64] = {};
    GetClassNameA(h, cls, sizeof cls);
    if (pid != GetCurrentProcessId() || strcmp(cls, "UnrealWindow") != 0) return TRUE;  // DE: UE4 windows class
    *reinterpret_cast<HWND*>(out) = h;
    return FALSE;
}
}  // namespace

void* GameWindow() {
    static HWND hwnd = nullptr;
    if (!hwnd || !IsWindow(hwnd)) {
        hwnd = nullptr;
        EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&hwnd));
    }
    return hwnd;
}
void BackBufferSize(int& w, int& h) {
    RECT rc{};
    w = h = 0;
    if (auto* hwnd = (HWND)GameWindow(); hwnd && GetClientRect(hwnd, &rc)) {
        w = rc.right - rc.left;
        h = rc.bottom - rc.top;
    }
}
// DE: RsGlobal::VirtualScreenWidth (map_ui.tsv): int width, int height
int ScreenWidth() { return Ref<int32_t>(DE(RsGlobal_VirtualScreenWidth)); }
int ScreenHeight() { return Ref<int32_t>(DE(RsGlobal_VirtualScreenWidth) + 4); }
bool IsForeground() {
    void* w = GameWindow();
    return w && GetForegroundWindow() == (HWND)w;
}
#endif

bool InGame() {
    CPlayerPed* ped = PlayerInfos()[0].ped;
    return ped && IsPedValid(ped) && ped->Matrix();
}

// =====================================================================================
//  SelfTest
// =====================================================================================
namespace {
struct Report {
    int pass = 0, fail = 0;
    void Check(const char* view, bool ok, const char* fmt, ...) {
        char msg[256];
        va_list a;
        va_start(a, fmt);
        vsnprintf(msg, sizeof msg, fmt, a);
        va_end(a);
        ok ? ++pass : ++fail;
        // "SELFTEST PASS <view>: <detail>": tools/e2e/game_views.py parses these lines
        ok ? LOGI("SELFTEST PASS %s: %s", view, msg) : LOGE("SELFTEST FAIL %s: %s", view, msg);
    }
    void Skip(const char* view, const char* why) { LOGI("SELFTEST SKIP %s: %s", view, why); }
};
bool Finite(const CVector& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool Unit(const CVector& v) { return std::fabs(v.Length() - 1.0f) < 0.02f; }

void TestPed(Report& r, CPlayerPed* me) {
    CMatrix* m = me->Matrix();
    CVector p = me->GetPosition();
    r.Check("entity.matrix", m && Finite(p) && p.Length() < 10000.0f && m->pos.x == p.x && m->pos.y == p.y && m->pos.z == p.z,
            "CJ at %.2f %.2f %.2f, matrix %p", p.x, p.y, p.z, (void*)m);
    if (m) r.Check("entity.matrix.rows", Unit(m->forward) && Unit(m->right) && Unit(m->up) && std::fabs(m->forward.Dot(m->up)) < 0.02f,
                   "forward |%.3f| right |%.3f| up |%.3f|", m->forward.Length(), m->right.Length(), m->up.Length());
    r.Check("entity.heading", std::fabs(me->GetHeading()) <= 3.15f && std::fabs(WrapAngle(me->CurrentRotation() - me->GetHeading())) < 0.35f,
            "matrix heading %.3f, CurrentRotation %.3f", me->GetHeading(), me->CurrentRotation());
    r.Check("entity.header", me->Type() == ENTITY_TYPE_PED && me->ModelIndex() == 0 && me->RwObject() != nullptr && me->IsVisible() && (me->Flags() & 1),
            "type %d model %d actor %p flags %08X status %d", me->Type(), me->ModelIndex(), me->RwObject(), me->Flags(), me->Status());
    r.Check("ped.core", me->PedType() == PED_TYPE_PLAYER1 && me->CreatedBy() <= PED_GAME_MISSION && me->Health() > 0 && me->Health() <= 255 &&
                            me->Armour() >= 0 && me->Armour() <= 100,
            "pedType %d createdBy %d health %.1f armour %.1f", me->PedType(), me->CreatedBy(), me->Health(), me->Armour());
    int state = me->PedState(), move = me->MoveState();
    r.Check("ped.state", state > 0 && state < 80 && state != 54 && state != 55 && state != 56 && move >= 0 && move <= 7,
            "pedState %d moveState %d (dead = 54..56)", state, move);
    r.Check("ped.flags", !(me->PedFlags() & 0x4000000) || me->IsDucking(), "flags %08X %08X %08X %08X inVehicle=%d ducking=%d inAir=%d",
            me->PedFlags(), me->PedFlags2(), me->PedFlags3(), me->PedFlags4(), me->InVehicle(), me->IsDucking(), me->IsInTheAir());
    r.Check("ped.intelligence", me->Intelligence() != nullptr, "intelligence %p", me->Intelligence());
    int slot = me->ActiveWeaponSlot();
    CWeapon* w = me->Weapons();
    bool weaponsOk = slot >= 0 && slot < NUM_WEAPON_SLOTS;
    for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) weaponsOk = weaponsOk && w[i].type >= 0 && w[i].type < 70 && w[i].ammoTotal >= 0 && w[i].ammoInClip >= 0;
    r.Check("ped.weapons", weaponsOk, "slot %d type %d clip %d total %d", slot, slot >= 0 && slot < NUM_WEAPON_SLOTS ? w[slot].type : -1,
            slot >= 0 && slot < NUM_WEAPON_SLOTS ? w[slot].ammoInClip : -1, slot >= 0 && slot < NUM_WEAPON_SLOTS ? w[slot].ammoTotal : -1);
    r.Check("ped.misc", me->FightingStyle() < 20 && me->Money() >= 0, "fightingStyle %d pedMoney %d", me->FightingStyle(), me->Money());

    // player data / info
    CPlayerInfo* info = PlayerInfo(0);
    r.Check("player.data", me->PlayerData() == (uint8_t*)info + 8 && me->Wanted() != nullptr, "PlayerData %p == Players[0]+8 %p, wanted %p",
            me->PlayerData(), (void*)((uint8_t*)info + 8), me->Wanted());
    CPedClothesDesc* cd = me->ClothesDesc();
    r.Check("player.clothes", cd && cd->fatStat >= 0 && cd->fatStat <= 1000 && cd->muscleStat >= 0 && cd->muscleStat <= 1000 && cd->textureKeys[0] != 0,
            "desc %p fat %.1f muscle %.1f torso key %016llX head key %016llX", (void*)cd, cd ? cd->fatStat : -1.f, cd ? cd->muscleStat : -1.f,
            cd ? (unsigned long long)cd->textureKeys[0] : 0ull, cd ? (unsigned long long)cd->textureKeys[1] : 0ull);
    r.Check("player.look", std::fabs(me->LookPitch()) < 6.3f, "lookPitch %.3f", me->LookPitch());
    r.Check("player.info", info->ped == me && info->playerState == 0 && info->maxHealth >= 100 && info->maxArmour >= 1 && info->maxArmour <= 100 &&
                                   info->money > -1000000 && info->money < 1000000000 && info->displayMoney > -1000000 && info->displayMoney < 1000000000,
            "money %d display %d state %d maxHealth %d maxArmour %d perks %d %d %d drive-by %d", info->money, info->displayMoney, info->playerState,
            info->maxHealth, info->maxArmour, info->notTired, info->fastReload, info->fireProof, info->canDoDriveBy);
    r.Check("player.focus", PlayerInFocus() == 0 && FindPlayerPed() == me && FindPlayerPed(0) == me, "focus %d FindPlayerPed %p", PlayerInFocus(), (void*)FindPlayerPed());
}

void TestPools(Report& r, CPlayerPed* me) {
    CPoolHeader *pp = PedPool(), *vp = VehiclePool(), *op = ObjectPool();
    r.Check("pool.sizes", pp && vp && op && pp->size == 1000 && vp->size == 1000 && op->size == 1500, "ped %d vehicle %d object %d",
            pp ? pp->size : -1, vp ? vp->size : -1, op ? op->size : -1);
    int h = GetPedRef(me);
    r.Check("pool.handle", IsPedValid(me) && GetPed(h) == me && GetPedRef(GetPed(h)) == h && GetPed(h + 1) == nullptr && !IsPedValid(nullptr),
            "CJ handle %08X index %d", h, h >> 8);
    int used = 0, ownType = 0;
    for (int i = 0; i < pp->size; ++i) used += pp->byteMap[i] >= 0;
    for (int i = 0; i < pp->size; ++i)
        if (pp->byteMap[i] >= 0) ownType += ((CPed*)(pp->objects + (size_t)i * kPedPoolElemSize))->Type() == ENTITY_TYPE_PED;
    r.Check("pool.peds", used >= 1 && used == ownType, "%d peds in use, all of entity type ped", used);
    r.Check("pool.room", HasRoom(vp, 0, "vehicle") && HasRoom(op, 0, "object"), "vehicle/object pools have free slots");

    // any other live ped: its fields must look like a ped too (CreatedBy 0..3, pedType 0..24, health sane)
    CPed* other = nullptr;
    for (int i = 0; i < pp->size && !other; ++i)
        if (pp->byteMap[i] >= 0) {
            auto* p = (CPed*)(pp->objects + (size_t)i * kPedPoolElemSize);
            if (p != me && p->PedType() >= PED_TYPE_CIVMALE) other = p;
        }
    if (other)
        r.Check("ped.other", other->CreatedBy() <= 3 && other->PedType() <= PED_TYPE_MISSION1 && other->Health() >= 0 && other->Health() <= 1000 && IsPedModel(other->ModelIndex()),
                "ped %p type %d model %d createdBy %d health %.1f", (void*)other, other->PedType(), other->ModelIndex(), other->CreatedBy(), other->Health());
    else r.Skip("ped.other", "no other ped around");
}

void TestModels(Report& r) {
    r.Check("model.info", IsValidModel(0) && IsPedModel(0) && !IsVehicleModel(0) && !IsObjectModel(0) && IsModelLoaded(0) && !IsValidModel(-1),
            "model 0 ped type %d loaded %d", ModelType(0), IsModelLoaded(0));
    r.Check("model.vehicle", IsValidModel(411) && IsVehicleModel(411) && !IsPedModel(411) && !IsObjectModel(411), "model 411 type %d", ModelType(411));
}

void TestCamera(Report& r, CPlayerPed* me) {
    CVector p = me->GetPosition();
    r.Check("cam.index", cam::ActiveCamIndex() < 3, "active cam %d, mode %d", cam::ActiveCamIndex(), cam::Mode());
    r.Check("cam.vectors", Finite(cam::Source()) && Unit(cam::Front()) && Unit(cam::Up()), "front |%.3f| up |%.3f| source %.2f %.2f %.2f", cam::Front().Length(),
            cam::Up().Length(), cam::Source().x, cam::Source().y, cam::Source().z);
    // third-person follow camera: a few metres from the player (skipped in a cutscene / a fly-by)
    float d = (cam::Source() - p).Length();
    if (!cam::WideScreenOn() && cam::Mode() != 17) r.Check("cam.source", d < 30.0f, "camera %.1f m from CJ", d);
    else r.Skip("cam.source", "widescreen/fly-by camera");
    r.Check("cam.fov", cam::Fov() > 10.0f && cam::Fov() < 150.0f, "fov %.1f weaponMode %d mouse3rd %d widescreen %d", cam::Fov(), cam::WeaponMode(),
            cam::UseMouse3rdPerson(), cam::WideScreenOn());
    // a point 10 m ahead of the camera projects onto the screen at about 10 m depth
    CVector ahead = cam::Source() + cam::Front() * 10.0f;
    float sx = 0, sy = 0, depth = 0;
    bool in = WorldToScreen(ahead, sx, sy, depth);
    r.Check("cam.project", in && std::fabs(depth - 10.0f) < 0.1f && std::fabs(sx - ScreenWidth() * 0.5f) < 2.0f && std::fabs(sy - ScreenHeight() * 0.5f) < 2.0f,
            "ahead -> %.0f,%.0f depth %.2f in %dx%d", sx, sy, depth, ScreenWidth(), ScreenHeight());
    CVector behind = cam::Source() - cam::Front() * 10.0f;
    r.Check("cam.behind", !WorldToScreen(behind, sx, sy, depth), "behind the camera not projected (depth %.2f)", depth);
    // the view-plane extents against the game's frustum test (IS_POINT_ON_SCREEN, which uses the camera frustum planes):
    // the angle where a point 20 m out leaves the screen sideways / vertically
    CVector fr = cam::Front(), up = cam::Up(), right = fr.Cross(up).Normalized();
    auto edge = [&](const CVector& axis) {
        for (int deg10 = 0; deg10 < 800; ++deg10) {
            float a = deg10 * 0.1f * 3.14159265f / 180.0f;
            CVector p = cam::Source() + (fr * std::cos(a) + axis * std::sin(a)) * 20.0f;
            if (!script::Cmd(0x00C2).F(p.x).F(p.y).F(p.z).F(0.0f).Run()) return a;
        }
        return 0.0f;
    };
    float eh = edge(right), ev = edge(up), tanH, tanV;
    ProjectionScale(tanH, tanV);
    LOGI("SELFTEST cam.frustum: game half-angles h %.2f v %.2f deg (tan %.3f %.3f); view fov global %.1f per-cam %.1f; ours tan %.3f %.3f", eh * 57.29578f, ev * 57.29578f,
         std::tan(eh), std::tan(ev), cam::Fov(), Ref<float>(cam::Active() - 0x20), tanH, tanV);
    // horizontal only: the game's frustum test is a symmetric cone (its vertical half-angle equals the horizontal one), so the
    // vertical extent (horizontal / aspect: UE's horizontal-FOV convention) cannot be checked against it
    r.Check("cam.frustum", eh > 0.3f && eh < 1.5f && std::fabs(std::tan(eh) - tanH) < 0.05f * tanH, "game edge tan h %.3f vs ours %.3f (global FOV %.1f)", std::tan(eh), tanH, cam::Fov());
}

void TestWindow(Report& r) {
    int w = 0, h = 0;
    BackBufferSize(w, h);
#ifdef __ANDROID__
    const bool hwnd = true;  // Android: no HWND by design (GameWindow is null)
#else
    const bool hwnd = GameWindow() != nullptr;
#endif
    r.Check("window", hwnd && w > 0 && h > 0 && ScreenWidth() > 0 && ScreenHeight() > 0, "hwnd %p client %dx%d virtual screen %dx%d foreground %d", GameWindow(), w, h,
            ScreenWidth(), ScreenHeight(), IsForeground());
}

void TestClock(Report& r) {
    static uint32_t last = 0;
    uint32_t now = TimeMs();
    float step = TimeStep();
    r.Check("timer.step", step > 0.0f && step < 20.0f, "timeStep %.3f", step);
    r.Check("timer.ms", now > 0 && (last == 0 || (int32_t)(now - last) >= 0), "time %u ms (previous call %u)", now, last);
    if (last && now == last) LOGW("SELFTEST: the clock did not advance between two calls (paused?)");
    last = now;
}

void TestScript(Report& r, CPlayerPed* me) {
    int h = GetPedRef(me);
    float x = 0, y = 0, z = 0;
    script::Cmd(0x00A0).I(h).Out(&x).Out(&y).Out(&z).Run();  // GET_CHAR_COORDINATES
    CVector p = me->GetPosition();
    r.Check("script.run", std::fabs(x - p.x) < 0.5f && std::fabs(y - p.y) < 0.5f && std::fabs(z - p.z) < 3.0f, "GET_CHAR_COORDINATES %.2f %.2f %.2f vs %.2f %.2f %.2f", x, y, z, p.x, p.y, p.z);
    int health = 0;
    script::Cmd(0x0226).I(h).Out(&health).Run();  // GET_CHAR_HEALTH (integer result)
    r.Check("script.health", std::abs((int)me->Health() - health) <= 1, "GET_CHAR_HEALTH %d vs view %.1f", health, me->Health());
    bool inCar = script::Cmd(0x00DF).I(h).Run();  // IS_CHAR_IN_ANY_CAR (the condition result)
    r.Check("script.cond", inCar == me->InVehicle(), "IS_CHAR_IN_ANY_CAR %d vs flag %d", inCar, me->InVehicle());
    r.Check("script.depth", !script::Running(), "no command left running");
}

// Spawns a car next to CJ (a script entity: CREATE_CAR), checks the vehicle view, removes it.
void TestVehicle(Report& r, CPlayerPed* me) {
    const int kModel = 411;  // infernus
    if (!LoadModelNow(kModel)) {
        r.Check("vehicle.load", false, "model %d did not load", kModel);
        return;
    }
    CVector p = me->GetPosition();
    int handle = -1;
    script::Cmd(0x00A5).I(kModel).F(p.x + 4.0f).F(p.y + 4.0f).F(p.z + 1.0f).Out(&handle).Run();  // CREATE_CAR
    CVehicle* v = GetVehicle(handle);
    r.Check("vehicle.create", v && IsVehicleValid(v) && GetVehicleRef(v) == handle, "CREATE_CAR handle %08X vehicle %p", handle, (void*)v);
    if (!v) return;
    CVector vp = v->GetPosition();
    r.Check("vehicle.entity", v->Type() == ENTITY_TYPE_VEHICLE && v->ModelIndex() == kModel && v->RwObject() && (vp - CVector(p.x + 4.0f, p.y + 4.0f, p.z + 1.0f)).Length() < 3.0f,
            "type %d model %d actor %p at %.1f %.1f %.1f", v->Type(), v->ModelIndex(), v->RwObject(), vp.x, vp.y, vp.z);
    r.Check("vehicle.core", v->Health() == 1000.0f && v->DoorLock() == 1 && v->MaxPassengers() >= 1 && v->MaxPassengers() <= 8 && v->NumPassengers() == 0 && v->Driver() == nullptr && v->Mass() > 100.0f,
            "health %.1f doorLock %d passengers %d/%d mass %.0f", v->Health(), v->DoorLock(), v->NumPassengers(), v->MaxPassengers(), v->Mass());
    r.Check("vehicle.class", v->VehicleSubClass() == VEHICLE_TYPE_AUTOMOBILE && v->VehicleClass() == VEHICLE_TYPE_AUTOMOBILE && !v->IsBike() && !v->IsTrain(),
            "class %d subclass %d", v->VehicleClass(), v->VehicleSubClass());
    r.Check("vehicle.createdBy", v->CreatedBy() == 2, "createdBy %d (script = 2)", v->CreatedBy());
    const uint8_t* c = v->Colors();
    r.Check("vehicle.colors", c[0] < 128 && c[1] < 128, "colours %d %d %d %d", c[0], c[1], c[2], c[3]);
    // CHANGE_CAR_COLOUR writes through the same bytes
    script::Cmd(0x0229).I(handle).I(7).I(9).Run();
    r.Check("vehicle.colors.write", v->Colors()[0] == 7 && v->Colors()[1] == 9, "colours now %d %d", v->Colors()[0], v->Colors()[1]);
    script::Cmd(0x0224).I(handle).I(555).Run();  // SET_CAR_HEALTH
    r.Check("vehicle.health.write", v->Health() == 555.0f, "health %.1f", v->Health());
    v->SetEngineOn(true);
    script::Cmd(0x0919).I(handle).I(1).Run();  // SET_CAR_LIGHTS_ON
    r.Check("vehicle.flags", v->EngineOn() && v->LightsOn() && !v->SirenOn(), "flags %08X %08X", v->VehicleFlagsLo(), v->VehicleFlagsHi());
    script::Cmd(0x0397).I(handle).I(1).Run();  // SWITCH_CAR_SIREN
    r.Check("vehicle.siren", v->SirenOn(), "siren bit set by SWITCH_CAR_SIREN (flags hi %08X)", v->VehicleFlagsHi());
    script::Cmd(0x020A).I(handle).I(3).Run();  // LOCK_CAR_DOORS
    r.Check("vehicle.doorlock.write", v->DoorLock() == 3, "doorLock %d", v->DoorLock());
    r.Check("vehicle.misc", std::fabs(v->SteerAngle()) < 1.0f && v->GasPedal() == 0.0f && v->BrakePedal() == 0.0f && v->Trailer() == nullptr && v->AttachedTo() == nullptr,
            "steer %.2f gas %.2f brake %.2f trailer %p attached %p", v->SteerAngle(), v->GasPedal(), v->BrakePedal(), (void*)v->Trailer(), (void*)v->AttachedTo());
    r.Check("vehicle.upgrades", v->Upgrades()[0] == 0xFFFF && v->Upgrades()[14] == 0xFFFF, "upgrade slots %04X ... %04X", v->Upgrades()[0], v->Upgrades()[14]);
    r.Check("vehicle.physical", v->MoveSpeed().Length() < 5.0f && v->TurnSpeed().Length() < 5.0f && (v->PhysicalFlags() & 2), "move %.2f turn %.2f flags %08X", v->MoveSpeed().Length(),
            v->TurnSpeed().Length(), v->PhysicalFlags());

    // put CJ in the car: the ped / vehicle links both ways
    script::Cmd(0x036A).I(GetPedRef(me)).I(handle).Run();  // WARP_CHAR_INTO_CAR
    r.Check("vehicle.driver", v->Driver() == me && me->InVehicle() && me->Vehicle() == v && FindPlayerVehicle(0) == v && me->VehicleIfIn() == v,
            "driver %p ped.vehicle %p inVehicle %d", (void*)v->Driver(), (void*)me->Vehicle(), me->InVehicle());
    script::Cmd(0x0362).I(GetPedRef(me)).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    r.Check("vehicle.exit", v->Driver() == nullptr && !me->InVehicle() && FindPlayerVehicle(0) == nullptr, "driver %p inVehicle %d", (void*)v->Driver(), me->InVehicle());
    script::Cmd(0x00A6).I(handle).Run();  // DELETE_CAR
    r.Check("vehicle.delete", !IsVehicleValid(v) && GetVehicle(handle) == nullptr, "slot freed");
    MarkModelNotNeeded(kModel);
}
}  // namespace

bool SelfTest(bool withVehicle) {
    Report r;
    LOGI("SELFTEST begin (vehicle=%d)", withVehicle);
    r.Check("addresses", game::de::Has(game::de::Id::FindPlayerPed) && DE(CWorld_Players) && DE(TheCamera) && DE(CPools_ms_pPedPool), "FindPlayerPed %llX Players %llX",
            (unsigned long long)DE(FindPlayerPed), (unsigned long long)DE(CWorld_Players));
    if (!InGame()) {
        r.Check("ingame", false, "no local player ped (main menu or loading)");
    } else {
        auto* me = FindPlayerPed(0);
        r.Check("ingame", me == PlayerInfos()[0].ped, "local player %p", (void*)me);
        TestClock(r);
        TestWindow(r);
        TestPed(r, me);
        TestPools(r, me);
        TestModels(r);
        TestCamera(r, me);
        TestScript(r, me);
        if (withVehicle) TestVehicle(r, me);
        else r.Skip("vehicle.*", "not requested (SelfTest(true) spawns a car)");
    }
    LOGI("SELFTEST end: %d passed, %d failed", r.pass, r.fail);
    return r.fail == 0;
}

}  // namespace game
