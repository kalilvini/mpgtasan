#pragma once
// The partner's character in the host's cutscenes: where it is in each shot and what it does there.
// The host's game picks the spot (the partner's follows, CS_SPOT) from the cutscene camera, the actors and what the game's
// collision holds around CJ: free floor or a wall behind it (leans on it, maybe smoking), always on CJ's floor, inside the
// frame, seen by the camera and covering nobody, out of the way of the scene's people and cars. A shot where CJ walks takes
// the partner along. Where it stands it plays the game's idles or clips of CJ cut from the cutscenes (SceneMocap), looks at
// the people of the scene (look-at) and moves its face (the ped's facial task).
#include <cstdint>
#include <string>

#include "shared/game/Game.h"

namespace coop::scene {

// POSE_WALK: along with CJ, behind him to one side (act: 0 left, 1 right, 2 right behind), as he goes
// POSE_WAY: along the way of the scene (cutscene_ways.txt, in coop.asi), each game by its own clock of the cutscene
// POSE_KISS_A / POSE_KISS_B: two random partners kissing in the background during the cutscene
// POSE_REACT: remaining partners cheering, dancing, waving, or reacting behind the kissing couple
enum Pose : uint8_t { POSE_STAND, POSE_LEAN, POSE_HIDDEN, POSE_WALK, POSE_WAY, POSE_KISS_A, POSE_KISS_B, POSE_REACT };

struct Spot {
    game::CVector ground;  // where the feet are
    float heading = 0;     // radians
    Pose pose = POSE_STAND;
    uint8_t act = 0;       // which animation of the pose
    uint8_t rank = 0;      // which partner it is for (ForRank)
};

game::CEntity* CutsceneCj();  // the cutscene CJ (null before the cutscene made it)
game::CVector CutsceneCjPos(game::CEntity* cj = nullptr);  // world position of cutscene CJ (UE actor or ms_cutsceneOffset)
int CutsceneObjectCount();    // every entity the cutscene made (its CJ and the rest)
bool WayStart(const char* cutscene, game::CVector& out);  // where the first partner's way begins (E2E: where to start the scene)
void SetCutscene(const char* name);  // the cutscene being loaded (its hand-made places, the seed of the draws)
// The partner's animations, the cigarette and what the map needs for this scene are loaded with the cutscene (streaming is
// slow once it runs, and takes no animation files at all).
void Prepare(const char* cutscene);
// host: every frame of a running cutscene: CJ's track, a new shot or a spot that no longer fits: the spot is chosen again
void Analyse();
// host: the spot just chosen, once
bool TakeDecision(Spot& s);
// partner: the host's choice
void FollowSpot(const Spot& s);
// The spot for now. False: none chosen yet.
bool CurrentSpot(Spot& out);
void TrackCj();                       // both games, every frame: where CJ goes (a walk takes the partner along)
const char* Describe(const Spot& s);  // "lean GANGS/leanIDLE", for logs
// The spot as the host's game chose it is the first partner's: the next partners' (rank 1..3) stand by it, the same in all games
Spot ForRank(Spot s, int rank);
// Places a kissing couple (second = false for Playa_Kiss, true for Grlfrd_Kiss) facing each other at the scene's spot
Spot ForKiss(Spot s, bool second, uint8_t style);
// Places remaining partners beside the kissing couple with a fun reaction (cheering, dancing, horror, waving)
Spot ForReact(Spot s, int rank, uint8_t act);
// Keeps the ped on the spot with the spot's animation. Call every frame while the cutscene runs.
void Hold(game::CPed* ped, const Spot& s);
// What the held ped plays now ("BLOCK/anim"), empty when nothing does.
std::string PlayingNow(game::CPed* ped);
// E2E: "t= pose= want= play= dWay= at=": the ped's animation list read back, and what the scene's way wants now
std::string Probe(game::CPed* ped);
// The cutscene is over: animations, props and freezing off for every ped that was held.
void ReleaseAll();

}  // namespace coop::scene
