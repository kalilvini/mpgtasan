// SACoopProbe.asi: Phase 0 runtime gates for the SA:COOP -> GTA SA Definitive Edition port.
// G1 second CPlayerPed via the native CREATE_PLAYER handler, G2 player group 0 untouched, G3 remote input through the
// CPad getter replay layer (record CJ's getter results, replay them while ped1's CPlayerPed::ProcessControl runs).
// Game-thread work runs from a hook on CGame::Process. Log: %TEMP%\SACoopProbe.log (e2e_gates.py parses it).
// Addresses: docs/de/de_core_probe.md + docs/de/CONTEXT.md, DE build SHA-256 ed7545eb... only.
#include <windows.h>
#include <bcrypt.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cstdarg>
#include <utility>
#include "MinHook.h"

typedef uint8_t u8;
static u8* B;  // image base; DE addresses below are VAs at the preferred base 0x140000000
#define VA(a) ((u8*)(B + ((uint64_t)(a) - 0x140000000ull)))

enum : uint64_t {
    A_PROCESS = 0x141146380,       // CGame::Process
    A_PLAYERPED_PC = 0x14124D660,  // CPlayerPed::ProcessControl (vtable slot 10)
    A_CREATE_PLAYER_GROUP = 0x1410B54E0,  // opcode group 0..99, case 0x53 = CREATE_PLAYER
    A_REBUILD_PLAYER = 0x141039940,       // CClothes::RebuildPlayer(ped, bool)
    A_GIVE_WEAPON = 0x141221500,          // (ped, type, ammo) -> slot   (GIVE_WEAPON_TO_CHAR 0x1B2)
    A_SET_WEAPON = 0x1412217D0,           // (ped, slot)
    A_PLAYERS = 0x1453EA730,       // 2 x 0x1C0, m_pPed at +0
    A_FOCUS = 0x14521E79A,
    A_PEDPOOL = 0x14572A598,
    A_GROUP0 = 0x1456221D0,        // 1184 B per group (B1)
    A_GROUPACTIVE = 0x14523AB78,
    A_SINGLETON = 0x145724750,     // Gameface singleton, +0x110 reset by ProcessControl
    A_LOOKD = 0x141159800,         // double(pad, ?, double, char, char, uint): aim/look stick, also read by ped tasks
};
static const size_t GROUP_SZ = 1184, PED_SZ = 0xB10;

static FILE* g_log;
static void L(const char* f, ...) {
    va_list a; va_start(a, f);
    fprintf(g_log, "[%8llu] ", GetTickCount64() % 100000000ull); vfprintf(g_log, f, a); fputc('\n', g_log); fflush(g_log);
    va_end(a);
}

// ---- CPad getter record/replay ----
// DE's CPad getters (all start `cmp word [rcx+30h],0` = DisablePlayerControls) do not read CPad state: they query UE input
// actions (e.g. walk: qword_14572AB00 -> vtbl+0x30) and the HID layer directly, so swapping CPad memory cannot drive a
// second player (G3 runs of 2026-10-21/22). Instead every scalar getter is hooked: while CJ's ProcessControl runs its
// results are recorded keyed by (getter, non-pointer args); while ped1's runs the recorded/synthetic values are returned
// and the original is skipped (no side effects on the local action objects). Excluded: void/out-param fns, camera-only
// sticks 0x14115A020/0x1411561C0, 0x14115B7D0 (called from CPools::LoadObjectPool, not a getter).
enum : u8 { A0 = 0, AB = 1, AD = 4, AP = 9 };  // arg kind: unused, byte, dword, pointer (keyed as a constant)
struct Getter { uint64_t va; u8 k2, k3; };
static const Getter GET[] = {
    {0x141155970}, {0x141155D40}, {0x141155F00}, {0x141155FF0}, {0x141156520, AB, AD} /*walk L/R*/,
    {0x141156640, AB, AD} /*walk U/D*/, {0x141156760}, {0x141156930}, {0x141156B00}, {0x141156C20}, {0x141156D40},
    {0x141156FB0}, {0x141157130}, {0x1411572B0}, {0x141157420}, {0x1411579D0}, {0x141157A50}, {0x141157BB0},
    {0x141157BE0}, {0x141157F50}, {0x141158230, AD}, {0x1411584C0}, {0x141158760}, {0x141158830}, {0x141158B80},
    {0x141158BE0}, {0x141158C50}, {0x141158D50, AP}, {0x141158E30}, {0x141158F30}, {0x141158F80}, {0x1411590B0},
    {0x141159180, AD, AB}, {0x141159640}, {0x141159720}, {0x14115AAF0, AP, AD}, {0x14115AE40, AP, AB}, {0x14115B070},
    {0x14115B2D0}, {0x14115BCA0},
};
static const int NG = sizeof(GET) / sizeof(GET[0]), NGD = NG + 1 /* + A_LOOKD */, SLOTS = 8;
static const int W_UD = 5;  // GET[] index of walk U/D (synthetic forward = -128, classic stick units)
struct Table { uint64_t key[NGD][SLOTS]; int64_t val[NGD][SLOTS]; u8 n[NGD]; };
static Table g_rec, g_syn; static Table* g_src = &g_syn;
enum Ctx { C_NONE, C_LOCAL, C_REMOTE };
static Ctx g_ctx;
static long g_nRec[NGD], g_nRecNz[NGD], g_nRep[NGD], g_nRepNz[NGD];
static void put(Table& t, int g, uint64_t k, int64_t v) {
    for (int i = 0; i < t.n[g]; i++) if (t.key[g][i] == k) { t.val[g][i] = v; return; }
    if (t.n[g] < SLOTS) { t.key[g][t.n[g]] = k; t.val[g][t.n[g]++] = v; }
}
static int64_t get(const Table& t, int g, uint64_t k) {
    for (int i = 0; i < t.n[g]; i++) if (t.key[g][i] == k) return t.val[g][i];
    return 0;  // never recorded = no input
}
static uint64_t arg(uint64_t a, u8 kind) { return kind == AP ? 1 : kind == AD ? (uint32_t)a : kind == AB ? (u8)a : 0; }

