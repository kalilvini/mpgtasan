// The partner's place and doings in the host's cutscene (see SceneSpot.h). Definitive Edition: the entities have no RenderWare
// geometry to read (their clump is a UE actor), so the picture is the game's own: the camera (CCam source/front/up, the
// projection in Game.cpp), the people and cars of the scene (CCutsceneMgr's objects), and collision (floor and
// IS_LINE_OF_SIGHT_CLEAR) for the floor, the walls and "nothing in the way".
#include "features/story/cutscene-partner/SceneSpot.h"

#ifdef _WIN32
#include <windows.h>
#undef near  // windows.h's macros, and names here
#undef far
#undef STRICT
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "common/lib/log/Log.h"
#ifdef __ANDROID__
#include "app/resources/RcData.h"
#endif
#include "common/lib/util/Util.h"
#include "features/story/cutscene-clips/SceneMocap.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"

namespace coop::scene {

namespace {
using namespace game;
using game::script::Cmd;

constexpr int kCigarette = 1485;  // CJ_CIGGY
constexpr float kRejected = -1e9f;
constexpr float kBody = 1.8f;  // a standing person, feet to head
constexpr float kHead = 1.65f;

// A variation played now and then instead of the act's loop: the person nods, thinks, shifts the weight, looks at the
// watch. Each starts and ends in its loop's pose (their root tracks stay within 6 cm of it), so the blends show no jump.
struct Fidget {
    const char* block;
    const char* anim;
    bool head;  // it moves the head itself: the look at the people of the scene lets go meanwhile
};
const Fidget kListen[] = {{"COP_AMBIENT", "Coplook_nod", true},   {"COP_AMBIENT", "Coplook_think", true},
                          {"PLAYIDLES", "shift", false},          {"PLAYIDLES", "shldr", false},
                          {"COP_AMBIENT", "Coplook_nod", true},   {"PLAYIDLES", "strleg", false},
                          {"PED", "XPRESSscratch", true},         {"PLAYIDLES", "time", true},
                          {"COP_AMBIENT", "Coplook_shake", true}, {"PED", "roadcross_gang", true}};
const Fidget kDealer[] = {{"DEALER", "DEALER_IDLE_01", false}, {"DEALER", "DEALER_IDLE_02", false},
                          {"DEALER", "DEALER_IDLE_03", false}, {"COP_AMBIENT", "Coplook_nod", true},
                          {"PLAYIDLES", "shift", false},       {"PED", "XPRESSscratch", true}};
const Fidget kSmoke[] = {{"SMOKING", "M_smk_drag", true}, {"SMOKING", "M_smk_tap", false}};

struct Act {
    const char* block;
    const char* anim;  // none: the clips of CJ listening in the cutscenes, one after another (SceneMocap)
    bool cigarette;
    float back;  // how far the animation's root track moves the body behind the ped's position
    const Fidget* fidgets = nullptr;
    size_t fidgetCount = 0;
};
const Act kStand[] = {{"DEALER", "DEALER_IDLE", false, 0, kDealer, std::size(kDealer)},
                      {"PED", "Idle_Gang1", false, 0, kListen, std::size(kListen)},
                      {"COP_AMBIENT", "Coplook_loop", false, 0, kListen, std::size(kListen)},
                      {"SMOKING", "M_smkstnd_loop", true, 0, kSmoke, std::size(kSmoke)}};
const Act kClips = {kMocapBlock, nullptr, false, 0};  // standing as CJ does in the cutscenes: in place of all but smoking
const Act kLean[] = {{"GANGS", "leanIDLE", false, 0.5f}, {"SMOKING", "M_smklean_loop", true, 0.24f}};
const Act kKissA[] = {{"KISSING", "Playa_Kiss_01", false, 0},
                      {"KISSING", "Playa_Kiss_02", false, 0},
                      {"KISSING", "Playa_Kiss_03", false, 0}};
const Act kKissB[] = {{"KISSING", "Grlfrd_Kiss_01", false, 0},
                      {"KISSING", "Grlfrd_Kiss_02", false, 0},
                      {"KISSING", "Grlfrd_Kiss_03", false, 0}};
const Act kReact[] = {{"RIOT", "RIOT_CHANT", false, 0},
                      {"ON_LOOKERS", "panic_hide", false, 0},
                      {"DANCING", "dnce_M_b", false, 0},
                      {"RIOT", "RIOT_FUKU", false, 0},
                      {"ON_LOOKERS", "wave_loop", false, 0},
                      {"DANCING", "dance_loop", false, 0}};

template <size_t N>
const Act* Pick(const Act (&list)[N], uint8_t i) {
    return &list[i % N];
}

const Act* ActOf(const Spot& s) {
    switch (s.pose) {
        case POSE_STAND: return s.act % std::size(kStand) != 3 && MocapCount() > 1 ? &kClips : Pick(kStand, s.act);
        case POSE_WALK:
        case POSE_WAY: return MocapCount() > 1 ? &kClips : Pick(kStand, 1);  // what he does when CJ stops
        case POSE_LEAN: return Pick(kLean, s.act);
        case POSE_KISS_A: return Pick(kKissA, s.act);
        case POSE_KISS_B: return Pick(kKissB, s.act);
        case POSE_REACT: return Pick(kReact, s.act);
        default: return nullptr;
    }
}

// The IFP block of an act, requested when it is not in memory yet (PED is always there).
bool BlockReady(const char* name) {
    if (!strcmp(name, "PED")) return true;
    if (!strcmp(name, kMocapBlock)) return MocapCount() > 0;  // ours: made in memory, never streamed
    if (!game::de::Has(game::de::Id::CAnimManager_GetAnimationBlockIndex)) return false;
#ifdef __ANDROID__  // Android: GetAnimationBlockIndex returns the block index as int, -1 when absent
    int i = Call<int32_t>(DE(CAnimManager_GetAnimationBlockIndex), name);
    if (i < 0) return false;
#else
    uintptr_t b = Call<uintptr_t>(DE(CAnimManager_GetAnimationBlockIndex), name);  // DE: the CAnimBlock* (0: unknown)
    if (!b) return false;
    int i = (int)((b - anim::Blocks()) / 0x20);
#endif
    if (anim::BlockLoaded(i)) return true;
    RequestModel(anim::kIfpBase + i, 2);
    return false;
}

void PlayAnim(int handle, const char* anim, const char* block, float blend, bool loop, bool holdLast = false) {
    Cmd(0x0605).I(handle).S(anim).S(block).F(blend).I(loop).I(0).I(0).I(holdLast).I(-1).Run();  // TASK_PLAY_ANIM
}

// ---- a living extra: the head turns to the people of the scene (TASK_LOOK_AT_COORD: the ped's IK look-at), the face moves
// (the ped's own facial task)
void LookAt(int handle, const CVector& at) { Cmd(0x06A9).I(handle).F(at.x).F(at.y).F(at.z).I(1500).Run(); }
void StopLooking(int handle) { Cmd(0x0647).I(handle).Run(); }  // CLEAR_LOOK_AT
enum Face { FACE_CURIOUS = 2, FACE_CHEWING = 8 };              // eFacialExpression
// DE: the facial task (type 305, vtable slot 4) sits among the ped's secondary tasks (intelligence +0x30, 8 each); its
// next-subtask logic (0x14136DA50) starts the expression whose type is at +0x1C for the time at +0x20, then resets +0x1C
bool SetFace(CPed* ped, Face f, int ms) {
    auto* intel = (uint8_t*)ped->Intelligence();
    for (int i = 0; intel && i < 6; ++i) {
        void* task = Field<void*>(intel, 0x30 + 8 * i);
        if (task && CallVirtual<int>(task, VSLOT(4)) == 305) {
            Field<int32_t>(task, 0x1C) = (int)f;
            Field<int32_t>(task, 0x20) = ms;
            return true;
        }
    }
    return false;
}
uint32_t Mix(uint32_t a, uint32_t b) {  // a hash: the same draws in both games
    uint32_t h = a ^ (b * 0x9E3779B9u);
    h ^= h >> 16, h *= 0x85EBCA6Bu, h ^= h >> 13, h *= 0xC2B2AE35u, h ^= h >> 16;
    return h;
}

// ---- world queries: collision
bool Seen(const CVector& a, const CVector& b) {  // nothing solid (building) in between
    return Cmd(0x06BD).F(a.x).F(a.y).F(a.z).F(b.x).F(b.y).F(b.z).I(1).I(0).I(0).I(0).I(0).Run();  // IS_LINE_OF_SIGHT_CLEAR
}
bool Floor(float x, float y, float fromZ, float& z) {  // the first surface below (x, y, fromZ)
    if (!game::de::Has(game::de::Id::CWorld_FindGroundZFor3DCoord)) return false;
    bool found = false;
    z = Call<float>(DE(CWorld_FindGroundZFor3DCoord), x, y, fromZ, &found, (CEntity**)nullptr, (void*)nullptr);  // 6 args
    return found;
}
// how far along dir from `from` the first solid is, -1: none within max
float Hit(const CVector& from, const CVector& dir, float max) {
    if (Seen(from, from + dir * max)) return -1.0f;
    float lo = 0, hi = max;
    for (int i = 0; i < 6; ++i) {
        float mid = (lo + hi) * 0.5f;
        (Seen(from, from + dir * mid) ? lo : hi) = mid;
    }
    return hi;
}

CVector Flat(CVector v) {
    v.z = 0;
    float l = v.Length2D();
    return l > 1e-4f ? v * (1.0f / l) : CVector{0, 1, 0};
}
float HeadingOf(const CVector& dir) { return std::atan2(-dir.x, dir.y); }
CVector Forward(float heading) { return {-std::sin(heading), std::cos(heading), 0}; }
CVector Turn(const CVector& v, float a) { return {v.x * std::cos(a) - v.y * std::sin(a), v.x * std::sin(a) + v.y * std::cos(a), 0}; }
// where the spot's animation puts the body: leaning moves it back from the ped's position
CVector BodyOf(const Spot& s) {
    const Act* a = ActOf(s);
    return a ? s.ground - Forward(s.heading) * a->back : s.ground;
}

// ---- the people and cars of the scene: CCutsceneMgr's objects
CEntity* CutsceneObject(int i) {
    return game::de::Has(game::de::Id::CCutsceneMgr_ms_pCutsceneObjects) ? Ref<CEntity*>(DE(CCutsceneMgr_ms_pCutsceneObjects) + (uintptr_t)i * 8) : nullptr;
}
int NumCutsceneObjects() {
    return game::de::Has(game::de::Id::CCutsceneMgr_ms_numCutsceneObjs) ? std::clamp(Ref<int32_t>(DE(CCutsceneMgr_ms_numCutsceneObjs)), 0, 50) : 0;
}
int NumUeObjects() {
    return game::de::Has(game::de::Id::CCutsceneMgr_ms_numUeObjects) ? std::clamp(Ref<int32_t>(DE(CCutsceneMgr_ms_numUeObjects)), 0, 50) : 0;
}
}  // namespace

// DE: the cutscene CJ (csplay, a CCutsceneObject) is in the second list; the classic list holds the other entities of a
// cutscene that DE does not replace by a UE sequence
CEntity* CutsceneCj() {
#ifndef __ANDROID__  // Android: no UE list, so the CJ is found in the classic list below
    if (!game::de::Has(game::de::Id::CCutsceneMgr_ms_ueObjects)) return nullptr;
    auto** ue = Ref<CEntity**>(DE(CCutsceneMgr_ms_ueObjects));
    for (int i = 0; ue && i < NumUeObjects(); ++i)
        if (ue[i] && ue[i]->ModelIndex() == 1) return ue[i];
#endif
    for (int i = 0; i < NumCutsceneObjects(); ++i)
        if (CEntity* o = CutsceneObject(i); o && o->ModelIndex() == 1) return o;
    return nullptr;
}
CVector CutsceneCjPos(CEntity* cj) {
    if (!cj) cj = CutsceneCj();
    if (cj) {
        // DE: UE actor at entity+0x20, RootComponent at actor+0x130, ComponentToWorld at +0x1C0 (Translation at +0x1D0).
        // Unreal coordinates: cm, Y inverted (x = ux * 0.01, y = -uy * 0.01, z = uz * 0.01).
#ifndef __ANDROID__  // Android: the UE actor/RootComponent layout does not apply to a classic CEntity; use GetPosition
        if (void* actor = cj->RwObject()) {
            if (void* root = Field<void*>(actor, 0x130)) {
                float ux = Field<float>(root, 0x1D0);
                float uy = Field<float>(root, 0x1D4);
                float uz = Field<float>(root, 0x1D8);
                CVector uePos{ux * 0.01f, -uy * 0.01f, uz * 0.01f};
                if (uePos.Length2D() > 10.0f && std::isfinite(uePos.x)) return uePos;
            }
        }
#endif
        CVector p = cj->GetPosition();
        if (p.Length2D() > 10.0f && std::isfinite(p.x)) return p;
    }
    // Fall back to cutscene offset if CJ position is unknown / near world origin
    if (game::de::Has(game::de::Id::CCutsceneMgr_ms_cutsceneOffset)) {
        CVector off = Ref<CVector>(DE(CCutsceneMgr_ms_cutsceneOffset));
        if (off.Length2D() > 10.0f && std::isfinite(off.x)) return off;
    }
    return CVector{};
}
int CutsceneObjectCount() { return NumUeObjects() + NumCutsceneObjects(); }

namespace {
struct Box {
    float x0, y0, x1, y1, depth;
};
struct Scene {
    CVector cj, cam, fwd;
    float floor = 0;
    std::vector<CEntity*> people;  // the other people (not CJ) in sight, within 20 m
    std::vector<CVector> peopleFeet, cars;
    std::vector<Box> boxes;  // CJ's and the people's, on screen
    bool cjBox = false;
};

// feet to head over a width of 70 cm, on the screen; false: some of it is behind the camera
bool Project(const CVector& feet, float height, Box& b) {
    CVector right = cam::Front().Cross(cam::Up()).Normalized(), up{0, 0, height};
    const CVector pts[] = {feet - right * 0.35f, feet + right * 0.35f, feet + up - right * 0.35f, feet + up + right * 0.35f};
    b = {1e9f, 1e9f, -1e9f, -1e9f, 1e9f};
    for (const CVector& p : pts) {
        float x, y, d;
        if (!WorldToScreen(p, x, y, d)) return false;
        b = {std::min(b.x0, x), std::min(b.y0, y), std::max(b.x1, x), std::max(b.y1, y), std::min(b.depth, d)};
    }
    return true;
}
bool InFrame(const Box& b, bool loose) {
    float w = (float)ScreenWidth(), h = (float)ScreenHeight();
    if (loose) return (b.x0 + b.x1) * 0.5f > 0 && (b.x0 + b.x1) * 0.5f < w && (b.y0 + b.y1) * 0.5f > 0 && (b.y0 + b.y1) * 0.5f < h && b.depth > 1.5f;
    return b.x0 >= 0.03f * w && b.x1 <= 0.97f * w && b.y0 >= 0.02f * h && b.y1 <= 0.98f * h && b.depth > 1.8f && b.depth < 25.0f;
}
bool Overlap(const Box& a, const Box& b) { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }

bool BuildScene(Scene& sc) {
    CEntity* cj = CutsceneCj();
    CVector cjPos = CutsceneCjPos(cj);
    if (cjPos.Length2D() < 10.0f) return false;
    sc.cj = cjPos;
    if (cj && cj->GetPosition().Length2D() < 10.0f) cj->SetPositionRaw(cjPos);
    sc.cam = cam::Source();
    sc.fwd = cam::Front();
    float z;
    sc.floor = Floor(sc.cj.x, sc.cj.y, sc.cj.z + 0.2f, z) && sc.cj.z - z < 2.0f ? z : sc.cj.z - 1.0f;
    Box b;
    CVector at{sc.cj.x, sc.cj.y, sc.floor};
    if (Project(at, kBody, b)) sc.boxes.push_back(b), sc.cjBox = true;
    for (int i = 0; i < NumCutsceneObjects(); ++i) {
        CEntity* o = CutsceneObject(i);
        // the people of the scene within 20 m (they may walk up), not those hidden until their part comes
        if (!o || o == cj || !(o->Flags() & 0x80) || (o->GetPosition() - sc.cj).Length() > 20.0f) continue;
        CVector feet = o->GetPosition();
        feet.z = sc.floor;
        if (IsPedModel(o->ModelIndex())) {
            sc.people.push_back(o);
            sc.peopleFeet.push_back(feet);
            if (Project(feet, kBody, b)) sc.boxes.push_back(b);
        } else if (IsVehicleModel(o->ModelIndex())) {
            sc.cars.push_back(o->GetPosition());
        }
    }
    return true;
}

// A text of coop.rc. Each game reads a way by its own clock and nothing of it goes over the network, so they must all hold the
// same one: in coop.asi it can't be lost or left over from another version, and the protocol keeps versions apart (08.11).
#ifdef __ANDROID__
std::string_view Embedded(const wchar_t* name) { return RcData(name); }
#else
std::string_view Embedded(const wchar_t* name) {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&Embedded, &self);
    HRSRC res = self ? FindResourceW(self, name, (LPCWSTR)RT_RCDATA) : nullptr;
    HGLOBAL data = res ? LoadResource(self, res) : nullptr;
    return data ? std::string_view((const char*)LockResource(data), SizeofResource(self, res)) : std::string_view();
}
#endif

// The next line of an embedded text, cut to fit and ended with a zero (the resource has none for sscanf); false at the end.
bool NextLine(std::string_view& text, char* line, size_t size) {
    if (text.empty()) return false;
    size_t end = std::min(text.find('\n'), text.size());
    size_t n = std::min(end, size - 1);
    memcpy(line, text.data(), n);
    line[n] = 0;
    text.remove_prefix(std::min(end + 1, text.size()));
    return true;
}

// ---- hand-made places (coop\cutscenes.txt): "NAME x y z heading pose [act]" (heading in degrees, pose stand or lean) or
// "NAME hidden" (the partner keeps out of the whole cutscene). A cutscene with places of its own uses only them, still
// checked shot by shot.
struct Places {
    bool hidden = false;
    std::vector<Spot> spots;
};
const Places* PlacesOf(const char* cutscene) {
    static std::map<std::string, Places> table;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        std::string_view text = Embedded(L"CUTSCENE_PLACES");
        char line[256], name[16], pose[16];
        for (int act = 0; NextLine(text, line, sizeof line);) {
            Spot sp;
            float deg = 0;
            int n = sscanf(line, "%15s %f %f %f %f %15s %d", name, &sp.ground.x, &sp.ground.y, &sp.ground.z, &deg, pose, &act);
            if (n < 1 || name[0] == '#') continue;
            for (char* c = name; *c; ++c) *c = (char)toupper((uint8_t)*c);
            Places& pl = table[name];
            if (strstr(line, " hidden")) {
                pl.hidden = true;
                continue;
            }
            if (n < 6) continue;
            if (!strcmp(pose, "stand")) sp.pose = POSE_STAND;
            else if (!strcmp(pose, "lean")) sp.pose = POSE_LEAN;
            else continue;  // sit and steps: not here (see CONTEXT.md)
            sp.act = (uint8_t)(n == 7 ? act : 0);
            sp.heading = deg * 0.0174533f;
            pl.spots.push_back(sp);
        }
        LOGI("Cutscene places by hand: %zu cutscenes", table.size());
    }
    auto it = table.find(cutscene);
    return it == table.end() ? nullptr : &it->second;
}

