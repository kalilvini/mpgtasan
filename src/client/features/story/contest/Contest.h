#pragma once
// A side activity played as a contest of two players. Who starts one may challenge the other (U) in its first 20
// seconds; who says yes (Y) plays the same in its own game, and when both are done each game tells who won. The
// activities: basketball's points challenge, pool, the casino's blackjack, roulette and wheel of fortune (not the
// machines), dancing in a club, the lowrider meet, the stadiums' Kickstart, Blood Ring, 8-Track and Dirt Track, the
// races and the triathlons. Each player plays its own game as ever: the contest only reads the result.
// The module itself shows the challenge's line (ui::SetStatusBox) and the board on top of the screen
// (ui::SetContestBoard) from OnRender and takes U / Y / N in OnKeyDown.
#include <cstdint>

namespace coop::contest {

// this player's activity may be a contest now (a side activity's call box offers it too: Y together, U a contest)
bool CanCall();
// the activity was called to be played together (a side activity's call): no contest of it
void JointCalled();
// a command of a script just ran (the triathlon's finish, Blood Ring's start)
void AfterCommand(void* script, uint16_t op, const uint8_t* ip);
// the answer a basketball court's script gets for that condition instead of its own (-1: its own)
int Answer(void* script, uint16_t op);
// the contest is played together instead (pool for two at the caller's table, Pool.cpp): over with no result line
void Drop();

}  // namespace coop::contest
