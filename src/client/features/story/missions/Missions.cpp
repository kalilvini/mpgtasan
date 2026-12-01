// Story missions run only in the host's game; the partner sees what the mission shows (Definitive Edition).
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <mod/amlmod.h>  // aml->HookInline
#endif

#include "features/story/missions/Missions.h"
#include "features/story/contest/Contest.h"
#include "features/story/courier/Courier.h"
#include "features/story/jobs/Jobs.h"
#include "features/story/minigames/Minigames.h"
#include "features/story/mission-rules/MissionRules.h"
#include "features/story/pool/Pool.h"
#include "features/story/race/Race.h"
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
#include "shared/game/Anim.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/chat/Chat.h"
#include "widgets/overlay/Overlay.h"

// The radar's two inlined IsPlayerOnAMission tests (CRadar::Draw3dMarkers, CRadar::DrawCoordBlip) hide the story's start
// points. The partner is on no mission of its own while the host is on one, and its own mission flag gates saves, phone
// calls and mission starts (about 30 readers), so only these two reads learn of the host's mission: a jmp each to a stub
// that repeats the original test with one more reason to hide (coop_radar_hide) and returns to the original code.
// Only rax (dead after the test) and the flags are touched. coop_radar_ref: [0] &OnAMissionFlag, [1] ScriptSpace,
// [2] draw3d: not on a mission, [3] draw3d: hide, [4] coordblip: on a mission, [5] coordblip: not on a mission.
extern "C" {
volatile uint8_t coop_radar_hide = 0;
uintptr_t coop_radar_ref[6] = {};
void coop_radar_stub1();
void coop_radar_stub2();

uintptr_t coop_cmd_ret = 0;
int8_t CoopScriptCommand(void* script, void* handler, int command);
void CoopScriptCommandStub();
}

#ifndef __ANDROID__  // x64 stubs; Android patches these sites with AML inline hooks (OnCommandCall, PatchRadar)
asm(R"(
.text
.p2align 4
.globl coop_radar_stub1
coop_radar_stub1:
    cmpb $0, coop_radar_hide(%rip)
    jne 2f
    movq coop_radar_ref(%rip), %rax
    movl (%rax), %eax
    testl %eax, %eax
    jz 1f
    addq coop_radar_ref+8(%rip), %rax
    cmpl $1, (%rax)
    jne 1f
2:  jmp *coop_radar_ref+24(%rip)
1:  jmp *coop_radar_ref+16(%rip)
.p2align 4
.globl coop_radar_stub2
coop_radar_stub2:
    cmpb $0, coop_radar_hide(%rip)
    jne 2f
    testl %r12d, %r12d
    jz 1f
    movq coop_radar_ref+8(%rip), %rax
    cmpl $1, (%rax,%rdx)
    jne 1f
2:  jmp *coop_radar_ref+32(%rip)
1:  jmp *coop_radar_ref+40(%rip)
.p2align 4
.globl CoopScriptCommandStub
CoopScriptCommandStub:
    # entered by jmp from the game's `call rax`: rsp is 16-aligned here, so only the 32-byte shadow space (no +8)
    subq $32, %rsp
    movl %r8d, %r8d
    movq %rax, %rdx
    movq %rbx, %rcx
    call CoopScriptCommand
    addq $32, %rsp
    movq coop_cmd_ret(%rip), %rdx
    jmp *%rdx
)");
#endif

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;
using game::de::Id;

// ---------------------------------------------------------------- engine
constexpr uintptr_t kScriptName = 0x10, kScriptIp = 0x20, kScriptIsMission = 0x12C;
constexpr uintptr_t kScriptCondResult = 0x115, kScriptLogicalOp = 0x120;
constexpr int kNumTraces = 250;
constexpr uintptr_t kTraceStride = 0x30, kTraceColour = 0, kTracePos = 8, kTraceCounter = 0x14, kTraceSize = 0x1C,
                    kTraceSprite = 0x28, kTraceFlags = 0x29, kTraceKind = 0x2A;
constexpr size_t kOnscreenSize = 0x154;
constexpr int BLIP_CAR = 1, BLIP_CHAR = 2, BLIP_OBJECT = 3, BLIP_COORD = 4;
constexpr size_t kEnexSize = 0x40;  // DE: stride 0x40 (CEntryExitManager_mp_poolEntryExits)

uintptr_t Trace(int i) { return DE(CRadar_ms_RadarTrace) + (uintptr_t)i * kTraceStride; }
uintptr_t Onscreen() { return DE(CUserDisplay_OnscnTimer); }
int32_t MainScriptSize() { return Ref<int32_t>(DE(CTheScripts_MainScriptSize)); }
bool CutsceneRunning() { return Ref<uint8_t>(DE(CCutsceneMgr_ms_running)) != 0; }

bool BlipAlive(int handle) {
    int i = handle & 0xFFFF;
    return i < kNumTraces && (Ref<uint8_t>(Trace(i) + kTraceFlags) & 2) && Ref<uint16_t>(Trace(i) + kTraceCounter) == (uint16_t)(handle >> 16);
}

int16_t EnexIndex(void* enex) {
    auto* pool = Ref<CPoolHeader*>(DE(CEntryExitManager_mp_poolEntryExits));
    if (!pool || !pool->objects || !enex) return -1;
    auto offset = (uintptr_t)enex - (uintptr_t)pool->objects;
    if (offset % kEnexSize != 0) return -1;
    int idx = (int)(offset / kEnexSize);
    return (idx >= 0 && idx < pool->size) ? (int16_t)idx : -1;
}

void* EnexAt(int16_t idx) {
    auto* pool = Ref<CPoolHeader*>(DE(CEntryExitManager_mp_poolEntryExits));
    if (!pool || !pool->objects || idx < 0 || idx >= pool->size) return nullptr;
    if (pool->byteMap && (pool->byteMap[idx] & 0x80)) return nullptr;  // free slot
    return pool->objects + (size_t)idx * kEnexSize;
}

void* FindMissionScript() {
    for (void* s = game::Ref<void*>(DE(CTheScripts_pActiveScripts)); s; s = game::Field<void*>(s, 0x00))
        if (game::Field<uint8_t>(s, kScriptIsMission)) return s;
    return nullptr;
}

const char* const kSideThreads[] = {
    "gym", "trace", "hotr", "kicks", "bloodr", "tri", "psch", "bikes", "bschoo",
    "shoot", "trucks", "quarrys", "trainsl", "psave1", "gfagnt"
};
bool SideThread(const char* name) {
    for (const char* side : kSideThreads)
        if (!strncmp(name, side, 8)) return true;
    return false;
}

char g_launcher[9] = {}, g_flagBy[9] = {};
bool g_saveFlag = false;
bool SideFlag() { return SideThread(g_flagBy) || !_strnicmp(g_flagBy, "valet", 5) || !strncmp(g_flagBy, "mob_ran", 8) || g_saveFlag; }

bool SideMission(void* script) {
    static const char* const kSide[] = {"none", "dual", "shtr", "grav", "otb", "pool2", "lowr", "zero5",
                                        "shrange", "gymls", "gymsf", "gymlv", "truck", "quarry", "boat", "bskool",
                                        "taxiodd", "ambulan", "firetru", "copcar", "burgjb", "freight", "pimp", "blood",
                                        "kicksta", "tria", "bcour", "mtbiker", "stunt"};
    const char* name = Field<char[8]>(script, kScriptName);
    for (const char* side : kSide)
        if (!_strnicmp(name, side, 8)) return true;
    return false;
}

bool HostOnMission() {
    if (void* s = FindMissionScript()) {
        if (!strncmp(Field<char[8]>(s, kScriptName), "noname", 8)) return false;
        return strncmp(Field<char[8]>(s, kScriptName), "buypro1", 8) && !SideMission(s) && !SideThread(g_launcher);
    }
    return core::IsOnMission() && !SideFlag();
}

uint64_t g_inheritedFlagMs = 0;
int32_t& MissionFlag() { return Ref<int32_t>(DE(CTheScripts_ScriptSpace) + (uintptr_t)Ref<int32_t>(DE(CTheScripts_OnAMissionFlag))); }
void HealInheritedFlag() {
    if (!g_inheritedFlagMs) return;
    if (!core::IsOnMission() || FindMissionScript()) {
        g_inheritedFlagMs = 0;
    } else if (NowMs() - g_inheritedFlagMs > 60000) {
        MissionFlag() = 0;
        g_inheritedFlagMs = 0;
        LOGW("The loaded world kept the mission flag up with no script holding it: lowered");
    }
}

// ---------------------------------------------------------------- shared side activities
enum : uint8_t { SIDE_OFFER = 1, SIDE_ACCEPT = 2, SIDE_DECLINE = 3, SIDE_END = 4, SIDE_LEAVE = 5, SIDE_PAY = 6, SIDE_DROP = 7,
                 SIDE_RESYNC = 8, SIDE_LOOT = 9, SIDE_TAKEN = 10, SIDE_ALARM = 11, SIDE_LEADS = 12 };
bool SideJob(const std::string& name) {
    static const char* const kJobs[] = {"taxiodd", "ambulan", "firetru", "copcar", "pimp",   "freight", "bcour",   "mtbiker",
                                        "stunt",   "cprace",  "burgjb",  "truck",  "tria",   "kicksta", "blood",   "quarry",
                                        "valet",   "shrange"};
    for (const char* j : kJobs)
        if (!_stricmp(name.c_str(), j)) return true;
    return false;
}
bool StadiumJob(const std::string& name) { return name == "kicksta" || name == "blood" || name == "cprace"; }

struct JobNames {
    const char *to, *of;
};
JobNames NamesOf(const std::string& name) {
    auto is = [&](const char* s) { return !_stricmp(name.c_str(), s); };
    if (is("taxiodd")) return {TR("совместное задание в такси", "a joint taxi job"), TR("совместного задания в такси", "the joint taxi job")};
    if (is("ambulan")) return {TR("совместное задание скорой", "a joint paramedic job"), TR("совместного задания скорой", "the joint paramedic job")};
    if (is("firetru")) return {TR("совместное задание пожарного", "a joint firefighter job"), TR("совместного задания пожарного", "the joint firefighter job")};
    if (is("copcar")) return {TR("совместное задание полиции", "a joint vigilante job"), TR("совместного задания полиции", "the joint vigilante job")};
    if (is("pimp")) return {TR("совместное задание сутенёра", "a joint pimp job"), TR("совместного задания сутенёра", "the joint pimp job")};
    if (is("freight")) return {TR("совместное задание на поезде", "a joint freight train job"), TR("совместного задания на поезде", "the joint freight train job")};
    if (is("bcour")) return {TR("совместную доставку", "a joint courier job"), TR("совместной доставки", "the joint courier job")};
    if (is("mtbiker")) return {TR("совместный заезд на Чилиад", "a joint Mount Chiliad ride"), TR("совместного заезда на Чилиад", "the joint Mount Chiliad ride")};
    if (is("stunt")) return {TR("совместные трюки", "joint stunts"), TR("совместных трюков", "the joint stunts")};
    if (is("burgjb")) return {TR("совместное ограбление", "a joint burglary"), TR("совместного ограбления", "the joint burglary")};
    if (is("truck")) return {TR("совместную грузоперевозку", "a joint trucking job"), TR("совместной грузоперевозки", "the joint trucking job")};
    if (is("tria")) return {TR("совместный триатлон", "a joint triathlon"), TR("совместного триатлона", "the joint triathlon")};
    if (is("kicksta")) return {TR("совместный Kickstart", "a joint Kickstart"), TR("совместного Kickstart", "the joint Kickstart")};
    if (is("blood")) return {TR("совместный Blood Ring", "a joint Blood Ring"), TR("совместного Blood Ring", "the joint Blood Ring")};
    if (is("quarry")) return {TR("совместную работу в карьере", "a joint quarry job"), TR("совместной работы в карьере", "the joint quarry job")};
    if (is("valet")) return {TR("совместную смену парковщика", "a joint valet shift"), TR("совместной смены парковщика", "the joint valet shift")};
    if (is("shrange")) return {TR("совместную стрельбу в тире", "a joint shooting range round"), TR("совместной стрельбы в тире", "the joint shooting range round")};
    return {TR("совместную гонку", "a joint race"), TR("совместной гонки", "the joint race")};
}
std::string JobTo(const std::string& name) { return SideJob(name) ? NamesOf(name).to : name; }
std::string JobOf(const std::string& name) { return SideJob(name) ? NamesOf(name).of : name; }

const char* JoinerHint(const std::string& name) {
    if (name == "taxiodd")
        return TR("Рядом с игроком %s у вас будет своё такси, и подработка в нём начнётся сама. Ваши пассажиры появятся, когда вы "
                  "отъедете подальше. Деньги за всех пассажиров получаете оба.",
                  "You get a taxi of your own next to %s, and its job starts by itself. Your fares turn up once you drive a bit "
                  "farther off. You both get the money for every fare.");
    if (name == "ambulan")
        return TR("Рядом с игроком %s у вас будет своя скорая. Больные садятся к любому из вас: остановитесь рядом с больным и "
                  "отвезите его в больницу.",
                  "You get an ambulance of your own next to %s. The patients get into either one: stop next to a patient and take "
                  "them to hospital.");
    if (name == "firetru")
        return TR("Рядом с игроком %s у вас будет своя пожарная машина. Тушите огонь вместе: потушенное вами засчитывается.",
                  "You get a fire truck of your own next to %s. Put out the fires together: the ones you put out count.");
    if (name == "copcar")
        return TR("Рядом с игроком %s у вас будет своя полицейская машина. Ловите преступников вместе: убитые вами засчитываются.",
                  "You get a police car of your own next to %s. Hunt the criminals together: the ones you kill count.");
    if (name == "burgjb")
        return TR("Дома для ограбления открыты и для вас. Выносите вещи и кладите их у задних дверей фургона игрока %s (F): они "
                  "засчитываются в общую добычу.",
                  "The burglary houses are open to you too. Carry things out and put them down at the back of %s's van (F): they "
                  "count for the loot of both.");
    if (name == "kicksta")
        return TR("Вы окажетесь на стадионе рядом с игроком %s, и у вас будет свой мотоцикл. Короны, которые берёте вы, идут в общий счёт.",
                  "You get to the stadium next to %s, on a bike of your own. The coronas you take count for the score of both.");
    if (name == "blood")
        return TR("Вы окажетесь на арене рядом с игроком %s в такой же машине. Контрольные точки, до которых доезжаете вы, тоже "
                  "добавляют время.",
                  "You get to the arena next to %s in a car like theirs. The checkpoints you reach add time too.");
    if (name == "quarry")
        return TR("Когда игрок %s сядет в бульдозер или самосвал, рядом с вами появится такой же. Засчитываются камни и бомбы, "
                  "которые вы столкнёте бульдозером, и ваши удары по самосвалу подрывников. Самосвал с грузом не задевайте: груз "
                  "упадёт или взорвётся.",
                  "Once %s gets into the bulldozer or the dumper, you get one like it. The rocks and bombs you push with your "
                  "bulldozer count, and so do your rams on the bombers' dumper. Keep clear of the loaded dumper: its load falls off "
                  "or blows up.");
    if (name == "valet")
        return TR("Машину гостя может отогнать любой из вас: остановите её на отмеченном месте, и она засчитается в смену игрока "
                  "%s. Деньги за смену получаете оба.",
                  "Either of you can park the guest's car: stop it on the marked bay, and it counts for %s's shift. You both get "
                  "the shift's money.");
    if (name == "shrange")
        return TR("Вы встанете в кабинку тира рядом с игроком %s и получите то же оружие. Стреляйте по мишеням прямо перед "
                  "кабинкой: ваши попадания идут в общий счёт.",
                  "You stand in the range booth next to %s with the same gun. Shoot the targets right in front of the booth: "
                  "your hits count for both of you.");
    return nullptr;
}
const char* CallerHint(const std::string& name) {
    if (name == "burgjb") return TR("%s тоже выносит вещи из домов и кладёт их в ваш фургон.", "%s carries things out of the houses into your van too.");
    if (name == "taxiodd") return TR("%s получает своё такси и возит своих пассажиров: деньги за всех пассажиров получаете оба.", "%s gets their own taxi and drives their own fares: you both get the money for every fare.");
    if (name == "ambulan") return TR("%s получает свою скорую: больные садятся к любому из вас.", "%s gets their own ambulance: the patients get into either one.");
    if (name == "firetru") return TR("%s получает свою пожарную машину и тушит огонь вместе с вами.", "%s gets their own fire truck and puts out the fires with you.");
    if (name == "copcar") return TR("%s получает свою полицейскую машину и ловит преступников вместе с вами.", "%s gets their own police car and hunts the criminals with you.");
    if (name == "kicksta") return TR("%s получает свой мотоцикл и тоже собирает короны в ваш счёт.", "%s gets a bike of their own and takes coronas for your score too.");
    if (name == "blood") return TR("%s получает такую же машину и тоже добавляет вам время на контрольных точках.", "%s gets a car like yours and adds time at the checkpoints too.");
    if (name == "quarry") return TR("%s получает такой же бульдозер или самосвал и толкает камни и бомбы вместе с вами.", "%s gets a bulldozer or a dumper like yours and pushes the rocks and bombs with you.");
    if (name == "valet") return TR("%s тоже отгоняет машины гостей: они засчитываются в вашу смену. Не уходите от отеля, иначе смена закончится.", "%s parks the guests' cars too: they count for your shift. Do not leave the hotel, or the shift ends.");
    if (name == "shrange") return TR("%s стреляет рядом с вами по вашим мишеням, и попадания идут в общий счёт.", "%s shoots at your targets next to you, and the hits count for both of you.");
    return nullptr;
}

struct Side {
    std::string name;
    uint64_t offerUntil = 0;
    bool offered = false;
    int32_t moneyAtStart = 0;
    int32_t paid = 0;
    std::vector<uint8_t> with;  // who joined ours
    bool hostLeads = false;     // the host's marks and texts are of a joint side activity (partner: not ours unless we joined)
    bool leadsSent = false;     // host: it said so
    uint8_t owner = 0xFF;
    std::string joined;
    uint8_t inviteFrom = 0xFF;
    std::string inviteName;
    uint64_t inviteUntil = 0;
    uint64_t boardUntil = 0, boardTryMs = 0;
    bool parallel = false;
    int32_t received = 0;
    uint64_t taxiAt = 0;
} g_side;
bool SideOwning() { return !g_side.with.empty(); }
bool SideHelps(uint8_t id) { return std::find(g_side.with.begin(), g_side.with.end(), id) != g_side.with.end(); }
bool SideJoined() { return g_side.owner != 0xFF; }
bool JointValet(void* script) { return Net().Online() && SideOwning() && g_side.name == "valet" && jobs::ValetThread(script); }

enum : uint8_t { AREA_LOCATE = 0, AREA_SPHERE = 1, AREA_CORONA = 2 };
struct Area {
    float x1, y1, x2, y2, z;
};
struct Shown {
    uint64_t id;
    uint8_t kind;
    Area area;
    uint64_t seenMs;
};
std::map<uint64_t, Shown> g_areas;
std::vector<Shown> g_partnerAreas;
uint64_t g_partnerAreasMs = 0;

void NoteCorona() {
    const auto* p = (const float*)DE(CTheScripts_ScriptParams);
    const auto* n = (const int32_t*)p;
    uint32_t id = 0x20000000u | ((uint32_t)(int)(p[0] * 4.0f) & 0x3FFFu) << 14 | ((uint32_t)(int)(p[1] * 4.0f) & 0x3FFFu);
    g_areas[id] = {id, AREA_CORONA, {p[0], p[1], p[3], (float)((n[6] & 0xFF) << 16 | (n[7] & 0xFF) << 8 | (n[8] & 0xFF)), p[2]}, NowMs()};
}

bool MissionSource(uint8_t from) {
    return (from == Net().HostId() && !Net().IsHost() && !g_side.hostLeads) || (SideJoined() && !g_side.parallel && from == g_side.owner) ||
           pool::TextsFrom(from);
}

void SendSide(uint8_t op, uint8_t to, const std::string& name = "", int32_t money = 0) {
    Writer w(proto::G_SIDE);
    w.U8(op);
    w.U8(to);
    w.Str(name, 8);
    w.I32(money);
    Net().Send(proto::CH_RELIABLE, w);
}

// ---------------------------------------------------------------- partner triggers
bool g_waitSent = false, g_hostWaits = false;
// the same at a marker of the mission itself (ObjectiveAnswer): host, the marker it holds and since when; partner
struct GoalWait {
    CVector at;
    uint64_t since = 0, seenMs = 0, heldMs = 0;
} g_goalWait;
bool g_goalWaitSent = false;
bool g_hostWaitsGoal = false;  // partner
Area g_waitArea{};


std::string PartnerWaitText() {
    return Format(TR("%s ждёт вас у маркера миссии", "%s is waiting for you at the mission marker"), Net().PeerName(Net().HostId()).c_str());
}