// ---- the choice
std::string g_cutscene;
uint32_t g_seed = 0;
Spot g_spot;
bool g_haveSpot = false, g_decided = false;
bool g_spotOut = false;  // the spot was taken out of the picture: the next shot does not keep it (0.3.2)
int g_shot = 0;
CVector g_prevCam, g_prevFwd;
bool g_haveCam = false;
uint64_t g_checkedAt = 0;

// How well the spot suits this shot; kRejected: not at all. loose: anywhere in the frame, cut by its edge or small at the
// back (a person does not vanish between two shots).
float Rate(const Scene& sc, const Spot& s, bool loose) {
    CVector body = BodyOf(s);
    float d = (body - sc.cj).Length2D();
    if (d < 0.9f || d > 7.0f) return kRejected;
    float z;
    if (Floor(body.x, body.y, sc.floor + 1.0f, z) && std::fabs(z - sc.floor) > 0.6f) return kRejected;  // a floor, but not CJ's
    body.z = sc.floor;
    for (const CVector& p : sc.peopleFeet)
        if ((p - body).Length2D() < 0.8f) return kRejected;
    for (const CVector& c : sc.cars)
        if ((c - body).Length2D() < 2.6f) return kRejected;
    CVector chest = body + CVector{0, 0, 1.0f};
    if (!Seen(sc.cj + CVector{0, 0, 0.0f}, chest)) return kRejected;  // a wall between CJ and the spot
    for (int k = 0; k < 8; ++k)  // room for the arms
        if (!Seen(chest, chest + Turn({1, 0, 0}, k * 0.7854f) * 0.45f)) return kRejected;
    Box b;
    if (!Project(body, kBody, b) || !InFrame(b, loose)) return kRejected;
    for (const Box& o : sc.boxes)  // covers nobody
        if (Overlap(b, o) && b.depth < o.depth + 0.3f) return kRejected;
    if (!loose && !Seen(sc.cam, body + CVector{0, 0, kHead})) return kRejected;  // the camera sees the head
    CVector toCam = Flat(sc.cam - body), face = Forward(s.heading);
    return -std::fabs(d - 2.2f) * 0.6f + 0.4f * face.Dot(toCam);
}

