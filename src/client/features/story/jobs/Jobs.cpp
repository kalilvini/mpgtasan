// Joint vehicle jobs where both players work (see Jobs.h)
//
// DE: the scripts' own numbers are not 1.0's. mainV1.scm / scriptv1.img (de_originaldata) were read for each one by what it
// does in the script (the strings it shows, the checks around it); the notes name the 1.0 number it stands for.
//  * a mission's locals (CTheScripts::LocalVariablesForCurrentMission) are 1.0's +8 in AMBULAN, QUARRY, BURGJB, KICKSTA,
//    BLOOD (+7 in PIMP): each constant below is the DE index, its comment the 1.0 one;
//  * main.scm's globals ($n = byte offset into CTheScripts::ScriptSpace) moved by pieces (+5680 .. +5748): each one below
//    is the DE offset, its comment the 1.0 one.
#include "features/story/jobs/Jobs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/mission/Mission.h"
#include "entities/player/Players.h"
#include "features/story/missions/Missions.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"

namespace coop::jobs {

namespace {
using namespace game;
using game::de::Id;
using game::script::Cmd;

constexpr int kScriptName = 0x10;  // DE: CRunningScript::name
constexpr int kAmbulance = 416;
constexpr int kPatient = 85, kOwnAmbulance = 42;  // AMBULAN: the patient its subroutine handles, its player's ambulance (1.0 77, 34)

int32_t& LocalRef(int n) { return Ref<int32_t>(DE(CTheScripts_LocalVariablesForCurrentMission) + (uintptr_t)n * 4); }
int32_t Local(int n) { return LocalRef(n); }
const int32_t* Params() { return (const int32_t*)DE(CTheScripts_ScriptParams); }
int32_t Int(int i) { return Params()[i]; }
float Float(int i) {
    float f;
    memcpy(&f, Params() + i, 4);
    return f;
}
#ifdef __ANDROID__
bool Named(void* script, const char* name) { return !strncasecmp(Field<char[8]>(script, kScriptName), name, 8); }
#else
bool Named(void* script, const char* name) { return !_strnicmp(Field<char[8]>(script, kScriptName), name, 8); }
#endif
int32_t& Global(uint32_t offset) { return Ref<int32_t>(DE(CTheScripts_ScriptSpace) + offset); }

// the copies of who joined our job
std::vector<CPed*> Helpers() {
    std::vector<CPed*> out;
    for (uint8_t id : SideHelpers())
        if (RemotePlayer* rp = Players::Instance().Get(id); rp && rp->ped && IsPedValid(rp->ped)) out.push_back(rp->ped);
    return out;
}
CVehicle* CarOf(CPed* p) { return p->InVehicle() ? p->Vehicle() : nullptr; }

// as the LOCATE commands measure: each axis apart, no z for the 2D ones
bool Within(const CVector& a, const CVector& b, float x, float y, float z) {
    CVector d = a - b;
    return std::fabs(d.x) < x && std::fabs(d.y) < y && (z <= 0.0f || std::fabs(d.z) < z);
}

// AMBULAN's patients the other player's ambulance came for: the patient, the copy of that ambulance here
std::map<int, int> g_taken;
bool g_seatsOfTheirs = false;  // a patient was just called to theirs: the seat count the script asks next is of that one

int Ambulance(uint16_t op, CPlayerPed* me, CPed* helper) {
    int my = GetPedRef(me), patient = Local(kPatient);
    CVehicle* theirs = CarOf(helper);
    if (op == 0x0106 && Int(0) == my) {  // LOCATE_CHAR_IN_CAR_CHAR_3D $PLAYER patient: 50 m wakes it, 10 m calls it in
        g_seatsOfTheirs = false;
        CPed* who = GetPed(Int(1));
        if (!who) return -1;
        float x = Float(2), y = Float(3), z = Float(4);
        bool near = me->InVehicle() && Within(me->GetPosition(), who->GetPosition(), x, y, z);
        bool nearTheirs = theirs && Within(theirs->GetPosition(), who->GetPosition(), x, y, z);
        // far from its player a patient stands frozen with no collision loaded: by the other player too it moves
        if (x > 20.0f) return near || nearTheirs ? 1 : 0;
        if (Int(1) != patient) return -1;
        if (near) {
            g_taken.erase(patient);  // our ambulance comes first
            return -1;
        }
        if (!nearTheirs || theirs->ModelIndex() != kAmbulance) return -1;
        if (!g_taken.count(patient)) {
            for (auto i = g_taken.begin(); i != g_taken.end();) i = GetPed(i->first) ? std::next(i) : g_taken.erase(i);
            LOGI("Joint ambulance: patient %d goes to the other player's ambulance", patient);
        }
        g_taken[patient] = GetVehicleRef(theirs);
        g_seatsOfTheirs = true;
        return 1;
    }
    auto it = g_taken.find(patient);
    CVehicle* car = it != g_taken.end() ? GetVehicle(it->second) : nullptr;
    CPed* who = GetPed(patient);
    if (!car || !who || car != theirs) return -1;
    if (op == 0x00F4 && Int(0) == my && Int(1) == patient)  // NOT LOCATE_CHAR_IN_CAR_CHAR_2D $PLAYER patient 20: it drove off
        return Within(car->GetPosition(), who->GetPosition(), Float(2), Float(3), 0.0f) ? 1 : 0;
    // LOCATE_STOPPED_CHAR_IN_CAR_3D $PLAYER at the hospital (not the one drawing its corona, which is our player's own):
    // the patient is delivered by the car it sits in
    if (op == 0x0103 && Int(0) == my && Int(7) == 0 && who->InVehicle() && who->Vehicle() == car)
        return car->MoveSpeed().Length() < 0.02f && Within(car->GetPosition(), {Float(1), Float(2), Float(3)}, Float(4), Float(5), Float(6))
                   ? 1
                   : 0;
    return -1;
}

// The ambulance variable of the command, set to theirs: GET_(MAXIMUM_)NUMBER_OF_PASSENGERS right after the patient
// was called (is there room for it) and TASK_ENTER_CAR_AS_PASSENGER of that patient. A task given again after the
// script's own would be a second script event of the frame for the patient, and which one wins is not certain.
int32_t* AmbulanceBefore(uint16_t op, const uint8_t* ip, CPed* helper) {
    bool seats = op == 0x01E9 || op == 0x01EA;
    if (!seats && op != 0x05CA) return nullptr;
    int patient = Local(kPatient);
    auto it = g_taken.find(patient);
    CVehicle* car = it != g_taken.end() ? GetVehicle(it->second) : nullptr;
    const uint8_t* arg = ip + 2;
    if (seats) {
        bool asked = g_seatsOfTheirs;
        if (op == 0x01EA) g_seatsOfTheirs = false;  // the second of the pair
        if (!asked) return nullptr;
    } else {
        int32_t who = -1;
        if (!game::script::ArgValue(arg, who) || who != patient) return nullptr;
        arg = game::script::NextArg(arg);
    }
    int32_t* var = game::script::OutVar(arg);
    if (!car || car != CarOf(helper) || var != &LocalRef(kOwnAmbulance)) return nullptr;
    return var;
}

// LOCATE_CHAR_ANY_MEANS_CHAR_2D $PLAYER criminal (when it fights) and LOCATE_CHAR_ANY_MEANS_CAR_2D $PLAYER its car (a stuck
// getaway car is put back on the road only away from the player): either player
int Police(uint16_t op, CPlayerPed* me, CPed* helper) {
    if ((op != 0x00F2 && op != 0x0202) || Int(0) != GetPedRef(me)) return -1;
    CEntity* e = op == 0x00F2 ? (CEntity*)GetPed(Int(1)) : (CEntity*)GetVehicle(Int(1));
    if (!e) return -1;
    CVector at = e->GetPosition();
    return Within(me->GetPosition(), at, Float(2), Float(3), 0.0f) || Within(helper->GetPosition(), at, Float(2), Float(3), 0.0f) ? 1 : 0;
}

// TASK_KILL_CHAR_ON_FOOT criminal $PLAYER: its player variable set to the other player when that one is nearer
int32_t* PoliceBefore(uint16_t op, const uint8_t* ip, CPlayerPed* me, CPed* helper) {
    if (op != 0x05E2) return nullptr;
    int32_t criminal = -1;
    const uint8_t* arg = ip + 2;
    if (!game::script::ArgValue(arg, criminal)) return nullptr;
    int32_t* var = game::script::OutVar(game::script::NextArg(arg));
    CPed* who = GetPed(criminal);
    if (!var || *var != GetPedRef(me) || !who) return nullptr;
    float theirs = (helper->GetPosition() - who->GetPosition()).Length(), ours = (me->GetPosition() - who->GetPosition()).Length();
    return theirs < ours ? var : nullptr;
}

// LOCATE_CHAR_ANY_MEANS_CAR_3D $PLAYER burning car 50: far from its player it stands frozen with no collision loaded
int Fire(uint16_t op, CPlayerPed* me, CPed* helper) {
    if (op != 0x0205 || Int(0) != GetPedRef(me)) return -1;
    CVehicle* v = GetVehicle(Int(1));
    if (!v) return -1;
    CVector at = v->GetPosition();
    return Within(me->GetPosition(), at, Float(2), Float(3), Float(4)) || Within(helper->GetPosition(), at, Float(2), Float(3), Float(4)) ? 1
                                                                                                                                     : 0;
}

// STUNT, the BMX rings of the skate park: LOCATE_CHAR_IN_CAR_3D $PLAYER ring 2.5 takes a ring when its player rides
// through it. The other player's bike through one takes it too, and so does its time (28.10: "забирается?" "неа").
int Stunt(uint16_t op, CPlayerPed* me, CPed* helper) {
    if (op != 0x0100 || Int(0) != GetPedRef(me) || !CarOf(helper)) return -1;
    return Within(helper->GetPosition(), {Float(1), Float(2), Float(3)}, Float(4), Float(5), Float(6)) ? 1 : -1;
}

// KICKSTA: a corona counts as its player rides through it (LOCATE_CHAR_ANY_MEANS_3D $PLAYER corona 1.5, then IS_CHAR_IN_MODEL
// $PLAYER 468): the other player's Sanchez there takes it too, after the GO (265@, its 3-2-1, is 10 then; 1.0 257@). Its
// other IS_CHAR_IN_MODEL checks (the countdown off the bike) stay its own player's.
constexpr int kKickGo = 265;
bool g_kickByHelper = false;
int Kickstart(uint16_t op, CPlayerPed* me, CPed* helper) {
    if (Int(0) != GetPedRef(me)) return -1;
    if (op == 0x00DD) {
        bool by = g_kickByHelper;
        g_kickByHelper = false;
        return by && Int(1) == 468 ? 1 : -1;
    }
    if (op != 0x00FE) return -1;
    CVehicle* bike = CarOf(helper);
    g_kickByHelper = Local(kKickGo) == 10 && bike && bike->ModelIndex() == 468 &&
                     Within(helper->GetPosition(), {Float(1), Float(2), Float(3)}, Float(4), Float(5), Float(6));
    return g_kickByHelper ? 1 : -1;
}

// BLOOD: its one LOCATE_CHAR_ANY_MEANS_3D $PLAYER, the checkpoint (+15 s on the clock, +300 health to its player's car):
// the other player's car through it takes it too
int BloodRing(uint16_t op, CPlayerPed* me, CPed* helper) {
    if (op != 0x00FE || Int(0) != GetPedRef(me) || !CarOf(helper)) return -1;
    return Within(helper->GetPosition(), {Float(1), Float(2), Float(3)}, Float(4), Float(5), Float(6)) ? 1 : -1;
}

// QUARRY: the other player's dozer copy pushes our rocks and bombs here (a physical car in our world), and the script counts
// them where they lie. "Rockfall" (stage 5) takes a rock into its pit only within 30 m of its player (50 for two of them:
// IS_NUMBER_GREATER_THAN_FLOAT_LVAR 30/50 > 86@, the rock at 70@..72@): within that of the other player too. "Sabotage"
// (stage 7) blows a bomb pushed to safety once both its player and its dozer are 21 m from it (IS_FLOAT_LVAR_GREATER_THAN_NUMBER
// 86@ 21, 87@ 21; the bomb at 67@..69@): not while the other player is that near. The literal is the command's
// ScriptParams[0], the variable is read in place. (DE locals = 1.0's +8: stage 42 was 34, rock 70 was 62, bomb 67 was 59.)
constexpr int kQuarryStage = 42, kRock = 70, kBomb = 67;
float LocalF(int n) { return Ref<float>(DE(CTheScripts_LocalVariablesForCurrentMission) + (uintptr_t)n * 4); }
int Quarry(uint16_t op, CPed* helper) {
    int stage = Local(kQuarryStage);
    if (op == 0x0023 && stage == 5 && (Float(0) == 30.0f || Float(0) == 50.0f))
        return (helper->GetPosition() - CVector{LocalF(kRock), LocalF(kRock + 1), LocalF(kRock + 2)}).Length() < Float(0) ? 1 : -1;
    if (op == 0x0021 && stage == 7 && Float(0) == 21.0f)
        return (helper->GetPosition() - CVector{LocalF(kBomb), LocalF(kBomb + 1), LocalF(kBomb + 2)}).Length() < 21.0f ? 0 : -1;
    return -1;
}

// PIMP: a girl is picked up by its player's car (47@, the one it sat in at the start; 1.0 40@): within 7 m of her
// (LOCATE_CHAR_IN_CAR_CHAR_2D $PLAYER girl 7), stopped, she gets in (TASK_ENTER_CAR_AS_PASSENGER girl 47@), and her run to
// the client goes on with that car and its player in it (IS_CHAR_IN_CAR $PLAYER 47@: out of it 20 s ends the job; the
// locates of $PLAYER by her and the client). The other player's car at her first is that car for her run: 47@ is its copy
// here, and those checks of our player are its player's (29.10: "напарник не может подобрать"). The next girl our car
// picks up gives 47@ back. Its zone checks (where the clients come) stay our player's. (DE: the girls are 42(44@,2), 1.0 35/37.)
constexpr int kPimpCar = 47, kPimpGirls = 42, kPimpGirl = 44;
int g_pimpOwn = -1;  // our player's own car of the job: 47@ as it began
int Pimp(uint16_t op, CPlayerPed* me, CPed* helper) {
    if (Int(0) != GetPedRef(me)) return -1;
    int32_t& car = LocalRef(kPimpCar);
    CVehicle* ours = CarOf(me);
    if (g_pimpOwn < 0 && ours && GetVehicleRef(ours) == car) g_pimpOwn = car;
    CVehicle* theirs = CarOf(helper);
    if (theirs && theirs->Driver() != helper) theirs = nullptr;  // its own wheel only
    bool swapped = theirs && car == GetVehicleRef(theirs);
    if (op == 0x00F4) {  // LOCATE_CHAR_IN_CAR_CHAR_2D $PLAYER who x y
        CPed* who = GetPed(Int(1));
        if (!who) return -1;
        CVector at = who->GetPosition();
        bool girl = Float(2) == 7.0f && Int(1) == Local(kPimpGirls + Local(kPimpGirl));
        bool oursNear = ours && Within(ours->GetPosition(), at, Float(2), Float(3), 0.0f);
        bool theirsNear = theirs && Within(theirs->GetPosition(), at, Float(2), Float(3), 0.0f);
        if (girl) {  // whose car takes her: ours first
            if (oursNear && g_pimpOwn >= 0 && ours == GetVehicle(g_pimpOwn) && car != g_pimpOwn) {
                car = g_pimpOwn;
                LOGI("Joint pimp job: our car picks the girl up");
            } else if (!oursNear && theirsNear && !swapped) {
                car = GetVehicleRef(theirs);
                LOGI("Joint pimp job: the other player's car picks the girl up");
                return 1;
            }
        }
        if (car == g_pimpOwn || !swapped) return -1;
        return theirsNear ? 1 : 0;
    }
    if (!swapped) return -1;
    if (op == 0x00DB && Int(1) == car) return 1;  // IS_CHAR_IN_CAR $PLAYER 47@: its player at its wheel (theirs above)
    if (op == 0x00F2 || op == 0x0104) {  // LOCATE_CHAR_ANY_MEANS_CHAR_2D/3D $PLAYER who: by its player
        CPed* who = GetPed(Int(1));
        if (!who) return -1;
        return Within(theirs->GetPosition(), who->GetPosition(), Float(2), Float(3), op == 0x0104 ? Float(4) : 0.0f) ? 1 : 0;
    }
    return -1;
}

// ---------------------------------------------------------------- burglary for two
// BURGJB lets its player into the burglary houses (ENABLE_BURGLARY_HOUSES), the game itself lifts their things
// (CPlayerInfo::FindObjectToSteal) and takes one out through the door with its carrier (CEntryExit::
// ProcessStealableObjects). The script counts the thing its player puts down 6 m behind the van (GET_OFFSET_FROM_CAR_IN_
// WORLD_COORDS 58@ 0 -6 0, within 3.5 x 3.5 x 2) with the enter button, and deletes it once let go (5 s at most).
constexpr int kBurglarVan = 609;  // BOXBURG: the job starts in it
// BURGJB's locals (1.0 +8): the things in the van (56@), its noise heap (49@, a float), its player in a house (100@), the
// residents woke (106@)
constexpr int kVanThings = 56, kNoiseHeap = 49, kInHouse = 100, kWoke = 106;
// its noise meter ($26864, 'BURG25': the residents' brains, BURGLAR, wake at 100) and a resident up ($12852: one phoned
// the police or armed itself)
constexpr uint32_t kNoiseMeter = 26864, kResidentUp = 12852;
bool g_houses = false;  // the burglary houses are open here for the joint burglary
bool g_atVan = false;   // a thing in hand at the van's back
int g_stashed = -1;     // the thing put down there: into the van once let go
uint64_t g_stashedMs = 0;

// what a ped carries (CTaskSimpleHoldEntity, or its pick up or put down: the entity at +0x10 of the task, as Objects.cpp
// reads it); the task's type tells hold (307), pick up (308) or put down (309)
constexpr uint32_t kLiftable = 0x2000;
CEntity* HeldBy(CPed* ped, int* typeOut = nullptr) {
    void* intel = ped && de::Has(Id::CTaskManager_FindActiveTaskByType) ? ped->Intelligence() : nullptr;
    if (!intel) return nullptr;
    for (int type : {307, 308, 309})
        if (void* t = Call<void*>(DE(CTaskManager_FindActiveTaskByType), (void*)((uint8_t*)intel + 8), type)) {
            if (typeOut) *typeOut = type;
            return Field<CEntity*>(t, 0x10);
        }
    return nullptr;
}
uint32_t& ObjectFlags(CEntity* o) { return Field<uint32_t>(o, 0x1BC); }  // DE: CObject flags (1.0 +0x140), bIsLiftable 0x2000

bool OwnBurglary() {
    void* s = RunningMission();
    return s && Named(s, "burgjb");
}

CVehicle* VanNear(const CVector& at) {
    CVehicle* best = nullptr;
    float bestDist = 20.0f;
    CPoolHeader* pool = VehiclePool();
    for (int i = 0; pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        if (float d = (v->GetPosition() - at).Length(); v->ModelIndex() == kBurglarVan && d < bestDist) bestDist = d, best = v;
    }
    return best;
}

// who joined: a thing in hand put down at the van's back, as BURGJB takes it of its player. True: into the van now.
// DE has no pad state to read the enter button from (PORTING.md §5): its press is the hold task (307) turning into the put
// down (309), as Objects.cpp sees the partner's.
CEntity* g_lastHeld = nullptr;
int g_lastHoldType = 0;
bool StashAtVan(CPlayerPed* me) {
    int type = 0;
    CEntity* held = HeldBy(me, &type);
    bool pressed = held && held == g_lastHeld && type == 309 && g_lastHoldType == 307;
    g_lastHeld = held, g_lastHoldType = type;
    if (me->InVehicle() || !held || !held->IsObject() || !(ObjectFlags(held) & kLiftable)) return false;
    CVehicle* van = VanNear(me->GetPosition());
    CMatrix* m = van ? van->Matrix() : nullptr;
    if (!m || !Within(me->GetPosition(), van->GetPosition() - m->forward * 6.0f, 3.5f, 3.5f, 2.0f)) return false;
    g_atVan = true;
    if (g_stashed != -1 || !pressed) return false;
    g_stashed = GetObjectRef((CObject*)held);
    g_stashedMs = NowMs();
    LOGI("Joint burglary: our thing (model %d) into the van", held->ModelIndex());
    return true;
}

// A house is furnished from a seed of its place (srand in Interior_c::Init), the same in both games. Each stealable thing
// has a record (the interior manager's m_Objects[32]: entity, model, interior, place, stolen), and a house furnished
// again leaves a stolen one out (Interior_c::PlaceObject). A thing one player lifts goes from the other's house as well:
// hidden, no collision, not liftable, its record stolen. Not deleted: the interior deletes its furniture as its player
// leaves (Interior_c::Unfurnish), and a second delete crashes.
// DE: the count is the row InteriorManager_c::m_ObjectCount, the records follow it, 0x20 each (1.0 0x1C): entity* +0,
// model i32 +8, interior id +0xC, place +0x10, stolen u8 +0x1C (docs/de/map_s5a.tsv).
bool HasThings() { return de::Has(Id::InteriorManager_c_m_ObjectCount); }
uint8_t* Thing(int i) { return (uint8_t*)(DE(InteriorManager_c_m_ObjectCount) + 4 + (uintptr_t)i * 0x20); }
int ThingCount() { return HasThings() ? std::clamp(Ref<int32_t>(DE(InteriorManager_c_m_ObjectCount)), 0, 32) : 0; }
int ThingModel(int i) { return *(int32_t*)(Thing(i) + 8); }
CVector ThingPlace(int i) { return *(CVector*)(Thing(i) + 0x10); }
// its object while it is there: the record keeps the pointer of a house left (deleted since)
CObject* ThingObject(int i) {
    auto* o = *(CObject**)Thing(i);
    return o && IsObjectValid(o) && o->ModelIndex() == ThingModel(i) ? o : nullptr;
}
struct Gone {
    int model;
    CVector at;
};
std::vector<Gone> g_gone;       // what the other player lifted: out of our houses too, as they are furnished
CEntity* g_liftTold = nullptr;  // the last thing of ours told about

void HideGone(CPlayerPed* me) {
    CEntity* mine = HeldBy(me);
    for (const Gone& g : g_gone)
        for (int i = 0; i < ThingCount(); ++i) {
            if (ThingModel(i) != g.model || (ThingPlace(i) - g.at).Length() > 0.05f) continue;
            Thing(i)[0x1C] = 1;  // stolen: a house furnished again leaves it out
            CObject* o = ThingObject(i);
            if (!o || (CEntity*)o == mine || !(ObjectFlags(o) & kLiftable)) continue;
            o->Flags() &= ~(0x80u | 1u);  // CEntity: m_bIsVisible, m_bUsesCollision
            ObjectFlags(o) &= ~kLiftable;
            LOGI("Joint burglary: a thing (model %d) the other player lifted is gone here too", g.model);
        }
}

// a thing of a house we hold, up from its place (not only walked to)
bool Lifted(CPlayerPed* me, Tell& t) {
    CEntity* held = HeldBy(me);
    if (!held) g_liftTold = nullptr;  // its place may hold the next thing
    if (!held || held == g_liftTold) return false;
    for (int i = 0; i < ThingCount(); ++i) {
        if ((CEntity*)ThingObject(i) != held) continue;
        CVector at = ThingPlace(i);
        if ((held->GetPosition() - at).Length() < 0.3f) return false;
        g_liftTold = held;
        t.taken = true, t.model = ThingModel(i), t.x = at.x, t.y = at.y, t.z = at.z;
        return true;
    }
    return false;
}

// The residents' brains (BURGLAR) wake at a full meter or when one is shot at or hurt, and then phone the police or
// fight (a resident up). Who joined keeps BURGJB's meter of its own player here: the sound level where it stands, x1.6,
// what is over 20 heaps up, 1% fades a frame. Full for 0.2 s or a resident up: woken, 10 s to get out of the house, then
// 3 stars; out of the house in time, nothing. The owner's own is BURGJB's.
float g_noise = 0.0f;
uint64_t g_fullMs = 0;     // the meter full since then
uint64_t g_wokeMs = 0;     // the residents woke for us then
int g_left = -1;           // the seconds to get out last shown
bool g_meterShown = false;
bool g_ownerWoke = false;  // owner: its residents' waking told

bool HasText(const char* key) {
    if (!de::Has(Id::CText_Get)) return false;
    const GxtChar* t = Call<const GxtChar*>(DE(CText_Get), (void*)nullptr, key);  // the BURGLAR table (is the key in it)
    return t && *t;
}
void Print(const char* key, int ms) {
    if (HasText(key)) Cmd(0x00BB).S8(key).I(ms).I(1).Run();  // PRINT
}
void ShowMeter(bool on) {  // added again when the owner's counters came over it
    if (on || g_meterShown) ShowOwnCounter(kNoiseMeter, "BURG25", on);
    g_meterShown = on;
}
void QuietDown() {  // out of the house, or no burglary: as BURGJB, all over
    ShowMeter(false);
    if (g_noise > 0.0f || g_wokeMs || g_fullMs) Global(kNoiseMeter) = 0, Global(kResidentUp) = 0;
    g_noise = 0.0f, g_fullMs = 0, g_wokeMs = 0, g_left = -1;
}

bool Noise(CPlayerPed* me) {
    int residents = 0;
    Cmd(0x0926).I(23).Out(&residents).Run();  // GET_NUMBER_OF_INSTANCES_OF_STREAMED_SCRIPT: the BURGLAR brains
    if (me->AreaCode() == 0 || residents <= 0 || !Cmd(0x0867).I(0).Run()) {  // IS_PROCEDURAL_INTERIOR_ACTIVE
        QuietDown();
        return false;
    }
    uint64_t now = NowMs();
    if (g_wokeMs) {
        int left = 10 - (int)((now - g_wokeMs) / 1000);
        if (left == g_left || left < 0) return false;
        g_left = left;
        if (left == 0) {
            if (!Cmd(0x010F).I(0).I(4).Run()) Cmd(0x010E).I(0).I(3).Run();  // IS_WANTED_LEVEL_GREATER, ALTER_WANTED_LEVEL_NO_DROP
            Print("BURG60", 5000);
        } else if (const char* key = left > 1 ? "BURG58" : "BURG59"; HasText(key)) {
            Cmd(0x01E4).S8(key).I(left).I(1000).I(1).Run();  // PRINT_WITH_NUMBER
        }
        return false;
    }
    ShowMeter(true);
    float level = 0.0f;
    CVector p = me->GetPosition();
    Cmd(0x0855).I(-1).F(p.x).F(p.y).F(p.z).Out(&level).Run();  // GET_SOUND_LEVEL_AT_COORDS
    level = std::isfinite(level) ? level * 1.6f : 0.0f;
    if (level > 20.0f) g_noise += level - 20.0f;
    g_noise = std::min(g_noise * 0.99f, 1000.0f);
    int32_t& meter = Global(kNoiseMeter);
    meter = std::clamp((int)g_noise, 0, 100);
    g_fullMs = meter >= 100 ? (g_fullMs ? g_fullMs : now) : 0;
    if ((!g_fullMs || now - g_fullMs <= 200) && Global(kResidentUp) != 1) return false;
    g_wokeMs = now, g_left = -1;  // the brains heard it: BURGJB clears its meter then
    g_noise = 0.0f, meter = 0;
    ShowMeter(false);
    Print("BURG55", 5000);
    LOGI("Joint burglary: the residents woke for us");
    return true;
}

// owner: its residents woke (106@, or a resident up) while its player is in a house; told once
bool OwnerWoke() {
    bool woke = OwnBurglary() && Local(kInHouse) == 1 && (Local(kWoke) == 1 || Global(kResidentUp) == 1);
    bool tell = woke && !g_ownerWoke;
    g_ownerWoke = woke;
    return tell;
}

// ---------------------------------------------------------------- the shooting range for two
// SHRANGE puts its player in the middle booth of its range (lane 1) between two rivals and counts each lane's broken
// target parts ($38104: 8 a lane, a frame and its 7 parts), whoever broke them: the lane first to break 3 targets wins
// rounds 1 and 2. Round 3's one target takes the shots of all three, and its new broken parts go to whoever
// IS_CHAR_SHOOTING says fired, a rival asked first. Who joined stands in the owner's booth with the owner's gun and shoots
// its copies of the targets (Props makes them solid there): each hit goes to the owner's game (PropCopyHit), which breaks
// its own part as its player's shot (RangeHit). Its own range ($13136, SHOOT's latch $100) stays off meanwhile: SHOOT
// (main.scm) starts SHRANGE only with both at 0.
constexpr uint32_t kRangeParts = 38104, kRangeStage = 37996, kRangeArea = 38012, kRangeOn = 13136, kShootLatch = 100;
uint64_t g_rangeHitMs = 0;  // owner: the other player broke a part of our middle lane then
bool g_rangeJoined = false;
int g_rangeGun = 0;              // joined: the owner's gun we were given
std::pair<int, int> g_rangeOwn;  // and ours of its slot before it (type, ammo)

int RangeLane(void* o) {  // owner: the lane of a target part of our joint round, -1 none
    void* s = o && SideLeading() && !Helpers().empty() ? RunningMission() : nullptr;
    if (!s || !Named(s, "shrange")) return -1;
    int h = GetObjectRef((CObject*)o);
    for (int i = 0; i < 24; ++i)
        if (Global(kRangeParts + (uint32_t)i * 4) == h) return i / 8;
    return -1;
}

// Round 3 asks IS_CHAR_SHOOTING for a frame's new broken parts of the middle lane: one the other player just broke is
// our player's, not a rival's that fired meanwhile
int RangeShooting(CPlayerPed* me) {
    if (!g_rangeHitMs || NowMs() - g_rangeHitMs > 250) return -1;
    if (Int(0) != GetPedRef(me)) return 0;
    g_rangeHitMs = 0;
    return 1;
}

void GiveGun(int h, int type, int ammo) {
    int model = -1;
    Cmd(0x0781).I(type).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    if (model > 0) LoadModelNow(model);
    Cmd(0x01B2).I(h).I(type).I(ammo).Run();  // GIVE_WEAPON_TO_CHAR
}
// joined: the owner's gun (0: none), ours of that slot back after
void RangeGun(CPlayerPed* me, int gun) {
    if (gun == g_rangeGun) return;
    int h = GetPedRef(me);
    if (g_rangeGun) {
        Cmd(0x0555).I(h).I(g_rangeGun).Run();  // REMOVE_WEAPON_FROM_CHAR
        if (g_rangeOwn.first > 0) GiveGun(h, g_rangeOwn.first, std::max(g_rangeOwn.second, 1));
    }
    g_rangeOwn = {0, 0};
    if (gun) {
        CWeapon was[NUM_WEAPON_SLOTS];
        memcpy(was, me->Weapons(), sizeof was);
        GiveGun(h, gun, 9999);
        Cmd(0x01B9).I(h).I(gun).Run();  // SET_CURRENT_CHAR_WEAPON
        for (int i = 0; i < NUM_WEAPON_SLOTS; ++i)
            if (me->Weapons()[i].type == gun) g_rangeOwn = {was[i].type, was[i].ammoTotal};
    }
    g_rangeGun = gun;
    LOGI("Joint range: gun %d", gun);
}

void RangeJoined(bool on) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || (!on && !g_rangeJoined)) return;
    g_rangeJoined = on;
    Global(kRangeOn) = on;  // SHOOT starts no range of ours
    if (!on) return RangeGun(me, 0);
    Global(kShootLatch) = 1;  // nor as our waiting one's clean-up lowers the range flag (SHOOT drops it in the street)
    if (RangeWaits(RunningMission())) Global(kRangeArea) = -1;  // it ends as when its player walks out
    // the owner's gun while we are in its range's room: pistol, shotgun, Uzi, AK-47 by its level
    const RemotePlayer* rp = Players::Instance().Get(SideLeader());
    bool there = rp && rp->hasState && rp->state.area && me->AreaCode() == rp->state.area;
    int gun = there ? rp->state.weapon : 0;
    if (!there) RangeGun(me, 0);
    else if (gun == 22 || gun == 25 || gun == 28 || gun == 30) RangeGun(me, gun);
}
}  // namespace