// goal: the wait at a marker of the mission itself (ObjectiveAnswer), not at a mission's start point (g_waitSent)
void SendWait(bool waiting, bool goal = false) {
    if (!goal) {
        if (waiting == g_waitSent && !waiting) return;
        g_waitSent = waiting;
    }
    Writer w(proto::G_MISSION_WAIT);
    w.U8(waiting ? 1 : 0);
    for (float f : {g_waitArea.x1, g_waitArea.y1, g_waitArea.x2, g_waitArea.y2, g_waitArea.z}) w.F32(f);
    w.I8(0);
    w.U8(goal ? 1 : 0);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Mission wait %s sent%s", waiting ? "started" : "cleared", goal ? " (at the mission's marker)" : "");
}

using CanStartFn = bool (*)(void*);
using StartScriptFn = int (*)(int);
using ScriptProcessFn = void (*)(void*);
CanStartFn g_origCanStart = nullptr;
StartScriptFn g_origStartScript = nullptr;
ScriptProcessFn g_origScriptProcess = nullptr;

void* g_currentScript = nullptr;

bool HookCanPlayerStartMission(void* ped) {
    if (!Net().Online()) return g_origCanStart(ped);
    if (!Net().IsHost()) {
        // DE's CEntryExit::TransitionStarted asks too, outside any script: no entrance let the partner in or out
        if (!g_currentScript) return g_origCanStart(ped);
        if (!Field<uint8_t>(g_currentScript, kScriptIsMission)) return false;
        return g_origCanStart(ped);
    }
    return g_origCanStart(ped);
}

int HookStartNewScript(int index) {
    return g_origStartScript(index);
}

// ---------------------------------------------------------------- screen, markers, CLEAR_AREA, radar
enum : uint8_t { SCREEN_FADE = 1, SCREEN_WIDE };
bool g_weFaded = false, g_weWide = false;
bool g_hostFadeOut = false, g_hostWide = false;
bool g_weFroze = false;

using GroupFn = char (*)(void*, int);
GroupFn g_origGroup3 = nullptr, g_origGroup6 = nullptr;
const int32_t* ScriptParams() { return (const int32_t*)DE(CTheScripts_ScriptParams); }

void SendScreen(uint8_t kind, int32_t a, int32_t b) {
    if (!HostReplicating()) return;
    Writer w(proto::G_FADE);
    w.U8(kind);
    w.I32(a);
    w.I32(b);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Script %s %d %d sent", kind == SCREEN_FADE ? "fade" : "widescreen", a, b);
}

char HookGroup3(void* script, int op) {
    char r = g_origGroup3(script, op);
    if (op == 0x016A) {  // DO_FADE: ms, 0 out / 1 in
        g_hostFadeOut = ScriptParams()[1] == 0;
        SendScreen(SCREEN_FADE, ScriptParams()[0], ScriptParams()[1]);
    }
    return r;
}

char HookGroup6(void* script, int op) {
    char r = g_origGroup6(script, op);
    if (op == 0x02A3) {  // SWITCH_WIDESCREEN_BORDERS
        g_hostWide = ScriptParams()[0] != 0;
        SendScreen(SCREEN_WIDE, g_hostWide, 0);
    }
    return r;
}

void FreezeForScene(bool on) {
    if (on == g_weFroze) return;
    g_weFroze = on;
    Cmd(0x01B4).I(0).I(on ? 0 : 1).Run();  // SET_PLAYER_CONTROL
    LOGI(on ? "The host's mission plays a scene: our control taken" : "The host's scene is over: our control back");
}

void HandleScreen(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    int32_t a = r.I32(), b = r.I32();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    if (kind == SCREEN_FADE) {
        Cmd(0x016A).I(std::clamp(a, 0, 10000)).I(b != 0).Run();  // DO_FADE
        g_weFaded = b == 0;
    } else if (kind == SCREEN_WIDE) {
        Cmd(0x02A3).I(a != 0).Run();  // SWITCH_WIDESCREEN_BORDERS
        g_weWide = a != 0;
    } else {
        return;
    }
    LOGI("Host script %s %d %d replayed", kind == SCREEN_FADE ? "fade" : "widescreen", a, b);
}

void RestoreScreen() {
    if (g_weFaded) Cmd(0x016A).I(500).I(1).Run();
    if (g_weWide) Cmd(0x02A3).I(0).Run();
    g_weFaded = g_weWide = false;
    FreezeForScene(false);
}

using ClearAreaFn = void (*)(CVector*, float, uint8_t);
ClearAreaFn g_origClearArea = nullptr;
[[maybe_unused]] size_t g_clearedMirrors = 0;
void HookScriptClearArea(CVector* at, float radius, uint8_t flag) {
    g_origClearArea(at, radius, flag);
    if (!g_currentScript || !Field<uint8_t>(g_currentScript, kScriptIsMission) || !Net().IsHost() || !HostReplicating()) return;
    std::vector<uint16_t> ids = Vehicles::Instance().ClearMirrors(*at, radius);
    if (ids.empty()) return;
    if (ids.size() > 255) ids.resize(255);
    g_clearedMirrors += ids.size();
    Writer w(proto::G_VEH_CLEAR);
    w.U8((uint8_t)ids.size());
    for (uint16_t id : ids) w.U16(id);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("CLEAR_AREA at %.0f %.0f, radius %.0f: %zu cars of the other players cleared", at->x, at->y, radius, ids.size());
}

using HighlightFn = void (*)(uint64_t, float, float, float, float, float);
HighlightFn g_origHighlight = nullptr;
void HookHighlight(uint64_t id, float x1, float y1, float x2, float y2, float z) {
    if (Net().Online() && Net().IsHost()) g_areas[id] = {id, AREA_LOCATE, {x1, y1, x2, y2, z}, NowMs()};
    g_origHighlight(id, x1, y1, x2, y2, z);
}

using PlaceMarkerSetFn = void (*)(uint64_t, uint32_t, CVector*, float, uint8_t, uint8_t, uint8_t, uint8_t, uint64_t, float, uint64_t, uint8_t, uint8_t);
PlaceMarkerSetFn g_origDrawSphere = nullptr;
void HookDrawSphere(uint64_t id, uint32_t type, CVector* pos, float radius, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint64_t pulse,
                    float pulseFraction, uint64_t rotate, uint8_t a12, uint8_t a13) {
    if (Net().Online() && Net().IsHost() && pos) g_areas[id] = {id, AREA_SPHERE, {pos->x, pos->y, radius, 0.0f, pos->z}, NowMs()};
    g_origDrawSphere(id, type, pos, radius, r, g, b, a, pulse, pulseFraction, rotate, a12, a13);
}

#ifdef __ANDROID__
// Android: DRAW_SPHERE inlines PlaceMarkerSet and calls C3dMarkers::PlaceMarker itself (row = that bl); same first args
struct FRotator {
    float pitch, yaw, roll;
};
using PlaceMarkerFn = void* (*)(uint64_t, uint16_t, CVector*, float, uint8_t, uint8_t, uint8_t, uint8_t, uint16_t, float, int16_t, float,
                                float, float, bool, bool, FRotator, bool);
PlaceMarkerFn g_origPlaceMarker = nullptr;
void* HookDrawSpherePlace(uint64_t id, uint16_t type, CVector* pos, float radius, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                          uint16_t pulse, float pulseFraction, int16_t rotate, float nx, float ny, float nz, bool zCheck, bool b2,
                          FRotator rot, bool b3) {
    if (Net().Online() && Net().IsHost() && pos) g_areas[id] = {id, AREA_SPHERE, {pos->x, pos->y, radius, 0.0f, pos->z}, NowMs()};
    return g_origPlaceMarker(id, type, pos, radius, r, g, b, a, pulse, pulseFraction, rotate, nx, ny, nz, zCheck, b2, rot, b3);
}
#endif

void HostSendAreas(bool force = false) {
    uint64_t now = NowMs();
    std::vector<const Shown*> live;
    for (auto it = g_areas.begin(); it != g_areas.end();) {
        if (now - it->second.seenMs > 300) it = g_areas.erase(it);
        else live.push_back(&it++->second);
    }
    size_t n = std::min<size_t>(live.size(), 32);
    Writer w(proto::G_MARKER);
    w.U8((uint8_t)n);
    for (size_t i = 0; i < n; ++i) {
        const Shown& s = *live[i];
        w.U64(s.id);
        w.U8(s.kind);
        for (float f : {s.area.x1, s.area.y1, s.area.x2, s.area.y2, s.area.z}) w.F32(f);
    }
    static std::vector<uint8_t> last;
    static uint64_t repeatedMs = 0;
    if (force || w.Buffer() != last) {
        last = w.Buffer();
        repeatedMs = now;
        Net().Send(proto::CH_RELIABLE, w);
    } else if (n && now - repeatedMs >= 500) {
        repeatedMs = now;
        Net().Send(proto::CH_STATE, w);
    }
}

void HandleMarkers(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    std::vector<Shown> areas;
    for (uint8_t i = 0; i < n && r.Ok(); ++i) {
        Shown s{};
        s.id = r.U64();
        s.kind = r.U8();
        s.area = {r.F32(), r.F32(), r.F32(), r.F32(), r.F32()};
        areas.push_back(s);
    }
    if (!r.Ok() || from != Net().HostId() || Net().IsHost()) return;
    if (areas.size() != g_partnerAreas.size()) LOGD("Host markers: %zu", areas.size());
    g_partnerAreas = std::move(areas);
    g_partnerAreasMs = NowMs();
}

void DrawHostMarkers() {
    if (!flow::InHostWorld()) return;
    if (g_hostWaits && g_origHighlight) g_origHighlight(0x40000002ull, g_waitArea.x1, g_waitArea.y1, g_waitArea.x2, g_waitArea.y2, g_waitArea.z);
    if (NowMs() - g_partnerAreasMs >= 1000) return;
    for (const Shown& s : g_partnerAreas) {
        uint64_t id = s.id ^ 0x40000000ull;
        if (s.kind == AREA_SPHERE) {
            CVector at{s.area.x1, s.area.y1, s.area.z};
            if (g_origDrawSphere) g_origDrawSphere(id, 1, &at, s.area.x2, 255, 0, 0, 228, 2048, 0.1f, 0, 1, 0);
        } else if (s.kind == AREA_CORONA) {
            uint32_t c = (uint32_t)s.area.y2;
            Cmd(0x024F).F(s.area.x1).F(s.area.y1).F(s.area.z).F(s.area.x2).I(0).I(0)
                .I((int)((c >> 16) & 0xFF)).I((int)((c >> 8) & 0xFF)).I((int)(c & 0xFF)).Run();  // DRAW_CORONA
        } else if (g_origHighlight) {
            g_origHighlight(id, s.area.x1, s.area.y1, s.area.x2, s.area.y2, s.area.z);
        }
    }
}
void PlaceMissionMarkers() { DrawHostMarkers(); }

#ifdef __ANDROID__
// Android (missions.inc rows): at the cbz a hidden radar makes the flag nonzero, at the ScriptSpace load the base points
// at a 1, so the game's own `cmp #1; b.eq` hides. Four short (one `b`) inline hooks; registers per site: flag, base.
const uint32_t g_one = 1;
template <int Flag, int Base>
void RadarHide(GlossRegisters* r, PHookHandle) {
    if (!coop_radar_hide) return;
    r->reg[Flag] = 4;                                     // at the cbz
    r->reg[Base] = (uint64_t)(uintptr_t)&g_one - 4;       // at the load: [base + 4] = 1
}
void PatchRadar() {
    uintptr_t r1 = DE(CRadar_Draw3dMarkers_IsPlayerOnAMission), r2 = DE(CRadar_DrawCoordBlip_IsPlayerOnAMission);
    using G = GlossRegisters;
    bool ok = aml->HookInline((void*)r1, &RadarHide<G::X9, G::X10>, true) && aml->HookInline((void*)(r1 + 0xC), &RadarHide<G::X9, G::X10>, true) &&
              aml->HookInline((void*)r2, &RadarHide<G::X8, G::X9>, true) && aml->HookInline((void*)(r2 + 0xC), &RadarHide<G::X8, G::X9>, true);
    if (!ok) LOGE("Missions: radar hooks failed: the partner sees the story's start points during the host's missions");
}
#else
void PatchRadar() {
    uintptr_t r1 = DE(CRadar_Draw3dMarkers_IsPlayerOnAMission), r2 = DE(CRadar_DrawCoordBlip_IsPlayerOnAMission);
    coop_radar_ref[0] = DE(CTheScripts_OnAMissionFlag);
    coop_radar_ref[1] = DE(CTheScripts_ScriptSpace);
    coop_radar_ref[2] = r1 + 0x19;
    coop_radar_ref[3] = r1 + 0x19 + Ref<int32_t>(r1 + 0x15);
    coop_radar_ref[4] = r2 + 0x16;
    coop_radar_ref[5] = r2 + 5 + Ref<int8_t>(r2 + 4);
    mem::Jump(r1, (const void*)&coop_radar_stub1);
    mem::Nop(r1 + 5, 1);
    mem::Jump(r2, (const void*)&coop_radar_stub2);
}
#endif

bool InArea(const Area& a, const CVector& p, float slack) {
    return p.x > std::min(a.x1, a.x2) - slack && p.x < std::max(a.x1, a.x2) + slack &&
           p.y > std::min(a.y1, a.y2) - slack && p.y < std::max(a.y1, a.y2) + slack &&
           (a.z < -50.0f || std::fabs(p.z - a.z) < 3.0f);
}

bool MarkerAt(const CVector& p, Area& out) {
    for (int i = 0; i < kNumTraces; ++i) {
        uintptr_t t = Trace(i);
        if (!(Ref<uint8_t>(t + kTraceFlags) & 2) || ((Ref<uint8_t>(t + kTraceKind) >> 2) & 0xF) != 5) continue;
        int8_t sprite = Ref<int8_t>(t + kTraceSprite);
        if (sprite == 31 || sprite == 32 || sprite == 35) continue;
        CVector c = Ref<CVector>(t + kTracePos);
        if ((c - p).Length2D() < 2.0f && std::fabs(c.z - p.z) < 3.0f) {
            out = {c.x - 1.5f, c.y - 1.5f, c.x + 1.5f, c.y + 1.5f, c.z};
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- race checkpoints and spheres
constexpr uintptr_t kCheckpointStride = 16, kSphereStride = 0x18;
struct Marked {
    uint8_t slot = 0;
    uint16_t type = 0;
    CVector pos, dir;
    float size = 0;
    bool operator==(const Marked& o) const {
        return slot == o.slot && type == o.type && (pos - o.pos).Length() < 0.05f && (dir - o.dir).Length() < 0.05f &&
               std::fabs(size - o.size) < 0.01f;
    }
};
std::vector<Marked> g_sentMarked;
std::map<uint8_t, std::pair<Marked, int>> g_placed;

std::vector<Marked> HostMarked() {
    std::vector<Marked> out;
    for (int i = 0; i < 20; ++i) {
        uintptr_t e = DE(CTheScripts_ScriptCheckpointArray) + (uintptr_t)i * kCheckpointStride;
        auto cp = Ref<uintptr_t>(e + 8);
        if (!Ref<uint8_t>(e) || !cp) continue;
        Marked m;
        m.slot = (uint8_t)i;
        m.type = Ref<uint16_t>(cp);
        if (m.type > 8) continue;
        m.pos = Ref<CVector>(cp + 0x10);
        m.dir = Ref<CVector>(cp + 0x1C);
        m.size = Ref<float>(cp + 0x2C);
        out.push_back(m);
    }
    for (int i = 0; i < 16; ++i) {
        uintptr_t s = DE(CTheScripts_ScriptSphereArray) + (uintptr_t)i * kSphereStride;
        if (!Ref<uint8_t>(s)) continue;
        Marked m;
        m.slot = (uint8_t)(32 + i);
        m.pos = Ref<CVector>(s + 8);
        m.size = Ref<float>(s + 0x14);
        out.push_back(m);
    }
    return out;
}

void HostSendMarked(bool force) {
    // a race for two: the other racer has its own checkpoint (Race.cpp), ours would show it where we are
    std::vector<Marked> now = HostReplicating() && !race::ForTwo() ? HostMarked() : std::vector<Marked>{};
    if (!force && now == g_sentMarked) return;
    g_sentMarked = now;
    Writer w(proto::G_CHECKPOINTS);
    w.U8((uint8_t)now.size());
    for (const Marked& m : now) {
        w.U8(m.slot);
        w.U16(m.type);
        w.Vec({m.pos.x, m.pos.y, m.pos.z});
        w.Vec({m.dir.x, m.dir.y, m.dir.z});
        w.F32(m.size);
    }
    Net().Send(proto::CH_RELIABLE, w);
}

void Unplace(int slot, int handle) {
    if (slot >= 32) Cmd(0x03BD).I(handle).Run();  // REMOVE_SPHERE
    else Cmd(0x06D6).I(handle).Run();             // DELETE_CHECKPOINT
}

void ClearPartnerMarked() {
    for (auto& [slot, placed] : g_placed) Unplace(slot, placed.second);
    g_placed.clear();
}

void HandleMarked(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    std::vector<Marked> now;
    for (uint8_t i = 0; i < n && r.Ok(); ++i) {
        Marked m;
        m.slot = r.U8();
        m.type = r.U16();
        Vec3 p = r.Vec(), d = r.Vec();
        m.pos = {p.x, p.y, p.z};
        m.dir = {d.x, d.y, d.z};
        m.size = r.F32();
        if (m.type <= 8 && (m.slot < 20 || (m.slot >= 32 && m.slot < 48))) now.push_back(m);
    }
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    for (auto it = g_placed.begin(); it != g_placed.end();) {
        auto same = std::find_if(now.begin(), now.end(), [&](const Marked& m) { return m == it->second.first; });
        if (same != now.end()) {
            ++it;
            continue;
        }
        Unplace(it->first, it->second.second);
        it = g_placed.erase(it);
    }
    for (const Marked& m : now) {
        auto it = g_placed.find(m.slot);
        if (it != g_placed.end() && it->second.first == m) continue;
        if (it != g_placed.end()) Unplace(it->first, it->second.second);
        int handle = 0;
        if (m.slot >= 32) Cmd(0x03BC).F(m.pos.x).F(m.pos.y).F(m.pos.z).F(m.size).Out(&handle).Run();  // ADD_SPHERE
        else Cmd(0x06D5).F(m.pos.x).F(m.pos.y).F(m.pos.z).F(m.dir.x).F(m.dir.y).F(m.dir.z).F(m.size).I(m.type).Out(&handle).Run();
        if (handle) g_placed[m.slot] = {m, handle};
    }
}

// ---------------------------------------------------------------- blips
enum : uint8_t { BLIP_SET = 1, BLIP_REMOVE = 2, BLIP_CLEAR = 3 };
struct BlipRecord {
    uint8_t index = 0;
    uint8_t type = 0, entKind = 0;
    uint16_t entId = 0;
    CVector pos{};
    uint8_t sprite = 0, flags25 = 0, display = 0;
    uint32_t colour = 0;
    uint16_t size = 0;
    int16_t enex = -1;

    void Write(Writer& w) const {
        w.U8(index);
        w.U8(type);
        w.U8(entKind);
        w.U16(entId);
        w.Vec({pos.x, pos.y, pos.z});
        w.U8(sprite);
        w.U8(flags25);
        w.U8(display);
        w.U32(colour);
        w.U16(size);
        w.I16(enex);
    }
    bool Read(Reader& r) {
        index = r.U8();
        type = r.U8();
        entKind = r.U8();
        entId = r.U16();
        Vec3 p = r.Vec();
        pos = {p.x, p.y, p.z};
        sprite = r.U8();
        flags25 = r.U8();
        display = r.U8();
        colour = r.U32();
        size = r.U16();
        enex = r.I16();
        return r.Ok();
    }
    bool operator==(const BlipRecord& o) const {
        return index == o.index && type == o.type && entKind == o.entKind && entId == o.entId &&
               sprite == o.sprite && flags25 == o.flags25 && display == o.display && colour == o.colour && size == o.size &&
               enex == o.enex && (pos - o.pos).Length() < 0.1f;
    }
};

std::set<uint8_t> g_blipsBaseline;
std::map<uint8_t, BlipRecord> g_sentBlips;
struct PartnerBlip {
    int handle = 0;
    uint8_t entKind = 0;
    uint16_t entId = 0;
};
std::map<uint8_t, PartnerBlip> g_blips;
std::map<uint8_t, BlipRecord> g_partnerBlipRecords;

void RemovePartnerBlip(PartnerBlip& pb) {
    if (pb.handle) Cmd(0x0164).I(pb.handle).Run();  // REMOVE_BLIP
    pb.handle = 0;
}

void ClearPartnerBlips() {
    for (auto& [i, pb] : g_blips) RemovePartnerBlip(pb);
    g_blips.clear();
}

void HostScanBlips(bool force) {
    std::set<uint8_t> present;
    for (int i = 0; i < kNumTraces; ++i) {
        uintptr_t t = Trace(i);
        if (!(Ref<uint8_t>(t + kTraceFlags) & 2)) continue;
        if (g_blipsBaseline.count((uint8_t)i)) continue;
        BlipRecord b{};
        b.index = (uint8_t)i;
        b.colour = Ref<uint32_t>(t + kTraceColour);
        b.size = Ref<uint16_t>(t + kTraceSize);
        b.sprite = Ref<uint8_t>(t + kTraceSprite);
        b.flags25 = Ref<uint8_t>(t + kTraceFlags);
        b.display = Ref<uint8_t>(t + kTraceKind) & 3;
        b.type = (Ref<uint8_t>(t + kTraceKind) >> 2) & 0xF;
        b.enex = EnexIndex(Ref<void*>(t + 0x20));
        int handle = (int)Ref<uint32_t>(t + 4);
        if (b.type == BLIP_CAR) {
            CVehicle* v = GetVehicle(handle);
            if (!v) continue;
            b.pos = v->GetPosition();
            if (NetVehicle* nv = Vehicles::Instance().Find(v)) b.entKind = 1, b.entId = nv->netId;
        } else if (b.type == BLIP_CHAR) {
            CPed* p = GetPed(handle);
            if (!p) continue;
            b.pos = p->GetPosition();
            if (p == FindPlayerPed(0)) b.entKind = 3, b.entId = Net().MyId();
            else if (RemotePlayer* rp = Players::Instance().FindByPed(p)) b.entKind = 3, b.entId = rp->id;
            else if (NetPed* np = Peds::Instance().Find(p)) b.entKind = 2, b.entId = np->netId;
        } else if (b.type == BLIP_OBJECT) {
            CObject* o = GetObject(handle);
            if (!o) continue;
            b.pos = o->GetPosition();
            if (uint16_t id = MissionObjectNetId(o)) b.entKind = 4, b.entId = id;
        } else if (b.type == BLIP_COORD && race::ForTwo()) {
            continue;  // our route's marks: the other racer has its own (Race.cpp)
        } else if (b.type != BLIP_COORD && b.type != 5 && b.type != 6) {
            continue;
        }
        present.insert(b.index);
        auto it = g_sentBlips.find(b.index);
        if (!force && it != g_sentBlips.end() && it->second == b) continue;
        g_sentBlips[b.index] = b;
        Writer w(proto::G_BLIP);
        w.U8(BLIP_SET);
        b.Write(w);
        Net().Send(proto::CH_RELIABLE, w);
    }
    for (auto it = g_sentBlips.begin(); it != g_sentBlips.end();) {
        if (present.count(it->first)) {
            ++it;
            continue;
        }
        Writer w(proto::G_BLIP);
        w.U8(BLIP_REMOVE);
        w.U8(it->first);
        Net().Send(proto::CH_RELIABLE, w);
        it = g_sentBlips.erase(it);
    }
}

void ApplyBlip(const BlipRecord& b) {
    int ent = -1;
    uint8_t kind = b.entKind;
    if (kind == 1) {
        NetVehicle* nv = Vehicles::Instance().Find(b.entId);
        ent = nv && IsVehicleValid(nv->veh) ? nv->handle : -1;
    } else if (kind == 2) {
        ent = Peds::Instance().HandleOf(b.entId);
    } else if (kind == 3) {
        CPed* p = b.entId == Net().MyId() ? (CPed*)FindPlayerPed(0) : nullptr;
        if (const RemotePlayer* rp = Players::Instance().Get((uint8_t)b.entId); rp && b.entId != Net().MyId()) p = rp->ped;
        ent = p ? GetPedRef(p) : -1;
    } else if (kind == 4) {
        ent = MissionObjectCopyHandle(b.entId);
    }
    if (ent < 0) kind = 0;

    PartnerBlip& pb = g_blips[b.index];
    if (pb.handle && !BlipAlive(pb.handle)) pb.handle = 0;
    if (pb.handle && (pb.entKind != kind || (kind && pb.entId != b.entId))) RemovePartnerBlip(pb);
    if (!pb.handle) {
        int h = 0;
        if (kind == 1) Cmd(0x0186).I(ent).Out(&h).Run();       // ADD_BLIP_FOR_CAR
        else if (kind == 2 || kind == 3) Cmd(0x0187).I(ent).Out(&h).Run();  // ADD_BLIP_FOR_CHAR
        else if (kind == 4) Cmd(0x0188).I(ent).Out(&h).Run();  // ADD_BLIP_FOR_OBJECT
        else Cmd(0x018A).F(b.pos.x).F(b.pos.y).F(b.pos.z).Out(&h).Run();  // ADD_BLIP_FOR_COORD
        pb.handle = h;
        pb.entKind = kind;
        pb.entId = b.entId;
        if (!h) return;
        LOGI("Host blip %d applied (kind %d, handle %08X)", b.index, kind, (unsigned)h);
    }
    uintptr_t t = Trace(pb.handle & 0xFFFF);
    Ref<uint32_t>(t + kTraceColour) = b.colour;
    Ref<uint16_t>(t + kTraceSize) = b.size;
    Ref<uint8_t>(t + kTraceSprite) = b.sprite;
    Ref<uint8_t>(t + kTraceFlags) = (uint8_t)(b.flags25 | 2);
    Ref<uint8_t>(t + kTraceKind) = (uint8_t)((Ref<uint8_t>(t + kTraceKind) & ~3) | (b.display & 3));
    Ref<void*>(t + 0x20) = EnexAt(b.enex);
    if (kind == 0) Ref<CVector>(t + kTracePos) = b.pos;
}

void HandleBlip(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    if (op == BLIP_SET) {
        BlipRecord b{};
        if (!b.Read(r)) return;
        g_partnerBlipRecords[b.index] = b;
        ApplyBlip(b);
    } else if (op == BLIP_REMOVE) {
        uint8_t idx = r.U8();
        g_partnerBlipRecords.erase(idx);
        auto it = g_blips.find(idx);
        if (it != g_blips.end()) {
            RemovePartnerBlip(it->second);
            g_blips.erase(it);
        }
    } else if (op == BLIP_CLEAR) {
        ClearPartnerBlips();
        g_partnerBlipRecords.clear();
    }
}

void ShowMissionMarks() {
    static uint64_t last = 0;
    if (NowMs() - last > 500) {
        last = NowMs();
        for (auto& [i, b] : g_partnerBlipRecords) {
            auto it = g_blips.find(i);
            bool coordFallback = it != g_blips.end() && it->second.entKind == 0 && b.entKind != 0;
            if (it == g_blips.end() || !it->second.handle || coordFallback) ApplyBlip(b);
        }
    }
}

// ---------------------------------------------------------------- contacts
struct Contact {
    CVector pos{};
    uint8_t sprite = 0, flags25 = 0, display = 0;
    uint32_t colour = 0;
    uint16_t size = 0;
    int16_t enex = -1;
    bool Same(const Contact& o) const {
        return sprite == o.sprite && (pos - o.pos).Length2D() < 2.0f && std::fabs(pos.z - o.pos.z) < 3.0f;
    }
};
std::vector<Contact> g_hostContacts;
bool g_haveHostContacts = false;

bool MissionContact(uintptr_t t) {
    if (!(Ref<uint8_t>(t + kTraceFlags) & 2) || ((Ref<uint8_t>(t + kTraceKind) >> 2) & 0xF) != 5) return false;
    int8_t s = Ref<int8_t>(t + kTraceSprite);
    return s != 31 && s != 32 && s != 35;
}

Contact ContactAt(uintptr_t t) {
    Contact c;
    c.pos = Ref<CVector>(t + kTracePos);
    c.sprite = Ref<uint8_t>(t + kTraceSprite);
    c.flags25 = Ref<uint8_t>(t + kTraceFlags);
    c.display = Ref<uint8_t>(t + kTraceKind) & 3;
    c.colour = Ref<uint32_t>(t + kTraceColour);
    c.size = Ref<uint16_t>(t + kTraceSize);
    c.enex = EnexIndex(Ref<void*>(t + 0x20));
    return c;
}

void SetContactLook(uintptr_t t, const Contact& c) {
    Ref<uint32_t>(t + kTraceColour) = c.colour;
    Ref<uint16_t>(t + kTraceSize) = c.size;
    Ref<void*>(t + 0x20) = EnexAt(c.enex);
    Ref<uint8_t>(t + kTraceFlags) = (uint8_t)(c.flags25 | 2);
    Ref<uint8_t>(t + kTraceKind) = (uint8_t)((Ref<uint8_t>(t + kTraceKind) & ~3) | c.display);
}

void HostSendContacts() {
    static std::vector<uint8_t> sent;
    static uint64_t sentMs = 0;
    Writer w(proto::G_CONTACTS);
    std::vector<Contact> list;
    for (int i = 0; i < kNumTraces; ++i)
        if (MissionContact(Trace(i))) list.push_back(ContactAt(Trace(i)));
    w.U8((uint8_t)std::min<size_t>(list.size(), 64));
    for (size_t i = 0; i < list.size() && i < 64; ++i) {
        const Contact& c = list[i];
        w.Vec({c.pos.x, c.pos.y, c.pos.z});
        w.U8(c.sprite);
        w.U8(c.flags25);
        w.U8(c.display);
        w.U32(c.colour);
        w.U16(c.size);
        w.I16(c.enex);
    }
    if (w.Buffer() == sent && NowMs() - sentMs < 5000) return;
    sent = w.Buffer();
    sentMs = NowMs();
    Net().Send(proto::CH_RELIABLE, w);
}

void TakeHostContacts() {
    if (!g_haveHostContacts || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    std::vector<bool> found(g_hostContacts.size());
    for (int i = 0; i < kNumTraces; ++i) {
        uintptr_t t = Trace(i);
        if (!MissionContact(t)) continue;
        Contact mine = ContactAt(t);
        size_t k = 0;
        while (k < g_hostContacts.size() && (found[k] || !g_hostContacts[k].Same(mine))) ++k;
        if (k == g_hostContacts.size()) {
            int handle = (int)Ref<uint32_t>(t + 4);
            if (handle) Cmd(0x0164).I(handle).Run();  // REMOVE_BLIP
            else Ref<uint8_t>(t + kTraceFlags) &= ~2;
            LOGI("Mission start point (sprite %d) at %.0f,%.0f gone: the host's game has it no more", mine.sprite, mine.pos.x, mine.pos.y);
            continue;
        }
        found[k] = true;
        SetContactLook(t, g_hostContacts[k]);
    }
    for (size_t k = 0; k < g_hostContacts.size(); ++k) {
        if (found[k]) continue;
        const Contact& c = g_hostContacts[k];
        int handle = -1;
        Cmd(0x02A7).F(c.pos.x).F(c.pos.y).F(c.pos.z).I(c.sprite).Out(&handle).Run();  // ADD_SPRITE_BLIP_FOR_CONTACT_POINT
        if (handle >= 0 && (handle & 0xFFFF) < kNumTraces) SetContactLook(Trace(handle & 0xFFFF), c);
        LOGI("Mission start point (sprite %d) at %.0f,%.0f added: the host's game has it", c.sprite, c.pos.x, c.pos.y);
    }
}

void HandleContacts(uint8_t from, Reader& r) {
    if (Net().IsHost() || from != Net().HostId()) return;
    uint8_t n = r.U8();
    std::vector<Contact> list;
    for (uint8_t i = 0; i < n && r.Ok(); ++i) {
        Contact c;
        Vec3 p = r.Vec();
        c.pos = {p.x, p.y, p.z};
        c.sprite = r.U8();
        c.flags25 = r.U8();
        c.display = r.U8() & 3;
        c.colour = r.U32();
        c.size = r.U16();
        c.enex = r.I16();
        list.push_back(c);
    }
    if (!r.Ok()) return;
    g_hostContacts = std::move(list);
    g_haveHostContacts = true;
    TakeHostContacts();
}

bool ContactMarkerAt(const CVector& p, float radius, Area& out) {
    for (int i = 0; i < kNumTraces; ++i) {
        uintptr_t t = Trace(i);
        if (!MissionContact(t)) continue;
        CVector c = Ref<CVector>(t + kTracePos);
        if ((c - p).Length2D() < radius && std::fabs(c.z - p.z) < 3.0f) {
            out = {c.x - 1.5f, c.y - 1.5f, c.x + 1.5f, c.y + 1.5f, c.z};
            return true;
        }
    }
    return false;
}

// partner at start point
enum : uint8_t { PW_AT = 1, PW_WORLD = 2, PW_LOADING = 4 };
struct PartnerAt {
    uint8_t flags = 0;
    Area marker{};
    int8_t area = 0;
    uint64_t ms = 0;
    uint64_t heldSince = 0;
};
std::map<uint8_t, PartnerAt> g_partnersAt;
uint8_t g_callDeclined = 0xFF;
uint8_t g_atSent = 0;

bool PartnerAtMarker(Area& out) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !flow::InHostWorld() || me->InVehicle() || me->Health() <= 0.0f || HostMissionRecent(0) || FindMissionScript()) return false;
    return ContactMarkerAt(me->GetPosition(), 2.5f, out);
}

void PartnerSendAt() {
    static uint64_t sentMs = 0;
    static CVector sentAt;
    Area marker{};
    bool at = PartnerAtMarker(marker);
    uint8_t flags = (at ? PW_AT : 0) | (flow::HostWorldWaiting() ? PW_WORLD : 0) | (flow::HostWorldLoading() ? PW_LOADING : 0);
    CVector c{(marker.x1 + marker.x2) * 0.5f, (marker.y1 + marker.y2) * 0.5f, marker.z};
    bool other = at && (c - sentAt).Length() > 1.0f;
    if (flags == g_atSent && !other && (!flags || NowMs() - sentMs < 1000)) return;
    if (flags == PW_AT && (g_atSent != PW_AT || other)) LOGI("At a mission start point (%.1f,%.1f): the host is called", c.x, c.y);
    g_atSent = flags, sentMs = NowMs(), sentAt = c;
    Writer w(proto::G_MISSION_WAIT);
    w.U8(flags);
    for (float f : {marker.x1, marker.y1, marker.x2, marker.y2, marker.z}) w.F32(f);
    w.I8(FindPlayerPed(0) ? FindPlayerPed(0)->AreaCode() : 0);
    w.U8(0);  // not a mission marker's wait: a partner's own at a start point
    Net().Send(proto::CH_RELIABLE, w);
}

bool PartnerWorldHolds(uint8_t id, const RemotePlayer* rp, const Area& marker) {
    auto it = g_partnersAt.find(id);
    if (it == g_partnersAt.end()) return false;
    PartnerAt& p = it->second;
    if ((p.flags & PW_LOADING) && NowMs() - p.ms < 15000) return true;
    bool here = rp && rp->ped && InArea(marker, rp->ped->GetPosition(), 1.0f);
    if (!here) p.heldSince = 0;
    else if (!p.heldSince) p.heldSince = NowMs();
    return (p.flags & PW_WORLD) && here && NowMs() - p.heldSince < 10000;
}

uint8_t PartnerCalling() {
    if (FindMissionScript() || HostOnMission()) return 0xFF;  // already on a mission: nobody to wait for at a marker
    for (const auto& [id, at] : g_partnersAt)
        if (id != g_callDeclined && (at.flags & PW_AT) && NowMs() - at.ms < 2500) return id;
    return 0xFF;
}

void GoToPartnerMarker(uint8_t id) {
    const PartnerAt& at = g_partnersAt[id];
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    const RemotePlayer* rp = Players::Instance().Get(id);
    CVector c{(at.marker.x1 + at.marker.x2) * 0.5f, (at.marker.y1 + at.marker.y2) * 0.5f, at.marker.z};
    CVector partner = rp && rp->ped ? rp->ped->GetPosition() : c + CVector{0.0f, 0.0f, 1.0f};
    CVector d = c - partner;
    d.z = 0.0f;
    CVector to = c;
    if (d.Length() < 0.9f) to = c + (d.Length() > 0.05f ? d.Normalized() : CVector{1.0f, 0.0f, 0.0f}) * 0.9f;
    to.z = partner.z;
    int h = GetPedRef(me);
    if (me->InVehicle()) Cmd(0x0362).I(h).F(to.x).F(to.y).F(to.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
    Cmd(0x04BB).I(0).Run();                                                 // SET_AREA_VISIBLE
    Cmd(0x0860).I(h).I(0).Run();                                            // SET_CHAR_AREA_VISIBLE
    Cmd(0x00A1).I(h).F(to.x).F(to.y).F(to.z - 1.0f).Run();                  // SET_CHAR_COORDINATES
    Cmd(0x0173).I(h).F(std::atan2(to.x - partner.x, partner.y - to.y) * 57.29578f).Run();
    LightArea(0, to);
    LOGI("Went over to %s's mission start point at %.1f,%.1f", Net().PeerName(id).c_str(), c.x, c.y);
}

void HandleMissionWait(uint8_t from, Reader& r) {
    uint8_t flags = r.U8();
    Area a{r.F32(), r.F32(), r.F32(), r.F32(), r.F32()};
    int8_t area = r.I8();
    bool goal = r.U8() == 1;  // at a marker of its mission, not at a mission's start
    if (!r.Ok()) return;
    if (Net().IsHost()) {
        PartnerAt& p = g_partnersAt[from];
        p = {flags, a, area, NowMs(), p.heldSince};
        if (from == g_callDeclined && !(flags & PW_AT)) g_callDeclined = 0xFF;
    } else if (from == Net().HostId()) {
        bool waiting = flags != 0;
        if (goal) {
            if (waiting != g_hostWaitsGoal) LOGI(waiting ? "The host waits at its mission's marker" : "The host does not wait at its mission's marker any more");
            g_hostWaitsGoal = waiting;
            return;
        }
        if (waiting != g_hostWaits) LOGI("Mission wait: host %s", waiting ? "waiting" : "not waiting");
        g_hostWaits = waiting;
        g_waitArea = a;
    }
}

// ---------------------------------------------------------------- texts
enum : uint8_t { TXT_MSG = 1, TXT_MSG_Q, TXT_BIG_Q, TXT_HELP, TXT_CLEAR_SMALL, TXT_TUNE };
struct FString {
    GxtChar* data;
    int32_t num, max;
};
GxtChar g_textPool[256][400];
unsigned g_textNext = 0;
GxtChar* PoolText(const std::wstring& w) {
    GxtString s = ToGxt(w);
    GxtChar* p = g_textPool[g_textNext++ & 255];
    size_t n = std::min(s.size(), std::size(g_textPool[0]) - 1);
    memcpy(p, s.data(), n * sizeof(GxtChar));
    p[n] = 0;
    return p;
}

using AddMsgFn = int64_t (*)(const char*, const GxtChar*, int32_t, int16_t, uint8_t);
using AddBigFn = void (*)(const GxtChar*, int32_t, uint16_t);
#ifdef __ANDROID__  // CHud::SetHelpMessage(FString const&, bool, bool, bool, unsigned int, int); the game's callers pass 0 for the last two
using HelpFn = void (*)(FString*, bool, bool, bool, uint32_t, int32_t);
#else
using HelpFn = double (*)(FString*, int64_t, uint8_t, char);
#endif
using ClearFn = void (*)();
AddMsgFn g_origMsg, g_origMsgQ;
AddBigFn g_origBigQ;
HelpFn g_origHelp;
ClearFn g_origClearSmall;
bool g_smallShown = false;
GxtString g_lastHelp;
uint64_t g_lastHelpMs = 0;

bool DialogueLine(const char* t) { return t && t[0] == '~' && t[1] == 'z' && t[2] == '~'; }

void SendText(uint8_t kind, const char* key, const GxtChar* text, uint32_t time, uint16_t flag, uint8_t bools) {
    if (!HostReplicating()) return;
    if (CutsceneRunning() && !g_currentScript) return;
    std::string utf8 = text ? WideToUtf8(FromGxt(text)) : std::string();
    Writer w(proto::G_TEXT);
    w.U8(kind);
    w.Str(utf8, 399);
    w.U32(time);
    w.U16(flag);
    w.U8(0);
    w.U8(bools);
    w.U32(0);
    w.Str(key ? std::string(key, strnlen(key, 8)) : std::string(), 8);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Mission text %d sent: \"%.60s\"", kind, utf8.c_str());
}

int64_t HookMsg(const char* key, const GxtChar* t, int32_t time, int16_t flag, uint8_t brief) {
    g_smallShown = true;
    SendText(TXT_MSG, key, t, time, (uint16_t)flag, brief);
    return g_origMsg(key, t, time, flag, brief);
}
int64_t HookMsgQ(const char* key, const GxtChar* t, int32_t time, int16_t flag, uint8_t brief) {
    g_smallShown = true;
    SendText(TXT_MSG_Q, key, t, time, (uint16_t)flag, brief);
    return g_origMsgQ(key, t, time, flag, brief);
}
void HookBigQ(const GxtChar* t, int32_t time, uint16_t style) {
    SendText(TXT_BIG_Q, nullptr, t, time, style, 0);
    g_origBigQ(t, time, style);
}
#ifdef __ANDROID__
// shortcut: PC's (a3, a4) taken as Android's 2nd and 3rd bools (permanent, add to brief); confirm against a PC partner
void HookHelp(FString* f, bool quick, bool a3, bool a4, uint32_t u, int32_t i) {
    if (f && f->data && f->num > 0) {
        uint64_t now = NowMs();
        if (g_lastHelp != f->data || now - g_lastHelpMs > 1000) {
            g_lastHelp = f->data;
            SendText(TXT_HELP, (const char*)DE(CText_MissionName), f->data, 0, a3, (uint8_t)a4);
        }
        g_lastHelpMs = now;
    }
    g_origHelp(f, quick, a3, a4, u, i);
}
#else
double HookHelp(FString* f, int64_t unused, uint8_t a3, char a4) {
    if (f && f->data && f->num > 0) {
        uint64_t now = NowMs();
        if (g_lastHelp != f->data || now - g_lastHelpMs > 1000) {
            g_lastHelp = f->data;
            SendText(TXT_HELP, (const char*)DE(CText_MissionName), f->data, 0, a3, (uint8_t)a4);
        }
        g_lastHelpMs = now;
    }
    return g_origHelp(f, unused, a3, a4);
}
#endif
void HookClearSmall() {
    if (g_smallShown) {
        g_smallShown = false;
        SendText(TXT_CLEAR_SMALL, nullptr, nullptr, 0, 0, 0);
    }
    g_origClearSmall();
}

void HandleText(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    std::string text = r.Str(399);
    uint32_t time = r.U32();
    uint16_t flag = r.U16();
    if (r.U8())
        for (int i = 0; i < 6; ++i) r.I32();
    uint8_t bools = r.U8();
    r.U32();
    std::string key = r.Str(8);
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    const GxtChar* t = PoolText(Utf8ToWide(text));
    switch (kind) {
    case TXT_MSG: g_origMsg(key.c_str(), t, (int32_t)time, (int16_t)flag, bools & 1); break;
    case TXT_MSG_Q: g_origMsgQ(key.c_str(), t, (int32_t)time, (int16_t)flag, bools & 1); break;
    case TXT_BIG_Q: g_origBigQ(t, (int32_t)time, flag); break;
    case TXT_HELP: {
        char* ns = (char*)DE(CText_MissionName);
        strncpy(ns, key.c_str(), 8);
        ns[8] = 0;
        FString f{(GxtChar*)t, (int32_t)GxtLen(t) + 1, (int32_t)GxtLen(t) + 1};
#ifdef __ANDROID__
        g_origHelp(&f, false, flag != 0, bools != 0, 0, 0);
#else
        g_origHelp(&f, 0, (uint8_t)flag, (char)bools);
#endif
        break;
    }
    case TXT_CLEAR_SMALL: g_origClearSmall(); break;
    case TXT_TUNE: Cmd(0x0394).I(flag).Run(); break;  // PLAY_MISSION_PASSED_TUNE
    default: return;
    }
    LOGI("Host text %d shown: \"%.60s\"", kind, text.c_str());
}

// ---------------------------------------------------------------- onscreen timers
std::vector<uint8_t> g_lastOnscreen;
bool g_onscreenSet = false;

void HostSendOnscreen() {
    std::vector<uint8_t> block((uint8_t*)Onscreen(), (uint8_t*)Onscreen() + kOnscreenSize);
    bool any = Ref<uint8_t>(Onscreen() + 0x38) != 0;
    for (int i = 0; i < 4; ++i) any |= Ref<uint8_t>(Onscreen() + 0x40 + i * 0x44 + 0x3E) != 0;
    if (!any && block == g_lastOnscreen) return;
    Writer w(proto::G_ONSCREEN);
    w.Bytes(block.data(), block.size());
    auto var = [&](uint32_t off) { w.I32(off && off + 4 <= (uint32_t)MainScriptSize() ? Ref<int32_t>(DE(CTheScripts_ScriptSpace) + off) : 0); };
    var(Ref<uint32_t>(Onscreen() + 0x00));
    for (int i = 0; i < 4; ++i) {
        uintptr_t c = Onscreen() + 0x40 + (uintptr_t)i * 0x44;
        var(Ref<uint32_t>(c + 0x00));
        var(Ref<uint32_t>(c + 0x04));
    }
    w.Str("", 8);
    Net().Send(any ? proto::CH_STATE : proto::CH_RELIABLE, w);
    g_lastOnscreen = std::move(block);
}

void HandleOnscreen(uint8_t from, Reader& r) {
    std::vector<uint8_t> block = r.Bytes(kOnscreenSize);
    int32_t values[9];
    for (int32_t& v : values) v = r.I32();
    r.Str(8);
    if (!r.Ok() || block.size() != kOnscreenSize || !MissionSource(from) || !core::IsPlayerReady() || !flow::InHostWorld() || minigames::OwnDance()) return;
    int32_t mainSize = MainScriptSize();
    auto set = [&](uint32_t off, int32_t v) {
        if (off && mainSize >= 4 && off <= (uint32_t)mainSize - 4) Ref<int32_t>(DE(CTheScripts_ScriptSpace) + off) = v;
    };
    uint8_t* b = block.data();
    set(*(uint32_t*)(b + 0x00), values[0]);
    for (int i = 0; i < 4; ++i) {
        set(*(uint32_t*)(b + 0x40 + i * 0x44 + 0x00), values[1 + i * 2]);
        set(*(uint32_t*)(b + 0x40 + i * 0x44 + 0x04), values[2 + i * 2]);
    }
    memcpy((void*)Onscreen(), b, kOnscreenSize);
    g_onscreenSet = true;
}

void ClearPartnerOnscreen() {
    if (!g_onscreenSet) return;
#ifdef __ANDROID__  // COnscreenTimer::Init() is a member there: the timer is CUserDisplay::OnscnTimer
    Call<void>(DE(COnscreenTimer_Init), (void*)DE(CUserDisplay_OnscnTimer));
#else
    Call<void>(DE(COnscreenTimer_Init));
#endif
    g_onscreenSet = false;
}

void ShowOwnCounterImpl(uint32_t varOffset, const char* label, bool on) {
    auto* t = (uint8_t*)Onscreen();
    if (!t) return;
    int slot = -1, freeSlot = -1;
    for (int i = 0; i < 4; ++i) {
        uint32_t var = *(uint32_t*)(t + 0x40 + i * 0x44);
        if (var == varOffset) slot = i;
        else if (!var && freeSlot < 0) freeSlot = i;
    }
    if (on) {
        if (slot < 0) slot = freeSlot;
        if (slot < 0) return;
        auto* c = t + 0x40 + slot * 0x44;
        *(uint32_t*)c = varOffset;
        strncpy((char*)(c + 8), label, 9);
        *(uint16_t*)(c + 0x3C) = 1;
        *(uint8_t*)(c + 0x3E) = 1;
    } else if (slot >= 0) {
        memset(t + 0x40 + slot * 0x44, 0, 0x44);
    }
}

constexpr uint32_t kNoiseVar = 26820;
bool g_noiseMission = false;
float g_ownNoise = 0.0f;
uint64_t g_loudSentMs = 0, g_partnerLoudMs = 0;

void ShowOwnNoise(bool on) { ShowOwnCounterImpl(kNoiseVar, "GUNS1_5", on); }

void UpdateOwnNoise() {
    CPlayerPed* me = FindPlayerPed(0);
    bool inside = g_noiseMission && me && me->AreaCode() != 0;
    ShowOwnNoise(inside);
    if (!inside || !me) {
        g_ownNoise = 0.0f;
        return;
    }
    float level = 0.0f;
    CVector p = me->GetPosition();
    Cmd(0x0855).I(-1).F(p.x).F(p.y).F(p.z).Out(&level).Run();  // GET_SOUND_LEVEL_AT_COORDS
    level = std::isfinite(level) ? level * 1.6f : 0.0f;
    if (level > 20.0f) g_ownNoise += level - 20.0f;
    g_ownNoise = std::min(g_ownNoise * 0.99f, 1000.0f);
    int v = std::clamp((int)g_ownNoise, 0, 100);
    Ref<int32_t>(DE(CTheScripts_ScriptSpace) + kNoiseVar) = v;
    if (v >= 100 && NowMs() - g_loudSentMs > 2000) {
        g_loudSentMs = NowMs();
        Writer w(proto::G_NOISE);
        Net().Send(proto::CH_RELIABLE, w);
        LOGI("Our noise meter is full: the colonel hears us");
    }
}

// ---------------------------------------------------------------- policy
float& PedDensity() { return Ref<float>(DE(CPopulation_PedDensityMultiplier)); }
float& CarDensity() { return Ref<float>(DE(CCarCtrl_CarDensityMultiplier)); }
void* PlayerWanted() {
    CPlayerPed* me = FindPlayerPed(0);
    return (me && me->PlayerData()) ? me->Wanted() : nullptr;
}
int32_t& CityStat() { return Ref<int32_t>(DE(CStats_StatTypesInt) + 181 * 4); }

struct Policy {
    uint8_t max = 6, backOff = 0;
    float mult = 1.0f;
    float peds = 1.0f, cars = 1.0f;
} g_ownPolicy;
bool g_policyApplied = false;
Policy g_hostPolicy;        // partner: the rules of the host's mission now
bool g_ownDensity = false;  // partner: its own densities stand, far from the host (KeepOwnRulesFar)
bool g_ownWanted = false;   // partner: its own wanted rules stand, far from the host
uint8_t g_sentMax = 0xFF, g_sentBackOff = 0xFF, g_sentCity = 0xFF;
float g_sentMult = -1.0f, g_sentPeds = -1.0f, g_sentCars = -1.0f;

void HostSendPolicy(bool force, bool clearWanted = false, uint8_t stars = 0xFF) {
    void* wanted = PlayerWanted();
    if (!wanted || !HostReplicating()) return;
    uint8_t max = (uint8_t)Ref<int32_t>(DE(CWanted_MaximumWantedLevel)), backOff = Field<uint8_t>(wanted, 0x1E) & 5;
    float mult = Field<float>(wanted, 0x14);
    uint8_t city = (uint8_t)std::clamp(CityStat(), 0, 255);
    float peds = PedDensity(), cars = CarDensity();
    if (!force && !clearWanted && stars == 0xFF && max == g_sentMax && backOff == g_sentBackOff && mult == g_sentMult && city == g_sentCity &&
        peds == g_sentPeds && cars == g_sentCars)
        return;
    g_sentMax = max, g_sentBackOff = backOff, g_sentMult = mult, g_sentCity = city, g_sentPeds = peds, g_sentCars = cars;
    Writer w(proto::G_MISSION_POLICY);
    w.U8(max);
    w.U8(backOff);
    w.F32(mult);
    w.U8(city);
    w.U8(clearWanted ? 1 : 0);
    w.F32(peds);
    w.F32(cars);
    w.U8(stars);
    w.U8(0);  // military zones off: not in DE (followups.md)
    Net().Send(proto::CH_RELIABLE, w);
}

void ApplyPolicy(const Policy& p) {
    void* wanted = PlayerWanted();
    if (!wanted) return;
    Cmd(0x01F0).I((int)p.max).Run();  // SET_MAX_WANTED_LEVEL
    Field<float>(wanted, 0x14) = p.mult;
    Field<uint8_t>(wanted, 0x1E) = (uint8_t)((Field<uint8_t>(wanted, 0x1E) & ~5) | (p.backOff & 5));
    PedDensity() = p.peds;
    CarDensity() = p.cars;
    LOGI("Host mission's police rules: max wanted %u, multiplier %.2f, back off %u, density of people %.2f and cars %.2f", p.max,
         p.mult, p.backOff, p.peds, p.cars);
}
// past the reach of the copies of the host's people (120 m), or on a street with the host indoors: not at its mission
constexpr float kOwnRulesFar = 150.0f;
bool FarFromHost() {
    CPlayerPed* me = FindPlayerPed(0);
    const RemotePlayer* host = Players::Instance().Get(Net().HostId());
    return me && host && host->hasState && me->AreaCode() == 0 &&
           (host->state.area != 0 || (host->state.pos - me->GetPosition()).Length2D() > kOwnRulesFar);
}
// a cutscene loaded or running here holds both densities at 0 and keeps ours: not to be taken from the live values then
bool SceneLoadedHere() {
    return game::de::Has(Id::CCutsceneMgr_ms_cutsceneLoadStatus) && Ref<uint8_t>(DE(CCutsceneMgr_ms_cutsceneLoadStatus)) != 0;
}

void HandlePolicy(uint8_t from, Reader& r) {
    uint8_t max = r.U8(), backOff = r.U8();
    float mult = r.F32();
    uint8_t city = r.U8();
    bool clearWanted = r.U8() != 0;
    float peds = r.F32(), cars = r.F32();
    uint8_t stars = r.U8();
    r.U8();  // military zones off: no DE row for CCullZones::bMilitaryZonesDisabled (followups.md)
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld() || max > 6 ||
        !(mult >= 0.0f && mult <= 10.0f) || city > 4 || !(peds >= 0.0f && peds <= 10.0f) || !(cars >= 0.0f && cars <= 10.0f))
        return;
    // Limitation: 1.0 took the densities held by a cutscene loading from CCutsceneMgr::m_fPrevPedDensity/CarDensity (the live
    // ones are 0 then); DE has no rows for them (followups.md)
    if (!g_policyApplied)
        if (void* wanted = PlayerWanted())
            g_ownPolicy = {(uint8_t)Ref<int32_t>(DE(CWanted_MaximumWantedLevel)), (uint8_t)(Field<uint8_t>(wanted, 0x1E) & 5), Field<float>(wanted, 0x14),
                           PedDensity(), CarDensity()};
    g_hostPolicy = {max, backOff, mult, peds, cars};
    g_ownWanted = FarFromHost();
    Policy now = g_hostPolicy;
    if (g_ownWanted) now.max = g_ownPolicy.max, now.backOff = g_ownPolicy.backOff, now.mult = g_ownPolicy.mult;
    if (g_ownDensity) now.peds = g_ownPolicy.peds, now.cars = g_ownPolicy.cars;
    ApplyPolicy(now);
    g_policyApplied = true;
    if (city > CityStat()) {
        LOGI("The host's story opened city level %u (ours %d)", city, CityStat());
        CityStat() = city;
    }
    if (clearWanted && !g_ownWanted) {
        Cmd(0x0110).I(0).Run();  // CLEAR_WANTED_LEVEL
        LOGI("The host's mission cleared the wanted level: ours too");
    }
    // the mission's stars where its police come: by the host, not across the map
    CPlayerPed* me = FindPlayerPed(0);
    const RemotePlayer* host = Players::Instance().Get(Net().HostId());
    int level = stars & 0x7F;  // bit 7: no drop
    if (me && level <= 6 && stars != 0xFF && host && host->hasState && host->state.area == me->AreaCode() &&
        (host->state.pos - me->GetPosition()).Length() < 150.0f) {
        Cmd(stars & 0x80 ? 0x010E : 0x010D).I(0).I(level).Run();  // ALTER_WANTED_LEVEL_NO_DROP, ALTER_WANTED_LEVEL
        LOGI("The host's mission set %d stars: ours too", level);
    }
}

// Most story missions set the densities to 0 for the place of their scenes, some for most of their time. Taken for the
// whole map, the streets around a partner far from the host had nobody on them till it came back. Far from the host its
// own densities stand. Indoors the host's still hold: "Home Invasion" keeps its house empty so.
// So the wanted rules: dozens of missions take the stars off their player (multiplier or maximum 0, a stars' wipe), and
// the partner got none anywhere on the map for as long as they ran (04.11). By the host they stay the mission's.
void KeepOwnRulesFar() {
    if (!g_policyApplied || !core::IsPlayerReady()) return;
    bool far = FarFromHost();
    if (void* wanted = PlayerWanted(); wanted && far != g_ownWanted) {
        g_ownWanted = far;
        const Policy& p = far ? g_ownPolicy : g_hostPolicy;
        Cmd(0x01F0).I((int)p.max).Run();  // SET_MAX_WANTED_LEVEL
        Field<float>(wanted, 0x14) = p.mult;
        Field<uint8_t>(wanted, 0x1E) = (uint8_t)((Field<uint8_t>(wanted, 0x1E) & ~5) | (p.backOff & 5));
        LOGI("Wanted rules: max %u, multiplier %.2f: %s", p.max, p.mult, far ? "far from the host, our own" : "by the host, its mission's");
    }
    // a scene here holds both at 0 and puts back what it found: looked at again after it
    if (SceneLoadedHere()) {
        g_ownDensity = false;
        return;
    }
    if (far == g_ownDensity) return;
    g_ownDensity = far;
    PedDensity() = far ? g_ownPolicy.peds : g_hostPolicy.peds;
    CarDensity() = far ? g_ownPolicy.cars : g_hostPolicy.cars;
    LOGI("Density of people %.2f and cars %.2f: %s", PedDensity(), CarDensity(), far ? "far from the host, our own" : "by the host, its mission's");
}

// ---------------------------------------------------------------- map edits & car commands
struct MapEdit {
    uint16_t op;
    CVector at;
    float radius;
    int32_t a, b;
};
struct PartnerEdit {
    MapEdit e;
    bool applied = false;
};
std::vector<MapEdit> g_mapEdits;
std::vector<PartnerEdit> g_partnerEdits;

int32_t ResolvedModel(int32_t m) {
    return (m < 0 && m > -395 && game::de::Has(Id::CTheScripts_UsedObjectArray_model))
               ? Ref<int32_t>(DE(CTheScripts_UsedObjectArray_model) + (uintptr_t)(-m) * 28)
               : m;
}

void SendMapEdit(const MapEdit& e) {
    Writer w(proto::G_MAP_EDIT);
    w.U16(e.op);
    w.Vec({e.at.x, e.at.y, e.at.z});
    w.F32(e.radius);
    w.I32(e.a);
    w.I32(e.b);
    Net().Send(proto::CH_RELIABLE, w);
}

void HandleMapEdit(uint8_t from, Reader& r) {
    uint16_t op = r.U16();
    Vec3 v = r.Vec();
    float radius = r.F32();
    int32_t a = r.I32(), b = r.I32();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld() ||
        (op != 0x0363 && op != 0x088D && op != 0x03B6) || !(radius > 0.0f && radius < 200.0f) || a <= 0 || a >= 20000 ||
        (op == 0x03B6 && (b <= 0 || b >= 20000)))
        return;
    CVector at{v.x, v.y, v.z};
    for (auto it = g_partnerEdits.begin(); it != g_partnerEdits.end();)
        it = it->e.op == op && it->e.a == a && (it->e.at - at).Length() < 1.0f ? g_partnerEdits.erase(it) : std::next(it);
    g_partnerEdits.push_back({MapEdit{op, at, radius, a, b}, false});
    LOGI("The host's mission edits the map: %04X at %.1f,%.1f (model %d, %d)", op, v.x, v.y, a, b);
}

void ApplyPartnerEdits() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    for (PartnerEdit& pe : g_partnerEdits) {
        float d = (me->GetPosition() - pe.e.at).Length();
        if (pe.applied && d > 300.0f) pe.applied = false;
        if (pe.applied || d > 150.0f) continue;
        pe.applied = true;
        Cmd(pe.e.op).F(pe.e.at.x).F(pe.e.at.y).F(pe.e.at.z).F(pe.e.radius).I(pe.e.a).I(pe.e.b).Run();
        LOGI("The host's map edit %04X at %.1f,%.1f done here", pe.e.op, pe.e.at.x, pe.e.at.y);
    }
}