struct Best {
    float score = kRejected;
    Spot spot;
    bool loose = false;
    void Offer(const Scene& sc, const Spot& s) {
        float r = Rate(sc, s, loose);
        if (r > score) score = r, spot = s;
    }
};

// A wall right behind p: the back against it, the face out of it. Two points 35 cm apart give its direction.
void OfferLean(const Scene& sc, const CVector& p, const CVector& face, Best& best) {
    CVector back = face * -1.0f, side{-back.y, back.x, 0}, chest = p + CVector{0, 0, 1.0f};
    float d0 = Hit(chest, back, 0.9f);
    if (d0 < 0.2f) return;
    float da = Hit(chest + side * 0.35f, back, d0 + 0.3f), db = Hit(chest - side * 0.35f, back, d0 + 0.3f);
    if (da < 0 || db < 0 || std::fabs(da - d0) > 0.12f || std::fabs(db - d0) > 0.12f) return;  // a post or a lamp, not a wall
    uint8_t act = (uint8_t)((g_seed / 4) % 2);
    // the back 9 cm off the wall: the ped's position as far out as its animation moves the body back
    CVector spot = p + back * d0 + face * (Pick(kLean, act)->back + 0.09f);
    spot.z = sc.floor;
    best.Offer(sc, Spot{spot, HeadingOf(face), POSE_LEAN, act});
}

// Free floor around CJ: faces CJ, turned a little to the camera like an extra on a film set.
void OfferFloor(const Scene& sc, Best& best) {
    for (float r : {1.4f, 1.9f, 2.5f, 3.2f, 4.0f})
        for (int a = 0; a < 20; ++a) {
            float ang = (float)a * (6.2831853f / 20.0f);
            CVector p = sc.cj + CVector{std::cos(ang) * r, std::sin(ang) * r, 0.0f};
            p.z = sc.floor;
            CVector face = Flat(Flat(sc.cj - p) + Flat(sc.cam - p) * 0.6f);
            best.Offer(sc, Spot{p, HeadingOf(face), POSE_STAND, (uint8_t)(g_seed % 4)});
            if (r >= 1.9f) OfferLean(sc, p, face, best);
        }
}

// No place in the picture and none to stay at: he stands by CJ where this shot does not look, so that a later shot looking
// that way finds him there rather than him popping up.
bool OutOfPicture(const Scene& sc, Spot& out) {
    float best = kRejected;
    for (float r : {1.9f, 2.5f, 3.2f, 1.4f, 4.0f})
        for (int a = 0; a < 20; ++a) {
            float ang = (float)a * (6.2831853f / 20.0f), score = -std::fabs(r - 2.2f);
            Spot s{sc.cj + CVector{std::cos(ang) * r, std::sin(ang) * r, 0.0f}, 0, POSE_STAND, (uint8_t)(g_seed % 4)};
            s.ground.z = sc.floor;
            s.heading = HeadingOf(Flat(sc.cj - s.ground));
            Box b;
            bool shown = Project(BodyOf(s), kBody, b) && InFrame(b, true);
            bool people = std::any_of(sc.peopleFeet.begin(), sc.peopleFeet.end(), [&](const CVector& p) { return (p - s.ground).Length2D() < 0.8f; });
            if (score <= best || shown || people || !Seen(sc.cj, s.ground + CVector{0, 0, 1.0f})) continue;
            best = score, out = s;
        }
    return best > kRejected;
}

// CJ's track: where he goes, from the frames of his object (the root of his animation moves it)
CVector g_cjPos, g_cjVel;
uint64_t g_cjAt = 0, g_walkSince = 0, g_stillSince = 0;
bool g_cjSeen = false, g_walking = false;
float CjSpeed() { return g_cjVel.Length2D(); }

struct Walker {
    CVector feet;
    float heading = 0, speed = 0;
    int turning = 0;  // on the spot: 1 to the left, -1 to the right
};
// behind CJ along his way, to one side (supports 4 partners: side -1, 0, 1, 2)
Walker WalkerNow(float floorZ, int side) {
    CVector dir = Flat(g_cjVel), left{-dir.y, dir.x, 0};
    Walker w;
    float back = side >= 2 ? 2.55f : 1.7f;
    float lat = side >= 2 ? -0.55f : 0.75f * (float)side;
    w.feet = CVector{g_cjPos.x, g_cjPos.y, floorZ} - dir * back + left * lat;
    w.heading = HeadingOf(dir);
    w.speed = CjSpeed();
    return w;
}

