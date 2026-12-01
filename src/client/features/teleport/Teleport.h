#pragma once
// /tp and /tphere as requests the other player answers with Y or N (Teleport.cpp registers the module: it owns the command,
// the Y/N keys and the status box line).
#include <string>
#include <vector>

namespace coop::teleport {
// /tp or /tphere as typed in the chat (also the F2 window's buttons): false when not one of them, or offline
bool Command(const std::string& cmd, const std::vector<std::string>& args);
}  // namespace coop::teleport