void SendCarCommand(uint16_t op, const int32_t* p) {
    CVehicle* v = GetVehicle(p[0]);
    NetVehicle* nv = v ? Vehicles::Instance().Find(v) : nullptr;
    if (!nv || !Vehicles::Instance().IsMirror(*nv)) return;
    Writer w(proto::G_VEH_SCRIPT);
    w.U16(nv->netId);
    w.U8(nv->owner);
    w.U16(op);
    if (op == 0x0683) {  // ATTACH_CAR_TO_CAR: the car it goes on by its net id, its place, the angles after them
        CVehicle* on = GetVehicle(p[1]);
        NetVehicle* carrier = on ? Vehicles::Instance().Find(on) : nullptr;
        if (!carrier) return;
        w.I32(carrier->netId);
        for (int i = 2; i < 8; ++i) w.I32(p[i]);
    } else {
        for (int i = 1; i < 4; ++i) w.I32(p[i]);
    }
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("The mission's command %04X on car %04X goes to its driver's game (player %d)", op, nv->netId, nv->owner);
}

void HandleCarCommand(uint8_t from, Reader& r) {
    uint16_t id = r.U16();
    uint8_t owner = r.U8();
    uint16_t op = r.U16();
    int32_t p[7] = {};
    for (int i = 0; i < (op == 0x0683 ? 7 : 3); ++i) p[i] = r.I32();
    NetVehicle* nv = Vehicles::Instance().Find(id);
    if (!r.Ok() || from != Net().HostId() || owner != Net().MyId() || !core::IsPlayerReady() || !nv ||
        Vehicles::Instance().IsMirror(*nv) || !Vehicles::Alive(*nv))
        return;
    const auto* f = (const float*)p;
    if (op == 0x0683) {
        NetVehicle* on = Vehicles::Instance().Find((uint16_t)p[0]);
        if (!on || !Vehicles::Alive(*on) || !std::isfinite(f[1] + f[2] + f[3] + f[4] + f[5] + f[6])) return;
        Cmd(0x0683).I(nv->handle).I(on->handle).F(f[1]).F(f[2]).F(f[3]).F(f[4]).F(f[5]).F(f[6]).Run();  // ATTACH_CAR_TO_CAR
    } else if (op == 0x00AB && std::isfinite(f[0]) && std::isfinite(f[1]) && std::isfinite(f[2]))
        Cmd(0x00AB).I(nv->handle).F(f[0]).F(f[1]).F(f[2]).Run();  // SET_CAR_COORDINATES
    else if (op == 0x0175 && std::isfinite(f[0]))
        Cmd(0x0175).I(nv->handle).F(f[0]).Run();  // SET_CAR_HEADING
    else if (op == 0x0519)
        Cmd(0x0519).I(nv->handle).I(p[0] ? 1 : 0).Run();  // FREEZE_CAR_POSITION
    else
        return;
    LOGI("The host's mission ran %04X on our car %04X", op, id);
}