bool RangeWaits(void* script) { return script && Named(script, "shrange") && Global(kRangeStage) == 0; }

std::vector<Tell> Update(const std::string& joined, const std::string& owned) {
    RangeJoined(joined == "shrange");
    if (owned != "pimp") g_pimpOwn = -1;  // a job of ours with the other player in it no more
    std::vector<Tell> tell;
    bool burglary = joined == "burgjb", owning = owned == "burgjb";
    if (burglary != g_houses) {
        if (burglary || !OwnBurglary()) Cmd(0x09E6).I(burglary ? 1 : 0).Run();  // ENABLE_BURGLARY_HOUSES (ours keeps them)
        g_houses = burglary;
        LOGI("Burglary houses %s here for the joint burglary", burglary ? "open" : "shut");
    }
    CPlayerPed* me = FindPlayerPed(0);
    if (g_stashed != -1) {
        CObject* o = GetObject(g_stashed);
        if (!o || !me || HeldBy(me) != (CEntity*)o || NowMs() - g_stashedMs > 5000) {
            if (o) Cmd(0x0108).I(g_stashed).Run();  // DELETE_OBJECT: into the van (out of its house by now, as BURGJB's)
            g_stashed = -1;
        }
    }
    g_atVan = false;
    if (!me || (!burglary && !owning)) {
        if (!burglary) QuietDown();
        g_gone.clear(), g_liftTold = nullptr, g_ownerWoke = false, g_lastHeld = nullptr, g_lastHoldType = 0;
        return tell;
    }
    HideGone(me);
    if (Tell t; Lifted(me, t)) tell.push_back(t);
    if (owning ? OwnerWoke() : Noise(me)) {
        Tell t;
        CVector p = me->GetPosition();
        t.alarm = true, t.x = p.x, t.y = p.y, t.z = p.z;
        tell.push_back(t);
    }
    if (burglary && StashAtVan(me)) {
        Tell t;
        t.loot = true;
        tell.push_back(t);
    }
    return tell;
}