typedef __int64(__fastcall* G4)(__int64, __int64, __int64, __int64);
static G4 g_gorig[NG];
template <int N> static __int64 __fastcall getterDet(__int64 a, __int64 b, __int64 c, __int64 d) {
    uint64_t k = arg(b, GET[N].k2) | arg(c, GET[N].k3) << 32;
    if (g_ctx == C_REMOTE) {
        int64_t v = get(*g_src, N, g_src == &g_syn ? 0 : k); g_nRep[N]++; g_nRepNz[N] += v != 0;  // synthetic: any args
        return v;
    }
    __int64 r = g_gorig[N](a, b, c, d);
    if (g_ctx == C_LOCAL) { put(g_rec, N, k, r); g_nRec[N]++; g_nRecNz[N] += (r & 0xFF) != 0; }
    return r;
}
typedef double(__fastcall* GD)(__int64, __int64, double, char, char, unsigned);
static GD g_lookOrig;
static double __fastcall lookDet(__int64 a, __int64 b, double c, char d, char e, unsigned f) {
    uint64_t k = (u8)d | (uint64_t)(u8)e << 8 | (uint64_t)(f & 0xFFFF) << 16;
    double v;
    if (g_ctx == C_REMOTE) {
        int64_t bits = get(*g_src, NG, g_src == &g_syn ? 0 : k); memcpy(&v, &bits, 8); g_nRep[NG]++; g_nRepNz[NG] += bits != 0;
        return v;
    }
    v = g_lookOrig(a, b, c, d, e, f);
    if (g_ctx == C_LOCAL) { int64_t bits; memcpy(&bits, &v, 8); put(g_rec, NG, k, bits); g_nRec[NG]++; g_nRecNz[NG] += v != 0; }
    return v;
}
template <int... I> static bool hookGetters(std::integer_sequence<int, I...>) {
    static G4 dets[] = {getterDet<I>...};
    bool ok = true;
    for (int i = 0; i < NG; i++)
        if (MH_CreateHook(VA(GET[i].va), (void*)dets[i], (void**)&g_gorig[i]) != MH_OK || MH_EnableHook(VA(GET[i].va)) != MH_OK) {
            L("getter hook %d (%llx) FAILED", i, (unsigned long long)GET[i].va); ok = false;
        }
    if (MH_CreateHook(VA(A_LOOKD), (void*)lookDet, (void**)&g_lookOrig) != MH_OK || MH_EnableHook(VA(A_LOOKD)) != MH_OK) {
        L("look getter hook FAILED"); ok = false;
    }
    return ok;
}