bool CarDoorCommand(uint16_t op) { return op == 0x0657 || op == 0x0508 || op == 0x0689 || op == 0x068A || op == 0x08A6; }
struct DoorCommand {
    uint16_t op;
    int32_t door, more;
};
struct CarDoors {
    std::vector<DoorCommand> commands;
    uint16_t sentTo = 0;
};
std::map<int, CarDoors> g_carDoors;

void SendCarDoors(int handle, CarDoors& cd) {
    CVehicle* v = GetVehicle(handle);
    NetVehicle* nv = v ? Vehicles::Instance().Find(v) : nullptr;
    if (!nv) return;
    for (const DoorCommand& c : cd.commands) {
        Writer w(proto::G_CAR_DOOR);
        w.U16(nv->netId);
        w.U16(c.op);
        w.I32(c.door);
        w.I32(c.more);
        Net().Send(proto::CH_RELIABLE, w);
    }
    cd.sentTo = nv->netId;
}

void SendCarDoor(uint16_t op, const int32_t* p) {
    CarDoors& cd = g_carDoors[p[0]];
    DoorCommand c{op, op == 0x0508 ? 0 : p[1], op == 0x0689 || op == 0x08A6 ? p[2] : 0};
    if (op == 0x0508) cd.commands.clear();
    else cd.commands.erase(std::remove_if(cd.commands.begin(), cd.commands.end(), [&](const DoorCommand& o) { return o.door == c.door; }),
                           cd.commands.end());
    cd.commands.push_back(c);
    SendCarDoors(p[0], cd);
}

void ResendCarDoors() {
    for (auto it = g_carDoors.begin(); it != g_carDoors.end();) {
        CVehicle* v = GetVehicle(it->first);
        if (!v) {
            it = g_carDoors.erase(it);
            continue;
        }
        NetVehicle* nv = Vehicles::Instance().Find(v);
        if (nv && nv->netId != it->second.sentTo) SendCarDoors(it->first, it->second);
        ++it;
    }
}

void HandleCarDoor(uint8_t from, Reader& r) {
    uint16_t id = r.U16(), op = r.U16();
    int32_t door = r.I32(), more = r.I32();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !CarDoorCommand(op) || door < 0 || door > 5)
        return;
    NetVehicle* nv = Vehicles::Instance().Find(id);
    if (!nv || !Vehicles::Alive(*nv)) return;
    LOGD("The host's mission's door command %04X (door %d) on its car %04X", op, door, id);
    float f;
    memcpy(&f, &more, 4);
    if (op == 0x0508) Cmd(op).I(nv->handle).Run();
    else if (op == 0x0689) Cmd(op).I(nv->handle).I(door).I(more).Run();
    else if (op == 0x08A6) Cmd(op).I(nv->handle).I(door).F(std::isfinite(f) ? f : 1.0f).Run();
    else Cmd(op).I(nv->handle).I(door).Run();
}

// ---------------------------------------------------------------- weapons
enum : uint8_t { WEAPON_GIVE = 1, WEAPON_TAKE = 2, WEAPON_TAKE_ALL = 3 };
struct WeaponSlots {
    int type[NUM_WEAPON_SLOTS] = {}, ammo[NUM_WEAPON_SLOTS] = {};
    void Take(CPed* p) {
        if (!p) return;
        CWeapon* w = p->Weapons();
        for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) type[i] = w[i].type, ammo[i] = w[i].ammoTotal;
    }
};
WeaponSlots* g_tickWeapons = nullptr;  // host: CJ's weapons before the mission script's commands of this frame
CVector g_tickFrom;                     // host: where CJ was before them

std::set<int> g_missionWeapons;
std::map<int, std::pair<int, int>> g_replaced;

void GiveWeaponNow(int h, int type, int count) {
    int model = -1;
    Cmd(0x0781).I(type).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    if (model > 0) LoadModelNow(model);
    Cmd(0x01B2).I(h).I(type).I(std::clamp(count, 1, 99999)).Run();  // GIVE_WEAPON_TO_CHAR
}

void TakeBackMissionWeapon(CPlayerPed* me, int weapon) {
    if (!me) return;
    int h = GetPedRef(me);
    Cmd(0x0555).I(h).I(weapon).Run();  // REMOVE_WEAPON_FROM_CHAR
    if (auto it = g_replaced.find(weapon); it != g_replaced.end()) {
        GiveWeaponNow(h, it->second.first, it->second.second);
        g_replaced.erase(it);
    }
}

void SendMissionWeapon(uint8_t op, int weapon, int ammo, bool inHand) {
    if (!HostReplicating()) return;
    Writer w(proto::G_MISSION_WEAPON);
    w.U8(op);
    w.U8((uint8_t)weapon);
    w.I32(ammo);
    w.U8(inHand ? 1 : 0);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Mission weapon %d (%s, %d) sent", weapon, op == WEAPON_GIVE ? "give" : "take", ammo);
}
// REMOVE_ALL_CHAR_WEAPONS of CJ: the story takes all he has (Tenpenny before the exile of "The Green Sabre", the river of
// "The Da Nang Thang"), and the partner by the host loses all too (the players' choice, 02.11). Where CJ was at the
// frame's start goes along: the exile sets CJ in Angel Pine in the same frame, the partner still by the old place.
void SendTakeAll(const CVector& at) {
    if (!HostReplicating()) return;
    Writer w(proto::G_MISSION_WEAPON);
    w.U8(WEAPON_TAKE_ALL);
    w.U8(0);
    w.I32(0);
    w.U8(0);
    w.Vec({at.x, at.y, at.z});
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("The mission took all of CJ's weapons: the partners by the host lose theirs too");
}

void SendWeaponChanges(const WeaponSlots& was, CPed* cj) {
    for (int i = 0; i < NUM_WEAPON_SLOTS; ++i) {
        const CWeapon& now = cj->Weapons()[i];
        if (was.type[i] > 0 && (!now.type || now.type != was.type[i])) SendMissionWeapon(WEAPON_TAKE, was.type[i], 0, false);
        if (now.type > 0 && (now.type != was.type[i] || now.ammoTotal != was.ammo[i]))
            SendMissionWeapon(WEAPON_GIVE, now.type, now.ammoTotal, cj->ActiveWeapon().type == now.type);
    }
}

void HandleMissionWeapon(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    int weapon = r.U8();
    int ammo = r.I32();
    bool inHand = r.U8() != 0;
    Vec3 at = op == WEAPON_TAKE_ALL ? r.Vec() : Vec3{};
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me) return;
    int h = GetPedRef(me);
    if (op == WEAPON_TAKE_ALL) {
        const RemotePlayer* host = Players::Instance().Get(Net().HostId());
        CVector from{at.x, at.y, at.z}, pos = me->GetPosition();
        if ((from - pos).Length() > 150.0f && !(host && host->hasState && (host->state.pos - pos).Length() < 150.0f)) return;
        Cmd(0x048F).I(h).Run();  // REMOVE_ALL_CHAR_WEAPONS
        g_missionWeapons.clear();
        g_replaced.clear();  // nothing of ours to give back
        ui::TheChat().AddSystem(TR("Вместе с CJ хоста вы тоже остались без оружия.", "Like the host's CJ, you lost all your weapons."));
        LOGI("The host's mission took all of CJ's weapons: ours too");
        return;
    }
    if (weapon <= 0 || weapon > 46) return;
    auto give = [&](int type, int count) { GiveWeaponNow(h, type, count); };
    if (op == WEAPON_GIVE) {
        WeaponSlots was;
        was.Take(me);
        give(weapon, ammo);
        Cmd(0x017B).I(h).I(weapon).I(std::clamp(ammo, 1, 99999)).Run();  // SET_CHAR_AMMO
        if (inHand) Cmd(0x01B9).I(h).I(weapon).Run();  // SET_CURRENT_CHAR_WEAPON
        for (int i = 0; i < NUM_WEAPON_SLOTS; ++i)
            if (was.type[i] > 0 && me->Weapons()[i].type == weapon && !g_replaced.count(weapon))
                g_replaced[weapon] = {was.type[i], was.ammo[i]};
        g_missionWeapons.insert(weapon);
    } else if (g_missionWeapons.erase(weapon)) {
        TakeBackMissionWeapon(me, weapon);
    }
}

// ---------------------------------------------------------------- look / clothes
constexpr int kClothesKeys = 28;
uint32_t g_lookBase[kClothesKeys];
bool g_lookBaseSet = false;
uint32_t g_ownKeys[kClothesKeys], g_wantKeys[kClothesKeys];
bool g_ownKeysSet = false, g_lookPending = false;

void SendMissionLook() {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !me->ClothesDesc()) return;
    const auto* now = (const uint32_t*)me->ClothesDesc();
    std::vector<std::pair<uint8_t, uint32_t>> changed;
    for (int i = 0; i < kClothesKeys; ++i)
        if (now[i] != g_lookBase[i]) changed.push_back({(uint8_t)i, now[i]});
    Writer w(proto::G_MISSION_LOOK);
    w.U8((uint8_t)changed.size());
    for (auto [i, key] : changed) w.U8(i), w.U32(key);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("The mission's clothes: %zu keys changed, sent", changed.size());
}

void ApplyMissionLook(bool evenDriving = false) {
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !me->ClothesDesc()) return;
    g_lookPending = !evenDriving && me->PedState() == 50;  // PEDSTATE_DRIVING
    if (g_lookPending) return;
    memcpy(me->ClothesDesc(), g_wantKeys, sizeof g_wantKeys);
    if (game::de::Has(Id::CClothes_RebuildPlayer)) Call<void>(DE(CClothes_RebuildPlayer), me, 0);
}

void RestoreOwnLook(bool evenDriving = false) {
    if (!g_ownKeysSet || !core::IsPlayerReady()) return;
    memcpy(g_wantKeys, g_ownKeys, sizeof g_wantKeys);
    g_ownKeysSet = false;
    ApplyMissionLook(evenDriving);
}

void HandleMissionLook(uint8_t from, Reader& r) {
    uint8_t n = r.U8();
    std::vector<std::pair<uint8_t, uint32_t>> changed;
    for (uint8_t i = 0; i < n && r.Ok(); ++i) {
        uint8_t idx = r.U8();
        uint32_t key = r.U32();
        if (idx < kClothesKeys) changed.push_back({idx, key});
    }
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !me->ClothesDesc()) return;
    if (!g_ownKeysSet) {
        memcpy(g_ownKeys, me->ClothesDesc(), sizeof g_ownKeys);
        memcpy(g_wantKeys, g_ownKeys, sizeof g_wantKeys);
        g_ownKeysSet = true;
    }
    for (auto [idx, key] : changed) g_wantKeys[idx] = key;
    ApplyMissionLook();
    LOGI("The host's mission clothes (%zu keys) put on", changed.size());
}

// ---------------------------------------------------------------- person refs & relations
bool PersonRef(int handle, uint8_t& kind, uint16_t& id) {
    CPed* p = GetPed(handle);
    if (p && p == FindPlayerPed(0)) kind = 3, id = Net().MyId();
    else if (NetPed* np = p ? Peds::Instance().Find(p) : nullptr) kind = 2, id = np->netId;
    else return false;
    return true;
}
int PersonHandle(uint8_t kind, uint16_t id) {
    if (kind == 2) return Peds::Instance().HandleOf(id);
    if (kind == 3 && id == Net().MyId()) return GetPedRef(FindPlayerPed(0));
    const RemotePlayer* rp = kind == 3 ? Players::Instance().Get((uint8_t)id) : nullptr;
    return rp && rp->ped ? rp->pedHandle : -1;
}

struct NoCollide {
    uint8_t kind;
    uint16_t id;
    CVector at;
    float radius;
    int32_t model;
    uint8_t state;
    uint64_t until;
};
std::vector<NoCollide> g_noCollide;

void SendNoCollide(const int32_t* p) {
    uint8_t kind;
    uint16_t id;
    if (!PersonRef(p[6], kind, id)) return;
    const auto* f = (const float*)p;
    Writer w(proto::G_PED_NO_COLLIDE);
    w.U8(kind);
    w.U16(id);
    w.Vec({f[0], f[1], f[2]});
    w.F32(f[3]);
    w.I32(ResolvedModel(p[4]));
    w.U8((uint8_t)p[5]);
    Net().Send(proto::CH_RELIABLE, w);
}

void HandleNoCollide(uint8_t from, Reader& r) {
    NoCollide nc{};
    nc.kind = r.U8();
    nc.id = r.U16();
    Vec3 p = r.Vec();
    nc.at = {p.x, p.y, p.z};
    nc.radius = r.F32();
    nc.model = r.I32();
    nc.state = r.U8();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld() ||
        !(nc.radius > 0.0f && nc.radius < 50.0f) || nc.model <= 0 || nc.model >= 20000)
        return;
    nc.until = NowMs() + 10000;
    g_noCollide.push_back(nc);
}