std::string LootText(std::string& hint) {
    if (!g_atVan || g_stashed != -1) return "";
    hint = TR("F - положить", "F: put it in");
    return TR("Положить вещь в фургон?", "Put the thing into the van?");
}

int Stashed() {
    if (!OwnBurglary()) return 0;
    int32_t& things = LocalRef(kVanThings);
    things += 1;
    Cmd(0x097A).F(-1000.0f).F(-1000.0f).F(-1000.0f).I(1058).Run();  // REPORT_MISSION_AUDIO_EVENT_AT_POSITION: as BURGJB's
    LOGI("Joint burglary: the other player's thing into our van (%d)", things);
    return things;
}

void Taken(int model, float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || g_gone.size() >= 256) return;
    g_gone.push_back({model, {x, y, z}});
}

void Alarm(float x, float y, float z) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || (me->GetPosition() - CVector{x, y, z}).Length() > 50.0f)
        return;  // another house
    if (OwnBurglary()) {  // its heap full: BURGJB's meter and the brains do the rest
        if (Local(kInHouse) != 1 || Local(kWoke) == 1 || Global(kResidentUp) == 1) return;
        Ref<float>(DE(CTheScripts_LocalVariablesForCurrentMission) + (uintptr_t)kNoiseHeap * 4) = 150.0f;
    } else if (g_houses && !g_wokeMs) {
        g_noise = 150.0f;
    } else {
        return;
    }
    LOGI("Joint burglary: the residents woke for the other player in our house too");
}

