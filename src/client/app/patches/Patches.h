#pragma once

namespace coop::patches {

// Engine patches required by co-op:
//  * CGameLogic::IsCoopGameGoingOn always false (the native split-screen mode must never activate)
//  * CCarCtrl::CreateCarForScript loads the model of a car a script creates when it is not in memory
//  * CTheScripts::ClearSpaceForMissionEntity does not clear the spot of copies of other players' peds and props
void Apply();

}  // namespace coop::patches