// ---- the scene's way. Chosen at each cut from what is drawn around CJ just then, the partner knew no map and no more than the
// shot (1.0 v0.3.2). The game's own files hold it all: the place, CJ's and everybody's tracks, the camera. tests: cspath.py
// works out from them where he stands, when he goes and which way round the furniture, starting and stopping gently at an
// easy pace, and writes it to cutscene_ways.txt (in coop.asi). The ways are world coordinates, the same in 1.0 and DE. All
// the games read the same text by the scene's clock, so nothing of it goes over the network.
// The time of CJ's animation (s): DE's cutscene timer (CCutsceneMgr::ms_cutsceneTimer, the clock the cutscene's animations
// run by); -1 where this game cannot tell.
float CutsceneClock() {
    return game::de::Has(game::de::Id::CCutsceneMgr_ms_cutsceneTimer) ? Ref<float>(DE(CCutsceneMgr_ms_cutsceneTimer)) : -1.0f;
}
struct WayKey {
    float t;  // the time of CJ's animation
    CVector at;
    float heading;
    int mark;  // 1: he is put here, not walked; 2: no way known from here on
};
using Way = std::vector<WayKey>;
const Way* WayOf(const char* cutscene, int rank = 0) {
    static std::map<std::string, Way> table;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        std::string_view text = Embedded(L"CUTSCENE_WAYS");
        char line[128], name[16];
        Way* way = nullptr;
        while (NextLine(text, line, sizeof line)) {
            WayKey k;
            if (isalpha((uint8_t)line[0]) && sscanf(line, "%15s", name) == 1) way = &table[name];
            else if (way && sscanf(line, "%f %f %f %f %f %d", &k.t, &k.at.x, &k.at.y, &k.at.z, &k.heading, &k.mark) == 6) way->push_back(k);
        }
        LOGI("Cutscene ways: %zu cutscenes", table.size());
    }
    std::string key(cutscene, strnlen(cutscene, 8));
    for (char& c : key) c = (char)toupper((uint8_t)c);
    if (rank) key += Format("#%d", rank);  // the next partners' ways, worked out around the first one's
    auto it = table.find(key);
    return it == table.end() || it->second.size() < 2 ? nullptr : &it->second;
}
// where the way has him at the animation's time t; false: it knows nothing of that moment
bool WayAt(const Way& way, float t, Walker& w) {
    auto next = std::upper_bound(way.begin(), way.end(), t, [](float v, const WayKey& k) { return v < k.t; });
    if (next == way.begin()) return false;
    const WayKey& a = *(next - 1);
    if (a.mark == 2) return false;
    w.feet = a.at, w.heading = a.heading, w.speed = 0, w.turning = 0;
    if (next == way.end() || next->mark) return true;
    float span = std::max(next->t - a.t, 0.01f), f = std::clamp((t - a.t) / span, 0.0f, 1.0f);
    w.feet = a.at + (next->at - a.at) * f;
    float turn = std::remainder(next->heading - a.heading, 6.2831853f);
    w.heading = a.heading + turn * f;
    w.speed = (next->at - a.at).Length2D() / span;
    if (w.speed < 0.05f && std::fabs(turn) / span > 0.3f) w.turning = turn > 0.0f ? 1 : -1;
    return true;
}
// the first partner's way now (the next partners': WayOf with their rank): not at places chosen by hand, and where the clips
// to walk with are made
bool WayNow(Walker& w) {
    const Places* own = PlacesOf(g_cutscene.c_str());
    if ((own && (own->hidden || !own->spots.empty())) || !MocapWalkCount() || MocapCount() < 2) return false;
    const Way* way = WayOf(g_cutscene.c_str());
    float t = CutsceneClock();
    return way && t >= 0.0f && WayAt(*way, t, w);
}

Spot Choose(const Scene& sc) {
    const Places* own = PlacesOf(g_cutscene.c_str());
    bool may = !(own && own->hidden);
    bool before = may && g_haveSpot && g_spot.pose != POSE_HIDDEN;
    // the scene's way, where there is one (not at places chosen by hand)
    if (may) {
        Walker w;
        if (WayNow(w)) return Spot{w.feet, w.heading, POSE_WAY, 0};
    }
    if (may && g_walking && MocapWalkCount() && !(own && !own->spots.empty())) {  // CJ walks: along with him, if nothing is in between
        Walker w = WalkerNow(sc.floor, 1);
        if (Seen(sc.cj, w.feet + CVector{0, 0, 1.0f})) return Spot{w.feet, w.heading, POSE_WALK, 2};  // act = side + 1, side 1: to his left
    }
    auto offer = [&](Best& to) {
        if (own && !own->spots.empty()) {
            for (const Spot& sp : own->spots) to.Offer(sc, sp);
        } else {
            OfferFloor(sc, to);
        }
    };
    // 0.3.2: a shot keeps him where he stood whenever that is in its picture, else he jumped across every cut ("второй
    // Сиджей постоянно телепортируется", 28.10); a place he took out of the picture is not kept (29.10, SWEET1B)
    if (before && !g_spotOut && g_spot.pose != POSE_WALK && Rate(sc, g_spot, false) > kRejected) return g_spot;
    Best best;
    if (may) offer(best);
    if (best.score > kRejected) return g_spotOut = false, best.spot;
    // Nothing in the picture fits this shot (a close-up, a cramped room): he stays where he was if that is not in the way,
    // or stands by out of the picture.
    if (before && g_spot.pose != POSE_WALK && Rate(sc, g_spot, true) > kRejected) return g_spot;
    Spot out;
    if (may && !(own && !own->spots.empty()) && OutOfPicture(sc, out)) return g_spotOut = true, out;
    Best loose;
    loose.loose = true;
    if (may) offer(loose);
    if (loose.score > kRejected) return g_spotOut = false, loose.spot;
    Spot hidden = g_haveSpot ? g_spot : Spot{{sc.cj.x, sc.cj.y, sc.floor}, 0, POSE_STAND, 0};  // on the floor, not in the air
    hidden.pose = POSE_HIDDEN;
    g_spotOut = false;
    return hidden;
}

// One gait for him: a clip drawn at each walk changed it within a scene, and the three brisk ones crept at the way's pace
// (05.11). This one goes at 1.06 m/s by itself, the pace of the ways.
constexpr size_t kGait = 2;
size_t Gait() { return kGait % MocapWalkCount(); }
// The clips start and end in poses of their own: a quarter of a second between them was a jerk every 5 s (06.11)
constexpr float kClipBlend = 0.8f;  // s
// In and out of the walk and the turn: a quarter of a second was a jerk at every start and stop (06.11)
constexpr float kStepBlend = 2.5f;  // 1 / s

// What he does at a moment of a scene, the players' word of 06.11: instead of the clips, while he stands (animation's time, s)
struct SceneAct {
    const char* scene;
    float from, to;
    const char* block;
    const char* anim;
    bool loop;
};
const SceneAct kSceneActs[] = {
    {"CAT_3", 11.8f, 14.2f, "PED", "handscower", false},          // Catalina at the door: he flinches with CJ
    {"W2_ALT", 0.0f, 1e6f, "COP_AMBIENT", "Coplook_loop", true},  // CJ and Woozie at the game: he watches, his arms crossed
};
const SceneAct* SceneActAt(float t) {
    for (const SceneAct& a : kSceneActs)
        if (!strncmp(g_cutscene.c_str(), a.scene, 8) && t >= a.from && t < a.to) return &a;
    return nullptr;
}

// ---- peds held in the scene
struct Held {
    int handle = -1;
    Spot spot;
    bool placed = false;
    int stage = 0;  // 0 loading the animation, 1 the cigarette is in the hand, 2 the loop plays, 3 a variation plays
    int prop = -1;  // the cigarette
    uint64_t checkedAt = 0, startedAt = 0, clipAt = 0;
    // the living extra: its draws come from the spot and the time since it was placed
    uint32_t seed = 0;
    uint32_t slot = ~0u, faceSlot = ~0u, turns = 0;
    float fidgetAt = -1, faceAt = -1;  // ms since the spot when the drawn variation, the gum, begin
    float loopClock = -1;              // and when the loop first played at this spot
    uint8_t pick = 0;
    const Fidget* fidget = nullptr;  // the variation playing
    const char* clip = nullptr;      // the cutscene clip playing, and how many came before it at this spot
    uint32_t clips = 0;
    bool walking = false;  // walking with CJ: the walk plays (else the clips)
    int turning = 0;       // turning on the spot: the game's small steps play (Walker::turning)
    const SceneAct* act = nullptr;  // the scene's own act instead of the clips (kSceneActs)
    const char* walk = nullptr;
    float walkSpeed = 1, heading = 0, turnRate = 0;  // turnRate: rad/s his heading goes round at now
    int weapon = -1;       // what it held as the scene took it (-1: not looked yet)
    uint64_t speedAt = 0, fidgetSince = 0, lookedAt = 0;
    int lookTarget = -2;  // -1 nobody, 0 CJ, 1.. the people
    bool lookOn = false;
};
std::map<CPed*, Held> g_held;

