#include "entities/player/PadReplay.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "common/lib/log/Log.h"
#include "shared/game/de/Addr.h"
#include "shared/lib/memory/Memory.h"

namespace coop::input {

namespace {

// Argument kinds that are part of a getter's key: unused, byte, dword, pointer (a constant: the ped it asks about).
enum : uint8_t { A0 = 0, AB = 1, AD = 4, AP = 9 };
// Declared return type (IDA): W1 = a char/bool, in AL only (the bits above are garbage), an int in EAX; the look stick is a
// double in xmm0.
enum Kind : uint8_t { W1, WIDE, LOOK };

struct Getter {
    game::de::Id id;
    uint8_t k2, k3;
    Kind kind;
};

// The 40 scalar CPad getters of the probe (probe/SACoopProbe.cpp GET[], G3 PASS x2) + the look stick. Never in the table:
// the void/out-param getters, the camera sticks (0x14115A020, 0x1411561C0) and 0x14115B7D0 (called from
// CPools::LoadObjectPool, not a getter). The index order is the wire's; G_COUNT in PadReplay.h is its size.
#define GT(name, kind, k2, k3) {game::de::Id::name, k2, k3, kind}
constexpr Getter kGetters[G_COUNT] = {
    GT(CPad_Getter_1155970, WIDE, A0, A0), GT(CPad_Getter_1155D40, WIDE, A0, A0), GT(CPad_Getter_1155F00, WIDE, A0, A0),
    GT(CPad_Getter_1155FF0, WIDE, A0, A0), GT(CPad_Getter_1156520, WIDE, AB, AD),  // walk left/right
    GT(CPad_Getter_1156640, WIDE, AB, AD),                                         // walk up/down (G_WALK_UD)
    GT(CPad_Getter_1156760, W1, A0, A0), GT(CPad_Getter_1156930, W1, A0, A0), GT(CPad_Getter_1156B00, W1, A0, A0),
    GT(CPad_Getter_1156C20, W1, A0, A0), GT(CPad_Getter_1156D40, W1, A0, A0), GT(CPad_Getter_1156FB0, W1, A0, A0),
    GT(CPad_Getter_1157130, W1, A0, A0), GT(CPad_Getter_11572B0, W1, A0, A0), GT(CPad_Getter_1157420, W1, A0, A0),
    GT(CPad_Getter_11579D0, WIDE, A0, A0), GT(CPad_Getter_1157A50, WIDE, A0, A0), GT(CPad_Getter_1157BB0, W1, A0, A0),
    GT(CPad_Getter_1157BE0, W1, A0, A0), GT(CPad_Getter_1157F50, WIDE, A0, A0), GT(CPad_Getter_1158230, W1, AD, A0),
    GT(CPad_Getter_11584C0, W1, A0, A0), GT(CPad_Getter_1158760, W1, A0, A0), GT(CPad_Getter_1158830, WIDE, A0, A0),
    GT(CPad_Getter_1158B80, W1, A0, A0), GT(CPad_Getter_1158BE0, W1, A0, A0), GT(CPad_Getter_1158C50, W1, A0, A0),
    GT(CPad_Getter_1158D50, W1, AP, A0), GT(CPad_Getter_1158E30, W1, A0, A0), GT(CPad_Getter_1158F30, W1, A0, A0),
    GT(CPad_Getter_1158F80, W1, A0, A0), GT(CPad_Getter_11590B0, W1, A0, A0),
    GT(CPad_Getter_1159180, W1, AD, AB),
    GT(CPad_Getter_1159640, W1, A0, A0), GT(CPad_Getter_1159720, W1, A0, A0),
    GT(CPad_GetWeapon, WIDE, AP, AD),  // fire (G_FIRE)
    GT(CPad_Getter_115AE40, W1, AP, AB),
    GT(CPad_GetTarget, W1, A0, A0),  // aim (G_AIM)
    GT(CPad_Getter_115B2D0, W1, A0, A0), GT(CPad_Getter_115BCA0, WIDE, A0, A0),
    GT(CPad_Getter_11575D0, WIDE, AB, AB),  // car gun fired (pad, bool, bool, bool): CVehicle::DoDriveByShootings (G_CARFIRE)
    GT(CPad_Getter_1159800, LOOK, A0, A0),  // double(pad, ?, double, char, char, uint): the aim/look stick
};
#undef GT

uint64_t Arg(uint64_t a, uint8_t kind) { return kind == AP ? 1 : kind == AD ? (uint32_t)a : kind == AB ? (uint8_t)a : 0; }
uint32_t Key(uint64_t b, uint64_t c, const Getter& g) {
    uint64_t lo = Arg(b, g.k2), hi = Arg(c, g.k3);
    return (uint32_t)lo ^ (uint32_t)(hi * 0x9E3779B1u);
}

enum Ctx { NONE, LOCAL, REMOTE, DRIVE };
Ctx g_ctx = NONE;
std::vector<Entry> g_cur;    // this frame of the local CJ
std::vector<Entry> g_sticky;   // non-zero results seen since the last packet (a press shorter than a packet survives)
bool g_changed = false;        // the set of non-zero char/bool results differs from the previous frame's
std::vector<Entry> g_prev;  // the previous frame's non-zero getters: a change sends at once
bool g_localSeen = false;      // the local ProcessControl ran since the last packet (a paused game sends no input)
const Table* g_src = nullptr;
bool g_fresh = false;
const int16_t* g_walk = nullptr;  // BeginReplay's walk stick override: {left/right, up/down}

void Put(std::vector<Entry>& v, int g, uint32_t key, int32_t val) {
    auto it = std::find_if(v.begin(), v.end(), [&](const Entry& e) { return e.g == g && e.key == key; });
    if (val == 0) {
        if (it != v.end()) v.erase(it);
    } else if (it != v.end()) {
        it->val = val;
    } else {
        v.push_back(Entry{(uint8_t)g, false, key, val});
    }
}

using G4 = int64_t (*)(int64_t, int64_t, int64_t, int64_t);
G4 g_orig[G_COUNT];
// DoDriveByShootings (the driver's drive-by) and the passenger's fire read these outside the ped's ProcessControl: look
// left/right, the car gun, and (replay only) the on-foot fire getter. DRIVE records them (local) or returns them (remote).
uint8_t g_drive = 0;
bool g_driveReplay = false;
constexpr int G_LOOKL = 6, G_LOOKR = 7, G_CARFIRE = 40;
constexpr int G_WALK_LR = 4, G_WALK_UD = 5;

template <int N>
int64_t Det(int64_t a, int64_t b, int64_t c, int64_t d) {
    constexpr const Getter& G = kGetters[N];
    if (g_ctx == DRIVE && (N == G_LOOKL || N == G_LOOKR || N == G_CARFIRE)) {
        constexpr uint8_t bit = N == G_LOOKL ? D_LEFT : N == G_LOOKR ? D_RIGHT : D_FIRE;
        if (g_driveReplay) return (g_drive & bit) ? 1 : 0;
        int64_t r = g_orig[N](a, b, c, d);
        if (G.kind == W1 ? (r & 0xFF) : (r & 0xFFFF)) g_drive |= bit;
        return r;
    }
    uint32_t key = Key((uint64_t)b, (uint64_t)c, G);
    if (g_ctx == REMOTE && g_walk && (N == G_WALK_LR || N == G_WALK_UD)) return (int64_t)(uint32_t)(int32_t)g_walk[N - G_WALK_LR];
    if (g_ctx == REMOTE) {
        const Entry* e = g_src ? g_src->Find(N, key) : nullptr;
        if (!e) return N == G_FIRE && (g_drive & D_FIRE) ? 1 : 0;  // an occupant's table is empty: its fire comes as a bit
        if (!e->level && !g_fresh) return 0;  // a press already replayed once (its packet's first frame)
        return G.kind == W1 ? (int64_t)(uint8_t)e->val : (int64_t)(uint32_t)e->val;
    }
    int64_t r = g_orig[N](a, b, c, d);
    if (g_ctx == LOCAL) Put(g_cur, N, key, G.kind == W1 ? (int32_t)(r & 0xFF) : (int32_t)r);
    return r;
}

#ifdef __ANDROID__  // CPad::AimWeaponLeftRight(CPed*, float, bool, bool, SensitivityType) -> float (pad.inc)
using Num = float;
using Look = float (*)(int64_t, int64_t, float, bool, bool, unsigned);
#else
using Num = double;
using Look = double (*)(int64_t, int64_t, double, char, char, unsigned);
#endif
Look g_look;
#ifdef __ANDROID__
float LookDet(int64_t a, int64_t b, float c, bool d, bool e, unsigned f) {
#else
double LookDet(int64_t a, int64_t b, double c, char d, char e, unsigned f) {
#endif
    uint32_t key = (uint8_t)d | (uint32_t)(uint8_t)e << 8 | (uint32_t)(f & 0xFFFF) << 16;
    if (g_ctx == REMOTE) {
        const Entry* en = g_src ? g_src->Find(G_COUNT - 1, key) : nullptr;
        float v = 0;
        if (en) memcpy(&v, &en->val, 4);
        return v;
    }
    Num v = g_look(a, b, c, d, e, f);
    if (g_ctx == LOCAL) {
        float fv = (float)v;
        int32_t bits;
        memcpy(&bits, &fv, 4);
        Put(g_cur, G_COUNT - 1, key, bits);
    }
    return v;
}

template <int... I>
bool HookAll(std::integer_sequence<int, I...>) {
    static void* dets[] = {(void*)&Det<I>...};
    bool ok = true;
    for (int i = 0; i < G_COUNT - 1; ++i) {
        uintptr_t a = game::de::g_addr[(size_t)kGetters[i].id];
#ifdef __ANDROID__  // a getter with no Android row (pad.inc TODO) is left alone: the others still replay
        if (!a) {
            LOGW("CPad getter #%d has no Android address: not replayed", i);
            continue;
        }
#endif
        ok &= a && mem::Hook(a, dets[i], (void**)&g_orig[i], "CPad getter");
    }
    uintptr_t a = game::de::g_addr[(size_t)kGetters[G_COUNT - 1].id];
    return ok && a && mem::Hook(a, (void*)&LookDet, (void**)&g_look, "CPad look stick");
}

}  // namespace

const Entry* Table::Find(int g, uint32_t key) const {
    for (const Entry& x : e)
        if (x.g == g && x.key == key) return &x;
    return nullptr;
}

void Table::MergeEdgesFrom(const Table& older) {
    for (const Entry& o : older.e)
        if (kGetters[o.g].kind != LOOK && !o.level && !Find(o.g, o.key)) e.push_back(o);
}

bool Table::Has(int g) const {
    return std::any_of(e.begin(), e.end(), [&](const Entry& x) { return x.g == g; });
}

void Table::Write(Writer& w) const {
    w.VarU32((uint32_t)e.size());
    for (const Entry& x : e) {
        w.U8((uint8_t)(x.g | (x.level ? 0x80 : 0)));
        w.VarU32(x.key);
        if (kGetters[x.g].kind == W1) w.U8((uint8_t)x.val);
        else w.I32(x.val);
    }
}

bool Table::Read(Reader& r) {
    e.clear();
    uint32_t n = r.VarU32();
    if (n > 64) return false;
    for (uint32_t i = 0; i < n && r.Ok(); ++i) {
        Entry x;
        uint8_t g = r.U8();
        x.level = (g & 0x80) != 0;
        x.g = g & 0x7F;
        if (x.g >= G_COUNT) return false;
        x.key = r.VarU32();
        x.val = kGetters[x.g].kind == W1 ? (int32_t)r.U8() : r.I32();
        e.push_back(x);
    }
    return r.Ok();
}

bool Install() {
    bool ok = HookAll(std::make_integer_sequence<int, G_COUNT - 1>{});
    if (!ok) LOGE("CPad getters: a hook failed, remote input stays off");
    return ok;
}

void BeginLocal() {
    g_cur.clear();
    g_ctx = LOCAL;
}

void EndLocal() {
    g_ctx = NONE;
    g_localSeen = true;
    std::vector<Entry> now;
    for (const Entry& e : g_cur) {
        if (kGetters[e.g].kind == LOOK) continue;
        Put(g_sticky, e.g, e.key, e.val);
        now.push_back(e);
    }
    auto same = [](const Entry& a, const Entry& b) { return a.g == b.g && a.key == b.key; };  // presence, not the stick's value
    if (now.size() != g_prev.size() || !std::equal(now.begin(), now.end(), g_prev.begin(), same)) g_changed = true;
    g_prev.swap(now);
}

bool Changed() { return g_changed; }

Table TakeSend() {
    Table t;
    if (g_localSeen)
        for (const Entry& e : g_cur)
            if (kGetters[e.g].kind == LOOK) t.e.push_back(e);
    for (Entry e : g_sticky) {
        e.level = std::any_of(g_cur.begin(), g_cur.end(), [&](const Entry& c) { return c.g == e.g && c.key == e.key; });  // still held now
        if (e.level) {
            auto c = std::find_if(g_cur.begin(), g_cur.end(), [&](const Entry& x) { return x.g == e.g && x.key == e.key; });
            e.val = c->val;  // a stick's current value, not the first one seen
        }
        t.e.push_back(e);
    }
    g_sticky.clear();
    g_localSeen = false;
    g_changed = false;
    return t;
}

void BeginReplay(const Table& t, bool fresh, uint8_t drive, const int16_t* walk) {
    g_src = &t;
    g_fresh = fresh;
    g_drive = drive;
    g_walk = walk;
    g_ctx = REMOTE;
}

void EndReplay() {
    g_ctx = NONE;
    g_src = nullptr;
    g_walk = nullptr;
    g_drive = 0;
}

void BeginDriveBy(const uint8_t* replay) {
    g_drive = replay ? *replay : 0;
    g_driveReplay = replay != nullptr;
    g_ctx = DRIVE;
}

uint8_t EndDriveBy() {
    g_ctx = NONE;
    uint8_t bits = g_drive;
    g_drive = 0;
    g_driveReplay = false;
    return bits;
}

}  // namespace coop::input