void ApplyNoCollides() {
    uint64_t now = NowMs();
    for (auto it = g_noCollide.begin(); it != g_noCollide.end();) {
        int handle = PersonHandle(it->kind, it->id);
        if (handle >= 0 && handle != GetPedRef(FindPlayerPed(0))) {
            Cmd(0x0985).F(it->at.x).F(it->at.y).F(it->at.z).F(it->radius).I(it->model).I(it->state).I(handle).Run();
            LOGD("The host's mission's person %04X goes through model %d's object here too", it->id, it->model);
            it = g_noCollide.erase(it);
        } else if (now >= it->until) {
            it = g_noCollide.erase(it);
        } else {
            ++it;
        }
    }
}

constexpr uint16_t kOnTrain = 0xFFFF;
struct PersonOnCar {
    bool on;
    uint8_t kind;
    uint16_t id, car;
    CVector offset;
    int32_t heading;
    float range;
    int32_t weapon;
    uint64_t until;
};
std::vector<PersonOnCar> g_personOnCar;

bool SendPersonOnCar(bool on, const int32_t* p) {
    PersonOnCar a{};
    if (!PersonRef(p[0], a.kind, a.id)) return false;
    if (on) {
        CVehicle* v = GetVehicle(p[1]);
        NetVehicle* nv = v ? Vehicles::Instance().EnsureNetworked(v) : nullptr;
        if (!nv && !(v && v->IsTrain())) return false;
        const auto* f = (const float*)p;
        a.car = nv ? nv->netId : kOnTrain;  // a train is no shared vehicle: each game has its own (Trains)
        a.offset = CVector{f[2], f[3], f[4]};
        a.heading = p[5], a.range = f[6], a.weapon = p[7];
    }
    Writer w(proto::G_PED_ATTACH);
    w.U8(on ? 1 : 0);
    w.U8(a.kind);
    w.U16(a.id);
    w.U16(a.car);
    w.Vec({a.offset.x, a.offset.y, a.offset.z});
    w.I32(a.heading);
    w.F32(a.range);
    w.I32(a.weapon);
    Net().Send(proto::CH_RELIABLE, w);
    return true;
}

// host: a mission person put on a car, kept until it is off again. One made and tied on in the same frame far from the
// partner ("Fender Ketchup": Johnny on the hood) is shared only later, and the partner's copy ran after the car, walked
// into it or stood on its roof (30.10): it goes once shared. Its fall off with no DETACH_CHAR_FROM_CAR
// (TASK_DIVE_FROM_ATTACHMENT_AND_GET_UP at that mission's end) goes as one.
struct OnCar {
    int32_t p[8];
    bool sent;
};
std::vector<OnCar> g_onCar;
void TrackPersonOnCar(bool on, const int32_t* p, bool sent) {
    if (p[0] == GetPedRef(FindPlayerPed(0))) return;  // CJ as a gunner: his own rules (the vehicle's gun)
    g_onCar.erase(std::remove_if(g_onCar.begin(), g_onCar.end(), [&](const OnCar& c) { return c.p[0] == p[0]; }), g_onCar.end());
    if (on) {
        OnCar c{{}, sent};
        memcpy(c.p, p, sizeof c.p);
        g_onCar.push_back(c);
    }
}
void HostOnCarUpdate() {
    for (auto it = g_onCar.begin(); it != g_onCar.end();) {
        CPed* ped = GetPed(it->p[0]);
        if (!ped || !ped->AttachedTo()) {
            if (ped && it->sent) SendPersonOnCar(false, it->p);
            it = g_onCar.erase(it);
            continue;
        }
        if (!it->sent && (it->sent = SendPersonOnCar(true, it->p))) LOGD("Mission person on a car: sent once shared");
        ++it;
    }
}

// partner: the host made its vehicle's gunner (ATTACH_CHAR_TO_CAR with a gun: the minigun in the door of the helicopter
// of "The Da Nang Thang", the AK at the back of the car in "Reuniting the Families"), and the partner had nothing to do
// there. Our CJ goes on the copy of that vehicle too, on its other side with the same gun (sides 1 and 3 swapped, one in
// the middle goes 0.7 m to the right), and the host's game puts our copy there (G_PED_ATTACH). The enter key takes him
// off for the rest of that part, back where he stood, as Zero's turret does (RcToys). The attachment gives the vehicle's
// gun and takes it; our own gun of that slot comes back after.
// A vehicle's gun: CPed::AttachPedToEntity gives it with its model in memory or not, and that model brings the gun's animations
// (default.ide). 25 ms after going on the helicopter of "The Da Nang Thang" the partner's game crashed (05.11): the minigun's
// group, not loaded, in CAnimManager::BlendAnimation. The attachment waits for the model, as Zero's turret does.
bool GunModelReady(int weapon) {
    int model = -1;
    if (weapon > 0) Cmd(0x0781).I(weapon).Out(&model).Run();  // GET_WEAPONTYPE_MODEL
    if (model <= 0 || IsModelLoaded(model)) return true;
    RequestModel(model, 0);  // in the background, a frame or two
    return false;
}
struct Gunner {
    bool want = false;  // the host is a gunner on that vehicle
    uint16_t car = 0;
    CVector offset;
    int32_t side = 0, weapon = 0;
    float range = 0.0f;
    bool on = false;        // our CJ on it
    bool declined = false;  // taken off by the enter key: not again in this part
    int slotType = 0, slotAmmo = 0, held = 0;
    CVector stood;
    uint64_t triedMs = 0;
    float power = 0.0f;  // "Catalyst": the throw held so far
} g_gunner;

// Limitation: the 1.0 build also called CPed::DettachPedFromEntity when the vehicle was deleted under CJ (no detach left him
// hanging in the air); no DE row for it (followups.md), the DETACH_CHAR_FROM_CAR below only runs while CJ is still attached.
void GunnerOff(CPlayerPed* me, bool back) {
    int h = GetPedRef(me);
    Cmd(0x02AB).I(h).I(0).I(0).I(0).I(0).I(0).Run();  // SET_CHAR_PROOFS
    if (!g_gunner.weapon) Cmd(0x09A3).I(0).Run();  // DRAW_CROSSHAIR
    if (me->AttachedTo()) Cmd(0x0465).I(h).Run();  // DETACH_CHAR_FROM_CAR: the gun he held before back in hand
    Cmd(0x0555).I(h).I(g_gunner.weapon).Run();     // REMOVE_WEAPON_FROM_CHAR: the vehicle's
    if (g_gunner.slotType > 0 && g_gunner.slotAmmo > 0) GiveWeaponNow(h, g_gunner.slotType, g_gunner.slotAmmo);
    if (g_gunner.held) Cmd(0x01B9).I(h).I(g_gunner.held).Run();  // SET_CURRENT_CHAR_WEAPON
    if (back) Cmd(0x00A1).I(h).F(g_gunner.stood.x).F(g_gunner.stood.y).F(g_gunner.stood.z - 1.0f).Run();  // SET_CHAR_COORDINATES
    int32_t p[8] = {h};
    SendPersonOnCar(false, p);
    g_gunner.on = false;
    LOGI("Second gunner: off the host's vehicle%s", back ? ", back where we stood" : "");
}

// the carriage of our copy of the train the host stands on
int TrainByHost() {
    const RemotePlayer* host = Players::Instance().Get(Net().HostId());
    CPoolHeader* pool = VehiclePool();
    CVehicle* best = nullptr;
    float bestD = 40.0f;
    for (int i = 0; host && host->ped && pool && i < pool->size; ++i) {
        if (pool->byteMap[i] < 0) continue;
        auto* v = (CVehicle*)(pool->objects + (size_t)i * kVehiclePoolElemSize);
        float d = (v->GetPosition() - host->ped->GetPosition()).Length();
        if (v->IsTrain() && d < bestD) best = v, bestD = d;
    }
    return best ? GetVehicleRef(best) : -1;
}

void GunnerOn(CPlayerPed* me, int car) {
    int h = GetPedRef(me);
    if (me->InVehicle()) {  // out first, on it at the next try (a ped in a vehicle is not attached)
        CVector p = me->GetPosition();
        Cmd(0x0362).I(h).F(p.x).F(p.y).F(p.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        return;
    }
    if (!GunModelReady(g_gunner.weapon)) return;
    CVector o = g_gunner.offset;
    if (std::fabs(o.x) > 0.3f) o.x = -o.x;
    else o.x += 0.7f;
    if (int rank = PartnerRank(Net().MyId()); rank > 0) {
        static constexpr float kGunnerY[4] = {0.0f, -0.8f, 0.8f, -1.5f};
        o.y += kGunnerY[std::clamp(rank, 0, 3)];  // beside the first partner (up to 4 partners)
    }
    int side = g_gunner.side == 1 || g_gunner.side == 3 ? 4 - g_gunner.side : g_gunner.side;
    if (!g_gunner.weapon) Cmd(0x09A3).I(1).Run();  // DRAW_CROSSHAIR: the box goes where the camera looks
    g_gunner.stood = me->GetPosition();
    g_gunner.held = me->ActiveWeapon().type;
    // CWeaponInfo[eWeaponType] standard skill, m_nSlot at +0x14 (as WeaponGift.cpp; DE: map_033_anims.tsv)
    int slot = 0;
    if (g_gunner.weapon > 0 && g_gunner.weapon <= 46 && game::de::Has(Id::CWeaponInfo_aWeaponInfo))
        slot = std::clamp(Field<int32_t>((uint8_t*)DE(CWeaponInfo_aWeaponInfo) + (uintptr_t)g_gunner.weapon * 0x70, 0x14), 0, NUM_WEAPON_SLOTS - 1);
    const CWeapon& had = me->Weapons()[slot];
    g_gunner.slotType = had.type, g_gunner.slotAmmo = had.ammoTotal;  // one like the vehicle's too: its count back after
    if (me->AreaCode() != 0) Cmd(0x0860).I(h).I(0).Run(), Cmd(0x04BB).I(0).Run();  // SET_CHAR_AREA_VISIBLE, SET_AREA_VISIBLE
    Cmd(0x0464).I(h).I(car).F(o.x).F(o.y).F(o.z).I(side).F(g_gunner.range).I(g_gunner.weapon).Run();  // ATTACH_CHAR_TO_CAR
    if (!me->AttachedTo()) return;
    Cmd(0x01B9).I(h).I(g_gunner.weapon).Run();  // SET_CURRENT_CHAR_WEAPON
    Cmd(0x02AB).I(h).I(1).I(1).I(1).I(1).I(1).Run();  // SET_CHAR_PROOFS: the missions make their gunner so, or he fell off dead
    g_gunner.on = true;
    int32_t p[8] = {h, car};
    memcpy(&p[2], &o.x, 4), memcpy(&p[3], &o.y, 4), memcpy(&p[4], &o.z, 4), p[5] = side, memcpy(&p[6], &g_gunner.range, 4);
    p[7] = g_gunner.weapon;
    SendPersonOnCar(true, p);
    ui::TheChat().AddSystem(TR("Вы второй стрелок рядом с хостом. Клавиша посадки в машину снимет вас.",
                               "You are the second gunner next to the host. The enter key takes you off."));
    LOGI("Second gunner: on the host's vehicle at %.2f,%.2f,%.2f side %d, weapon %d", o.x, o.y, o.z, side, g_gunner.weapon);
}

void GunnerUpdate() {
    CPlayerPed* me = core::IsPlayerReady() ? FindPlayerPed(0) : nullptr;
    if (!me) return;
    // DE: the CPad state is dead (PORTING.md §5): the buttons through IS_BUTTON_PRESSED as RcToys and Emotes do (15 triangle =
    // the enter key, 17 circle = the fire button)
    static bool enterWas = false;
    bool enterNow = game::script::PadHeld(15);
    bool enter = enterNow && !enterWas;
    enterWas = enterNow;
    if (g_gunner.on) {
        bool leave = enter;
        if (leave) g_gunner.declined = true;
        if (leave || !me->AttachedTo() || me->Health() <= 0.0f || !g_gunner.want || !HostMissionRecent(0)) return GunnerOff(me, leave);
        // "Catalyst": the fire button powers the throw up, its release throws, as the mission does for the host (2 a frame)
        if (!g_gunner.weapon) {
            if (game::script::PadHeld(17)) {
                g_gunner.power = std::min(g_gunner.power + 2.0f, 100.0f);
            } else {
                if (g_gunner.power > 20.0f) rules::Throw(g_gunner.power);
                g_gunner.power = 0.0f;
            }
        }
        return;
    }
    if (!g_gunner.want || g_gunner.declined || !HostMissionRecent(0) || !flow::InHostWorld() || me->Health() <= 0.0f ||
        CutsceneRunning() || SceneWatched() || NowMs() - g_gunner.triedMs < 1000)
        return;
    g_gunner.triedMs = NowMs();
    if (g_gunner.car == kOnTrain) {
        if (int train = TrainByHost(); train >= 0) GunnerOn(me, train);
    } else if (NetVehicle* nv = Vehicles::Instance().Find(g_gunner.car); nv && Vehicles::Alive(*nv)) {
        GunnerOn(me, nv->handle);
    }
}

// "Shared life" (the host's choice creating the game, 0.3.3): a partner's death fails the host's story mission as the
// host's own would. FAIL_CURRENT_MISSION alone brings the mission back from its main part to its cleanup with no
// "mission failed"; the death-arrest flag (CRunningScript +0x124 in DE, 1.0 +0xD4: set by CRunningScript::Process
// 0x1410B5210 when it sends the mission through its failed part: `*(a1+292) = 1`, as the 1.0 field with the same shift
// 0x50 as m_bIsMission 0x12C/0xDC) sends it through its failed part first, as a death does.
constexpr uintptr_t kScriptDeathArrestDone = 0x124;
std::map<uint8_t, bool> g_deadBefore;
void SharedLifeUpdate() {
    for (auto& [id, rp] : Players::Instance().All()) {
        bool dead = rp.hasState && (rp.state.flags & OnFootState::F_DEAD);
        bool was = std::exchange(g_deadBefore[id], dead);
        void* s = dead && !was && Net().SharedLife() && HostOnMission() ? FindMissionScript() : nullptr;
        if (!s || !StoryMission(s)) continue;
        Field<uint8_t>(s, kScriptDeathArrestDone) = 1;
        Cmd(0x045C).Run();  // FAIL_CURRENT_MISSION
        ui::TheChat().AddSystem(Format(TR("Игрок %s погиб: миссия провалена.", "%s died: mission failed."), Net().PeerName(id).c_str()));
        LOGI("Shared life: player %d died, %.8s fails", id, Field<char[8]>(s, kScriptName));
    }
}

void HandlePersonOnCar(uint8_t from, Reader& r) {
    PersonOnCar a{};
    a.on = r.U8() != 0;
    a.kind = r.U8();
    a.id = r.U16();
    a.car = r.U16();
    Vec3 o = r.Vec();
    a.heading = r.I32();
    a.range = r.F32();
    a.weapon = r.I32();
    if (!r.Ok() || from == Net().MyId() || !std::isfinite(o.x) || !std::isfinite(o.y) || !std::isfinite(o.z) ||
        std::fabs(o.x) > 20.0f || std::fabs(o.y) > 20.0f || std::fabs(o.z) > 20.0f || !std::isfinite(a.range) ||
        a.weapon < 0 || a.weapon > 46)
        return;
    a.offset = {o.x, o.y, o.z};
    a.until = NowMs() + 10000;
    if (a.kind == 3 && a.id == Net().HostId() && from == Net().HostId() && !Net().IsHost()) {  // the host's CJ
        // on the train of "Catalyst" with no gun: the partner throws the boxes too (the players' choice, 04.11)
        g_gunner.want = a.on && (a.weapon > 0 || !_stricmp(HostMissionName().c_str(), "ryder3"));
        if (g_gunner.want) g_gunner.car = a.car, g_gunner.offset = a.offset, g_gunner.side = a.heading, g_gunner.range = a.range,
                           g_gunner.weapon = a.weapon;
        else g_gunner.declined = false;  // its next turn as a gunner is ours too
        // off at once: the host's move after it finds us off the vehicle
        if (!g_gunner.want && g_gunner.on && core::IsPlayerReady()) GunnerOff(FindPlayerPed(0), false);
    }
    std::erase_if(g_personOnCar, [&](const PersonOnCar& w) { return w.kind == a.kind && w.id == a.id; });
    g_personOnCar.push_back(a);
}

void ApplyPersonsOnCars() {
    for (auto it = g_personOnCar.begin(); it != g_personOnCar.end();) {
        int ped = PersonHandle(it->kind, it->id);
        CPed* p = ped >= 0 ? GetPed(ped) : nullptr;
        NetVehicle* nv = it->on ? Vehicles::Instance().Find(it->car) : nullptr;
        bool ready = p && p != FindPlayerPed(0) && (!it->on || (nv && Vehicles::Alive(*nv) && !p->InVehicle() && GunModelReady(it->weapon)));
        if (ready) {
            int32_t was = p->PedType();
            if (it->kind == 3) p->PedType() = 4;
            if (it->on)
                Cmd(0x0464).I(ped).I(nv->handle).F(it->offset.x).F(it->offset.y).F(it->offset.z).I(it->heading).F(it->range)
                    .I(it->weapon).Run();  // ATTACH_CHAR_TO_CAR
            else
                Cmd(0x0465).I(ped).Run();  // DETACH_CHAR_FROM_CAR
            p->PedType() = was;
            LOGD("The host's mission's person %04X %s here too", it->id, it->on ? "on its car" : "off its car");
            it = g_personOnCar.erase(it);
        } else if (NowMs() >= it->until) {
            it = g_personOnCar.erase(it);
        } else {
            ++it;
        }
    }
}

void SendFace(bool talk, int handle, int32_t ms) {
    uint8_t kind;
    uint16_t id;
    if (!PersonRef(handle, kind, id)) return;
    Writer w(proto::G_MISSION_FACE);
    w.U8(kind);
    w.U16(id);
    w.I32(talk ? std::max(ms, 1) : 0);
    Net().Send(proto::CH_RELIABLE, w);
}

void HandleMissionFace(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    uint16_t id = r.U16();
    int32_t ms = r.I32();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady()) return;
    int handle = PersonHandle(kind, id);
    if (handle < 0 || handle == GetPedRef(FindPlayerPed(0))) return;
    if (ms > 0) Cmd(0x0673).I(handle).I(std::min(ms, 60000)).Run();  // START_CHAR_FACIAL_TALK
    else Cmd(0x0674).I(handle).Run();                                // STOP_CHAR_FACIAL_TALK
}

void SendMissionIfp(bool load, const std::string& name) {
    Writer w(proto::G_MISSION_IFP);
    w.U8(load ? 1 : 0);
    w.Str(name, 24);
    Net().Send(proto::CH_RELIABLE, w);
}

void HandleMissionIfp(uint8_t from, Reader& r) {
    uint8_t load = r.U8();
    std::string name = r.Str(24);
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || name.empty()) return;
    if (load) Cmd(0x04ED).S(name.c_str()).Run();  // REQUEST_ANIMATION
    else Cmd(0x04EF).S(name.c_str()).Run();       // REMOVE_ANIMATION
}

void SendLookAt(const int32_t* p) {
    uint8_t kind, tkind;
    uint16_t id, tid;
    if (!PersonRef(p[0], kind, id) || !PersonRef(p[1], tkind, tid)) return;
    Writer w(proto::G_MISSION_LOOK_AT);
    w.U8(kind);
    w.U16(id);
    w.U8(tkind);
    w.U16(tid);
    w.I32(p[2]);
    Net().Send(proto::CH_RELIABLE, w);
}

void HandleLookAt(uint8_t from, Reader& r) {
    uint8_t kind = r.U8();
    uint16_t id = r.U16();
    uint8_t tkind = r.U8();
    uint16_t tid = r.U16();
    int32_t ms = r.I32();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady()) return;
    int who = PersonHandle(kind, id), whom = PersonHandle(tkind, tid);
    if (who < 0 || whom < 0 || who == whom || who == GetPedRef(FindPlayerPed(0))) return;
    Cmd(0x05BF).I(who).I(whom).I(std::clamp(ms, -1, 60000)).Run();  // TASK_LOOK_AT_CHAR
}

void SendHint(uint8_t op, const std::string& key) {
    Writer w(proto::G_MISSION_HINT);
    w.U8(op);
    w.Str(key, 16);
    Net().Send(proto::CH_RELIABLE, w);
}

void HandleHint(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    std::string key = r.Str(16);
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || key.empty()) return;
    if (op == 1) Cmd(0x00BC).S8(key.c_str()).I(3000).I(1).Run();  // PRINT_NOW
}

// ---------------------------------------------------------------- spotted char hook
using CanSeeFn = char (*)(CPed*, CEntity*, bool);
CanSeeFn g_origCanSee = nullptr;
char HookSpottedChar(CPed* ped, CEntity* target, bool anyAngle) {
    char seen = g_origCanSee(ped, target, anyAngle);
    if (seen || !Net().Online() || !Net().IsHost() || target != (CEntity*)FindPlayerPed(0) || !HostReplicating() ||
        !StoryMission(g_currentScript))
        return seen;
    for (auto& [id, rp] : Players::Instance().All())
        if (rp.ped && rp.ped->AreaCode() == ped->AreaCode() && g_origCanSee(ped, rp.ped, anyAngle)) {
            LOGD("The mission's ped saw player %d, not the host: spotted all the same", id);
            return 1;
        }
    return 0;
}

// ---------------------------------------------------------------- IPL edits
struct IplEdit {
    uint8_t op;
    std::string name;
};
std::vector<IplEdit> g_iplEdits;

void SendIpl(const IplEdit& e) {
    Writer w(proto::G_IPL);
    w.U8(e.op);
    w.Str(e.name, 32);
    Net().Send(proto::CH_RELIABLE, w);
}

void HandleIpl(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    std::string name = r.Str(32);
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld() || op > 2 ||
        name.empty())
        return;
    if (op == 0) Cmd(0x0776).S(name.c_str()).Run();       // REQUEST_IPL
    else if (op == 1) Cmd(0x0777).S(name.c_str()).Run();  // REMOVE_IPL
    else Cmd(0x0778).S(name.c_str()).Run();               // REMOVE_IPL_DISCREETLY
    LOGI("The host's map part %s %s here", name.c_str(), op == 0 ? "comes in" : "goes");
}

// ---------------------------------------------------------------- scenes on the engine
enum : uint8_t { SCENE_SAMPLE = 1, SCENE_END = 2 };
enum : uint8_t { SCENE_WIDE = 1, SCENE_CONTROL_OFF = 2 };

bool g_scriptCam = false;
bool CameraTake(uint16_t op) {
    return op == 0x0158 || op == 0x0159 || op == 0x0160 || (op >= 0x0679 && op <= 0x067E) || op == 0x0943 || op == 0x0944;
}

bool g_hostScene = false;
uint8_t g_hostSceneId = 0;

bool TheCameraWide() {
    return game::de::Has(Id::TheCamera_m_bWideScreenBorder) ? (Ref<uint8_t>(DE(TheCamera_m_bWideScreenBorder)) != 0) : g_hostWide;
}

bool HostScene() {
    if (CutsceneRunning() || !HostOnMission()) g_scriptCam = false;
    if (!HostReplicating() || !HostOnMission() || CutsceneRunning()) return false;
    bool wide = TheCameraWide();
    bool off = game::de::Has(Id::CPad_Pad0) ? ((Ref<uint16_t>(DE(CPad_Pad0)) & 0x20) != 0) : false;
    return (g_scriptCam && (wide || off)) || (wide && off);
}

void SendSceneEnd() {
    Writer w(proto::G_SCENE_CAM);
    w.U8(SCENE_END);
    w.U8(g_hostSceneId);
    Net().Send(proto::CH_RELIABLE, w);
}

void HostSceneUpdate() {
    static uint8_t shot = 0;
    static uint64_t sentMs = 0;
    static CVector lastSrc, sentSrc, sentFront;
    static float sentFov = 0.0f;
    if (!HostScene()) {
        if (g_hostScene) {
            SendSceneEnd();
            LOGI("Scene %u on the engine: over", g_hostSceneId);
        }
        g_hostScene = false;
        return;
    }
    CVector src = cam::Source(), front = cam::Front();
    float fov = 70.0f;
    bool cut = !g_hostScene || (src - lastSrc).Length() > 3.0f;
    if (!g_hostScene) {
        ++g_hostSceneId, shot = 0;
        LOGI("Scene %u on the engine: the partners see it", g_hostSceneId);
    }
    if (cut) ++shot;
    g_hostScene = true, lastSrc = src;
    bool moved = (src - sentSrc).Length() > 0.01f || (front - sentFront).Length() > 0.001f || std::fabs(fov - sentFov) > 0.05f;
    if (!cut && NowMs() - sentMs < (moved ? 50u : 250u)) return;
    sentMs = NowMs(), sentSrc = src, sentFront = front, sentFov = fov;
    Writer w(proto::G_SCENE_CAM);
    w.U8(SCENE_SAMPLE);
    w.U8(g_hostSceneId);
    w.U8(shot);
    w.U32((uint32_t)sentMs);
    w.Vec({src.x, src.y, src.z});
    w.Vec({front.x, front.y, front.z});
    w.F32(fov);
    CPlayerPed* me = FindPlayerPed(0);
    w.I8(me ? me->AreaCode() : 0);
    bool off = game::de::Has(Id::CPad_Pad0) ? ((Ref<uint16_t>(DE(CPad_Pad0)) & 0x20) != 0) : false;
    w.U8((TheCameraWide() ? SCENE_WIDE : 0) | (off ? SCENE_CONTROL_OFF : 0));
    Net().Send(proto::CH_STATE, w);
}

