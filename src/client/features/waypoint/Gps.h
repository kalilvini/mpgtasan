#pragma once
// The road route to the map target on the radar while driving (Gps.cpp).
#include <cstdint>
#include <map>

#include "shared/game/Types.h"

namespace coop::gps {

// Waypoints calls DrawRoute with remote waypoints.
void DrawRoute(const std::map<uint8_t, game::CVector2D>& remote);

}  // namespace coop::gps