// Whom the partner looks at: CJ if he is in front, else the nearest of the people in front. Now and then a glance of a second
// at someone else.
bool Attention(const Held& h, CPed* ped, uint64_t now, CVector& at, int& who) {
    Scene sc;
    if (!BuildScene(sc)) return false;
    CVector me = ped->GetPosition(), face = Forward(h.spot.heading);
    std::vector<std::pair<int, CVector>> front;
    auto consider = [&](int id, CVector feet) {
        CVector d = feet - me;
        float l = d.Length2D();
        if (l > 0.5f && l < 15.0f && (d.x * face.x + d.y * face.y) > -0.2f * l) front.push_back({id, feet + CVector{0, 0, kHead}});  // ~100 degrees
    };
    consider(0, CVector{sc.cj.x, sc.cj.y, sc.floor});
    for (size_t i = 0; i < sc.peopleFeet.size(); ++i) consider((int)i + 1, sc.peopleFeet[i]);
    if (front.empty()) return false;
    size_t pick = 0;
    for (size_t i = 1; i < front.size() && front[0].first != 0; ++i)
        if ((front[i].second - me).Length2D() < (front[pick].second - me).Length2D()) pick = i;
    float clock = (float)(now - h.startedAt);
    if (front.size() > 1) {  // a glance of a second at someone else, in some of every 6 s
        uint32_t slot = (uint32_t)(clock / 6000.0f), r = Mix(h.seed ^ 0x2545F491u, slot);
        float from = slot * 6000.0f + 1500.0f + (float)((r >> 8) % 3000);
        if (r % 100 < 30 && clock >= from && clock < from + 1200.0f) pick = (r >> 20) % front.size();
    }
    at = front[pick].second, who = front[pick].first;
    return true;
}

void StartFidget(Held& h, const Fidget& f, uint64_t now) {
    if (!BlockReady(f.block)) return;
    PlayAnim(h.handle, f.anim, f.block, 4.0f, false);  // once
    h.stage = 3, h.fidget = &f, h.fidgetSince = now;
    LOGD("Cutscene partner: %s/%s", f.block, f.anim);
}

// the clips act: the next one drawn from the spot (the same in both games), never the one that ends
void NextClip(Held& h, float blend) {
    size_t n = MocapCount();
    uint32_t r = Mix(h.seed, ++h.clips);
    const char* c = MocapClip(r % n);
    if (c == h.clip) c = MocapClip(r % n + 1);
    h.clip = c;
    PlayAnim(h.handle, c, kMocapBlock, blend, false, true);  // once, holding its last frame until the next one takes over
    h.checkedAt = h.clipAt = NowMs();
    LOGD("Cutscene partner: clip %s", c);
}
const char* AnimNow(const Held& h, const Act* a) { return a->anim ? a->anim : h.clip ? h.clip : "-"; }

// Every frame while the loop or a variation plays: now and then a variation, the head to the people of the scene, a stick of gum.
void Live(CPed* ped, Held& h, const Act* a) {
    uint64_t now = NowMs();
    float clock = (float)(now - h.startedAt);
    if (!a->anim) {  // the next clip blends in over the end of this one (clips are 5 s: the clock is the lookup)
        if (h.stage == 2 && h.clip && !h.walking && !h.turning && !h.act && now - h.clipAt > 5000.0f - kClipBlend * 1000.0f) NextClip(h, 1.0f / kClipBlend);
    } else if (h.stage == 3) {  // back to the loop just before the variation ends
        if (now - h.fidgetSince > 2500 || !Cmd(0x0611).I(h.handle).S(h.fidget->anim).Run()) {  // IS_CHAR_PLAYING_ANIM
            PlayAnim(h.handle, a->anim, a->block, 4.0f, true);
            h.stage = 2, h.checkedAt = now, h.fidget = nullptr;
        }
    } else if (h.stage == 2 && a->fidgetCount) {
        uint32_t slot = (uint32_t)((clock + (float)(h.seed % 6000)) / 6000.0f);
        if (slot != h.slot) {  // in seven of ten stretches of 6 s, one variation
            uint32_t r = Mix(h.seed, slot);
            h.slot = slot;
            h.fidgetAt = r % 100 < 70 ? slot * 6000.0f - (float)(h.seed % 6000) + 300.0f + (float)((r >> 8) % 3000) : -1.0f;
            h.pick = (uint8_t)((r >> 20) % a->fidgetCount);
        }
        if (h.loopClock < 0) h.loopClock = clock;
        if (h.fidgetAt >= 0 && clock >= h.fidgetAt) {
            bool afterLoop = h.fidgetAt >= h.loopClock + 1500.0f;  // the loop's pose first, a moment after a move
            h.fidgetAt = -1;
            if (afterLoop) StartFidget(h, a->fidgets[h.pick], now);
        }
    }
    if (h.fidget && h.fidget->head) {  // the variation moves the head itself
        if (h.lookOn) StopLooking(h.handle), h.lookOn = false;
    } else if (now - h.lookedAt > 250) {  // it follows the head as it moves
        CVector at;
        int who = -1;
        h.lookedAt = now;
        if (Attention(h, ped, now, at, who)) {
            if (who != h.lookTarget && Mix(h.seed, ++h.turns) % 100 < 50 && SetFace(ped, FACE_CURIOUS, 1200))  // the brows up at a new one
                LOGD("Cutscene partner: curious face");
            if (!h.lookOn) LOGI("Cutscene partner: looks at %s", who == 0 ? "CJ" : "a person of the scene");
            LookAt(h.handle, at);
            h.lookOn = true, h.lookTarget = who;
        } else if (h.lookOn) {
            StopLooking(h.handle);
            h.lookOn = false, h.lookTarget = -1;
        }
    }
    uint32_t slot = (uint32_t)(clock / 15000.0f);  // gum now and then: in a third of every 15 s
    if (slot != h.faceSlot) {
        uint32_t r = Mix(h.seed ^ 0x5F3759DFu, slot);
        h.faceSlot = slot;
        h.faceAt = r % 100 < 35 ? slot * 15000.0f + 2000.0f + (float)((r >> 8) % 8000) : -1.0f;
    }
    if (h.faceAt >= 0 && clock >= h.faceAt) {
        h.faceAt = -1;
        LOGD("Cutscene partner: gum %s", SetFace(ped, FACE_CHEWING, 3500) ? "chewed" : "refused");
    }
}

// How he goes round. A heading following the way's keys started and stopped each turn at once, up to 5 rad/s ("резкие", 06.11):
// it eases in and out now, within `ease` seconds of the way (a critically damped spring), and no faster than a person turns.
constexpr float kMostTurn = 2.5f;   // rad/s
constexpr float kEaseWalk = 0.15f;  // s: on the go he must keep to where he walks
constexpr float kEaseStand = 0.3f;
void EaseHeading(Held& h, float want, float ease) {
    float dt = TimeStep() / 50.0f;
    if (dt <= 0.0f) return;
    float omega = 2.0f / ease, x = omega * dt, decay = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
    float full = std::remainder(want - h.heading, 6.2831853f), off = std::clamp(full, -kMostTurn * ease, kMostTurn * ease);
    float temp = (h.turnRate - omega * off) * dt;
    h.turnRate = (h.turnRate - omega * temp) * decay;
    h.heading += off + (temp - off) * decay;
}
const char* TurnClip(int side) { return side > 0 ? "Turn_L" : "Turn_R"; }