uint32_t NoiseVar() { return g_houses ? kNoiseMeter : 0; }

void WorldLoaded() {  // its own weapons: no range gun among them
    g_rangeJoined = false, g_rangeGun = 0, g_rangeOwn = {0, 0};
}

int32_t* BeforeCommand(void* script, uint16_t op, const uint8_t* ip, int32_t& was) {
    if (op != 0x01E9 && op != 0x01EA && op != 0x05CA && op != 0x05E2) return nullptr;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !SideLeading()) return nullptr;
    for (CPed* helper : Helpers()) {
        int32_t* var = nullptr;
        int32_t now = 0;
        if (Named(script, "ambulan") && (var = AmbulanceBefore(op, ip, helper))) now = g_taken[Local(kPatient)];
        else if (Named(script, "copcar") && (var = PoliceBefore(op, ip, me, helper))) now = GetPedRef(helper);
        if (!var) continue;
        was = *var;
        *var = now;
        return var;
    }
    return nullptr;
}

// BURGJB's lockup: it opens with its player within 20 m of it and the van there (LOCATE_CHAR_ANY_MEANS_3D, once in the
// script) and takes the van in with that player at its wheel (LOCATE_CHAR_IN_CAR_3D, once). The other player drove the
// van there and stood before a shut door (28.10).
int Burglary(uint16_t op, CPlayerPed* me, CPed* helper) {
    if ((op != 0x00FE && op != 0x0100) || Int(0) != GetPedRef(me) || (op == 0x0100 && !CarOf(helper))) return -1;
    return Within(helper->GetPosition(), {Float(1), Float(2), Float(3)}, Float(4), Float(5), Float(6)) ? 1 : -1;
}
int AnswerFor(void* script, uint16_t op, CPlayerPed* me, CPed* helper) {
    if (Named(script, "ambulan")) return Ambulance(op, me, helper);
    if (Named(script, "copcar")) return Police(op, me, helper);
    if (Named(script, "firetru")) return Fire(op, me, helper);
    if (Named(script, "stunt")) return Stunt(op, me, helper);
    if (Named(script, "burgjb")) return Burglary(op, me, helper);
    if (Named(script, "kicksta")) return Kickstart(op, me, helper);
    if (Named(script, "blood")) return BloodRing(op, me, helper);
    if (Named(script, "quarry")) return Quarry(op, helper);
    if (Named(script, "shrange")) return op == 0x02E0 ? RangeShooting(me) : -1;
    if (Named(script, "pimp")) return Pimp(op, me, helper);
    return -1;
}