struct SceneSample {
    uint8_t scene = 0, shot = 0;
    uint32_t ms = 0;
    CVector src{}, front{};
    float fov = 70.0f;
    int8_t area = 0;
    uint8_t flags = 0;
    uint64_t recv = 0;
};
SceneSample g_scenePrev{}, g_sceneLast{};
bool g_sceneHave = false;
uint8_t g_sceneEnded = 0;
uint64_t g_sceneEndedMs = 0;
bool g_watching = false;
bool g_sceneLoading = false;
uint64_t g_sceneLoadStartedMs = 0;
bool g_sceneFadeApplied = false;

bool IsSceneLoaded(const CVector& pos) {
    if (!game::de::Has(game::de::Id::CWorld_FindGroundZFor3DCoord)) return true;
    // float(x, y, z, bool* found, CEntity** out, void* hitRecord): six args, the hit record is written through when found
    for (float up : {5.0f, 50.0f}) {
        bool found = false;
        Call<float>(DE(CWorld_FindGroundZFor3DCoord), pos.x, pos.y, pos.z + up, &found, (CEntity**)nullptr, (void*)nullptr);
        if (found) return true;
    }
    return false;
}
CVector g_shownSrc{}, g_shownFront{};
float g_shownFov = 70.0f;
uint8_t g_shownScene = 0, g_shownShot = 0;
uint64_t g_shownMs = 0, g_appliedMs = 0, g_sceneLogMs = 0;
CVector g_appliedSrc{}, g_appliedLook{};

void HandleSceneCam(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    if (op == SCENE_END) {
        uint8_t id = r.U8();
        if (from == Net().HostId() && !Net().IsHost()) {
            g_sceneEnded = id, g_sceneEndedMs = NowMs();
            g_sceneHave = false;
        }
        return;
    }
    SceneSample s{};
    s.scene = r.U8();
    s.shot = r.U8();
    s.ms = r.U32();
    Vec3 src = r.Vec(), front = r.Vec();
    s.src = {src.x, src.y, src.z};
    s.front = {front.x, front.y, front.z};
    s.fov = r.F32();
    s.area = r.I8();
    s.flags = r.U8();
    s.recv = NowMs();
    float fl = s.front.Length();
    if (!r.Ok() || op != SCENE_SAMPLE || from != Net().HostId() || Net().IsHost() || !std::isfinite(s.src.x) ||
        !std::isfinite(s.src.y) || !std::isfinite(s.src.z) || !(fl > 0.5f && fl < 1.5f) || !(s.fov > 5.0f && s.fov < 170.0f))
        return;
    if (s.scene == g_sceneEnded && NowMs() - g_sceneEndedMs < 2000) return;
    bool same = g_sceneHave && s.scene == g_sceneLast.scene;
    if (same && (int32_t)(s.ms - g_sceneLast.ms) <= 0) return;
    g_scenePrev = same && s.shot == g_sceneLast.shot ? g_sceneLast : s;
    g_sceneLast = s;
    g_sceneHave = true;
}

bool SceneWatchable(bool keep) {
    CPlayerPed* me = FindPlayerPed(0);
    const RemotePlayer* host = Players::Instance().Get(Net().HostId());
    if (!flow::InHostWorld() || !host || !host->hasState || !me) return false;
    if (me->Health() <= 0.0f) return false;
    if (g_sceneLast.area != me->AreaCode()) return false;
    float toHost = (host->state.pos - me->GetPosition()).Length(), toCamera = (g_sceneLast.src - me->GetPosition()).Length();
    if (toHost > (keep ? 150.0f : 100.0f) || toCamera > (keep ? 200.0f : 150.0f)) return false;
    return true;
}

// DBG: what the game's camera really does in a scene on the engine: the active cam's mode/source/front against what we asked
// for (the host's sample), the areas, the fade state (GET_FADING_STATUS: black or mid-fade) and whether the world is there
void LogSceneCamera(const char* why) {
    const SceneSample& s = g_sceneLast;
    CPlayerPed* me = FindPlayerPed(0);
    CVector ped = me ? me->GetPosition() : CVector{}, src = cam::Source(), front = cam::Front();
    CVector askFront = g_shownFront.Normalized();
    float off = (src - g_shownSrc).Length(), turn = (front - askFront).Length();
    LOGD("Scene %u shot %u camera (%s): mode %u source %.1f,%.1f,%.1f front %.2f,%.2f,%.2f, asked %.1f,%.1f,%.1f / %.2f,%.2f,%.2f "
         "(%.1f m, %.2f off), area %d (host %d), ped %.1f,%.1f,%.1f, fading %d, widescreen %d, world %d",
         s.scene, s.shot, why, (unsigned)cam::Mode(), src.x, src.y, src.z, front.x, front.y, front.z, g_shownSrc.x, g_shownSrc.y,
         g_shownSrc.z, askFront.x, askFront.y, askFront.z, off, turn, me ? (int)me->AreaCode() : -1, (int)s.area, ped.x, ped.y,
         ped.z, (int)Cmd(0x016B).Run(), (int)TheCameraWide(), (int)IsSceneLoaded(g_shownSrc));
    if (off > 2.0f || turn > 0.2f)
        LOGW("Scene %u: the game's camera is not the one we asked for (%.1f m, %.2f off)", s.scene, off, turn);
}

void FinishStartWatching() {
    g_sceneLoading = false;
    const SceneSample& s = g_sceneLast;
    CVector look = s.src + s.front * 10.0f;
    // Not CAMERA_PERSIST_POS/TRACK/FOV: with them DE's per-tick scripted-camera step (0x1411048C0) overwrites the active cam's
    // source, front and FOV with the scriptable lerp values (CAMERA_SET_VECTOR_MOVE/TRACK, zero here) after every CCam update
    // (the partner's front sat at 1,0,0 all scene). The 1.0 port wrote those values itself every frame; here 015F/0160 do it.
    Cmd(0x0925).Run();  // CAMERA_RESET_NEW_SCRIPTABLES: no persist flag, no lerp of an earlier scene
    Cmd(0x015F).F(s.src.x).F(s.src.y).F(s.src.z).F(0.0f).F(0.0f).F(0.0f).Run();  // SET_FIXED_CAMERA_POSITION
    Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();  // POINT_CAMERA_AT_POINT
    g_appliedSrc = s.src, g_appliedLook = look, g_appliedMs = NowMs();
    g_sceneLogMs = 0;  // the first tick logs (the game's camera is processed after this command)
    g_watching = true;
    FreezeForScene(true);
    if (g_weFaded || g_sceneFadeApplied) {
        Cmd(0x016A).I(250).I(1).Run();  // DO_FADE in: scene is up, world loaded!
        g_weFaded = false;
        g_sceneFadeApplied = false;
    }
    LOGI("The host's scene %u on the engine: watching (world loaded in %llu ms)", s.scene,
         (unsigned long long)(NowMs() - g_sceneLoadStartedMs));
}

void StartWatching() {
    const SceneSample& s = g_sceneLast;
    g_shownSrc = s.src, g_shownFront = s.front, g_shownFov = s.fov;
    g_shownScene = s.scene, g_shownShot = s.shot, g_shownMs = NowMs();
    Cmd(0x03CB).F(s.src.x).F(s.src.y).F(s.src.z).Run();  // LOAD_SCENE around camera
    if (!g_weFaded) {
        Cmd(0x016A).I(0).I(0).Run();  // Keep/make screen black until world loaded
        g_sceneFadeApplied = true;
    }
    g_sceneLoading = true;
    g_sceneLoadStartedMs = NowMs();
    FreezeForScene(true);
    LOGI("The host's scene %u on the engine: streaming world at %.1f,%.1f,%.1f", s.scene, s.src.x, s.src.y, s.src.z);
}

void StopWatching(bool restore) {
    if (!g_watching && !g_sceneLoading) return;
    g_watching = false;
    g_sceneLoading = false;
    Cmd(0x0925).Run();  // CAMERA_RESET_NEW_SCRIPTABLES
    if (restore) {
        Cmd(0x02EB).Run();  // RESTORE_CAMERA_JUMPCUT
        Cmd(0x0373).Run();  // SET_CAMERA_BEHIND_PLAYER
    }
    if (g_weFaded || g_sceneFadeApplied) {
        Cmd(0x016A).I(250).I(1).Run();  // DO_FADE in
        g_weFaded = false;
        g_sceneFadeApplied = false;
    }
    FreezeForScene(g_weWide && TheCameraWide());
    LOGI("The host's scene on the engine: over here");
}

void ApplySceneCamera() {
    const SceneSample& l = g_sceneLast;
    const SceneSample& p = g_scenePrev;
    uint64_t now = NowMs();
    if (now - g_sceneLogMs >= 1000) g_sceneLogMs = now, LogSceneCamera("tick");
    float frame = std::min(0.1f, (now - g_shownMs) / 1000.0f);
    g_shownMs = now;
    CVector v, vf;
    float vfov = 0.0f;
    uint32_t dtMs = l.ms - p.ms;
    if (p.scene == l.scene && p.shot == l.shot && dtMs >= 5 && dtMs < 1000) {
        float dt = dtMs / 1000.0f;
        v = (l.src - p.src) * (1.0f / dt), vf = (l.front - p.front) * (1.0f / dt), vfov = (l.fov - p.fov) / dt;
        if (v.Length() > 60.0f) v = vf = CVector{}, vfov = 0.0f;
    }
    float age = std::min(0.1f, (now - l.recv) / 1000.0f);
    CVector want = l.src + v * age, wantFront = l.front + vf * age;
    float wantFov = l.fov + vfov * age;
    bool snap = g_shownScene != l.scene || g_shownShot != l.shot || (want - g_shownSrc).Length() > 5.0f;
    if (snap) {
        g_shownSrc = want, g_shownFront = wantFront, g_shownFov = wantFov;
        g_shownScene = l.scene, g_shownShot = l.shot;
    } else {
        float blend = std::min(1.0f, frame * 10.0f);
        g_shownSrc += (want - g_shownSrc) * blend;
        g_shownFront += (wantFront - g_shownFront) * blend;
        g_shownFov += (wantFov - g_shownFov) * blend;
    }
    CVector look = g_shownSrc + g_shownFront.Normalized() * 10.0f;
    // The host's script asks for a shot once (015F also teleports the UE streaming actor with a blocking world load): only
    // when it moved, and every half second in case the game dropped it
    if (now - g_appliedMs < 500 && (g_shownSrc - g_appliedSrc).Length() < 0.02f && (look - g_appliedLook).Length() < 0.05f) return;
    g_appliedSrc = g_shownSrc, g_appliedLook = look, g_appliedMs = now;
    Cmd(0x015F).F(g_shownSrc.x).F(g_shownSrc.y).F(g_shownSrc.z).F(0.0f).F(0.0f).F(0.0f).Run();
    Cmd(0x0160).F(look.x).F(look.y).F(look.z).I(2).Run();
}

void PartnerSceneUpdate() {
    bool has = g_sceneHave && NowMs() - g_sceneLast.recv < 1500;
    if (g_sceneLoading) {
        if (!has || !SceneWatchable(false)) {
            StopWatching(true);
            return;
        }
        uint64_t elapsed = NowMs() - g_sceneLoadStartedMs;
        if ((elapsed >= 300 && IsSceneLoaded(g_shownSrc)) || elapsed >= 1500) {
            FinishStartWatching();
        }
        return;
    }
    if (!g_watching) {
        if (has && SceneWatchable(false)) StartWatching();
        return;
    }
    if (!has || !SceneWatchable(true)) {
        StopWatching(true);
        return;
    }
    ApplySceneCamera();
}

// ---------------------------------------------------------------- mission start/end
bool g_active = false, g_partnerMission = false;
uint64_t g_partnerMissionEndedAt = 0;
int32_t g_moneyAtStart = 0;
std::string g_missionName;

void HostStartMission(const std::string& name) {
    g_active = true;
    g_missionName = name;
    g_moneyAtStart = PlayerInfos()[0].money;
    coop_radar_hide = 1;
    ClearPartnerOnscreen();
    Writer w(proto::G_MISSION_START);
    w.Str(name, 16);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Mission started: \"%s\"", name.c_str());
    SendWait(false);
    HostScanBlips(true);
    HostSendMarked(true);
    HostSendAreas(true);
    HostSendPolicy(true);
    HostSendContacts();
}

void HandleMissionStart(uint8_t from, Reader& r) {
    std::string name = r.Str(16);
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    g_side.hostLeads = false;
    g_partnerMission = true;
    g_missionName = name;
    coop_radar_hide = 1;
    ui::TheChat().AddSystem(Format(TR("%s начал миссию.", "%s started a mission."), Net().PeerName(from).c_str()));
    LOGI("Host started mission \"%s\"", name.c_str());
}

void HostEndMission() {
    if (!g_active) return;
    g_active = false;
    coop_radar_hide = 0;
    int32_t earned = PlayerInfos()[0].money - g_moneyAtStart;
    if (earned > 0) {
        Writer rw(proto::G_MISSION_REWARD);
        rw.I32(earned);
        Net().Send(proto::CH_RELIABLE, rw);
        LOGI("Mission reward: $%d", earned);
    }
    Writer w(proto::G_MISSION_END);
    Net().Send(proto::CH_RELIABLE, w);
    LOGI("Mission ended (\"%s\")", g_missionName.c_str());
    g_sentBlips.clear();
    g_areas.clear();
    g_sentMarked.clear();
    g_lastOnscreen.clear();
    g_mapEdits.clear();
    g_iplEdits.clear();
    g_carDoors.clear();
    g_missionName.clear();
    HostSendAreas(true);
    HostSendMarked(true);
    SendWait(false);
}

void HandleMissionEnd(uint8_t from, Reader&) {
    if (from != Net().HostId() || Net().IsHost()) return;
    g_partnerMission = false;
    g_partnerMissionEndedAt = NowMs();
    coop_radar_hide = 0;
    ui::TheChat().AddSystem(Format(TR("%s завершил миссию.", "%s finished the mission."), Net().PeerName(from).c_str()));
    LOGI("Host finished mission (\"%s\")", g_missionName.c_str());
    RestoreScreen();
    ClearPartnerMarked();
    g_partnerAreas.clear();
    ClearPartnerBlips();
    ClearPartnerOnscreen();
    RestoreOwnLook(true);
    StopWatching(true);
    rules::MissionOver();
    if (g_gunner.on && core::IsPlayerReady()) GunnerOff(FindPlayerPed(0), false);
    g_gunner = {};
    g_partnerEdits.clear();
    g_noCollide.clear();
    g_personOnCar.clear();
    g_policyApplied = false;
    if (g_ownPolicy.max <= 6) ApplyPolicy(g_ownPolicy);
    for (auto it = g_missionWeapons.begin(); it != g_missionWeapons.end();) {
        TakeBackMissionWeapon(FindPlayerPed(0), *it);
        it = g_missionWeapons.erase(it);
    }
}

void HandleReward(uint8_t from, Reader& r) {
    int32_t money = r.I32();
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld() || money <= 0 || money > 100000000) return;
    PlayerInfos()[0].money += money;
    ui::TheChat().AddSystem(Format(TR("Награда за миссию: $%d.", "Mission reward: $%d."), money));
    LOGI("Reward from host: $%d", money);
}

// ---------------------------------------------------------------- side activities execution
void LeaveArena() {
    struct Exit {
        const char* job;
        int8_t area;
        float x, y, z;
    };
    static const Exit kExits[] = {{"kicksta", 14, 1105.210f, 1604.649f, 12.055f}, {"blood", 15, -2126.3f, -440.6f, 34.5f},
                                  {"cprace", 7, 2693.184f, -1699.655f, 9.389f},     {"cprace", 4, 1101.781f, 1604.578f, 11.551f}};
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !core::IsPlayerReady()) return;
    for (const Exit& e : kExits) {
        if (g_side.joined != e.job || me->AreaCode() != e.area) continue;
        int h = GetPedRef(me);
        if (me->InVehicle()) Cmd(0x0362).I(h).F(e.x + 2.0f).F(e.y).F(e.z).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        Cmd(0x04BB).I(0).Run();                                                 // SET_AREA_VISIBLE
        Cmd(0x0860).I(h).I(0).Run();                                            // SET_CHAR_AREA_VISIBLE
        Cmd(0x00A1).I(h).F(e.x + 2.0f).F(e.y).F(e.z).Run();                     // SET_CHAR_COORDINATES
        LOGI("Out of the %s arena (area %d) as the joint run ended", e.job, e.area);
        return;
    }
}

void DropJoined() {
    LeaveArena();
    g_side.owner = 0xFF;
    g_side.joined.clear();
    g_side.boardUntil = 0;
    g_side.parallel = false;
    g_side.taxiAt = 0;
    ClearPartnerBlips();
    g_partnerBlipRecords.clear();
    g_partnerAreas.clear();
    ClearPartnerMarked();
    ClearPartnerOnscreen();
}

void StartParallel() {
    g_side.parallel = true;
    ClearPartnerBlips();
    g_partnerBlipRecords.clear();
    g_partnerAreas.clear();
    ClearPartnerMarked();
    ClearPartnerOnscreen();
}

void ForgetSent() {
    g_sentBlips.clear();
    g_sentMarked.clear();
    g_lastOnscreen.clear();
    HostSendAreas(true);
}

void BoardSide() {
    if (!SideJoined() || NowMs() >= g_side.boardUntil || NowMs() - g_side.boardTryMs < 1000) return;
    g_side.boardTryMs = NowMs();
    CPlayerPed* me = FindPlayerPed(0);
    const RemotePlayer* owner = Players::Instance().Get(g_side.owner);
    if (!me || !owner || !owner->hasState || !owner->ped || me->InVehicle()) return;
    if (g_side.joined == "taxiodd" && !g_side.parallel) {
        CVector p = owner->ped->GetPosition();
        int veh = 0;
        Cmd(0x00A5).I(420).F(p.x + 3.0f).F(p.y + 3.0f).F(p.z).Out(&veh).Run();  // CREATE_CAR TAXI
        if (veh) {
            Cmd(0x036A).I(GetPedRef(me)).I(veh).I(-1).Run();  // WARP_CHAR_INTO_CAR
            g_side.taxiAt = NowMs() + 2000;
            g_side.boardUntil = 0;
            LOGI("Boarded own taxi next to side leader");
        }
    }
}

void SideUpdate() {
    if (g_side.inviteFrom != 0xFF && NowMs() >= g_side.inviteUntil) g_side.inviteFrom = 0xFF;
    if (g_side.offered && NowMs() >= g_side.offerUntil) g_side.offered = false;
    if (SideJoined() && g_side.taxiAt && NowMs() >= g_side.taxiAt) {
        g_side.taxiAt = 0;
        CPlayerPed* me = FindPlayerPed(0);
        if (me && me->InVehicle()) {
            StartParallel();
            LOGI("Started parallel taxi job");
        }
    }
    if (Net().IsHost() && SideOwning() != g_side.leadsSent) {  // before its marks: a partner who did not join leaves them out
        g_side.leadsSent = SideOwning();
        SendSide(SIDE_LEADS, 0xFF, g_side.name, g_side.leadsSent);
    }
    // a joint burglary: a thing of ours into the van, a thing we lifted, the residents woken for us (Jobs.cpp)
    const std::string& joint = SideOwning() ? g_side.name : g_side.joined;
    uint8_t other = SideOwning() ? (uint8_t)0xFF : g_side.owner;
    for (const jobs::Tell& t : jobs::Update(SideJoined() ? g_side.joined : std::string(), SideOwning() ? g_side.name : std::string())) {
        if (t.loot) SendSide(SIDE_LOOT, other, joint);
        auto at = [&](uint8_t op, int32_t value) {
            Writer w(proto::G_SIDE);
            w.U8(op), w.U8(other), w.Str(joint, 8), w.I32(value), w.Vec({t.x, t.y, t.z});
            Net().Send(proto::CH_RELIABLE, w);
        };
        if (t.taken) at(SIDE_TAKEN, t.model);
        if (t.alarm) at(SIDE_ALARM, 0);
    }
}

void HandleSide(uint8_t from, Reader& r) {
    uint8_t op = r.U8(), to = r.U8();
    std::string name = r.Str(8);
    int32_t money = r.I32();
    if (!r.Ok() || (to != 0xFF && to != Net().MyId()) || !core::IsPlayerReady() || !flow::InSharedWorld()) return;
    bool job = SideJob(name);
    std::string who = Net().PeerName(from);
    if (op == SIDE_LEADS) {
        if (from == Net().HostId()) g_side.hostLeads = money != 0;
    } else if (op == SIDE_OFFER) {
        void* own = FindMissionScript();
        if (name == "shrange" && jobs::RangeWaits(own)) own = nullptr;  // ours waiting at its marker ends as we join (Jobs.cpp)
        bool busy = own || jobs::ValetShift() || SideJoined() || (Net().IsHost() ? HostOnMission() : HostMissionRecent(0));
        if (!job || busy) {
            SendSide(SIDE_DECLINE, from, name);
            LOGI("%s's call to %s declined: busy", who.c_str(), name.c_str());
            return;
        }
        g_side.inviteFrom = from, g_side.inviteName = name, g_side.inviteUntil = NowMs() + 20000;
        LOGI("%s calls us in (%s)", who.c_str(), name.c_str());
    } else if (op == SIDE_ACCEPT) {
        if (name != g_side.name) {  // over already
            SendSide(SIDE_END, from, name);
            return;
        }
        if (SideHelps(from)) return;
        g_side.with.push_back(from), g_side.offered = false;
        ForgetSent();
        contest::Drop();
        ui::TheChat().AddSystem(Format(TR("%s принимает приглашение на %s.", "%s accepts your invitation to %s."), who.c_str(), JobTo(name).c_str()));
        if (const char* hint = CallerHint(name)) ui::TheChat().AddSystem(Format(hint, who.c_str()));
        LOGI("%s joined our side activity (%s)", who.c_str(), name.c_str());
    } else if (op == SIDE_DECLINE) {
        if (name != g_side.name || !g_side.offered) return;
        g_side.offered = false;
        ui::TheChat().AddSystem(Format(TR("%s отклоняет приглашение на %s.", "%s declines your invitation to %s."), who.c_str(), JobTo(name).c_str()));
    } else if (op == SIDE_END) {
        if (!SideJoined() || from != g_side.owner) return;
        DropJoined();
        ui::TheChat().AddSystem(Format(TR("Конец %s.", "That is the end of %s."), JobOf(name).c_str()));
        if (money > 0 && money <= 10000000) {
            PlayerInfos()[0].money += money;
            g_side.received += money;
            ui::TheChat().AddSystem(Format(TR("Награда за задание: $%d.", "Reward for the job: $%d."), money));
        }
        LOGI("%s's side activity over (%s), $%d", who.c_str(), name.c_str(), money);
    } else if (op == SIDE_PAY) {
        bool owner = SideJoined() && from == g_side.owner, helper = SideHelps(from);
        if ((!owner && !helper) || money <= 0 || money > 10000000) return;
        PlayerInfos()[0].money += money;
        g_side.received += money;
        ui::TheChat().AddSystem(owner ? Format(TR("За задание: +$%d.", "For the job: +$%d."), money)
                                      : Format(TR("За пассажиров игрока %s: +$%d.", "For %s's fares: +$%d."), who.c_str(), money));
        LOGI("%s's side activity paid us $%d", who.c_str(), money);
    } else if (op == SIDE_RESYNC) {
        if (!SideHelps(from)) return;
        ForgetSent();
        LOGI("%s is back to our side activity (%s)", who.c_str(), name.c_str());
    } else if (op == SIDE_LOOT) {
        if (!SideHelps(from)) return;
        if (int things = jobs::Stashed())
            ui::TheChat().AddSystem(Format(TR("%s кладёт вещь в фургон. Вещей в фургоне: %d.", "%s puts a thing into the van. Things in it: %d."),
                                           who.c_str(), things));
    } else if (op == SIDE_TAKEN || op == SIDE_ALARM) {  // a joint burglary's house: the same in both games (Jobs.cpp)
        Vec3 p = r.Vec();
        bool partner = SideHelps(from) || (SideJoined() && from == g_side.owner);
        if (!r.Ok() || !partner || name != "burgjb") return;
        if (op == SIDE_TAKEN) jobs::Taken(money, p.x, p.y, p.z);
        else jobs::Alarm(p.x, p.y, p.z);
        if (g_side.with.size() > 1) {  // what one of those who joined did goes on to the others: their word is the owner's
            Writer w(proto::G_SIDE);
            w.U8(op), w.U8(0xFF), w.Str(name, 8), w.I32(money), w.Vec(p);
            Net().Send(proto::CH_RELIABLE, w);
        }
    } else if (op == SIDE_LEAVE) {
        if (!SideHelps(from)) return;
        std::erase(g_side.with, from);
        ui::TheChat().AddSystem(Format(TR("%s выходит из %s.", "%s leaves %s."), who.c_str(), JobOf(name).c_str()));
        LOGI("%s left our side activity (%s)", who.c_str(), name.c_str());
    }
}