// Along a way or with CJ (both games: the path comes from the clock or their own CJ): put on it every frame, stepping on the spot
// with CJ's walk from the cutscenes as fast as the path goes, the clips when he stands. Turning on the spot he takes the small
// steps the game's own people take (PED/Turn_L, Turn_R: they keep the root as it is, his heading comes from here). The walk played
// on the spot for it looked like treading (06.11).
void HoldMoving(CPed* ped, Held& h, const Spot& s, bool start, const Walker& w, float stepsFrom, float stepsTo, const SceneAct* act = nullptr) {
    uint64_t now = NowMs();
    if (start) {
        if (ped->InVehicle()) Cmd(0x0362).I(h.handle).F(w.feet.x).F(w.feet.y).F(w.feet.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        Cmd(0x0792).I(h.handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: the previous act stops, and what he did before the scene
        Cmd(0x04D7).I(h.handle).I(1).Run();  // FREEZE_CHAR_POSITION: moved by hand, not by physics (sets may lack collision)
        if (h.prop >= 0) Cmd(0x0108).I(h.prop).Run(), h.prop = -1;  // DELETE_OBJECT
        h.seed = Mix(Mix((uint32_t)std::lround(s.ground.x * 100.0f), (uint32_t)std::lround(s.ground.y * 100.0f)), POSE_WALK * 8u + s.act);
        h.stage = 0, h.walking = false, h.turning = 0, h.clip = nullptr, h.clips = 0, h.fidget = nullptr, h.slot = ~0u, h.loopClock = -1, h.act = nullptr;
        h.heading = w.heading, h.turnRate = 0, h.startedAt = now;
    }
    h.spot = s, h.placed = true;
    bool moving = w.speed > (h.walking ? stepsTo : stepsFrom);
    // put somewhere else (a jump of the way, on a cut): he stands there facing as he should, he does not spin round in the shot
    if ((w.feet - ped->GetPosition()).Length2D() > 0.7f) h.heading = w.heading, h.turnRate = 0;
    EaseHeading(h, w.heading, moving ? kEaseWalk : kEaseStand);
    // As 1.0: the matrix itself, no script command. DE's SET_CHAR_COORDINATES / SET_CHAR_HEADING (a teleport) end the ped's animation task
    // each time they run: given every frame, the walk or the clip was never seen playing and was restarted every 0.55 s (E2E read-back)
    if (CMatrix* m = ped->Matrix()) {
        float c = std::cos(h.heading), sn = std::sin(h.heading);
        m->right = {c, sn, 0}, m->forward = {-sn, c, 0}, m->up = {0, 0, 1};
    }
    SetEntityPosition(ped, w.feet + CVector{0, 0, 1.0f});  // DE: the ped's origin is 1 m over its feet (SET_CHAR_COORDINATES takes feet, as the copies are placed)
    ped->CurrentRotation() = ped->AimingRotation() = h.heading;
    ped->PedFlags() = (ped->PedFlags() | 0x3u) & ~0x200u;  // bIsStanding, bWasStanding, not bIsInTheAir
    ped->Flags() |= 0x80;
    // the small steps until the eased heading has got there
    int turning = moving ? 0 : w.turning ? w.turning : std::fabs(std::remainder(w.heading - h.heading, 6.2831853f)) > 0.1f ? h.turning : 0;
    if (moving || turning || (act && !BlockReady(act->block))) act = nullptr;
    if (h.stage == 0) {
        // The task given in the frame he is first put here did not take in any of the 67 scenes of 05.11: the clip was gone at
        // the first check, and another started half a second in. Hold gives it a frame later and it takes (why is not known).
        h.stage = 1;
    } else if (h.stage == 1 || moving != h.walking || turning != h.turning || act != h.act) {
        bool stepped = h.walking || h.turning;
        h.walking = moving, h.turning = turning, h.stage = 2, h.act = act;
        if (moving) {
            h.walk = MocapWalk(Gait()), h.walkSpeed = MocapWalkSpeed(Gait()), h.speedAt = 0;
            PlayAnim(h.handle, h.walk, kMocapBlock, kStepBlend, true);
            h.checkedAt = NowMs();
            LOGI("Cutscene partner walks: %s (%.2f m/s)", h.walk, w.speed);
        } else if (turning) {
            PlayAnim(h.handle, TurnClip(turning), "PED", kStepBlend, true);
            h.checkedAt = NowMs();
            LOGD("Cutscene partner turns: %s", TurnClip(turning));
        } else if (act) {
            PlayAnim(h.handle, act->anim, act->block, 4.0f, act->loop, !act->loop);
            h.clip = act->anim, h.checkedAt = NowMs();
            LOGD("Cutscene partner: %s/%s by the scene", act->block, act->anim);
        } else {
            NextClip(h, stepped ? kStepBlend : 1.0f / kClipBlend);  // out of a walk soon, or he treads on the spot
        }
    }
    now = NowMs();
    if (h.walking && now - h.speedAt > 100) {  // the steps as fast as the path goes
        h.speedAt = now;
        Cmd(0x0393).I(h.handle).S(h.walk).F(std::clamp(w.speed / h.walkSpeed, 0.2f, 1.8f)).Run();  // SET_CHAR_ANIM_SPEED
    }
    Live(ped, h, &kClips);
    // Anything may end the animation: it starts again. The time is read after Live: its next clip set checkedAt past an older
    // `now`, the difference came out huge, and the clip just given was found not playing and swapped a frame later (05.11).
    if (uint64_t at = NowMs(); h.stage == 2 && at - h.checkedAt > (h.clips > 1 ? 500u : 150u)) {
        h.checkedAt = at;
        if (!Cmd(0x0611).I(h.handle).S(h.walking ? h.walk : h.turning ? TurnClip(h.turning) : AnimNow(h, &kClips)).Run()) h.stage = 0;  // IS_CHAR_PLAYING_ANIM
    }
}

void HoldWalk(CPed* ped, Held& h, const Spot& s, bool start) {
    if (!g_cjSeen) return;
    float z;
    float floorZ = Floor(g_cjPos.x, g_cjPos.y, g_cjPos.z + 0.2f, z) && g_cjPos.z - z < 2.0f ? z : g_cjPos.z - 1.0f;
    HoldMoving(ped, h, s, start, WalkerNow(floorZ, (int)s.act - 1), 0.6f, 0.25f);  // act: the side of CJ + 1 (ForRank turns it)
}
// Along the scene's way: the steps from the first slow ones on, or he would slide off standing as the way starts gently
void HoldWay(CPed* ped, Held& h, const Spot& s, bool start) {
    const Way* way = WayOf(g_cutscene.c_str(), s.rank);
    CVector aside{};
    if (!way && s.rank) {  // none of its own: the first one's, a step off (up to 4 partners)
        way = WayOf(g_cutscene.c_str());
        if (way) {
            float h = way->front().heading;
            CVector right{std::cos(h), std::sin(h), 0.0f}, back{std::sin(h), -std::cos(h), 0.0f};
            if (s.rank == 1) aside = right * 0.9f;
            else if (s.rank == 2) aside = right * -0.9f;
            else aside = right * 0.45f + back * 0.85f;
        }
    }
    float t = CutsceneClock();
    Walker w;
    if (t < 0.0f) return;  // stays where it was
    if (!way || !WayAt(*way, t, w)) w.feet = s.ground, w.heading = s.heading, w.speed = 0;  // this game has no such way
    w.feet = w.feet + aside;
    HoldMoving(ped, h, s, start, w, 0.15f, 0.08f, SceneActAt(t));
}

}  // namespace

bool WayStart(const char* cutscene, CVector& out) {
    const Way* way = WayOf(cutscene);
    if (way) out = way->front().at;
    return way != nullptr;
}

void SetCutscene(const char* name) {
    g_cutscene = name ? name : "";
    for (char& c : g_cutscene) c = (char)toupper((uint8_t)c);
    g_seed = 0;
    for (char c : g_cutscene) g_seed = Mix(g_seed, (uint8_t)c);
}

// The map's animated objects need their IFP, and the game streams no IFP while a cutscene runs (CStreaming::RequestModelStream). Played
// far from where the game has been, a scene shows such a building's LOD all through: the Burger Shot of STRAP1A in /cs on both screens,
// in one of 147 scenes, as the request goes through right after it (06.11). The same for a partner far from the host in the real mission.
// [INFERENCE: 1.0 finding; not checked in DE, where the request is harmless when the block is there]
const struct {
    const char* scene;
    const char* block;
} kMapBlocks[] = {
    {"STRAP1A", "LAW"}, {"STRAP4A", "LAW"}, {"SYND_3A", "SFSE"}, {"TRUTH_2", "COUNXREF"}, {"CRASV2A", "COUNXREF"}, {"CRASV2B", "COUNXREF"},
};

void Prepare(const char* cutscene) {
    for (const auto& b : kMapBlocks)
        if (!_stricmp(cutscene, b.scene)) BlockReady(b.block);
    auto request = [](const Act& a) {
        BlockReady(a.block);
        for (size_t i = 0; i < a.fidgetCount; ++i) BlockReady(a.fidgets[i].block);
    };
    for (const Act& a : kStand) request(a);
    for (const Act& a : kLean) request(a);
    BlockReady("KISSING");
    BlockReady("RIOT");
    BlockReady("ON_LOOKERS");
    BlockReady("DANCING");
    RequestModel(kCigarette);
    LoadAllRequestedModels(false);
}

void TrackCj() {
    CEntity* cj = CutsceneCj();
    CVector pos = CutsceneCjPos(cj);
    if (pos.Length2D() < 10.0f) {
        g_cjSeen = false;
        return;
    }
    if (cj && cj->GetPosition().Length2D() < 10.0f) cj->SetPositionRaw(pos);
    uint64_t now = NowMs();
    float dt = std::clamp((float)(now - g_cjAt) * 0.001f, 0.001f, 0.5f);
    if (g_cjSeen && now > g_cjAt) {
        CVector raw = (pos - g_cjPos) * (1.0f / dt);
        raw.z = 0;
        g_cjVel = (pos - g_cjPos).Length2D() > 1.5f ? CVector{0, 0, 0} : g_cjVel * 0.85f + raw * 0.15f;  // a jump is a cut, no walk
    } else {
        g_cjVel = {0, 0, 0};
    }
    g_cjPos = pos, g_cjAt = now, g_cjSeen = true;
    // a walk begins when CJ goes on for 0.4 s, ends when he has been still for 0.4 s
    if (CjSpeed() > 0.8f) g_stillSince = 0, g_walkSince = g_walkSince ? g_walkSince : now;
    else if (CjSpeed() < 0.35f) g_walkSince = 0, g_stillSince = g_stillSince ? g_stillSince : now;
    if (!g_walking && g_walkSince && now - g_walkSince > 400) g_walking = true;
    if (g_walking && g_stillSince && now - g_stillSince > 400) g_walking = false;
}

void Analyse() {
    Scene sc;
    if (!BuildScene(sc)) return;
    uint64_t now = NowMs();
    bool cut = !g_haveCam || (sc.cam - g_prevCam).Length() > 1.5f || sc.fwd.Dot(g_prevFwd) < 0.97f;
    g_prevCam = sc.cam, g_prevFwd = sc.fwd, g_haveCam = true;
    if (cut) ++g_shot;
    Walker way;
    bool wayNow = WayNow(way);
    bool wayChange = g_haveSpot && (g_spot.pose == POSE_WAY) != wayNow;  // the scene's way begins or ends
    bool walkChange = g_haveSpot && g_spot.pose != POSE_WAY && (g_walking != (g_spot.pose == POSE_WALK)) && MocapWalkCount();
    bool recheck = now - g_checkedAt > (g_haveSpot && g_spot.pose == POSE_HIDDEN ? 1000u : 400u);
    if (!(cut || recheck || !g_haveSpot || walkChange || wayChange)) return;
    g_checkedAt = now;
    // a spot that still fits keeps the partner where he is: a jump across the cut would show
    Spot s;
    bool keep = !cut && !walkChange && !wayChange && g_haveSpot && g_spot.pose != POSE_HIDDEN && g_spot.pose != POSE_WALK &&
                g_spot.pose != POSE_WAY && Rate(sc, g_spot, false) > kRejected;
    if (g_haveSpot && (g_spot.pose == POSE_WALK || g_spot.pose == POSE_WAY) && !walkChange && !wayChange) keep = true;
    s = keep ? g_spot : Choose(sc);
    // a way is walked by the clock, each frame (Hold): its spot is the same all along
    bool same = g_haveSpot && s.pose == g_spot.pose && s.act == g_spot.act && (s.pose == POSE_WAY || (s.ground - g_spot.ground).Length() < 0.05f);
    if (same) return;
    g_spot = s, g_haveSpot = true, g_decided = true;
    LOGI("Cutscene %s spot (shot %d): %s at %.1f,%.1f,%.1f facing %.0f deg, CJ %.1f,%.1f,%.1f (%.1f m away)", g_cutscene.c_str(), g_shot, Describe(s),
         s.ground.x, s.ground.y, s.ground.z, s.heading * 57.29578f, sc.cj.x, sc.cj.y, sc.cj.z, (s.ground - sc.cj).Length2D());
}

bool TakeDecision(Spot& s) {
    if (!g_decided) return false;
    g_decided = false;
    s = g_spot;
    return true;
}

void FollowSpot(const Spot& s) {
    g_spot = s, g_haveSpot = true;
    LOGI("Cutscene spot from the host: %s at %.1f,%.1f,%.1f", Describe(s), s.ground.x, s.ground.y, s.ground.z);
}

// Before the first frame Analyse can judge (and for the partner's game before the host's word): where the scene's way has
// him, from the first frame of the scene. He came in a moment after the picture, in plain view (06.11).
bool CurrentSpot(Spot& out) {
    if (g_haveSpot) {
        out = g_spot;
        return true;
    }
    Walker w;
    if (!WayNow(w)) return false;
    out = Spot{w.feet, w.heading, POSE_WAY, 0};
    return true;
}

// The first partner's spot as the host's game chose it; the next partners' (ranks 1..3) stand by it, the same in all games
Spot ForRank(Spot s, int rank) {
    s.rank = (uint8_t)std::max(rank, 0);
    if (!s.rank || s.pose == POSE_HIDDEN || s.pose == POSE_WAY) return s;  // a way: its own per rank (WayOf)
    if (s.pose == POSE_WALK) {
        s.act = (uint8_t)((s.act + s.rank) % 4);  // 4 distinct slots behind CJ
        return s;
    }
    // rank 1: right, rank 2: left, rank 3: staggered behind (or further along the wall if leaning)
    CVector right{std::cos(s.heading), std::sin(s.heading), 0.0f}, back{std::sin(s.heading), -std::cos(s.heading), 0.0f};
    if (s.rank == 1) s.ground = s.ground + right * 0.9f;
    else if (s.rank == 2) s.ground = s.ground + right * -0.9f;
    else if (s.pose == POSE_LEAN) s.ground = s.ground + right * 1.75f;
    else s.ground = s.ground + right * 0.45f + back * 0.85f;
    return s;
}

Spot ForKiss(Spot s, bool second, uint8_t style) {
    if (s.pose == POSE_HIDDEN) return s;
    // Rotate 90 deg from the spot heading so the camera sees them kissing in profile, 1.0 m apart
    float h = std::remainder(s.heading + 1.5707963f, 6.2831853f);
    CVector fwd{-std::sin(h), std::cos(h), 0.0f};
    s.ground = s.ground + fwd * (second ? 0.5f : -0.5f);
    s.heading = second ? std::remainder(h + 3.14159265f, 6.2831853f) : h;
    s.pose = second ? POSE_KISS_B : POSE_KISS_A;
    s.act = style % 3;
    s.rank = second ? 1 : 0;
    return s;
}

Spot ForReact(Spot s, int rank, uint8_t act) {
    s = ForRank(s, rank);
    if (s.pose == POSE_HIDDEN) return s;
    s.pose = POSE_REACT;
    s.act = act % (uint8_t)std::size(kReact);
    return s;
}

const char* Describe(const Spot& s) {
    static char buf[96];
    static const char* poses[] = {"stand", "lean", "out of the picture", "walk", "way", "kissA", "kissB", "react"};
    const Act* a = ActOf(s);
    if (!a) return poses[std::min<int>(s.pose, 7)];
    snprintf(buf, sizeof buf, "%s %s/%s", poses[std::min<int>(s.pose, 7)], a->block, a->anim ? a->anim : "clips");
    return buf;
}

void Hold(CPed* ped, const Spot& s) {
    if (s.ground.Length2D() < 10.0f) return;  // Never place partner at origin
    Held& h = g_held[ped];
    int handle = GetPedRef(ped);
    // Empty hands in a scene: he stood by CJ with the chainsaw he had out when INTRO1A began (05.11). Each frame: the copy
    // gets the gun again from its owner's state until the owner's game has started the scene as well. After the scene that
    // state brings the copy's gun back. (DE: SET_CURRENT_CHAR_WEAPON only; 1.0 also called CPed::SetCurrentWeapon at once)
    if (h.weapon < 0) h.weapon = ped->ActiveWeapon().type;
    if (ped->ActiveWeapon().type != 0) Cmd(0x01B9).I(handle).I(0).Run();
    bool newAct = !h.placed || h.spot.pose != s.pose || h.spot.act != s.act;
    bool moved = !h.placed || (h.spot.ground - s.ground).Length() > 0.05f || std::fabs(h.spot.heading - s.heading) > 0.01f;
    h.handle = handle;
    if (s.pose == POSE_WALK) return HoldWalk(ped, h, s, newAct);
    if (s.pose == POSE_WAY && MocapWalkCount() && MocapCount() > 1) return HoldWay(ped, h, s, newAct);
    if (moved) {
        if (h.placed) Cmd(0x0792).I(handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: no landing from a fall here
        // still seated (its on-foot state has not come yet): moving it would move the vehicle, so out first
        if (ped->InVehicle()) Cmd(0x0362).I(handle).F(s.ground.x).F(s.ground.y).F(s.ground.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        Cmd(0x04D7).I(handle).I(1).Run();                                       // FREEZE_CHAR_POSITION: the scene's collision may not be loaded here
        Cmd(0x00A1).I(handle).F(s.ground.x).F(s.ground.y).F(s.ground.z).Run();  // SET_CHAR_COORDINATES (feet)
        Cmd(0x0173).I(handle).F(s.heading * 57.29578f).Run();                   // SET_CHAR_HEADING
        h.stage = 0;                                                            // the move ends the animation task: it starts again
    }
    const Act* a = ActOf(s);
    if (newAct) {
        if (h.stage > 0) Cmd(0x0792).I(handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: the previous act stops
        if (h.prop >= 0 && (!a || !a->cigarette)) {
            Cmd(0x0108).I(h.prop).Run();  // DELETE_OBJECT
            h.prop = -1;
        }
        h.stage = 0;
    }
    if (moved || newAct) {  // the variations start over, drawn from the new spot
        h.seed = Mix(Mix((uint32_t)std::lround(s.ground.x * 100.0f), (uint32_t)std::lround(s.ground.y * 100.0f)), s.pose * 8u + s.act);
        h.slot = ~0u, h.fidgetAt = -1, h.loopClock = -1, h.fidget = nullptr, h.clip = nullptr, h.clips = 0, h.walking = false;
        h.startedAt = NowMs();
    }
    h.spot = s;
    h.placed = true;
    ped->CurrentRotation() = ped->AimingRotation() = s.heading;
    // frozen, it never lands after a move: "in the air", it would fall and the fall cancels the animation
    ped->PedFlags() = (ped->PedFlags() | 0x3u) & ~0x200u;  // bIsStanding, bWasStanding, not bIsInTheAir
    if (!a) {                                              // nowhere to be in this shot
        ped->Flags() &= ~0x80u;
        return;
    }
    ped->Flags() |= 0x80;  // bIsVisible: cutscenes hide players
    if (h.stage == 0) {
        bool ready = BlockReady(a->block);
        if (a->cigarette && !IsModelLoaded(kCigarette)) {
            RequestModel(kCigarette);
            ready = false;
        }
        if (!ready) return;
        if (a->cigarette) {
            if (h.prop < 0 && HasRoom(ObjectPool(), kKeepObjects, "object"))
                Cmd(0x0107).I(kCigarette).F(s.ground.x).F(s.ground.y).F(s.ground.z + 1.0f).Out(&h.prop).Run();  // CREATE_OBJECT
            // TASK_PICK_UP_OBJECT: into the right hand, no pick-up animation
            if (h.prop >= 0) Cmd(0x070A).I(handle).I(h.prop).F(0.0f).F(0.0f).F(0.0f).I(6).I(16).S("NULL").S("NULL").I(-1).Run();
        }
        h.stage = 1;
        return;  // the animation starts next frame, once the hand holds the cigarette
    }
    if (h.stage == 1) {
        if (!a->anim) NextClip(h, 8.0f);
        else PlayAnim(handle, a->anim, a->block, 8.0f, true);
        h.stage = 2, h.checkedAt = NowMs();  // the task starts it next frame
        LOGI("Cutscene partner: %s/%s started", a->block, AnimNow(h, a));
    }
    if (s.pose != POSE_KISS_A && s.pose != POSE_KISS_B) Live(ped, h, a);
    // anything may end the animation (an event of the ped, the sync of a remote player): it starts again
    if (h.stage == 2 && NowMs() - h.checkedAt > 500) {
        h.checkedAt = NowMs();
        if (!Cmd(0x0611).I(handle).S(AnimNow(h, a)).Run()) {  // IS_CHAR_PLAYING_ANIM
            LOGD("Cutscene partner: %s/%s stopped, starting it again (ped flags %08X)", a->block, AnimNow(h, a), ped->PedFlags());
            Cmd(0x0792).I(handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY: whatever took over
            h.stage = 0;
        }
    }
}

std::string PlayingNow(CPed* ped) {
    auto it = g_held.find(ped);
    if (it == g_held.end() || it->second.stage < 2) return "";
    Held& h = it->second;
    const Act* a = ActOf(h.spot);
    if (!a) return "";
    const char* name = h.walking ? h.walk : AnimNow(h, a);
    return Cmd(0x0611).I(h.handle).S(name).Run() ? Format("%s/%s", a->block, name) : "";  // IS_CHAR_PLAYING_ANIM
}

// E2E read-back (tools/e2e/cutscenes.py): what the ped's animation list holds now, by the keys of the names we play (the
// association itself, not what was asked for), next to what the scene's way wants at this time of the cutscene.
std::string Probe(CPed* ped) {
    auto it = g_held.find(ped);
    if (it == g_held.end() || !ped->RwObject()) return "pose=none";
    const Held& h = it->second;
    static const char* poses[] = {"stand", "lean", "hidden", "walk", "way"};
    std::vector<std::pair<uint32_t, std::string>> names;
    auto add = [&](const char* n) {
        if (n) names.push_back({Call<uint32_t>(DE(CKeyGen_GetUppercaseKey), n), n});
    };
    for (size_t i = 0; i < MocapCount(); ++i) add(MocapClip(i));
    for (size_t i = 0; i < MocapWalkCount(); ++i) add(MocapWalk(i));
    for (const Act& a : kStand) {
        add(a.anim);
        for (size_t i = 0; i < a.fidgetCount; ++i) add(a.fidgets[i].anim);
    }
    for (const Act& a : kLean) add(a.anim);
    for (const SceneAct& a : kSceneActs) add(a.anim);
    add("Turn_L"), add("Turn_R"), add("CAR_sitp");
    std::string play;
    for (void* a = anim::First(ped->RwObject()); a; a = anim::Next(a)) {
        if (anim::BlendDelta(a) < 0.0f || anim::BlendAmount(a) < 0.5f || (anim::Flags(a) & (anim::F_SECONDARY | anim::F_INDESTRUCTIBLE))) continue;
        uint32_t key = anim::NameKey(anim::Hierarchy(a));
        auto n = std::find_if(names.begin(), names.end(), [&](auto& p) { return p.first == key; });
        play += (play.empty() ? "" : "+") + (n != names.end() ? n->second : Format("?%08X", key));
    }
    const char* want = "-";
    float dWay = -1, t = CutsceneClock();
    CVector wp{};
    if (h.spot.pose == POSE_WAY && t >= 0.0f) {
        const Way* way = WayOf(g_cutscene.c_str(), h.spot.rank);
        Walker w;
        if (way && WayAt(*way, t, w)) {
            want = w.speed > 0.15f ? "walk" : w.turning ? "turn" : "idle";
            dWay = (w.feet - ped->GetPosition()).Length2D(), wp = w.feet;
        }
    }
    CVector p = ped->GetPosition();
    return Format("t=%.2f pose=%s want=%s play=%s dWay=%.2f wp=%.2f,%.2f at=%.2f,%.2f,%.2f", t, poses[std::min<int>(h.spot.pose, 4)],
                  want, play.empty() ? "-" : play.c_str(), dWay, wp.x, wp.y, p.x, p.y, p.z);
}

void ReleaseAll() {
    for (auto& [ped, h] : g_held) {
        if (GetPed(h.handle) == ped) {
            if (h.lookOn) StopLooking(h.handle);
            if (h.stage > 0) Cmd(0x0792).I(h.handle).Run();  // CLEAR_CHAR_TASKS_IMMEDIATELY
            Cmd(0x04D7).I(h.handle).I(0).Run();              // FREEZE_CHAR_POSITION off
            ped->Flags() |= 0x80;
            // his gun back, if the mission left it to him and nothing else came to his hand (DE: the script command alone)
            if (h.weapon > 0 && ped == FindPlayerPed(0) && ped->Health() > 0.0f && !ped->InVehicle() && ped->ActiveWeapon().type == 0)
                for (int i = 0; i < NUM_WEAPON_SLOTS; ++i)
                    if (ped->Weapons()[i].type == h.weapon) {
                        Cmd(0x01B9).I(h.handle).I(h.weapon).Run();  // SET_CURRENT_CHAR_WEAPON
                        break;
                    }
        }
        if (h.prop >= 0) Cmd(0x0108).I(h.prop).Run();  // DELETE_OBJECT
    }
    g_held.clear();
    g_haveSpot = g_decided = g_haveCam = g_walking = g_cjSeen = g_spotOut = false;
    g_walkSince = g_stillSince = 0;
    g_cjVel = {0, 0, 0};
    g_shot = 0;
    g_cutscene.clear();
}

}  // namespace coop::scene