// ---- helpers over game memory ----
static u8* players(int i) { return *(u8**)VA(A_PLAYERS + 0x1C0 * i); }
static bool inPool(u8* p) {
    u8* pool = *(u8**)VA(A_PEDPOOL);
    if (!p || !pool) return false;
    u8* objs = *(u8**)pool; u8* flags = *(u8**)(pool + 8); int size = *(int*)(pool + 16);
    if (p < objs || p >= objs + (size_t)size * PED_SZ || (size_t)(p - objs) % PED_SZ) return false;
    return !(flags[(p - objs) / PED_SZ] & 0x80);  // high bit = free slot
}
static bool pos(u8* ped, float* o) {
    u8* m = *(u8**)(ped + 0x18);
    const float* p = m ? (const float*)(m + 0x30) : (const float*)(ped + 8);
    memcpy(o, p, 12); return true;
}
static bool fwd(u8* ped, float* o) {  // matrix row 1 = forward (CMatrix rows right/forward/up/pos, 16 B each)
    u8* m = *(u8**)(ped + 0x18); if (!m) return false;
    memcpy(o, m + 0x10, 12); return true;
}
static float dist2d(const float* a, const float* b) { return hypotf(a[0] - b[0], a[1] - b[1]); }
static int ammo(u8* ped) {  // clip + total of the current slot (CWeapon 0x28 B at ped+0x7F0, slot byte ped+0xA10)
    int slot = *(char*)(ped + 0xA10); int* w = (int*)(ped + 0x7F0 + slot * 0x28);
    return w[2] + w[3];
}

// ---- camera/aim context (G4): the DE equivalents of the 1.0 SaveLocal/RestoreLocal/ApplyRemote camera fields ----
// TheCamera 0x1453E13E0. DE layout (all verified against code, see docs/de/map_camera.tsv): active cam index u8 +0x5B,
// mouse-3rd flag u8 +0x5A, CCam[3] at +0x1B0 stride 0x1B8 {u16 mode +0, front +0xE8, source +0xF4, up +0x10C},
// shake start u32 +0x5C / force f32 +0x13C, PlayerWeaponMode {u16 mode,f32 dur,i16,i16} +0x6CC, AimingTargetCoors +0x6F0,
// global FOV f32 0x1450311FC (the aim vector function reads it, not a per-cam fov).
enum : uint64_t { A_CAM = 0x1453E13E0, A_FOV = 0x1450311FC, A_FIND3RD = 0x141119960 };
enum { CAM_BASE = 0x1B0, CAM_STRIDE = 0x1B8, CAM_N = 3, O_MODE = 0, O_FRONT = 0xE8, O_SRC = 0xF4, O_UP = 0x10C,
       O_M3 = 0x5A, O_ACT = 0x5B, O_SHKS = 0x5C, O_SHKF = 0x13C, O_ORIENT = 0x160, O_WM = 0x6CC, O_AIMC = 0x6F0 };
static u8* camp() { return VA(A_CAM); }
static u8* camN(int i) { return camp() + CAM_BASE + CAM_STRIDE * i; }
// O_ORIENT (0x1453E1540): the camera heading the on-foot player task turns the ped by while aiming
// (aim rotation +0x788 = LimitRadianAngle(GetRadianAngleBetweenPoints(0,0,stick) - TheCamera+0x160), 0x141361FE9)
struct CamSave { u8 cams[CAM_N * CAM_STRIDE]; u8 wm[12], aimc[12], m3, act; float shakeF, orient; uint32_t shakeS; float fov; };
static void camSave(CamSave& s) {
    memcpy(s.cams, camN(0), sizeof s.cams); memcpy(s.wm, camp() + O_WM, 12); memcpy(s.aimc, camp() + O_AIMC, 12);
    s.m3 = camp()[O_M3]; s.act = camp()[O_ACT]; s.shakeF = *(float*)(camp() + O_SHKF); s.shakeS = *(uint32_t*)(camp() + O_SHKS); s.fov = *(float*)VA(A_FOV);
    s.orient = *(float*)(camp() + O_ORIENT);
}
static void camRestore(const CamSave& s) {
    memcpy(camN(0), s.cams, sizeof s.cams); memcpy(camp() + O_WM, s.wm, 12); memcpy(camp() + O_AIMC, s.aimc, 12);
    camp()[O_M3] = s.m3; camp()[O_ACT] = s.act; *(float*)(camp() + O_SHKF) = s.shakeF; *(uint32_t*)(camp() + O_SHKS) = s.shakeS; *(float*)VA(A_FOV) = s.fov;
    *(float*)(camp() + O_ORIENT) = s.orient;
}
// what the remote's ProcessControl sees: a camera looking along `front` from `src`, aiming at `aim` (the sender records these on its own aim)
struct CamState { uint16_t mode, wmMode; u8 wmRaw[12], m3; float front[3], src[3], up[3], aim[3], fov, rot, orient; };  // rot: sender's ped m_fCurrentRotation/m_fAimingRotation
static void camApply(const CamState& c) {
    int a = camp()[O_ACT] < CAM_N ? camp()[O_ACT] : 0;
    for (int i : {a, 0}) {  // the weapon-fire code reads cam 0 and the active cam
        u8* k = camN(i); *(uint16_t*)(k + O_MODE) = c.mode;
        memcpy(k + O_FRONT, c.front, 12); memcpy(k + O_SRC, c.src, 12); memcpy(k + O_UP, c.up, 12);
    }
    memcpy(camp() + O_WM, c.wmRaw, 12); *(uint16_t*)(camp() + O_WM) = c.wmMode; memcpy(camp() + O_AIMC, c.aim, 12);
    camp()[O_M3] = c.m3; *(float*)VA(A_FOV) = c.fov; *(float*)(camp() + O_ORIENT) = c.orient;
}
static float headingOf(const float* f) { return atan2f(-f[0], f[1]); }  // GTA heading from a forward vector
static float angDiff(float a, float b) { float d = fmodf(a - b, 6.2831853f); if (d > 3.1415927f) d -= 6.2831853f; if (d < -3.1415927f) d += 6.2831853f; return fabsf(d); }