int Answer(void* script, uint16_t op) {
    if (op != 0x0106 && op != 0x00F4 && op != 0x0103 && op != 0x00F2 && op != 0x0202 && op != 0x0205 && op != 0x0100 && op != 0x00FE &&
        op != 0x00DD && op != 0x0021 && op != 0x0023 && op != 0x02E0 && op != 0x00DB && op != 0x0104)
        return -1;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !SideLeading()) return -1;
    int answer = -1;  // yes from any of them, else no from any
    for (CPed* helper : Helpers()) {
        int a = AnswerFor(script, op, me, helper);
        if (a > 0) return a;
        if (a == 0) answer = 0;
    }
    return answer;
}

// ---------------------------------------------------------------- the valet's shift for two
// valet.scm serves one guest's car at a time ($49464; 1.0 $43736): its player at the wheel (GET_DRIVER_OF_CAR ==
// $PLAYER_ACTOR) gets a parking bay, and the car counts stopped within 4 m of it (LOCATE_STOPPED_CAR_3D, the car's own
// check). The other player's copy at that wheel stands for our player: the car is its game's then, our copy of it rests
// where it stops. The shift flag is $13160 (1.0 $7480), set by the main script's VALET trigger.
namespace {
constexpr uint32_t kValetShift = 13160, kValetCar = 49464;
}
bool ValetThread(void* script) { return script && Named(script, "valet"); }
void* ValetShift() {
    for (void* s = Ref<void*>(DE(CTheScripts_pActiveScripts)); s; s = Field<void*>(s, 0x00))
        if (ValetThread(s)) return Global(kValetShift) == 1 ? s : nullptr;
    return nullptr;
}
void ValetAfter(uint16_t op, const uint8_t* ip) {
    if (op != 0x046C && op != 0x0811) return;
    CPlayerPed* me = FindPlayerPed(0);
    int32_t first = 0;
    int32_t* out = game::script::OutVar(game::script::NextArg(ip + 2));  // valet.scm's are globals
    if (!me || !out || !game::script::ArgValue(ip + 2, first)) return;
    for (CPed* helper : Helpers()) {
        // GET_DRIVER_OF_CAR of the guest's car: the other player drives it for us (a "stolen" car otherwise, dropped)
        if (op == 0x046C && first == Global(kValetCar) && *out == GetPedRef(helper)) *out = GetPedRef(me);
        // GET_CAR_CHAR_IS_USING $PLAYER_ACTOR: its valets keep off the car the other player takes too
        else if (op == 0x0811 && first == GetPedRef(me) && *out == -1)
            Cmd(0x0811).I(GetPedRef(helper)).Out(out).Run();
    }
}
// IS_CHAR_IN_CAR and LOCATE_CHAR_ANY_MEANS_CAR_3D of $PLAYER_ACTOR: its clean-up of cars in the way spares the other's
int ValetAnswer(uint16_t op) {
    if (op != 0x00DB && op != 0x0205) return -1;
    CPlayerPed* me = FindPlayerPed(0);
    CVehicle* v = GetVehicle(Int(1));
    if (!me || !v || Int(0) != GetPedRef(me)) return -1;
    for (CPed* helper : Helpers())
        if (op == 0x00DB ? CarOf(helper) == v : Within(helper->GetPosition(), v->GetPosition(), Float(2), Float(3), Float(4))) return 1;
    return -1;
}

}  // namespace coop::jobs

