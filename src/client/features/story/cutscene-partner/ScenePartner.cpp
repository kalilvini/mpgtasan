// The host's cutscenes in the partner's game too (Definitive Edition).
//
// CCutsceneMgr is the classic one, recompiled (anim/cuts/<name>.CUT/.DAT/.IFP; docs/de/map_cutscenes.tsv): the host's game
// reports LoadCutsceneData (name) and Start (cutscene offset, interior), the partner's game replays them with the script
// opcodes LOAD_CUTSCENE / SET_CUTSCENE_OFFSET / START_CUTSCENE; the end (FinishCutscene) goes out when it happens.
//  * the partner's own ped waits at the cutscene's place (hidden, frozen) so the world around it loads, and comes back after;
//  * the host's copy is hidden on the partner's screen (the cutscene CJ is the host); on the host the partner's copy
//    stands beside the cutscene CJ;
//  * skipping takes everybody: the skip button (CCutsceneMgr::IsSkipPressed) only votes, the host skips once all said yes.
//  * the partner's character is one of the scene's people: the host's game picks where it stands and what it does in each
//    shot (SceneSpot.cpp, CS_SPOT), the partner's own player and the host's copy of the partner stand there;
//  * a partner in a car at the start gets out and back in after; one in the air, an aircraft or a boat stays out (CS_ABSENT:
//    the host's skip vote does not wait for it).
// Cutscenes that DE replaces by a UE sequence (LOAD_CUTSCENE finds the name in its hash map, no LoadCutsceneData call)
// are not synced.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "common/api/protocol/Protocol.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/player/Players.h"
#include "entities/session/Flow.h"
#include "features/story/cutscene-partner/SceneSpot.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "widgets/overlay/Overlay.h"