// CCamera::Find3rdPersonCamTargetVector(this, range, muzzle*, outSource*, outTarget*): the shot/aim line; log what the remote gets
typedef __int64(__fastcall* F3)(__int64, float, float*, float*, float*);
static F3 g_f3Orig;
static float g_shotSrc[3], g_shotTgt[3]; static long g_nShot;
static __int64 __fastcall f3Det(__int64 cam, float range, float* muzzle, float* outSrc, float* outTgt) {
    __int64 r = g_f3Orig(cam, range, muzzle, outSrc, outTgt);
    if (g_ctx == C_REMOTE) { memcpy(g_shotSrc, outSrc, 12); memcpy(g_shotTgt, outTgt, 12); g_nShot++; }
    return r;
}

// ---- CPlayerPed::ProcessControl detour: record for CJ, replay + PlayerInFocus=1 (+ G4 camera swap) for ped1 ----
typedef __int64(__fastcall* PC)(void*);
static PC g_pcOrig;
static volatile bool g_g3, g_g4;
static CamState g_cs;                       // synthetic remote camera (G4)
static float g_hd[4], g_camDelta, g_camDeltaMax;  // ped1 heading samples, local camera drift across ped1's processing
static __int64 __fastcall pcDet(void* ped) {
    if (!g_g3) return g_pcOrig(ped);
    if (ped == players(0)) {
        memset(g_rec.n, 0, sizeof g_rec.n);  // this frame's values only
        g_ctx = C_LOCAL; __int64 r = g_pcOrig(ped); g_ctx = C_NONE;
        return r;
    }
    if (ped != players(1)) return g_pcOrig(ped);
    u8 focus = *VA(A_FOCUS);
    u8* sing = *(u8**)VA(A_SINGLETON); u8 sv[8] = {};
    if (sing) memcpy(sv, sing + 0x110, 8);
    CamSave cs; float before[3] = {};
    if (g_g4) {
        camSave(cs); memcpy(before, camN(cs.act < CAM_N ? cs.act : 0) + O_FRONT, 12); camApply(g_cs);
        // the sender's camera code (CCam aim process 0x141105C80) turns ITS ped (+0x784 current, +0x788 aiming rotation) with the camera; that code
        // never runs for the remote ped, so the receiver writes the sender's rotations (the 1.0 mod lerps them too)
        *(float*)((u8*)ped + 0x784) = *(float*)((u8*)ped + 0x788) = g_cs.rot;
    }
    *VA(A_FOCUS) = 1; g_ctx = C_REMOTE;
    __int64 r = g_pcOrig(ped);
    g_ctx = C_NONE; *VA(A_FOCUS) = focus;
    if (g_g4) {
        u8* m = *(u8**)((u8*)ped + 0x18);
        if (m) g_hd[0] = headingOf((float*)(m + 0x10));
        g_hd[1] = *(float*)((u8*)ped + 0x784); g_hd[2] = *(float*)((u8*)ped + 0x788); g_hd[3] = *(float*)((u8*)ped + 0x780);
        camRestore(cs);
        const float* after = (float*)(camN(cs.act < CAM_N ? cs.act : 0) + O_FRONT);
        g_camDelta = angDiff(headingOf(before), headingOf(after)); if (g_camDelta > g_camDeltaMax) g_camDeltaMax = g_camDelta;
    }
    if (sing) memcpy(sing + 0x110, sv, 8);
    return r;
}