namespace coop {

bool RangeTarget(void* object) { return jobs::RangeLane(object) >= 0; }

void RangeHit(uint8_t from, void* object, float damage, int weapon) {  // the middle lane is our player's
    std::vector<uint8_t> helpers = SideHelpers();
    if (!game::de::Has(game::de::Id::CObject_ObjectDamage) ||
        std::find(helpers.begin(), helpers.end(), from) == helpers.end() || jobs::RangeLane(object) != 1 ||
        !(damage > 0.0f && damage < 1e6f) || weapon > 58)
        return;
    auto* o = (game::CObject*)object;
    bool shown = o->IsVisible();
    game::CVector at = o->GetPosition(), up{0.0f, 0.0f, 1.0f};
    game::Call<void>(DE(CObject_ObjectDamage), o, damage, &at, &up, (game::CEntity*)game::FindPlayerPed(0), weapon);
    if (shown && !o->IsVisible()) jobs::g_rangeHitMs = NowMs();  // broken: round 3 asks who fired
}

bool RangeCopy(uint8_t owner, int model) {
    if (!jobs::g_rangeJoined || owner != SideLeader() || !game::de::Has(game::de::Id::CTheScripts_UsedObjectArray_model)) return false;
    for (int m = 323; m <= 330; ++m)  // TARGET_FRAME..TARGET_HEAD, the script's -323..-330 (CTheScripts::UsedObjectArray, 0x1C each)
        if (model == game::Ref<int32_t>(DE(CTheScripts_UsedObjectArray_model) + (uintptr_t)m * 0x1C)) return true;
    return false;
}

}  // namespace coop