namespace coop {

namespace {
using namespace game;
using game::script::Cmd;
using game::de::Id;

enum : uint8_t { CS_LOAD = 1, CS_START = 2, CS_END = 3, CS_SKIP_VOTE = 4, CS_SKIP_STATE = 5, CS_SPOT = 6, CS_ABSENT = 7, CS_WIDE = 8, CS_KISS = 9 };

bool Running() { return Ref<uint8_t>(DE(CCutsceneMgr_ms_running)) != 0; }
#ifdef __ANDROID__  // Android: ms_finished is not exported; HasCutsceneFinished is true while no cutscene runs (callers pair it with Running())
bool Finished() { return Call<bool>(DE(CCutsceneMgr_HasCutsceneFinished)); }
#else
bool Finished() { return Ref<uint8_t>(DE(CCutsceneMgr_ms_finished)) != 0; }
#endif
#ifdef __ANDROID__  // ms_cutscenePlayStatus only moves at StartCutscene there: the script's own test says loaded
bool Loaded() { return game::script::Cmd(0x06B9).Run(); }  // HAS_CUTSCENE_LOADED
#else
bool Loaded() { return Ref<int32_t>(DE(CCutsceneMgr_ms_mode)) == 2; }  // 1: streaming, 2: ready / playing
#endif

int NumObjs() { return scene::CutsceneObjectCount(); }

void Send(uint8_t op, const char* name = "", int32_t area = 0, CVector at = {}) {
    Writer w(proto::G_CUTSCENE);
    w.U8(op);
    w.Str(name, 32);
    w.I32(area);
    w.Vec({at.x, at.y, at.z});
    // a load carries the host's mission text table: the partner's copy of the cutscene looks its subtitles up there
    // (CText::Get), and the partner runs no script that loads it, so each line read "<KEY> missing!"
    if (op == CS_LOAD) w.Str(game::de::Has(game::de::Id::CText_MissionName) ? (const char*)DE(CText_MissionName) : "", 8);
    Net().Send(proto::CH_RELIABLE, w);
}

// ---------------------------------------------------------------- state
using LoadFn = void (*)(const char*);
using VoidFn = void (*)();
using SkipFn = bool (*)();
LoadFn g_origLoad = nullptr;
VoidFn g_origStart = nullptr;
SkipFn g_origSkip = nullptr;

bool g_hostCs = false;            // host: a cutscene it started is reported as running
bool g_held = false;              // host: the partners copies are held at the scene's spot
char g_hostName[32] = {};         // host: the last one loaded, for a partner who joins during it
CVector g_hostOffset;
int32_t g_hostArea = 0;
std::set<uint8_t> g_absent;       // host: partners that stay out of the scene (in the air, an aircraft, a boat)
bool g_wide = false;              // host: widescreen as last sent

int g_state = 0;  // partner: 0 none, 1 loading, 2 running, 3 ending
char g_partnerName[32] = {};      // partner: name of cutscene currently loading/running (dedups host resync broadcasts)
bool g_startRequested = false;
CVector g_offset;
int32_t g_area = 0;
uint64_t g_endAt = 0;
bool g_finishCalled = false;
bool g_inScene = false;
CVector g_scenePos;
CVector g_hostEndPos;
int32_t g_hostEndArea = 0;
float g_sceneHeading = 0;
int8_t g_sceneArea = 0;
std::set<uint8_t> g_hiddenHosts;
int g_csCar = -1, g_csSeat = -1;  // partner: the vehicle and seat the scene took our player out of
bool g_ownWide = false;           // partner: we put the widescreen on
uint64_t g_fadeInAt = 0;          // partner: when the screen comes back after the scene was put up in black
bool g_placedLogged = false;

// skip vote
bool g_finishNow = false;        // IsSkipPressed answers yes once: the vote went through here / the host's cutscene ended
bool g_skipHeld = false;         // the button was down in the last frame: one press, one vote
bool g_skipOpen = false;
uint64_t g_skipSince = 0;        // host: when the vote began
std::set<uint8_t> g_skipYes;
uint8_t g_skipNo = 0xFF;         // who wants to watch on (shown for a moment)
uint64_t g_skipNoMs = 0;

// random kissing couple picked per cutscene (2 random non-absent partners when >= 2 partners are online)
uint8_t g_kissA = 0xFF, g_kissB = 0xFF, g_kissStyle = 0;
bool g_kissPicked = false;
uint32_t g_csSeq = 0;

// ---------------------------------------------------------------- skip vote
void SendSkipState() {
    Writer w(proto::G_CUTSCENE);
    w.U8(CS_SKIP_STATE);
    w.Str("", 32);
    w.I32(0);
    w.Vec({0, 0, 0});
    w.U8(g_skipOpen);
    w.U8(g_skipNo);
    w.U8((uint8_t)g_skipYes.size());
    for (uint8_t id : g_skipYes) w.U8(id);
    Net().Send(proto::CH_RELIABLE, w);
}

void CloseSkipVote(uint8_t no) {
    if (!g_skipOpen && no == 0xFF) return;
    g_skipOpen = false;
    g_skipYes.clear();
    g_skipNo = no;
    g_skipNoMs = no == 0xFF ? 0 : NowMs();
    if (Net().IsHost()) SendSkipState();
}

// a vote from a player (the host's own too); the host runs the vote
void SkipVote(uint8_t who, bool yes) {
    if (!Net().IsHost()) {
        Writer w(proto::G_CUTSCENE);
        w.U8(CS_SKIP_VOTE);
        w.Str("", 32);
        w.I32(0);
        w.Vec({0, 0, 0});
        w.U8(yes);
        Net().Send(proto::CH_RELIABLE, w);
        if (yes) g_skipYes.insert(who);  // shown at once, the host's answer follows
        return;
    }
    if (!Running()) return;
    if (!yes) return CloseSkipVote(who);
    if (!g_skipOpen) g_skipSince = NowMs(), g_skipNo = 0xFF, g_skipNoMs = 0;
    g_skipOpen = true;
    g_skipYes.insert(who);
    LOGI("Cutscene skip: player %u agreed (%zu of %zu)", who, g_skipYes.size(), Net().Peers().size() + 1);
    SendSkipState();
}

// a player whose game is in the host's world (a partner still in the menu sees no cutscene and has no say)
bool InHostWorld(uint8_t id) {
    if (id == Net().MyId()) return true;
    const RemotePlayer* rp = Players::Instance().Get(id);
    return rp && rp->ped;
}

void HostSkipUpdate() {
    if (!g_skipOpen) return;
    if (!Running() || NowMs() - g_skipSince > 15000) return CloseSkipVote(0xFF);  // over, or no answer
    if (!g_skipYes.count(Net().MyId()) || game::cam::Mode() != 17) return;      // MODE_FLYBY: the cutscene plays
    for (auto& [id, peer] : Net().Peers())
        if (InHostWorld(id) && !g_absent.count(id) && !g_skipYes.count(id)) return;
    LOGI("Cutscene skipped: everybody agreed");
    CloseSkipVote(0xFF);
    g_finishNow = true;
}

// Update (cutscene camera mode 17) asks every frame whether to skip; the script's skip check asks too
bool HookIsSkipPressed() {
    bool down = g_origSkip();
    if (!Net().Online() || Net().Peers().empty()) return down;
    if (g_finishNow) {
        g_finishNow = false;
        return true;
    }
    down = down && game::IsForeground();  // the game also says yes for a window in the background
    bool press = down && !g_skipHeld;
    g_skipHeld = down;
    if (press && !g_skipYes.count(Net().MyId())) SkipVote(Net().MyId(), true);
    return false;
}

void HandleSkip(uint8_t from, uint8_t op, Reader& r) {
    if (op == CS_SKIP_VOTE) {
        bool yes = r.U8() != 0;
        if (r.Ok() && Net().IsHost()) SkipVote(from, yes);
        return;
    }
    bool open = r.U8() != 0;
    uint8_t no = r.U8(), n = r.U8();
    std::set<uint8_t> yes;
    for (uint8_t i = 0; i < n; ++i) yes.insert(r.U8());
    if (!r.Ok() || from != Net().HostId() || Net().IsHost()) return;
    g_skipOpen = open;
    g_skipYes = std::move(yes);
    g_skipNo = no;
    g_skipNoMs = !open && no != 0xFF ? NowMs() : 0;  // a vote closes with the name of who wants to watch on
}

// ---------------------------------------------------------------- host
void SendKiss() {
    Writer w(proto::G_CUTSCENE);
    w.U8(CS_KISS);
    w.Str("", 32);
    w.I32(0);
    w.Vec({0, 0, 0});
    w.U8(g_kissA);
    w.U8(g_kissB);
    w.U8(g_kissStyle);
    Net().Send(proto::CH_RELIABLE, w);
}

void PickKissCouple() {
    if (g_kissPicked) return;
    std::vector<uint8_t> cand;
    for (auto& [id, peer] : Net().Peers()) {
        const RemotePlayer* rp = Players::Instance().Get(id);
        if (rp && rp->ped && !g_absent.count(id)) cand.push_back(id);
    }
    if (cand.size() < 2) return;
    std::mt19937 rng((uint32_t)(NowMs() ^ (++g_csSeq * 2654435761u)));
    std::shuffle(cand.begin(), cand.end(), rng);
    g_kissA = cand[0];
    g_kissB = cand[1];
    g_kissStyle = (uint8_t)(rng() % 3);
    g_kissPicked = true;
    SendKiss();
    LOGI("Cutscene kissing couple picked: %s & %s (style %u)", Net().PeerName(g_kissA).c_str(), Net().PeerName(g_kissB).c_str(),
         (unsigned)g_kissStyle);
}

scene::Spot SpotForPlayer(const scene::Spot& base, uint8_t id) {
    if (g_kissA != 0xFF && g_kissB != 0xFF) {
        if (id == g_kissA) return scene::ForKiss(base, false, g_kissStyle);
        if (id == g_kissB) return scene::ForKiss(base, true, g_kissStyle);
        // Non-kissing partners stand beside the kissing couple (ranks starting at 1 so they don't overlap center)
        int rank = 1;
        uint8_t me = Net().MyId(), host = Net().HostId();
        if (me != host && me != g_kissA && me != g_kissB && me < id) ++rank;
        for (auto& [other, peer] : Net().Peers())
            if (other != host && other != g_kissA && other != g_kissB && other < id) ++rank;
        return scene::ForReact(base, rank, (uint8_t)((g_kissStyle + id + g_kissA) % 6));
    }
    return scene::ForRank(base, PartnerRank(id));
}

void SendSpot(const scene::Spot& sp) {
    Writer w(proto::G_CUTSCENE);
    w.U8(CS_SPOT);
    w.Str("", 32);
    w.I32(0);
    w.Vec({sp.ground.x, sp.ground.y, sp.ground.z});
    w.F32(sp.heading);
    w.U8(sp.pose);
    w.U8(sp.act);
    Net().Send(proto::CH_RELIABLE, w);
}

void HookLoad(const char* name) {
    if (Net().Online() && Net().IsHost() && name) {
        // a script that clears one cutscene and loads the next in the same frame: the end goes out first
        if (g_hostCs) {
            Send(CS_END);
            g_hostCs = false;
        }
        g_absent.clear();
        g_kissA = g_kissB = 0xFF;
        g_kissPicked = false;
        strncpy(g_hostName, name, sizeof(g_hostName) - 1);
        scene::SetCutscene(name);
        scene::Prepare(name);  // before the cutscene's own streaming requests
        Send(CS_LOAD, name);
        LOGI("Cutscene %s loading (replicated)", name);
    }
    g_origLoad(name);
}

void HookStart() {
    if (Net().Online() && Net().IsHost()) {
        CPlayerPed* me = FindPlayerPed(0);
        g_hostOffset = Ref<CVector>(DE(CCutsceneMgr_ms_cutsceneOffset));
        g_hostArea = me ? me->AreaCode() : 0;
        g_wide = game::cam::WideScreenOn();
        Send(CS_START, "", g_hostArea | (g_wide ? 0x100 : 0), g_hostOffset);  // bit 8: widescreen on
        g_hostCs = true;
        LOGI("Cutscene %s starting (replicated): offset %.1f,%.1f,%.1f area %d wide %d", g_hostName, g_hostOffset.x, g_hostOffset.y,
             g_hostOffset.z, g_hostArea, g_wide);
    }
    g_origStart();
}

void ReleasePartners() {
    scene::ReleaseAll();
    g_held = false;
}

// the partner's copy where the scene's spot is; none chosen (or no cutscene CJ): beside the cutscene CJ
void HostHoldPartners() {
    PickKissCouple();
    scene::TrackCj();
    scene::Analyse();
    scene::Spot sp;
    if (scene::TakeDecision(sp)) SendSpot(sp);
    CEntity* cj = scene::CutsceneCj();
    CVector cjPos = scene::CutsceneCjPos(cj);
    CMatrix* m = cj ? cj->Matrix() : nullptr;
    bool haveSpot = scene::CurrentSpot(sp);
    if (!haveSpot && cjPos.Length2D() < 10.0f && g_hostOffset.Length2D() < 10.0f) return;
    g_held = true;
    float heading = m ? std::atan2(-m->forward.x, m->forward.y) : (haveSpot ? sp.heading : 0.0f);
    int k = 0;
    for (auto& [id, peer] : Net().Peers()) {
        const RemotePlayer* rp = Players::Instance().Get(id);
        if (!rp || !rp->ped || g_absent.count(id)) continue;
        if (haveSpot && sp.ground.Length2D() > 10.0f) {
            scene::Hold(rp->ped, SpotForPlayer(sp, id));  // kissing couple + other partners placed the same in all games
            if (k++ == 0 && !g_placedLogged) {
                g_placedLogged = true;
                LOGI("Cutscene partner copy placed at %.1f,%.1f,%.1f (CJ %.1f,%.1f,%.1f)", rp->ped->GetPosition().x, rp->ped->GetPosition().y,
                     rp->ped->GetPosition().z, cjPos.x, cjPos.y, cjPos.z);
            }
            continue;
        }
        CVector base = cjPos.Length2D() > 10.0f ? cjPos : g_hostOffset;
        if (base.Length2D() < 10.0f) continue;
        CVector p = base + CVector{2.0f + 0.9f * (float)k++, 0.0f, 0.0f};
        Cmd(0x04D7).I(rp->pedHandle).I(1).Run();                       // FREEZE_CHAR_POSITION
        Cmd(0x00A1).I(rp->pedHandle).F(p.x).F(p.y).F(p.z - 1.0f).Run();  // SET_CHAR_COORDINATES
        rp->ped->CurrentRotation() = rp->ped->AimingRotation() = heading;
        if (!g_placedLogged) {
            g_placedLogged = true;
            LOGI("Cutscene partner copy placed at %.1f,%.1f,%.1f (fallback, CJ %.1f,%.1f,%.1f, offset %.1f,%.1f,%.1f)",
                 p.x, p.y, p.z, cjPos.x, cjPos.y, cjPos.z, g_hostOffset.x, g_hostOffset.y, g_hostOffset.z);
        }
    }
}

void HostUpdate() {
    bool cs = Running();
    if (g_hostCs && (!cs || Finished())) {
        CPlayerPed* me = FindPlayerPed(0);
        CVector hostPos = me ? me->GetPosition() : CVector{};
        int32_t hostArea = me ? me->AreaCode() : 0;
        Send(CS_END, "", hostArea, hostPos);
        g_hostCs = false;
        LOGI("Cutscene ended (replicated, host at %.1f,%.1f,%.1f area %d)", hostPos.x, hostPos.y, hostPos.z, hostArea);
    }
    if (cs && g_hostCs) {
        HostHoldPartners();
        if (bool wide = game::cam::WideScreenOn(); wide != g_wide) {  // the black bars of the scene
            g_wide = wide;
            Send(CS_WIDE, "", wide);
        }
    } else if (g_held) {
        ReleasePartners();
    }
    HostSkipUpdate();
}

// ---------------------------------------------------------------- partner
// Our player waits at the cutscene's place (hidden, frozen): the world around it loads and stays; the scene's spot (Hold)
// shows it once the host has chosen one.
void EnterScene() {
    CPlayerPed* me = FindPlayerPed(0);
    int h = GetPedRef(me);
    if (!g_inScene) {
        g_inScene = true;
        g_scenePos = me->GetPosition();
        g_sceneHeading = me->CurrentRotation();
        g_sceneArea = me->AreaCode();
        g_csCar = g_csSeat = -1;
        g_hostEndPos = {};
        g_hostEndArea = 0;
        if (CVehicle* v = me->InVehicle() ? me->Vehicle() : nullptr) {  // out of the car for the scene, back in after
            g_csCar = GetVehicleRef(v);
            g_csSeat = PassengerSeatOf(v, me);
            Cmd(0x0362).I(h).F(g_offset.x).F(g_offset.y).F(g_offset.z + 1.0f).Run();  // WARP_CHAR_FROM_CAR_TO_COORD
        }
    }
    Cmd(0x01B4).I(0).I(0).Run();  // SET_PLAYER_CONTROL off
    Cmd(0x016A).I(0).I(0).Run();  // DO_FADE: black while the world around the scene loads
    Cmd(0x04BB).I(g_area).Run();  // SET_AREA_VISIBLE: cutscenes in interiors
    Cmd(0x0860).I(h).I(g_area).Run();
    Cmd(0x04D7).I(h).I(1).Run();                                               // FREEZE_CHAR_POSITION
    Cmd(0x00A1).I(h).F(g_offset.x).F(g_offset.y).F(g_offset.z).Run();         // SET_CHAR_COORDINATES
    Cmd(0x0337).I(h).I(0).Run();                                               // SET_CHAR_VISIBLE off
    Cmd(0x03CB).F(g_offset.x).F(g_offset.y).F(g_offset.z).Run();              // LOAD_SCENE around the cutscene
    g_fadeInAt = NowMs() + 1200;
}

// back into the vehicle the scene took us out of, as a mission script does with CJ
void ReturnToCar() {
    CVehicle* v = g_csCar >= 0 ? GetVehicle(g_csCar) : nullptr;
    int h = GetPedRef(FindPlayerPed(0));
    // only where it was left: a car that moved or sank meanwhile (its ground was not loaded) stays where it is
    bool there = v && (v->GetPosition() - g_scenePos).Length() < 6.0f;
    if (there && v->Health() > 0.0f) {
        if (g_csSeat < 0) {
            if (!v->Driver()) {
                Cmd(0x036A).I(h).I(g_csCar).Run();  // WARP_CHAR_INTO_CAR
                LOGI("Back in the vehicle the cutscene took us out of");
            }
        } else {
            int seat = g_csSeat < v->MaxPassengers() && !v->Passengers()[g_csSeat] ? g_csSeat : -1;
            if (seat < 0) {
                for (int s = 0; s < v->MaxPassengers() && s < 8; ++s)
                    if (!v->Passengers()[s]) {
                        seat = s;
                        break;
                    }
            }
            if (seat >= 0) {
                Cmd(0x0430).I(h).I(g_csCar).I(seat).Run();  // WARP_CHAR_INTO_CAR_AS_PASSENGER
                LOGI("Back in the vehicle the cutscene took us out of (seat %d)", seat);
            }
        }
    }
    g_csCar = g_csSeat = -1;
}

void LeaveScene() {
    for (uint8_t id : g_hiddenHosts)
        if (const RemotePlayer* rp = Players::Instance().Get(id); rp && rp->ped) {
            rp->ped->Flags() |= 0x80;
            Cmd(0x04D7).I(rp->pedHandle).I(0).Run();
        }
    g_hiddenHosts.clear();
    scene::ReleaseAll();
    if (!g_inScene) return;
    g_inScene = false;
    CPlayerPed* me = FindPlayerPed(0);
    int h = GetPedRef(me);

    CVector dest = g_scenePos;
    int8_t destArea = g_sceneArea;
    if (g_hostEndPos.Length2D() > 10.0f && (g_hostEndPos - g_offset).Length2D() > 50.0f) {
        dest = g_hostEndPos + PartnerSide(g_sceneHeading, Net().MyId(), 1.2f);
        destArea = (int8_t)g_hostEndArea;
    }

    Cmd(0x04BB).I(destArea).Run();       // SET_AREA_VISIBLE
    Cmd(0x0860).I(h).I(destArea).Run();  // SET_CHAR_AREA_VISIBLE
    Cmd(0x04D7).I(h).I(0).Run();         // FREEZE_CHAR_POSITION off
    Cmd(0x0337).I(h).I(1).Run();         // SET_CHAR_VISIBLE on
    Cmd(0x0792).I(h).Run();              // CLEAR_CHAR_TASKS_IMMEDIATELY: the scene's animation stops
    Cmd(0x00A1).I(h).F(dest.x).F(dest.y).F(dest.z - 1.0f).Run();
    me->CurrentRotation() = me->AimingRotation() = g_sceneHeading;

    // Stream world around destination synchronously before showing player
    Cmd(0x03CB).F(dest.x).F(dest.y).F(dest.z).Run();  // LOAD_SCENE around destination

    ReturnToCar();
    LOGI("Cutscene finished: player restored to %.1f,%.1f,%.1f (area %d), world loaded", dest.x, dest.y, dest.z, destArea);
}

// what the mission script does after a cutscene
void PartnerClear() {
    Cmd(0x02EA).Run();  // CLEAR_CUTSCENE: resets ms_running
    LeaveScene();
    if (g_ownWide) Cmd(0x02A3).I(0).Run();  // SWITCH_WIDESCREEN off
    g_ownWide = false;
    Cmd(0x016A).I(500).I(1).Run();  // DO_FADE in: the scene ends dark
    Cmd(0x02EB).Run();            // RESTORE_CAMERA_JUMPCUT
    Cmd(0x01B4).I(0).I(1).Run();  // SET_PLAYER_CONTROL on
    g_state = 0;
    g_partnerName[0] = 0;
    g_absent.clear();
    g_kissA = g_kissB = 0xFF;
    g_kissPicked = false;
    g_fadeInAt = 0;
    g_finishNow = g_finishCalled = g_startRequested = false;
    LOGI("Host cutscene finished here");
}

void PartnerEnd() {
    if (g_state == 2) g_state = 3, g_endAt = NowMs(), g_finishCalled = false, g_finishNow = true;
    else if (g_state == 1) g_state = 3, g_endAt = NowMs();
}

void SendAbsent() {
    Send(CS_ABSENT);
}

void HandleCutscene(uint8_t from, Reader& r) {
    uint8_t op = r.U8();
    std::string name = r.Str(32);
    int32_t area = r.I32();
    Vec3 at = r.Vec();
    std::string table = op == CS_LOAD ? r.Str(8) : std::string();
    if (op == CS_SKIP_VOTE || op == CS_SKIP_STATE) return HandleSkip(from, op, r);
    if (op == CS_ABSENT) {  // a partner out of the scene: skip vote and partner cutscene placement ignore it
        if (r.Ok()) {
            g_absent.insert(from);
            if (Net().IsHost()) {
                g_skipYes.erase(from);
                if (from == g_kissA || from == g_kissB) g_kissA = g_kissB = 0xFF, g_kissPicked = false;
            }
        }
        return;
    }
    if (!r.Ok() || from != Net().HostId() || Net().IsHost() || !core::IsPlayerReady() || !flow::InHostWorld()) return;
    if (op == CS_LOAD) {
        // Ignore duplicate CS_LOAD for the cutscene already loading/playing (e.g. host broadcast on another peer's resync)
        if ((g_state == 1 || g_state == 2) && g_partnerName[0] && !_stricmp(g_partnerName, name.c_str())) return;
        // the previous one is cleared first (its end may come in the same frame as the next load)
        if (g_state == 2) PartnerEnd();
        if (g_state != 0) PartnerClear();
        strncpy(g_partnerName, name.c_str(), sizeof g_partnerName - 1);
        g_partnerName[sizeof g_partnerName - 1] = 0;
        // An aircraft, a boat or the air (a parachute, a jetpack) stays out of the scene: loading takes the player out of its
        // vehicle, and after it the player would be back in mid-air or in the water, with the aircraft gone on. A car or a
        // bike gets out and back in.
        CPlayerPed* me = FindPlayerPed(0);
        int type = me->InVehicle() && me->Vehicle() ? me->Vehicle()->VehicleSubClass() : -1;
        bool flying = type == VEHICLE_TYPE_HELI || type == VEHICLE_TYPE_PLANE || type == VEHICLE_TYPE_BOAT || type == VEHICLE_TYPE_FHELI ||
                      type == VEHICLE_TYPE_FPLANE || (type < 0 && !(me->PedFlags() & 1));  // bIsStanding
        if (flying) {
            LOGI("Host cutscene %s: not here, our player is in the air or on the water", name.c_str());
            SendAbsent();
            return;
        }
        LOGI("Host cutscene %s: loading here%s", name.c_str(), me->InVehicle() ? " (out of the car for it)" : "");
        scene::SetCutscene(name.c_str());
        scene::Prepare(name.c_str());
        Cmd(0x02E4).S8(name.c_str()).Run();  // LOAD_CUTSCENE
        if (!table.empty() && game::de::Has(game::de::Id::CText_MissionName)) {
            char* ns = (char*)DE(CText_MissionName);
            strncpy(ns, table.c_str(), 8);
            ns[8] = 0;
        }
        g_state = 1;
        g_startRequested = false;
    } else if (op == CS_START) {
        if (g_state == 2) return;  // already running this cutscene (duplicate broadcast on another peer's resync)
        g_startRequested = true;
        g_area = area & 0xFF;
        g_offset = {at.x, at.y, at.z};
        if (area & 0x100) g_ownWide = true, Cmd(0x02A3).I(1).Run();  // SWITCH_WIDESCREEN: the scene's black bars
    } else if (op == CS_WIDE) {
        if (g_state == 2) {
            g_ownWide = area != 0;
            Cmd(0x02A3).I(area != 0).Run();
        }
    } else if (op == CS_SPOT) {
        scene::Spot sp;
        sp.ground = {at.x, at.y, at.z};
        sp.heading = r.F32();
        sp.pose = (scene::Pose)std::min<uint8_t>(r.U8(), scene::POSE_WAY);
        sp.act = r.U8();
        if (sp.ground.Length2D() < 10.0f) {
            sp.ground = g_offset.Length2D() > 10.0f ? g_offset + CVector{2.0f, 0.0f, 0.0f} : g_scenePos;
        }
        if (r.Ok()) scene::FollowSpot(sp);
    } else if (op == CS_KISS) {
        uint8_t a = r.U8(), b = r.U8(), style = r.U8();
        if (r.Ok()) g_kissA = a, g_kissB = b, g_kissStyle = style;
    } else if (op == CS_END) {
        g_hostEndPos = {at.x, at.y, at.z};
        g_hostEndArea = area & 0xFF;
        LOGI("Host cutscene ended (state %d, running %d, host at %.1f,%.1f,%.1f area %d)", g_state, Running(),
             g_hostEndPos.x, g_hostEndPos.y, g_hostEndPos.z, g_hostEndArea);
        PartnerEnd();
    }
}

void HidePartnerHost() {
    if (const RemotePlayer* host = Players::Instance().Get(Net().HostId()); host && host->ped) {
        host->ped->Flags() &= ~0x80u;  // the cutscene CJ is the host
        if (g_hiddenHosts.insert(Net().HostId()).second) Cmd(0x04D7).I(host->pedHandle).I(1).Run();  // FREEZE_CHAR_POSITION
    }
}

void PartnerUpdate() {
    if (g_state == 1 && g_startRequested && Loaded()) {
        EnterScene();
        Cmd(0x0244).F(g_offset.x).F(g_offset.y).F(g_offset.z).Run();  // SET_CUTSCENE_OFFSET
        Cmd(0x02E7).Run();                                             // START_CUTSCENE
        g_state = 2;
        g_placedLogged = false;
        LOGI("Host cutscene started here");
    } else if (g_state == 2) {
        HidePartnerHost();
        if (g_fadeInAt && NowMs() > g_fadeInAt) g_fadeInAt = 0, Cmd(0x016A).I(500).I(1).Run();  // DO_FADE in: the scene is up
        scene::TrackCj();
        scene::Spot sp;
        CPlayerPed* me = FindPlayerPed(0);
        if (scene::CurrentSpot(sp)) {
            if (sp.ground.Length2D() < 10.0f) {
                sp.ground = g_offset.Length2D() > 10.0f ? g_offset + CVector{2.0f, 0.0f, 0.0f} : g_scenePos;
            }
            scene::Hold(me, SpotForPlayer(sp, Net().MyId()));
            for (auto& [id, peer] : Net().Peers()) {
                if (id == Net().HostId() || g_absent.count(id)) continue;
                if (const RemotePlayer* rp = Players::Instance().Get(id); rp && rp->ped)
                    scene::Hold(rp->ped, SpotForPlayer(sp, id));
            }
            if (!g_placedLogged) {
                g_placedLogged = true;
                CEntity* cj = scene::CutsceneCj();
                CVector p = me->GetPosition(), c = scene::CutsceneCjPos(cj);
                LOGI("Cutscene partner placed at %.1f,%.1f,%.1f: %.1f m from the cutscene CJ (%.1f,%.1f,%.1f), %.1f m from where it was (%.1f,%.1f,%.1f), %s",
                     p.x, p.y, p.z, (p - c).Length2D(), c.x, c.y, c.z, (p - g_scenePos).Length2D(), g_scenePos.x, g_scenePos.y, g_scenePos.z,
                     scene::Describe(sp));
            }
        }
    } else if (g_state == 3) {
        uint64_t now = NowMs();
        if (!Running() || Finished()) {
            PartnerClear();
        } else if (!g_finishCalled && now - g_endAt > 2500) {  // the skip check was not asked (no fly-by camera yet)
            g_finishCalled = true;
            g_finishNow = false;
            Call<void>(DE(CCutsceneMgr_FinishCutscene));
        } else if (now - g_endAt > 8000) {
            PartnerClear();
        }
    }
}

// ---------------------------------------------------------------- E2E
// tools/e2e/cutscenes.py has no script channel into the game: SACOOP_E2E_CUTSCENE=<name>[,<name>...] makes the server's
// host, once the partner is there, load the first of the names that loads, start it at its feet, and clear it after
// the end; every game presses the skip button (as a vote) a few seconds into the running cutscene.
void E2eCutscene() {
    static const char* env = getenv("SACOOP_E2E_CUTSCENE");
    if (!env) return;
    static std::vector<std::string> names;
    static int stage = 0, idx = 0;
    static uint64_t at = 0;
    if (names.empty()) {
        std::string s = env;
        for (size_t i = 0; i < s.size();) {
            size_t j = s.find(',', i);
            if (j == std::string::npos) j = s.size();
            if (j > i) names.push_back(s.substr(i, j - i));
            i = j + 1;
        }
    }
    uint64_t now = NowMs();
    CPlayerPed* me = FindPlayerPed(0);
    if (stage == 0) {
        bool partner = false;
        for (auto& [id, peer] : Net().Peers())
            if (InHostWorld(id)) partner = true;
        if (!partner || !me || me->InVehicle() || Running()) return;  // (the new game's own sweet1 mission and its cutscene come first: waited out)
        if (!at) at = now;
        if (now - at < 45000 || idx >= (int)names.size()) return;
        LOGI("E2E: host loads cutscene %s", names[idx].c_str());
        Cmd(0x02E4).S8(names[idx].c_str()).Run();  // LOAD_CUTSCENE
        stage = 1, at = now;
    } else if (stage == 1) {
        if (Loaded()) {
            CVector p = me->GetPosition();
            LOGI("E2E: host cutscene %s loaded (%d objects before Start)", names[idx].c_str(), NumObjs());
            Cmd(0x01B4).I(0).I(0).Run();                      // SET_PLAYER_CONTROL off
            CVector o{p.x, p.y, p.z - 1.0f};
            if (scene::WayStart(names[idx].c_str(), o)) o.x += 3.0f;  // the ways are in the scene's own place: start there (CJ stands at the offset, 1 m up)
            Cmd(0x0244).F(o.x).F(o.y).F(o.z).Run();            // SET_CUTSCENE_OFFSET
            Cmd(0x02E7).Run();                                // START_CUTSCENE
            stage = 2, at = now;
        } else if (now - at > 20000) {  // not a cutscene of the classic loader here (DE plays it as a UE sequence): the next name
            LOGI("E2E: host cutscene %s did not load (mode %d)", names[idx].c_str(), Ref<int32_t>(DE(CCutsceneMgr_ms_mode)));
            Cmd(0x02EA).Run();  // CLEAR_CUTSCENE
            ++idx, stage = 0, at = 0;
        }
    } else if (stage == 2) {
        if (Running()) {
            CEntity* cj = scene::CutsceneCj();
            CVector c = cj ? cj->GetPosition() : CVector{};
            LOGI("E2E: host cutscene running (%d objects after Start, CJ %s at %.1f,%.1f,%.1f)", NumObjs(), cj ? "found" : "missing", c.x, c.y, c.z);
#ifdef __ANDROID__  // Android: the PC list offsets around ms_mode do not hold here, so log only the proven values
            LOGI("E2E: cutscene objects %d, mode %d", NumObjs(), Ref<int32_t>(DE(CCutsceneMgr_ms_mode)));
#else
            uintptr_t mode = DE(CCutsceneMgr_ms_mode), off = DE(CCutsceneMgr_ms_cutsceneOffset);
            LOGI("E2E: cutscene lists: models %d, cut objects %d, second list %d, objs %d, mode %d", Ref<int32_t>(mode - 0x18), Ref<int32_t>(mode - 0x24),
                 Ref<int32_t>(off + 0x28), NumObjs(), Ref<int32_t>(mode));
#endif
            stage = 3, at = now;
        }
        else if (now - at > 20000) LOGI("E2E: host cutscene never started"), stage = 9;
    } else if (stage == 3) {
        static uint64_t seen = 0;
        if (now - seen > 2000 && now - at < 8000) {
            seen = now;
            CEntity* cj = scene::CutsceneCj();
            LOGI("E2E: cutscene objects now %d, CJ %s, mode %d", NumObjs(), cj ? "found" : "missing", Ref<int32_t>(DE(CCutsceneMgr_ms_mode)));
        }
        if (Finished() || !Running()) {
            LOGI("E2E: host cutscene finished, clearing");
            Cmd(0x02EA).Run();            // CLEAR_CUTSCENE
            Cmd(0x02EB).Run();            // RESTORE_CAMERA_JUMPCUT
            Cmd(0x01B4).I(0).I(1).Run();  // SET_PLAYER_CONTROL on
            stage = 9;
            LOGI("E2E: host cutscene cleared");
        } else if (now - at > 60000) {
            LOGI("E2E: host cutscene did not finish");
            stage = 9;
        }
    }
}

// the partner's character plays something (the game's idle or a clip): logged once per animation
void E2eAnim() {
    static const bool on = getenv("SACOOP_E2E_CUTSCENE") != nullptr;
    static std::string last;
    static uint64_t at = 0;
    if (!on || !Running() || NowMs() - at < 1000) return;
    at = NowMs();
    CPed* ped = nullptr;
    if (!Net().IsHost()) ped = g_state == 2 ? FindPlayerPed(0) : nullptr;
    else
        for (auto& [id, peer] : Net().Peers())
            if (const RemotePlayer* rp = Players::Instance().Get(id); rp && rp->ped && g_held) ped = rp->ped;
    std::string now = ped ? scene::PlayingNow(ped) : "";
    if (!now.empty() && now != last) LOGI("E2E: partner character plays %s", now.c_str()), last = now;
    if (ped) {  // once a second: the animation read back from the ped's list, the way's wish, the distance to the cutscene CJ
        CEntity* cj = scene::CutsceneCj();
        LOGI("E2E scene %s dCJ=%.2f", scene::Probe(ped).c_str(), (ped->GetPosition() - scene::CutsceneCjPos(cj)).Length2D());
    }
}

void E2eSkip() {
    static const bool on = getenv("SACOOP_E2E_CUTSCENE") != nullptr;
    static uint64_t since = 0;
    static const uint64_t skipMs = getenv("SACOOP_E2E_SKIP_S") ? (uint64_t)atoi(getenv("SACOOP_E2E_SKIP_S")) * 1000 : 8000;
    static bool pressed = false;
    if (!on) return;
    if (!Running()) {
        since = 0;
        pressed = false;
        return;
    }
    if (!since) since = NowMs();
    if (!pressed && NowMs() - since > skipMs) {
        pressed = true;
        LOGI("E2E: skip pressed");
        SkipVote(Net().MyId(), true);
    }
}

// ---------------------------------------------------------------- module
class Cutscenes : public Module {
public:
    const char* Name() const override { return "Cutscenes"; }

