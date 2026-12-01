#pragma once
#include <string>
#include <vector>

namespace coop::server {

// The server inside the host player's process. Same options as coop-server (see main.cpp), e.g. {L"--data", dir}.
// The server thread does not call log::Open or log::SetSink: it logs through the logger the process already set up.
bool StartInProcess(const std::vector<std::wstring>& args);  // false: already running, or the UDP port is taken
void StopInProcess();                                       // returns once the server thread has ended
bool RunningInProcess();
void QueueInProcessCommand(const std::string& line);        // a console command, as typed in coop-server's console

}  // namespace coop::server