// ---- state machine on the game thread ----
typedef __int64(__fastcall* PROCFN)(__int64, __int64, __int64, __int64);
static PROCFN g_procOrig;
static int st; static int settle; static ULONGLONG until;
static u8 g_grp[GROUP_SZ + 8]; static bool g_restore;
static u8* ped0; static u8* ped1;
static float cj0[3];
static int res[5];  // G1 G2 G3A G3M G4: 1 pass, 0 fail
static struct { u8 wmRaw[12]; uint16_t mode, wmMode; u8 m3; bool ok; } g_tmpl;  // CJ's own aim state, captured during G3M
static float g_lb, g_tb; static ULONGLONG nextLog;
static int gidx(uint64_t va) { for (int i = 0; i < NG; i++) if (GET[i].va == va) return i; return 0; }

static void dumpGroup(const char* tag, const u8* g) {
    u8* pool = *(u8**)VA(A_PEDPOOL); u8* objs = *(u8**)pool; int size = *(int*)(pool + 16);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < GROUP_SZ + 1; i++) h = (h ^ g[i]) * 1099511628211ull;
    L("G2 %s hash=%016llx active0=%d", tag, (unsigned long long)h, g[GROUP_SZ]);
    for (size_t o = 0; o + 8 <= GROUP_SZ; o += 8) {
        u8* p = *(u8**)(g + o);
        if (p >= objs && p < objs + (size_t)size * PED_SZ) L("G2 %s ped ptr at +0x%zx = %p (pool idx %zu)%s", tag, o, p, (size_t)(p - objs) / PED_SZ, p == ped0 ? " [CJ]" : p == ped1 ? " [ped1]" : "");
    }
}
static void snapGroup(u8* dst) { memcpy(dst, VA(A_GROUP0), GROUP_SZ); dst[GROUP_SZ] = *VA(A_GROUPACTIVE); }
static bool compareGroup(const char* tag) {
    u8 now[GROUP_SZ + 8]; snapGroup(now);
    bool same = !memcmp(now, g_grp, GROUP_SZ + 1);
    dumpGroup(tag, now);
    if (!same) for (size_t i = 0; i < GROUP_SZ + 1; i++) if (now[i] != g_grp[i]) { L("G2 first diff +0x%zx %02x -> %02x", i, g_grp[i], now[i]); break; }
    return same;
}

static bool createPlayer1(const float* p) {
    alignas(16) static u8 scr[1024]; u8 code[64]; memset(scr, 0, sizeof scr); u8* c = code;
    *c++ = 1; *(int*)c = 1; c += 4;                               // id 1
    for (int i = 0; i < 3; i++) { *c++ = 6; *(float*)c = p[i]; c += 4; }  // x y z
    *c++ = 3; *(uint16_t*)c = 0; c += 2;                          // result -> local var 0
    *(u8**)(scr + 32) = code;                                     // CRunningScript::m_pCurrentIP
    __try { ((char(__fastcall*)(void*, int))VA(A_CREATE_PLAYER_GROUP))(scr, 0x53); }
    __except (EXCEPTION_EXECUTE_HANDLER) { L("G1 CREATE_PLAYER handler EXCEPTION 0x%lx", GetExceptionCode()); return false; }
    return true;
}
static bool rebuild(u8* ped) {
    __try { ((void(__fastcall*)(void*, int))VA(A_REBUILD_PLAYER))(ped, 0); }
    __except (EXCEPTION_EXECUTE_HANDLER) { L("G1 RebuildPlayer EXCEPTION 0x%lx", GetExceptionCode()); return false; }
    return true;
}
static void arm(u8* ped) {
    __try {
        int slot = ((int(__fastcall*)(void*, int, int))VA(A_GIVE_WEAPON))(ped, 22, 500);
        ((void(__fastcall*)(void*, int))VA(A_SET_WEAPON))(ped, slot);
    } __except (EXCEPTION_EXECUTE_HANDLER) { L("G3 GiveWeapon EXCEPTION 0x%lx", GetExceptionCode()); }
}

// G3A: synthetic walk U/D = -128 replayed to ped1 for 4 s, hands off. G3M: e2e_gates.py holds W, then RMB+LMB on the real
// keyboard/mouse; CJ's recorded getter results are replayed to ped1 (the network path minus the network).
static float p1s[3], cjs[3]; static int am0, am1;
static void stats(const char* tag) {
    for (int i = 0; i < NGD; i++)
        if (g_nRec[i] || g_nRep[i])
            L("G3%s getter %llx rec %ld (nz %ld) rep %ld (nz %ld)", tag, (unsigned long long)(i < NG ? GET[i].va : A_LOOKD), g_nRec[i], g_nRecNz[i], g_nRep[i], g_nRepNz[i]);
    memset(g_nRec, 0, sizeof g_nRec); memset(g_nRecNz, 0, sizeof g_nRecNz); memset(g_nRep, 0, sizeof g_nRep); memset(g_nRepNz, 0, sizeof g_nRepNz);
}