    void OnInstallHooks() override {
#ifdef __ANDROID__  // Android: ms_finished, ms_numUeObjects and ms_ueObjects are not exported (cutscenes.inc)
        const Id need[] = {Id::CCutsceneMgr_LoadCutsceneData, Id::CCutsceneMgr_Start, Id::CCutsceneMgr_IsSkipPressed,
                           Id::CCutsceneMgr_FinishCutscene, Id::CCutsceneMgr_ms_running, Id::CCutsceneMgr_HasCutsceneFinished,
                           Id::CCutsceneMgr_ms_mode, Id::CCutsceneMgr_ms_numCutsceneObjs,
                           Id::CCutsceneMgr_ms_pCutsceneObjects, Id::CCutsceneMgr_ms_cutsceneOffset,
                           Id::CAnimManager_GetAnimationBlockIndex, Id::CWorld_FindGroundZFor3DCoord};
#else
        const Id need[] = {Id::CCutsceneMgr_LoadCutsceneData, Id::CCutsceneMgr_Start, Id::CCutsceneMgr_IsSkipPressed,
                           Id::CCutsceneMgr_FinishCutscene, Id::CCutsceneMgr_ms_running, Id::CCutsceneMgr_ms_finished,
                           Id::CCutsceneMgr_ms_mode, Id::CCutsceneMgr_ms_numCutsceneObjs,
                           Id::CCutsceneMgr_ms_pCutsceneObjects, Id::CCutsceneMgr_ms_cutsceneOffset,
                           Id::CCutsceneMgr_ms_numUeObjects, Id::CCutsceneMgr_ms_ueObjects,
                           Id::CAnimManager_GetAnimationBlockIndex, Id::CWorld_FindGroundZFor3DCoord};
#endif
        for (Id id : need)
            if (!game::de::Has(id)) {
                LOGE("Cutscenes: address row #%d unresolved: cutscene sync is off", (int)id);
                return;
            }
        m_hooked = mem::HookFn(DE(CCutsceneMgr_LoadCutsceneData), &HookLoad, &g_origLoad, "CCutsceneMgr::LoadCutsceneData") &&
                   mem::HookFn(DE(CCutsceneMgr_Start), &HookStart, &g_origStart, "CCutsceneMgr::Start") &&
                   mem::HookFn(DE(CCutsceneMgr_IsSkipPressed), &HookIsSkipPressed, &g_origSkip, "CCutsceneMgr::IsSkipPressed");
        if (!m_hooked) {
            LOGE("Cutscenes: a hook failed: cutscene sync is off");
            return;
        }
        Net().SetHandler(proto::G_CUTSCENE, &HandleCutscene);
    }