std::string OtherName() {
    if (Net().Peers().size() > 1) return TR("напарников", "your partners");
    return Net().Peers().empty() ? std::string() : Net().PeerName(Net().Peers().begin()->first);
}
bool CanCall() {
    return !g_side.name.empty() && !SideOwning() && !SideJoined() && !g_side.offered && NowMs() < g_side.offerUntil && !Net().Peers().empty();
}

std::string SideCallText(std::string& hint) {
    hint.clear();
    if (!Net().Online()) return "";
    if (g_side.inviteFrom != 0xFF) {
        hint = TR("Y - принять, N - отклонить", "Y: accept, N: decline");
        return Format(TR("%s зовёт вас на %s", "%s invites you to %s"), Net().PeerName(g_side.inviteFrom).c_str(), JobTo(g_side.inviteName).c_str());
    }
    if (CanCall()) {
        hint = contest::CanCall() ? TR("Y - позвать, U - соревноваться", "Y: invite, U: contest") : TR("Y - позвать", "Y: invite");
        return Format(TR("Позвать %s на %s?", "Invite %s to %s?"), OtherName().c_str(), JobTo(g_side.name).c_str());
    }
    if (g_side.offered && !g_side.name.empty())
        return Format(TR("Ждём ответа %s на приглашение", "Waiting for %s to answer"), OtherName().c_str());
    return jobs::LootText(hint);
}

bool SideCallKey(bool yes) {
    if (!Net().Online()) return false;
    if (g_side.inviteFrom != 0xFF) {
        uint8_t from = g_side.inviteFrom;
        std::string name = g_side.inviteName;
        g_side.inviteFrom = 0xFF;
        void* own = FindMissionScript();
        if (name == "shrange" && jobs::RangeWaits(own)) own = nullptr;
        if (yes && !own && !jobs::ValetShift()) {
            g_side.owner = from, g_side.joined = name;
            if (name != "freight")
                g_side.boardUntil = NowMs() + (name == "quarry" ? 120000 : StadiumJob(name) ? 60000 : 15000), g_side.boardTryMs = 0;
            SendSide(SIDE_ACCEPT, from, name);
            ui::TheChat().AddSystem(Format(TR("Вы приняли приглашение %s на %s.", "You accepted %s's invitation to %s."), Net().PeerName(from).c_str(), JobTo(name).c_str()));
            if (const char* hint = JoinerHint(name)) ui::TheChat().AddSystem(Format(hint, Net().PeerName(from).c_str()));
            LOGI("Joined %s's side activity (%s)", Net().PeerName(from).c_str(), name.c_str());
        } else {
            SendSide(SIDE_DECLINE, from, name);
        }
        return true;
    }
    if (yes && CanCall()) {
        g_side.offered = true;
        contest::JointCalled();
        SendSide(SIDE_OFFER, 0xFF, g_side.name);
        LOGI("Called the other player in (%s)", g_side.name.c_str());
        return true;
    }
    std::string hint;
    uint8_t id = Net().IsHost() && SideCallText(hint).empty() ? PartnerCalling() : 0xFF;
    if (id == 0xFF) return false;
    if (yes) GoToPartnerMarker(id);
    else g_callDeclined = id;
    return true;
}

bool SideCallOpenImpl() { return Net().Online() && CanCall(); }
void SideCallWithdrawImpl() { g_side.offerUntil = 0; }

// ---------------------------------------------------------------- script command dispatcher

int AirportGateAnswer(void* script, uint16_t op) {
    if ((op != 0x0471 && op != 0x00FE) || _strnicmp(Field<char[8]>(script, kScriptName), "apgate", 8)) return -1;
    const auto* p = ScriptParams();
    const auto* f = (const float*)p;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || p[0] != GetPedRef(me) || (op == 0x00FE && f[4] != 4.5f)) return -1;
    CObject* gate = op == 0x0471 ? GetObject(p[1]) : nullptr;
    if (op == 0x0471 && !gate) return -1;
    CVector at = gate ? gate->GetPosition() : CVector{f[1], f[2], f[3]};
    float rx = gate ? f[2] : f[4], ry = gate ? f[3] : f[5], rz = gate ? 0.0f : f[6];
    for (auto& [id, rp] : Players::Instance().All()) {
        if (!rp.ped || !rp.hasState || rp.ped->AreaCode() != 0) continue;
        CVector d = (rp.ped->InVehicle() ? rp.ped->Vehicle()->GetPosition() : rp.ped->GetPosition()) - at;
        if (std::fabs(d.x) < rx && std::fabs(d.y) < ry && (rz <= 0.0f || std::fabs(d.z) < rz)) return 1;
    }
    return -1;
}

// The host waits for the partner at the objective (0.3.3, the players' idea): a marker of the host's story mission that
// the host reached (LOCATE_..._2D/3D of its player at a point, with the marker drawn) counts only once a partner on its
// way is there too, so the partner does not arrive after what happened there. 45 s at most, none while the mission's
// clock is on the screen (the wait could run it out), and none for a partner off doing something else (over 300 m).
constexpr float kGoalNear = 30.0f, kGoalFar = 300.0f;
constexpr uint64_t kGoalMaxMs = 45000;
int ObjectiveAnswer(void* script, uint16_t op) {
    bool d3 = op >= 0x00FE && op <= 0x0103, d2 = op >= 0x00EC && op <= 0x00F1;
    if ((!d2 && !d3) || !Net().IsHost() || !HostReplicating() || !StoryMission(script)) return -1;
    const auto* p = ScriptParams();  // CTheScripts::ScriptParams, as the command read them
    const auto* f = (const float*)p;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || p[0] != GetPedRef(me) || !p[d3 ? 7 : 5] || Ref<uint32_t>(Onscreen())) return -1;  // the clock's variable (COnscreenTimer +0)
    CVector at{f[1], f[2], d3 ? f[3] : 0.0f}, pos = me->InVehicle() ? me->Vehicle()->GetPosition() : me->GetPosition();
    if (std::fabs(pos.x - at.x) >= f[d3 ? 4 : 3] || std::fabs(pos.y - at.y) >= f[d3 ? 5 : 4] || (d3 && std::fabs(pos.z - at.z) >= f[6]))
        return -1;  // not there: the game's own answer
    bool coming = false;
    for (auto& [id, rp] : Players::Instance().All()) {
        if (!rp.ped || !rp.hasState || (rp.state.flags & OnFootState::F_DEAD)) continue;
        CVector d = rp.ped->GetPosition() - at;
        float dist = std::sqrt(d.x * d.x + d.y * d.y);
        coming = coming || (dist > kGoalNear && dist < kGoalFar);
    }
    uint64_t now = NowMs();
    if ((g_goalWait.at - at).Length() > 1.0f || now - g_goalWait.seenMs > 3000) g_goalWait = {at, now, now, 0};  // another one
    g_goalWait.seenMs = now;
    if (!coming || now - g_goalWait.since > kGoalMaxMs) return -1;
    if (!g_goalWait.heldMs) LOGI("At the mission's marker %.0f,%.0f: waiting for the partner (%.8s)", at.x, at.y, Field<char[8]>(script, kScriptName));
    g_goalWait.heldMs = now;
    return 0;  // not there yet
}

// A vehicle job by its button (2, or square on a pad) started in the game of a player who only rode in the car: main.scm's
// R3 thread asks IS_CHAR_IN_ANY_CAR, the car's model and the button, all true beside the driver too. AMBULAN at its start
// throws the people beside its player out of the car and lets them go, and the player was one of them: CJ got out and
// walked off on his own, his controls gone (a player's comment, 02.11). In the single game the player never rides beside
// anyone and a job starts at the wheel: riding beside the other player, R3 sees this one out of any car.
bool PassengerJobButton(void* script, uint16_t op) {
    if (op != 0x00DF || !Net().Online() || _strnicmp(Field<char[8]>(script, kScriptName), "r3", 8)) return false;
    if (!game::de::Has(Id::CRunningScript_CollectParameters) || !game::de::Has(Id::CRunningScript_UpdateCompareFlag)) return false;
    CPlayerPed* me = FindPlayerPed(0);
    if (!me || !me->InVehicle() || !me->Vehicle() || me->Vehicle()->Driver() == me) return false;
    uint8_t*& ip = Field<uint8_t*>(script, kScriptIp);
    uint8_t* at = ip;
    Call<void>(DE(CRunningScript_CollectParameters), script, (int16_t)1);  // the person's handle
    if (ScriptParams()[0] != GetPedRef(me)) {
        ip = at;
        return false;
    }
    Call<void>(DE(CRunningScript_UpdateCompareFlag), script, false);
    static CVehicle* told = nullptr;
    if (told != me->Vehicle()) told = me->Vehicle(), LOGI("Riding beside the driver: the vehicle jobs' button does nothing here");
    return true;
}

// COPCAR sets each of its 12 criminals to die in its seat (SET_CHAR_FORCE_DIE_IN_CAR): CTaskComplexDieInCar then neither
// stops the car nor lets the body out, and the car of a dead driver drove on with its orders (the players' report, 08.11; the
// user's choice: as any killed driver). Without it the car brakes, the driver falls out after 2 s and the passengers stay
// seated, as with the other mission people. Its parameters taken, the flag not set.
bool CriminalsDieSeated(void* script, uint16_t op) {
    if (op != 0x0982 || !Net().Online() || _strnicmp(Field<char[8]>(script, kScriptName), "copcar", 8)) return false;
    if (!game::de::Has(Id::CRunningScript_CollectParameters)) return false;
    Call<void>(DE(CRunningScript_CollectParameters), script, (int16_t)2);  // the criminal, the flag
    return true;
}

// A script of this game lets a player go (MARK_CHAR_AS_NO_LONGER_NEEDED: an ordinary person then, out of its car and
// wandering) or takes the other player's copy out of its car (TASK_LEAVE_CAR_IMMEDIATELY). AMBULAN does both to whoever
// sits beside its player: the other player riding there got out here and walked off while it rode on in its own game.
// Players are nobody's to let go, and a copy's seat is its owner's game's to say.
bool ReleasesPlayer(void* script, uint16_t op) {
    if ((op != 0x01C2 && op != 0x0622) || !Net().Online() || !game::de::Has(Id::CRunningScript_CollectParameters)) return false;
    uint8_t*& ip = Field<uint8_t*>(script, kScriptIp);
    uint8_t* at = ip;
    Call<void>(DE(CRunningScript_CollectParameters), script, (int16_t)1);  // the person's handle
    CPed* ped = GetPed(ScriptParams()[0]);
    ip = at;
    bool copy = ped && Players::Instance().FindByPed(ped);
    if (!copy && !(op == 0x01C2 && ped && ped == FindPlayerPed(0))) return false;
    Call<void>(DE(CRunningScript_CollectParameters), script, (int16_t)(op == 0x0622 ? 2 : 1));
    static int told = 0;
    if (told++ < 5)
        LOGW("%.8s: %04X of %s: not done", Field<char[8]>(script, kScriptName), op, copy ? "the other player's copy" : "our player");
    return true;
}

// A mission that waits for a model which never loads stands still for good: "Architectural Espionage" asks for its cops
// after the photo of the blueprints and loops on HAS_MODEL_LOADED (01.11). After 10 s the model is asked for again, before
// all others (STREAMING_MISSION_REQUIRED | STREAMING_PRIORITY_REQUEST): a request lost on the way goes in again, one kept
// behind others goes first. Nothing loads at once (a file that fails is read again and again). After 15 s it is said in the
// log. Limitation: the 1.0 build also logged the model's txd and CStreaming's counters; DE has no rows for them.
struct ModelWait {
    uint64_t since = 0, last = 0;
    bool again = false, told = false;
};
std::map<int, ModelWait> g_modelWaits;
void NoteModelWait(void* script) {
    int model = ResolvedModel(ScriptParams()[0]);  // HAS_MODEL_LOADED's model, as the command read it
    if (IsModelLoaded(model)) {
        g_modelWaits.erase(model);
        return;
    }
    uint64_t now = NowMs();
    ModelWait& w = g_modelWaits[model];
    if (now - w.last > 1000) w = {now, now, false, false};  // asked for anew
    w.last = now;
    if (!w.again && now - w.since >= 10000) {
        w.again = true;
        RequestModel(model, 0x4 | 0x10);
        LOGW("%.8s has waited 10 s for model %d (state %d): asked for again, first", Field<char[8]>(script, kScriptName), model,
             ModelLoadState(model));
    }
    if (w.told || now - w.since < 15000) return;
    w.told = true;
    LOGW("%.8s has waited 15 s for model %d (state %d)", Field<char[8]>(script, kScriptName), model, ModelLoadState(model));
}

std::map<void*, const uint8_t*> g_missionThreads;

void NoteMissionThread() {
    for (void* s = game::Ref<void*>(DE(CTheScripts_pActiveScripts)); s; s = game::Field<void*>(s, 0x00))
        if (!g_missionThreads.count(s))
            g_missionThreads[s] = Field<const uint8_t*>(s, kScriptName);
}

int8_t ScriptCommand(void* script, void* handler, int command) {
    g_currentScript = script;
    const uint8_t* ip = Field<uint8_t*>(script, kScriptIp) - 2;
    uint16_t op = (uint16_t)command;
    if (PassengerJobButton(script, op) || CriminalsDieSeated(script, op) || ReleasesPlayer(script, op) || rules::SkipCommand(script, op))
        return 0;
    // A story mission moves one of main.scm's own objects, made at the game's start and never the mission's: the garage
    // door of "Fender Ketchup", the shutter of "You've Had Your Chips", Area 69's blast doors. It never reached the
    // partner. Announced before the move, where the partner's own one stands (SLIDE_OBJECT, SET_OBJECT_COORDINATES,
    // ROTATE_OBJECT, SET_OBJECT_HEADING, SET_OBJECT_ROTATION; the object in a global variable).
    if ((op == 0x034E || op == 0x01BC || op == 0x034D || op == 0x0177 || op == 0x0453) && ip[2] == 0x02 && Net().Online() &&
        Net().IsHost() && HostReplicating() && StoryMission(script))
        AnnounceScmObject(Ref<int32_t>(DE(CTheScripts_ScriptSpace) + *(const uint16_t*)(ip + 3)));
    bool dressing = (op == 0x087B || op == 0x0784 || op == 0x070D) && Net().Online() && Net().IsHost() && HostReplicating() &&
                    StoryMission(script);
    if (dressing && op != 0x070D && !g_lookBaseSet) {
        CPlayerPed* me = FindPlayerPed(0);
        if (me && me->ClothesDesc())
            memcpy(g_lookBase, me->ClothesDesc(), sizeof g_lookBase), g_lookBaseSet = true;
    }
    uint8_t cond = Field<uint8_t>(script, kScriptCondResult);
    uint16_t andOr = Field<uint16_t>(script, kScriptLogicalOp);

    int32_t jobWas = 0;
    int32_t* jobVar = Net().Online() && Field<uint8_t>(script, kScriptIsMission) ? jobs::BeforeCommand(script, op, ip, jobWas) : nullptr;
    bool story = Net().Online() && Net().IsHost() && HostReplicating() && StoryMission(script);
    if (story && !jobVar) jobVar = rules::BeforeCommand(script, ip, jobWas);  // a stretch of the mission that goes for another player
    int8_t r = ((char (*)(void*, int))handler)(script, command);
    if (jobVar) *jobVar = jobWas;
    if (story) rules::AfterCommand(op, ip);
    // DONT_REMOVE_OBJECT takes the object off the mission's list, the same frame it was made: the cabins of "Deconstruction",
    // the doors of "Small Town Bank" and the rest never reached the partner (HostScan reads that list)
    if (story && op == 0x01C7) AnnounceKeptObject(ScriptParams()[0]);
    if (op == 0x0248 && Field<uint8_t>(script, kScriptIsMission)) NoteModelWait(script);  // HAS_MODEL_LOADED in a mission

    if (op == 0x004F && Net().Online() && Net().IsHost() && MissionThread(script)) NoteMissionThread();  // START_NEW_SCRIPT
    if (op == 0x0394 && Net().Online()) SendText(TXT_TUNE, nullptr, nullptr, (uint32_t)ScriptParams()[0], 0, 0);

    if (dressing && op == 0x070D && g_lookBaseSet) SendMissionLook();
    if (CarDoorCommand(op) && Net().Online() && Net().IsHost() && HostReplicating() && StoryMission(script))
        SendCarDoor(op, ScriptParams());
    if (op == 0x0090 && ip[2] == 0x02 && *(const uint16_t*)(ip + 3) == kNoiseVar && NowMs() - g_partnerLoudMs < 1500 &&
        Net().Online() && Net().IsHost() && StoryMission(script))
        Ref<int32_t>(DE(CTheScripts_ScriptSpace) + kNoiseVar) = 100;
    if ((op == 0x04ED || op == 0x04EF || op == 0x0673 || op == 0x0674) && Net().Online() && Net().IsHost() && HostReplicating() &&
        MissionThread(script)) {
        const auto* p = ScriptParams();
        if (op == 0x04ED || op == 0x04EF) SendMissionIfp(op == 0x04ED, (const char*)(ip + 2));
        else SendFace(op == 0x0673, p[0], p[1]);
    }
    if (op == 0x05BF && Net().Online() && Net().IsHost() && HostReplicating() && StoryMission(script))
        SendLookAt(ScriptParams());
    if (op == 0x0985 && Net().Online() && Net().IsHost() && HostReplicating() && StoryMission(script))
        SendNoCollide(ScriptParams());
    if ((op == 0x0464 || op == 0x0465) && Net().Online() && Net().IsHost() && HostReplicating() && StoryMission(script))
        TrackPersonOnCar(op == 0x0464, ScriptParams(), SendPersonOnCar(op == 0x0464, ScriptParams()));
    // REMOVE_ALL_CHAR_WEAPONS of CJ (the story takes all he has), and CJ made a gunner of a turret on an object or a bike
    // (ATTACH_CHAR_TO_OBJECT, ATTACH_CHAR_TO_BIKE): the gun is the turret's, not one the mission gives to keep (#102)
    if (op == 0x048F && g_tickWeapons && ScriptParams()[0] == GetPedRef(FindPlayerPed(0)) && StoryMission(script))
        SendTakeAll(g_tickFrom);
    if ((op == 0x0464 || op == 0x0465 || op == 0x04F4 || op == 0x06A7) && g_tickWeapons &&
        ScriptParams()[0] == GetPedRef(FindPlayerPed(0)))
        g_tickWeapons->Take(FindPlayerPed(0));
    if ((op == 0x00AB || op == 0x0175 || op == 0x0519 || op == 0x0683) && Net().Online() && Net().IsHost() && HostReplicating() &&
        StoryMission(script))
        SendCarCommand(op, ScriptParams());
    if (CameraTake(op) && Net().Online() && Net().IsHost() && HostReplicating() && StoryMission(script)) g_scriptCam = true;

    if (Net().Online() && Net().IsHost()) minigames::AfterCommand(script, op, ip, HostReplicating() && StoryMission(script));
    if (Net().Online()) contest::AfterCommand(script, op, ip);
    if (Net().Online() && Net().IsHost()) courier::AfterCommand(script, op);
    if (JointValet(script)) jobs::ValetAfter(op, ip);
    if (op == 0x024F && Net().Online() && SideOwning() && Field<uint8_t>(script, kScriptIsMission)) NoteCorona();

    if (Net().Online()) {
        bool mission = Field<uint8_t>(script, kScriptIsMission);
        int answer = pool::Answer(script, op);
        if (answer < 0 && mission) answer = jobs::Answer(script, op);
        if (answer < 0 && !mission) answer = courier::Answer(script, op);
        if (answer < 0 && !mission) answer = contest::Answer(script, op);
        if (answer < 0 && !mission) answer = AirportGateAnswer(script, op);
        if (answer < 0 && mission) answer = ObjectiveAnswer(script, op);
        if (answer < 0 && story) answer = rules::Answer(script, handler, command, ip);
        if (answer < 0 && JointValet(script)) answer = jobs::ValetAnswer(op);
        if (answer < 0 && op == 0x00A3 && SideJoined() && g_side.joined == "valet" && !_strnicmp(Field<char[8]>(script, kScriptName), "valet", 5))
            answer = 0;
        if (answer >= 0) {
            Field<uint8_t>(script, kScriptCondResult) = cond;
            Field<uint16_t>(script, kScriptLogicalOp) = andOr;
            if (game::de::Has(Id::CRunningScript_UpdateCompareFlag))
                Call<void>(DE(CRunningScript_UpdateCompareFlag), script, (bool)(answer != 0));
        } else if (mission) {
            pool::AfterCommand(script, op, ip);
        }
    }

    if ((op == 0x0110 || (op == 0x0629 && ScriptParams()[0] == 181)) && Net().Online() && Net().IsHost() && HostReplicating() &&
        StoryMission(script))
        HostSendPolicy(true, op == 0x0110);
    // ALTER_WANTED_LEVEL(_NO_DROP) of the mission's player: the partner by the host gets the stars too. "The Da Nang Thang"
    // repeats it every frame from its start to its end: 190 reliable messages a second (04.11).
    if ((op == 0x010D || op == 0x010E) && ScriptParams()[0] == 0 && Net().Online() && Net().IsHost() && HostReplicating() &&
        StoryMission(script)) {
        static uint8_t lastStars = 0xFF;
        static uint64_t lastStarsMs = 0;
        uint8_t stars = (uint8_t)(std::clamp(ScriptParams()[1], 0, 6) | (op == 0x010E ? 0x80 : 0));
        if (stars != lastStars || NowMs() - lastStarsMs >= 1000) {
            lastStars = stars, lastStarsMs = NowMs();
            HostSendPolicy(true, false, stars);
        }
    }
    if ((op == 0x0363 || op == 0x088D || op == 0x03B6) && Net().Online() && Net().IsHost() && HostReplicating() && StoryMission(script)) {
        const auto* p = (const float*)ScriptParams();
        MapEdit e{op, {p[0], p[1], p[2]}, p[3], ResolvedModel(((const int32_t*)p)[4]), ((const int32_t*)p)[5]};
        if (op == 0x03B6) e.b = ResolvedModel(e.b);
        g_mapEdits.push_back(e);
        SendMapEdit(e);
        LOGI("The mission's map edit %04X at %.1f,%.1f (model %d, %d) goes to the partners", op, e.at.x, e.at.y, e.a, e.b);
    }
    return r;
}

extern "C" __attribute__((used)) int8_t CoopScriptCommand(void* script, void* handler, int command) {
    return ScriptCommand(script, handler, command);
}

#ifdef __ANDROID__
// Android: CRunningScript::Process dispatches each command inline: x8 = {handler, this-adjust 0} = table[op / 100] (or
// ProcessCommands2600To2699 for op >= 0xA8C), x0 = script, w1 = op, then `blr x8` (Process+0x170, row
// CRunningScript_Process_CommandCall). A short inline hook there points x8 at CoopScriptCommandA64 and keeps the handler,
// so the game calls ScriptCommand(script, handler, op) as PC's stub does. Scripts run on the game thread only.
uintptr_t g_cmdHandler = 0;
int8_t CoopScriptCommandA64(void* script, int command) { return ScriptCommand(script, (void*)g_cmdHandler, command); }
void OnCommandCall(GlossRegisters* r, PHookHandle) {
    g_cmdHandler = r->regs.x8;
    r->regs.x8 = (uint64_t)&CoopScriptCommandA64;
}
#endif