static void tick() {
    ULONGLONG now = GetTickCount64();
    switch (st) {
    case 0:  // wait for CJ in gameplay
        ped0 = players(0);
        if (inPool(ped0) && *(u8**)(ped0 + 0x18)) { if (++settle >= 900) st = 1; } else settle = 0;
        break;
    case 1: {
        float p[3]; pos(ped0, p); pos(ped0, cj0); snapGroup(g_grp); dumpGroup("before", g_grp);
        L("CJ=%p pos %.2f %.2f %.2f inVeh=%d pedType=%d model=%d", ped0, p[0], p[1], p[2], (*(int*)(ped0 + 0x634) & 0x100) != 0, *(int*)(ped0 + 0x7E0), *(short*)(ped0 + 0x3A));
        float f[3] = {0, 1, 0}; fwd(ped0, f);
        float q[3] = {p[0] + f[0] * 3, p[1] + f[1] * 3, p[2]};
        L("G1 Players[1] before: %p", players(1));
        if (!createPlayer1(q)) { res[0] = 0; st = 90; break; }
        ped1 = players(1); until = now + 2000; st = 2; break; }
    case 2:
        if (now < until) break;
        {
            u8* actor = ped1 ? *(u8**)(ped1 + 0x20) : nullptr; float p[3] = {};
            if (ped1) pos(ped1, p);
            bool pool = inPool(ped1);
            L("G1 ped1=%p inPool=%d actor(+0x20)=%p pedType=%d model=%d pos %.2f %.2f %.2f dist to CJ %.2f", ped1, pool, actor, ped1 ? *(int*)(ped1 + 0x7E0) : -1, ped1 ? *(short*)(ped1 + 0x3A) : -1, p[0], p[1], p[2], ped1 ? dist2d(p, cj0) : -1);
            bool grpSame = compareGroup("after create");
            if (!grpSame && g_restore) { memcpy(VA(A_GROUP0), g_grp, GROUP_SZ); *VA(A_GROUPACTIVE) = g_grp[GROUP_SZ]; L("G2 restored group 0"); compareGroup("after restore"); grpSame = compareGroup("after restore (recheck)"); }
            res[1] = grpSame;
            bool ok = pool && actor;
            if (ok) ok = rebuild(ped1);
            L("G1 RebuildPlayer survived=%d", ok);
            res[0] = ok; until = now + 4000; st = 3;
            L("G1_DONE");
        }
        break;
    case 3:  // screenshot window, then G3A
        if (now < until) break;
        L("G2 recheck after rebuild: %s", compareGroup("after rebuild") ? "same" : "CHANGED");
        arm(ped0); arm(ped1);
        memset(&g_syn, 0, sizeof g_syn); put(g_syn, W_UD, 0, -128);
        g_src = &g_syn; pos(ped0, cjs); pos(ped1, p1s); g_g3 = true; until = now + 4000; st = 4;
        L("G3A begin: synthetic walk U/D=-128 for ped1, 4 s");
        break;
    case 4: {
        if (now < until) break;
        float p[3], c[3]; pos(ped1, p); pos(ped0, c);
        float d = dist2d(p, p1s), dc = dist2d(c, cjs);
        res[2] = d > 2.0f && dc < 0.5f;
        L("G3A ped1 moved %.2f m, CJ moved %.2f m", d, dc);
        stats("A");
        g_src = &g_rec; pos(ped0, cjs); pos(ped1, p1s); am0 = ammo(ped0); am1 = ammo(ped1);
        until = now + 9000; st = 5;
        L("G3M_BEGIN: replaying CJ's recorded getters to ped1 for 9 s (harness: W 3 s, then RMB+LMB)");
        break; }
    case 5: {
        // capture CJ's own aim camera state (RMB held: PlayerWeaponMode != 0) as the G4 template
        if (!g_tmpl.ok && *(uint16_t*)(camp() + O_WM) != 0) {
            int a = camp()[O_ACT] < CAM_N ? camp()[O_ACT] : 0; u8* k = camN(a);
            g_tmpl.mode = *(uint16_t*)(k + O_MODE); g_tmpl.wmMode = *(uint16_t*)(camp() + O_WM); memcpy(g_tmpl.wmRaw, camp() + O_WM, 12); g_tmpl.m3 = camp()[O_M3]; g_tmpl.ok = true;
            const float* f = (float*)(k + O_FRONT); const float* s = (float*)(k + O_SRC); const float* u = (float*)(k + O_UP); const float* ac = (float*)(camp() + O_AIMC);
            L("G4 template (CJ aiming): active=%d cam mode=%u weaponMode=%u (raw %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x) mouse3rd(+5A)=%d fov=%.1f front %.2f %.2f %.2f src %.1f %.1f %.1f up %.2f %.2f %.2f aimCoors %.1f %.1f %.1f",
              a, g_tmpl.mode, g_tmpl.wmMode, g_tmpl.wmRaw[0], g_tmpl.wmRaw[1], g_tmpl.wmRaw[2], g_tmpl.wmRaw[3], g_tmpl.wmRaw[4], g_tmpl.wmRaw[5], g_tmpl.wmRaw[6], g_tmpl.wmRaw[7], g_tmpl.wmRaw[8], g_tmpl.wmRaw[9], g_tmpl.wmRaw[10], g_tmpl.wmRaw[11],
              g_tmpl.m3, *(float*)VA(A_FOV), f[0], f[1], f[2], s[0], s[1], s[2], u[0], u[1], u[2], ac[0], ac[1], ac[2]);
        }
        if (now < until) break;
        float p[3], c[3]; pos(ped1, p); pos(ped0, c);
        float d = dist2d(p, p1s), dc = dist2d(c, cjs);
        int s0 = am0 - ammo(ped0), s1 = am1 - ammo(ped1);
        res[3] = dc > 1.5f && d > 1.5f && s0 > 0 && s1 > 0;
        L("G3M CJ moved %.2f m shots %d; ped1 moved %.2f m shots %d", dc, s0, d, s1);
        stats("M");
        // G4 setup: the local camera looks along lb; ped1's synthetic camera looks 150 degrees away and aims at a point 20 m that way
        int a = camp()[O_ACT] < CAM_N ? camp()[O_ACT] : 0;
        g_lb = headingOf((float*)(camN(a) + O_FRONT));
        g_tb = remainderf(g_lb + 2.618f, 6.2831853f);
        float dir[3] = {-sinf(g_tb), cosf(g_tb), 0}, p1[3]; pos(ped1, p1);
        CamState& s = g_cs; memset(&s, 0, sizeof s);
        s.mode = g_tmpl.ok ? g_tmpl.mode : 53; s.wmMode = g_tmpl.ok ? g_tmpl.wmMode : 53; s.m3 = g_tmpl.ok ? g_tmpl.m3 : 1;
        if (g_tmpl.ok) memcpy(s.wmRaw, g_tmpl.wmRaw, 12); else { *(int16_t*)(s.wmRaw + 8) = -1; *(int16_t*)(s.wmRaw + 10) = 1; }
        for (int i = 0; i < 3; i++) { s.front[i] = dir[i]; s.src[i] = p1[i] - dir[i] * 4.0f; s.aim[i] = p1[i] + dir[i] * 20.0f; }
        s.src[2] += 0.7f; s.aim[2] = p1[2] + 0.7f; s.up[2] = 1.0f; s.fov = *(float*)VA(A_FOV); s.rot = g_tb;
        // heading = f(stick) - orient, so turning the heading by +d turns orient by -d (the sender sends its own value)
        s.orient = remainderf(*(float*)(camp() + O_ORIENT) - (g_tb - g_lb), 6.2831853f);
        L("G4 local orient(+0x160) %.1f deg, remote orient %.1f deg", *(float*)(camp() + O_ORIENT) * 57.2958f, s.orient * 57.2958f);
        memset(&g_syn, 0, sizeof g_syn); put(g_syn, gidx(0x14115B070), 0, 1); put(g_syn, gidx(0x14115AAF0), 0, 1);  // aim + fire
        g_src = &g_syn; arm(ped1); am1 = ammo(ped1); g_nShot = 0; g_camDeltaMax = 0; g_g4 = true; until = now + 5000; nextLog = now; st = 6;
        L("G4 begin: local cam heading %.1f deg, ped1 synthetic aim heading %.1f deg (150 deg off), ammo %d, template=%d", g_lb * 57.2958f, g_tb * 57.2958f, am1, g_tmpl.ok);
        break; }
    case 6: {
        if (now >= nextLog) { nextLog = now + 500; L("G4 sample ped1 heading(matrix) %.1f cur(+784) %.1f aim(+788) %.1f +780 %.1f deg ammo %d shots-lines %ld", g_hd[0] * 57.2958f, g_hd[1] * 57.2958f, g_hd[2] * 57.2958f, g_hd[3] * 57.2958f, ammo(ped1), g_nShot); }
        if (now < until) break;
        g_g4 = false;
        float hdErr = angDiff(g_hd[0], g_tb) * 57.2958f;
        float shotErr = -1, sd[2] = {g_shotTgt[0] - g_shotSrc[0], g_shotTgt[1] - g_shotSrc[1]}; if (g_nShot) shotErr = angDiff(headingOf(sd), g_tb) * 57.2958f;
        int fired = am1 - ammo(ped1);
        int a = camp()[O_ACT] < CAM_N ? camp()[O_ACT] : 0;
        float endLocal = angDiff(headingOf((float*)(camN(a) + O_FRONT)), g_lb) * 57.2958f;
        res[4] = hdErr < 10.0f && fired > 0 && g_camDeltaMax * 57.2958f < 1.0f;
        L("G4 ped1 heading error %.1f deg, shot-line error %.1f deg (%ld Find3rd calls), rounds fired %d, local cam drift across ped1 processing max %.3f deg, local cam drift over the window %.2f deg", hdErr, shotErr, g_nShot, fired, g_camDeltaMax * 57.2958f, endLocal);
        stats("4");
        g_g3 = false;
        L("G2 final recheck: %s", compareGroup("final") ? "same" : "CHANGED");
        L("RESULT G1=%s G2=%s G3=%s G3A=%s G3M=%s G4=%s", res[0] ? "PASS" : "FAIL", res[1] ? "PASS" : "FAIL", res[2] && res[3] ? "PASS" : "FAIL", res[2] ? "PASS" : "FAIL", res[3] ? "PASS" : "FAIL", res[4] ? "PASS" : "FAIL");
        L("ALL_DONE"); st = 99; break; }
    case 90: L("RESULT G1=FAIL G2=SKIP G3=SKIP G3A=SKIP G3M=SKIP G4=SKIP"); L("ALL_DONE"); st = 99; break;
    }
}
static __int64 __fastcall procDet(__int64 a, __int64 b, __int64 c, __int64 d) {
    if (st < 99) tick();
    return g_procOrig(a, b, c, d);
}