    void OnPostProcess() override {
        if (!m_hooked || !core::IsPlayerReady() || !Net().Online()) return;
        if (Net().IsHost()) {
            HostUpdate();
            E2eCutscene();
        } else {
            PartnerUpdate();
        }
        E2eAnim();
        E2eSkip();
    }

    void OnRender() override {
        if (!m_hooked || !Net().Online() || (!Net().IsHost() && g_state == 0)) return;  // a partner out of the scene has no say
        std::string hint, text = SkipText(hint);
        if (!text.empty()) ui::SetStatusBox(text, hint);
    }

    // Esc: this player wants to watch on
    bool OnKeyDown(int vk) override {
        if (vk != 0x1B || !Net().Online() || !g_skipOpen || g_skipYes.count(Net().MyId())) return false;
        SkipVote(Net().MyId(), false);
        return true;
    }

    void OnPeerResync(uint8_t) override {
        // a partner joining during the host's cutscene loads it too, from the start (existing partners ignore the duplicate)
        if (!m_hooked || !Net().IsHost() || !g_hostCs || !g_hostName[0]) return;
        Send(CS_LOAD, g_hostName);
        Send(CS_START, "", g_hostArea | (g_wide ? 0x100 : 0), g_hostOffset);
        scene::Spot sp;
        if (scene::CurrentSpot(sp)) SendSpot(sp);
        if (g_kissA != 0xFF && g_kissB != 0xFF) SendKiss();
    }
    void OnPeerLeave(uint8_t id) override {
        if (!m_hooked) return;
        g_skipYes.erase(id);
        g_absent.erase(id);
        if (id == g_kissA || id == g_kissB) {
            g_kissA = g_kissB = 0xFF;
            if (Net().IsHost() && g_hostCs) SendKiss();
        }
        if (!Net().IsHost() && id == Net().HostId() && core::IsPlayerReady()) Abort();
    }
    void OnSessionEnd() override {
        if (m_hooked && core::IsPlayerReady()) Abort();
        Reset();
    }
    void OnGameStarted() override { Reset(); }
    void OnGameShutdown() override {
        if (m_hooked && Net().Online() && Net().IsHost() && g_hostCs) Send(CS_END);
        Reset();
    }

private:
    bool m_hooked = false;  // every address resolved and hooked: the module is live