void MissionsResync() {
    if (!Net().IsHost()) return;
    if (g_side.leadsSent) SendSide(SIDE_LEADS, 0xFF, g_side.name, 1);
    if (g_waitSent) SendWait(true);  // waiting at a marker: sent only on change, a partner new here has not seen it
    if (g_goalWaitSent) SendWait(true, true);
    if (!g_active) return;
    Writer w(proto::G_MISSION_START);
    w.Str(g_missionName, 16);
    Net().Send(proto::CH_RELIABLE, w);
    HostScanBlips(true);
    HostSendMarked(true);
    HostSendAreas(true);
    if (g_hostFadeOut) SendScreen(SCREEN_FADE, 500, 0);
    if (g_hostWide) SendScreen(SCREEN_WIDE, 1, 0);
    g_lastOnscreen.clear();
    HostSendPolicy(true);
    HostSendContacts();
    for (const auto& me : g_mapEdits) SendMapEdit(me);
    for (const auto& ie : g_iplEdits) SendIpl(ie);
    for (auto& [h, cd] : g_carDoors) cd.sentTo = 0, SendCarDoors(h, cd);
}

void E2eMission() {
    static const bool on = getenv("SACOOP_E2E_MISSION") != nullptr;
    static int stage = 0;
    static uint64_t at = 0;
    static int blip = 0;
    if (!on || !Net().IsHost() || Net().Peers().empty() || stage == 9) return;
    uint64_t now = NowMs();
    if (!at) at = now;
    auto step = [&](uint64_t afterMs) { return now - at >= afterMs; };
    if (stage == 0 && step(1000)) {
        bool partnerHere = false;
        for (auto& [id, peer] : Net().Peers()) {
            RemotePlayer* rp = Players::Instance().Get(id);
            partnerHere |= rp && rp->hasState && NowMs() - rp->stateRecvMs < 2000;
        }
        if (!partnerHere) return;
        MissionFlag() = 1;
        stage = 1, at = now;
        LOGI("E2E: host mission flag raised");
    } else if (stage == 1 && step(2000)) {
        static GxtChar text[] = GXT("E2E mission text"), help[] = GXT("E2E mission help"), big[] = GXT("E2E mission big");
        FString f{help, (int32_t)GxtLen(help) + 1, (int32_t)GxtLen(help) + 1};
        Call<int64_t>(DE(CMessages_AddMessageJumpQ), "COOPTST", (const GxtChar*)text, 12000, (int16_t)1, (uint8_t)0);
#ifdef __ANDROID__
        Call<void>(DE(CHud_SetHelpMessage), &f, false, false, false, 0u, 0);
#else
        Call<double>(DE(CHud_SetHelpMessage), &f, (int64_t)0, (uint8_t)0, (char)0);
#endif
        Call<void>(DE(CMessages_AddBigMessageQ), (const GxtChar*)big, 6000, (uint16_t)1);
        LOGI("E2E: host text, help and big message printed");
        CPlayerPed* me = FindPlayerPed(0);
        CVector p = me->GetPosition();
        Cmd(0x018A).F(p.x + 20.0f).F(p.y + 20.0f).F(p.z).Out(&blip).Run();
        stage = 2, at = now;
    } else if (stage == 2 && step(3000)) {
        Cmd(0x0164).I(blip).Run();
        MissionFlag() = 0;
        stage = 9;
        LOGI("E2E: host mission flag lowered, blip cleared");
    }
}

void HookScriptProcess(void* script) {
    void* prev = g_currentScript;
    g_currentScript = script;
    CPlayerPed* cj = Field<uint8_t>(script, kScriptIsMission) && Net().IsHost() && HostReplicating() ? FindPlayerPed(0) : nullptr;
    WeaponSlots weapons;
    if (cj) weapons.Take(cj), g_tickFrom = cj->GetPosition();
    WeaponSlots* prevWeapons = g_tickWeapons;
    g_tickWeapons = cj ? &weapons : nullptr;
    bool save = !strncmp(Field<char[8]>(script, kScriptName), "psave1", 8), flag = save && core::IsOnMission();
    g_origScriptProcess(script);
    g_tickWeapons = prevWeapons;
    if (save && core::IsOnMission() != flag) g_saveFlag = !flag;
    g_currentScript = prev;
    if (cj && FindPlayerPed(0) == cj) SendWeaponChanges(weapons, cj);
}

class Missions : public Module {
public:
    const char* Name() const override { return "Missions"; }
    void OnInstallHooks() override {
        const Id need[] = {Id::CRunningScript_Process, Id::CPlayerPed_CanPlayerStartMission, Id::CTheScripts_StartNewScript,
                           Id::CMessages_AddMessage, Id::CMessages_AddMessageJumpQ, Id::CMessages_AddBigMessageQ,
                           Id::CMessages_ClearSmallMessagesOnly, Id::CHud_SetHelpMessage, Id::CRadar_ms_RadarTrace,
                           Id::CTheScripts_pActiveScripts, Id::CTheScripts_ScriptSpace, Id::CTheScripts_MainScriptSize,
                           Id::CTheScripts_OnAMissionFlag, Id::CTheScripts_ScriptSphereArray, Id::CUserDisplay_OnscnTimer,
                           Id::COnscreenTimer_Init, Id::CStats_LastMissionPassedName, Id::CCutsceneMgr_ms_running, Id::CText_MissionName,
                           Id::CTheScripts_OpcodeGroup3, Id::CTheScripts_OpcodeGroup6, Id::CTheScripts_HighlightImportantArea,
                           Id::C3dMarkers_PlaceMarkerSet, Id::C3dMarkers_m_aMarkerArray, Id::CTheScripts_ScriptCheckpointArray,
                           Id::CTheScripts_DrawSphere_PlaceMarkerSet_call, Id::CTheScripts_ClearArea_ClearExcitingStuffFromArea_call,
                           Id::CRadar_Draw3dMarkers_IsPlayerOnAMission, Id::CRadar_DrawCoordBlip_IsPlayerOnAMission, Id::TheCamera,
                           Id::CTheScripts_ScriptParams, Id::CStats_StatTypesInt, Id::CTheScripts_MissionCleanUp};
        for (Id id : need)
            if (!game::de::Has(id)) {
                LOGE("Missions: address row #%d unresolved: mission sync is off", (int)id);
                return;
            }
        g_origDrawSphere = (PlaceMarkerSetFn)DE(C3dMarkers_PlaceMarkerSet);
        m_hooked = mem::HookFn(DE(CRunningScript_Process), &HookScriptProcess, &g_origScriptProcess, "CRunningScript::Process") &&
                   mem::HookFn(DE(CPlayerPed_CanPlayerStartMission), &HookCanPlayerStartMission, &g_origCanStart, "CPlayerPed::CanPlayerStartMission") &&
                   mem::HookFn(DE(CTheScripts_StartNewScript), &HookStartNewScript, &g_origStartScript, "CTheScripts::StartNewScript") &&
                   mem::HookFn(DE(CMessages_AddMessage), &HookMsg, &g_origMsg, "CMessages::AddMessage") &&
                   mem::HookFn(DE(CMessages_AddMessageJumpQ), &HookMsgQ, &g_origMsgQ, "CMessages::AddMessageJumpQ") &&
                   mem::HookFn(DE(CMessages_AddBigMessageQ), &HookBigQ, &g_origBigQ, "CMessages::AddBigMessageQ") &&
                   mem::HookFn(DE(CHud_SetHelpMessage), &HookHelp, &g_origHelp, "CHud::SetHelpMessage") &&
                   mem::HookFn(DE(CMessages_ClearSmallMessagesOnly), &HookClearSmall, &g_origClearSmall, "CMessages::ClearSmallMessagesOnly") &&
                   mem::HookFn(DE(CTheScripts_OpcodeGroup3), &HookGroup3, &g_origGroup3, "CTheScripts::OpcodeGroup3") &&
                   mem::HookFn(DE(CTheScripts_OpcodeGroup6), &HookGroup6, &g_origGroup6, "CTheScripts::OpcodeGroup6") &&
                   mem::HookFn(DE(CTheScripts_HighlightImportantArea), &HookHighlight, &g_origHighlight, "CTheScripts::HighlightImportantArea") &&
#ifdef __ANDROID__
                   mem::RedirectCallFn(DE(CTheScripts_DrawSphere_PlaceMarkerSet_call), &HookDrawSpherePlace, &g_origPlaceMarker) &&
#else
                   mem::RedirectCallFn(DE(CTheScripts_DrawSphere_PlaceMarkerSet_call), &HookDrawSphere, &g_origDrawSphere) &&
#endif
                   mem::RedirectCallFn(DE(CTheScripts_ClearArea_ClearExcitingStuffFromArea_call), &HookScriptClearArea, &g_origClearArea);
        if (!m_hooked) {
            LOGE("Missions: a hook failed: mission sync is off");
            return;
        }
        if (game::de::Has(Id::CPed_OurPedCanSeeThisEntity)) {
            mem::HookFn(DE(CPed_OurPedCanSeeThisEntity), &HookSpottedChar, &g_origCanSee, "CPed::OurPedCanSeeThisEntity");
        }
        if (game::de::Has(Id::CRunningScript_Process_CommandCall)) {
            uintptr_t site = DE(CRunningScript_Process_CommandCall);
#ifdef __ANDROID__
            // short (one `b`): the long hook's 16 bytes would cover Process+0x17C, the loop's own branch target
            if (!aml->HookInline((void*)site, &OnCommandCall, true)) LOGE("Missions: the script command hook failed");
#else
            coop_cmd_ret = site + 8;
            mem::Jump(site, (const void*)&CoopScriptCommandStub);
            mem::Nop(site + 5, 3);
#endif
        }
        PatchRadar();
        flow::Link().hostMissionRecent = &HostMissionRecent;
        flow::Link().atMissionMarker = &coop::AtMissionMarker;
        Net().SetHandler(proto::G_TEXT, &HandleText);
        Net().SetHandler(proto::G_BLIP, &HandleBlip);
        Net().SetHandler(proto::G_MISSION_WAIT, &HandleMissionWait);
        Net().SetHandler(proto::G_ONSCREEN, &HandleOnscreen);
        Net().SetHandler(proto::G_MISSION_START, &HandleMissionStart);
        Net().SetHandler(proto::G_MISSION_END, &HandleMissionEnd);
        Net().SetHandler(proto::G_MISSION_REWARD, &HandleReward);
        Net().SetHandler(proto::G_MISSION_WEAPON, &HandleMissionWeapon);
        Net().SetHandler(proto::G_FADE, &HandleScreen);
        Net().SetHandler(proto::G_MARKER, &HandleMarkers);
        Net().SetHandler(proto::G_CHECKPOINTS, &HandleMarked);
        Net().SetHandler(proto::G_CONTACTS, &HandleContacts);
        Net().SetHandler(proto::G_SIDE, &HandleSide);
        Net().SetHandler(proto::G_MISSION_POLICY, &HandlePolicy);
        Net().SetHandler(proto::G_MAP_EDIT, &HandleMapEdit);
        Net().SetHandler(proto::G_IPL, &HandleIpl);
        Net().SetHandler(proto::G_VEH_SCRIPT, &HandleCarCommand);
        Net().SetHandler(proto::G_CAR_DOOR, &HandleCarDoor);
        Net().SetHandler(proto::G_NOISE, [](uint8_t from, Reader&) {
            if (Net().IsHost() && from != Net().MyId()) g_partnerLoudMs = NowMs();
        });
        Net().SetHandler(proto::G_SCENE_CAM, &HandleSceneCam);
        Net().SetHandler(proto::G_MISSION_LOOK, &HandleMissionLook);
        Net().SetHandler(proto::G_MISSION_IFP, &HandleMissionIfp);
        Net().SetHandler(proto::G_MISSION_FACE, &HandleMissionFace);
        Net().SetHandler(proto::G_MISSION_LOOK_AT, &HandleLookAt);
        Net().SetHandler(proto::G_PED_NO_COLLIDE, &HandleNoCollide);
        Net().SetHandler(proto::G_PED_ATTACH, &HandlePersonOnCar);
        Net().SetHandler(proto::G_MISSION_HINT, &HandleHint);
    }

    void OnPreProcess() override {
        if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
        if (!Net().IsHost()) {
            PartnerSceneUpdate();
            DrawHostMarkers();
        }
        if (!Net().IsHost() || SideJoined()) PlaceMissionMarkers();
    }

    void OnPostProcess() override {
        if (!m_hooked || !core::IsPlayerReady()) return;
        HealInheritedFlag();
        if (!Net().Online()) return;
        if (Net().IsHost()) {
            if (bool on = HostOnMission(); on != g_active) {
                void* s = FindMissionScript();
                on ? HostStartMission(s ? std::string(Field<char[8]>(s, kScriptName), strnlen(Field<char[8]>(s, kScriptName), 8)) : "")
                   : HostEndMission();
            }
            HostSceneUpdate();
            HostScanBlips(false);
            HostSendOnscreen();
            HostSendMarked(false);
            HostSendAreas();
            HostSendPolicy(false);
            HostSendContacts();
            ResendCarDoors();
            // the same at a marker of the mission itself (ObjectiveAnswer)
            bool goalWaiting = g_active && g_goalWait.heldMs && NowMs() - g_goalWait.heldMs < 1000;
            if (goalWaiting != g_goalWaitSent) {
                g_goalWaitSent = goalWaiting;
                if (!goalWaiting) LOGI("The mission's marker: not waiting any more");
                SendWait(goalWaiting, true);
            }
            HostOnCarUpdate();
            SharedLifeUpdate();
        } else {
            PartnerSendAt();
            UpdateOwnNoise();
            ShowMissionMarks();
            GunnerUpdate();
            KeepOwnRulesFar();
        }
        SideUpdate();
        BoardSide();
        if (!g_partnerEdits.empty() && flow::InHostWorld()) ApplyPartnerEdits();
        if (!g_noCollide.empty()) ApplyNoCollides();
        if (!g_personOnCar.empty()) ApplyPersonsOnCars();
        E2eMission();
    }

    void OnRender() override {
        if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return;
        std::string hint, text = MissionWaitText(hint);
        if (text.empty()) text = SideCallText(hint);
        if (!text.empty()) ui::SetStatusBox(text, hint);
    }

    bool OnKeyDown(int vk) override {
        if (!m_hooked || !Net().Online() || !core::IsPlayerReady()) return false;
        if (vk == 'Y' || vk == 'N') return SideCallKey(vk == 'Y');
        return false;
    }

    void OnSessionStart() override {
        g_blipsBaseline.clear();
        for (int i = 0; i < kNumTraces; ++i)
            if (Ref<uint8_t>(Trace(i) + kTraceFlags) & 2) g_blipsBaseline.insert((uint8_t)i);
        g_areas.clear();
        g_partnerAreas.clear();
        g_partnerAreasMs = 0;
        g_policyApplied = false;
        g_ownKeysSet = false;
        g_mapEdits.clear();
        g_iplEdits.clear();
        g_carDoors.clear();
        g_personOnCar.clear();
        g_noCollide.clear();
    }

    void OnSessionEnd() override {
        coop_radar_hide = 0;
        if (m_hooked && core::IsPlayerReady()) {
            RestoreScreen();
            ClearPartnerMarked();
            g_partnerAreas.clear();
            ClearPartnerBlips();
            ClearPartnerOnscreen();
            RestoreOwnLook(true);
            StopWatching(true);
            if (g_gunner.on) GunnerOff(FindPlayerPed(0), false);
            g_gunner = {};
        }
        g_active = g_partnerMission = false;
        g_waitSent = g_hostWaits = false;
        g_goalWait = {};
        g_goalWaitSent = g_hostWaitsGoal = false;
        g_hostPolicy = {};
        g_ownDensity = g_ownWanted = false;
        g_sentBlips.clear();
        g_blipsBaseline.clear();
        g_areas.clear();
        g_partnerAreas.clear();
        g_partnerAreasMs = 0;
        g_sentMarked.clear();
        g_lastOnscreen.clear();
        g_partnersAt.clear();
        g_hostContacts.clear();
        g_haveHostContacts = false;
        g_policyApplied = false;
        g_side = Side{};
        g_mapEdits.clear();
        g_partnerEdits.clear();
        g_iplEdits.clear();
        g_carDoors.clear();
        g_personOnCar.clear();
        g_noCollide.clear();
    }

    void OnPeerResync(uint8_t) override { MissionsResync(); }
    void OnPeerLeave(uint8_t id) override {
        if (!m_hooked) return;
        g_partnersAt.erase(id);
        std::erase(g_side.with, id);  // a shared side activity goes on without it
        if (id == Net().HostId()) g_side.hostLeads = false;
        if (g_side.owner == id) DropJoined();
        if (!Net().IsHost() && id == Net().HostId() && core::IsPlayerReady()) {
            RestoreScreen();
            ClearPartnerMarked();
            g_partnerAreas.clear();
            ClearPartnerBlips();
            ClearPartnerOnscreen();
            RestoreOwnLook(true);
            StopWatching(true);
            g_partnerMission = false;
            g_hostWaits = g_hostWaitsGoal = false;
            coop_radar_hide = 0;
        }
    }

    void OnGameStarted() override {
        coop_radar_hide = 0;
        g_active = g_partnerMission = false;
        g_waitSent = g_hostWaits = false;
        g_goalWait = {};
        g_goalWaitSent = g_hostWaitsGoal = false;
        g_gunner = {};
        g_hostPolicy = {};
        g_ownDensity = g_ownWanted = false;
        g_sentBlips.clear();
        g_areas.clear();
        g_partnerAreas.clear();
        g_partnerAreasMs = 0;
        g_sentMarked.clear();
        g_lastOnscreen.clear();
        g_onscreenSet = false;
        g_inheritedFlagMs = NowMs();
        g_weFaded = g_weWide = false;
        g_hostFadeOut = g_hostWide = false;
        g_policyApplied = false;
        g_ownKeysSet = false;
        g_watching = false;
        g_sceneLoading = false;
        g_sceneFadeApplied = false;
        g_side = Side{};
        g_mapEdits.clear();
        g_partnerEdits.clear();
        g_iplEdits.clear();
        g_carDoors.clear();
        g_personOnCar.clear();
        g_noCollide.clear();
    }

    void OnGameShutdown() override {
        coop_radar_hide = 0;
        g_active = g_partnerMission = false;
        g_waitSent = g_hostWaits = false;
        g_goalWait = {};
        g_goalWaitSent = g_hostWaitsGoal = false;
        g_gunner = {};
        g_hostPolicy = {};
        g_ownDensity = g_ownWanted = false;
        g_sentBlips.clear();
        g_blips.clear();
        g_areas.clear();
        g_partnerAreas.clear();
        g_partnerAreasMs = 0;
        g_placed.clear();
        g_sentMarked.clear();
        g_lastOnscreen.clear();
        g_onscreenSet = false;
        g_weFaded = g_weWide = false;
        g_hostFadeOut = g_hostWide = false;
        g_policyApplied = false;
        g_ownKeysSet = false;
        g_watching = false;
        g_sceneLoading = false;
        g_sceneFadeApplied = false;
        g_side = Side{};
        g_mapEdits.clear();
        g_partnerEdits.clear();
        g_iplEdits.clear();
        g_carDoors.clear();
        g_personOnCar.clear();
        g_noCollide.clear();
    }

private:
    bool m_hooked = false;
};

Missions g_module;
struct Reg {
    Reg() { core::RegisterModule(&g_module); }
} g_reg;

}  // namespace
void ShowOwnCounter(uint32_t varOffset, const char* label, bool on) { ShowOwnCounterImpl(varOffset, label, on); }
bool SideCallOpen() { return SideCallOpenImpl(); }
void SideCallWithdraw() { SideCallWithdrawImpl(); }


std::string MissionWaitText(std::string& hint) {
    hint.clear();
    if (!Net().Online()) return "";
    if (Net().IsHost()) {
        bool many = Net().Peers().size() > 1;
        if (g_waitSent) return many ? TR("Ждём напарников", "Waiting for your partners") : TR("Ждём напарника", "Waiting for your partner");
        if (g_goalWaitSent)
            return many ? TR("Ждём напарников у цели", "Waiting for your partners at the objective")
                        : TR("Ждём напарника у цели", "Waiting for your partner at the objective");
        uint8_t id = PartnerCalling();
        if (id == 0xFF) return "";
        hint = TR("Y - переместиться к маркеру, N - нет", "Y: go to the marker, N: no");
        return Format(TR("%s ждёт вас у маркера миссии", "%s is waiting for you at the mission marker"), Net().PeerName(id).c_str());
    }
    std::string host = Net().PeerName(Net().HostId());
    if (g_hostWaits) return Format(TR("%s ждёт вас у маркера миссии", "%s is waiting for you at the mission marker"), host.c_str());
    if (g_hostWaitsGoal) return Format(TR("%s ждёт вас у цели", "%s is waiting for you at the objective"), host.c_str());
    if (g_atSent == PW_AT) return Format(TR("Ждём %s у маркера миссии", "Waiting for %s at the mission marker"), host.c_str());
    return "";
}

std::string CutsceneSkipText(std::string&) { return ""; }
bool CutsceneSkipDecline() { return false; }
void CutsceneSkipPress() {}
void ClaimMissionFlag() { g_flagBy[0] = 0; }

bool HostMissionRecent(uint64_t graceMs) {
    return g_partnerMission || (NowMs() - g_partnerMissionEndedAt < graceMs);
}
std::string HostMissionName() { return g_partnerMission ? g_missionName : std::string(); }

bool HostReplicating() {
    return Net().Online() && Net().IsHost() && !Net().Peers().empty() && (g_active || HostOnMission());
}

void* CurrentScript() { return g_currentScript; }

bool StoryMission(void* script) {
    return script && Field<uint8_t>(script, kScriptIsMission) && HostOnMission();
}

bool MissionThread(void* script) {
    if (StoryMission(script)) return true;
    if (!script || !HostOnMission()) return false;
    for (auto& [s, base] : g_missionThreads)
        if (s == script && Field<const uint8_t*>(script, kScriptName) == base) return true;
    return false;
}

void* RunningMission() { return FindMissionScript(); }

bool OwnSchool() {
    void* s = FindMissionScript();
    for (const char* name : {"dskool", "bskool", "boat", "desert5"})
        if (s && !_strnicmp(Field<char[8]>(s, kScriptName), name, 8)) return true;
    return false;
}

bool MissionClothesUnder(void* clothes) {
    if (!g_ownKeysSet) return false;
    memcpy(clothes, g_ownKeys, sizeof g_ownKeys);
    return true;
}

void MissionWeaponUnder(int& type, int& ammo) {
    if (g_gunner.on && type == g_gunner.weapon) {  // the host's vehicle's gun in our hands: our own of that slot
        type = g_gunner.slotType, ammo = g_gunner.slotType ? g_gunner.slotAmmo : 0;
        return;
    }
    auto it = g_replaced.begin();
    type = it != g_replaced.end() ? it->second.first : 0;
    ammo = it != g_replaced.end() ? it->second.second : 0;
}

bool SharePersonOnCar(bool on, int ped, int car, float x, float y, float z) {
    int32_t p[8] = {ped, car, *(int32_t*)&x, *(int32_t*)&y, *(int32_t*)&z, 0, 0, 0};
    return SendPersonOnCar(on, p);
}

bool SceneWatched() { return g_watching; }
bool SideLeading() { return Net().Online() && SideOwning(); }
uint8_t SideLeader() { return Net().Online() ? g_side.owner : 0xFF; }
std::vector<uint8_t> SideHelpers() { return Net().Online() ? g_side.with : std::vector<uint8_t>{}; }

bool AtMissionMarker() {
    Area marker{};
    return Net().Online() && !Net().IsHost() && core::IsPlayerReady() && PartnerAtMarker(marker);
}
__attribute__((weak)) bool MissionObjectCopy(void*) { return false; }
__attribute__((weak)) bool PoolTableCopy(void*) { return false; }
__attribute__((weak)) uint16_t MissionObjectNetId(void*) { return 0; }
__attribute__((weak)) int MissionObjectCopyHandle(uint16_t) { return -1; }
__attribute__((weak)) bool PropCopyHit(void*, void*, float, int) { return false; }
__attribute__((weak)) bool PartnerHolds(void*, void**, uint64_t*) { return false; }

}  // namespace coop
