#pragma once
#include <cstdint>

namespace coop::minigames {

// host, after each command of a script (Missions' command hook): the story mission's music minigames (the lowrider
// contest, the dance) are played by the partner too; story: the command is of the replicated story mission
void AfterCommand(void* script, uint16_t op, const uint8_t* ip, bool story);
// partner: our own dance runs (the host's on-screen texts are not copied over it)
bool OwnDance();
// host: a music minigame of the story mission is on
bool HostMinigame();
// host: this thread draws what the partner shows of its own (LOWGAME while the partner plays the lowrider contest)
bool PartnerShowsOwn(void* script);

}  // namespace coop::minigames