    // the host's cutscene stops here at once (its game is gone)
    static void Abort() {
        if (g_state == 0) return;
        if (Running() && !Finished()) Call<void>(DE(CCutsceneMgr_FinishCutscene));
        PartnerClear();
    }

    static void Reset() {
        g_hostCs = g_startRequested = g_inScene = g_finishNow = g_finishCalled = g_skipHeld = g_skipOpen = g_held = g_wide = g_ownWide = false;
        g_state = 0;
        g_partnerName[0] = 0;
        g_csCar = g_csSeat = -1;
        g_fadeInAt = 0;
        g_absent.clear();
        g_kissA = g_kissB = 0xFF;
        g_kissPicked = false;
        scene::ReleaseAll();  // the world they stood in is gone
        g_hiddenHosts.clear();
        g_skipYes.clear();
        g_skipNo = 0xFF;
        g_skipNoMs = 0;
    }

    // "Tester1 wants to skip the cutscene" and the keys to answer
    static std::string SkipText(std::string& hint) {
        uint8_t me = Net().MyId();
        if (!g_skipOpen) {
            bool no = g_skipNo != 0xFF && g_skipNo != me && g_skipNoMs && NowMs() - g_skipNoMs < 3000;
            return no ? Format(TR("%s хочет досмотреть", "%s wants to keep watching"), Net().PeerName(g_skipNo).c_str()) : "";
        }
        std::vector<uint8_t> players{me};
        for (auto& [id, peer] : Net().Peers())
            if (!Net().IsHost() || (InHostWorld(id) && !g_absent.count(id))) players.push_back(id);
        std::string yes, wait;
        int yesCount = 0;
        for (uint8_t id : players) {
            if (id == me) continue;
            std::string& list = g_skipYes.count(id) ? yes : wait;
            list += (list.empty() ? "" : ", ") + Net().PeerName(id);
            yesCount += g_skipYes.count(id) ? 1 : 0;
        }
        if (g_skipYes.count(me)) return wait.empty() ? "" : Format(TR("Ждём ответа %s", "Waiting for %s"), wait.c_str());
        hint = TR("Enter — пропустить, Esc — смотреть дальше", "Enter: skip, Esc: keep watching");
        return Format(yesCount > 1 ? TR("%s хотят пропустить катсцену", "%s want to skip the cutscene")
                                   : TR("%s хочет пропустить катсцену", "%s wants to skip the cutscene"),
                      yes.c_str());
    }
};

Cutscenes g_cutscenes;
struct Reg {
    Reg() { core::RegisterModule(&g_cutscenes); }
} g_reg;
}  // namespace

}  // namespace coop