static bool guardExe() {
    char path[MAX_PATH]; GetModuleFileNameA(nullptr, path, MAX_PATH);
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg; BCRYPT_HASH_HANDLE h; u8 dig[32]; static u8 buf[1 << 20]; DWORD n;
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0); BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0);
    while (ReadFile(f, buf, sizeof buf, &n, nullptr) && n) BCryptHashData(h, buf, n, 0);
    BCryptFinishHash(h, dig, 32, 0); BCryptDestroyHash(h); BCryptCloseAlgorithmProvider(alg, 0);
    LARGE_INTEGER sz; GetFileSizeEx(f, &sz); CloseHandle(f);
    char hex[65]; for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", dig[i]);
    L("exe %s size %lld sha256 %s", path, sz.QuadPart, hex);
    return !memcmp(hex, "ed7545eb", 8);
}

static DWORD WINAPI init(void*) {
    char tmp[MAX_PATH]; GetTempPathA(MAX_PATH, tmp); strcat(tmp, "SACoopProbe.log");
    g_log = fopen(tmp, "w"); if (!g_log) return 0;
    B = (u8*)GetModuleHandleA(nullptr);
    g_restore = getenv("SACOOP_RESTORE") && *getenv("SACOOP_RESTORE") == '1';
    L("SACoopProbe start, base %p, restore=%d", B, g_restore);
    if ((uint64_t)B != 0x140000000ull) L("note: image base moved (%p); addresses rebased", B);
    if (!guardExe()) { L("exe hash mismatch: bailing, no hooks installed"); return 0; }
    if (MH_Initialize() != MH_OK) { L("MH_Initialize failed"); return 0; }
    bool ok = MH_CreateHook(VA(A_PLAYERPED_PC), (void*)pcDet, (void**)&g_pcOrig) == MH_OK
           && MH_CreateHook(VA(A_PROCESS), (void*)procDet, (void**)&g_procOrig) == MH_OK
           && MH_CreateHook(VA(A_FIND3RD), (void*)f3Det, (void**)&g_f3Orig) == MH_OK
           && hookGetters(std::make_integer_sequence<int, NG>{});
    if (!ok || MH_EnableHook(VA(A_PLAYERPED_PC)) != MH_OK || MH_EnableHook(VA(A_PROCESS)) != MH_OK || MH_EnableHook(VA(A_FIND3RD)) != MH_OK) { L("hook install failed"); return 0; }
    L("hooks installed");
    return 0;
}
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void*) {
    if (why == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(h); CreateThread(nullptr, 0, init, nullptr, 0, nullptr); }
    return TRUE;
}
