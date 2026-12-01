#ifndef _WIN32
// coop-server (macOS, Linux): the same server as coop-server.exe, run in a terminal.
//
//   coop-server [--port N] [--name "..."] [--password X] [--world <save file> | --new-game] [--host <nick>]
//               [--friendly-fire 0|1] [--partner-teleport 0|1] [--config server.ini] [--data <dir>]
#include <chrono>
#include <csignal>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "app/server/InProcess.h"
#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"

using namespace coop;

static volatile std::sig_atomic_t g_stop = 0;

static void OnSignal(int) { g_stop = 1; }

int main(int argc, char** argv) {
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i) args.push_back(Utf8ToWide(argv[i]));

    std::wstring dataDir = ModuleDir() + L"server-data\\";
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == L"--data") {
            dataDir = args[i + 1];
            if (!dataDir.empty() && dataDir.back() != L'\\') dataDir += L'\\';
        }
    }
    EnsureDirectory(dataDir);
    log::Open(dataDir + L"server.log", true);

    LOGI("%s сервер %s (протокол %u)", COOP_NAME, COOP_VERSION_STR, kProtocolVersion);
    if (!server::StartInProcess(args)) {
        LOGE("Сервер не запущен. Возможно, UDP-порт занят другим процессом.");
        return 1;
    }
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    LOGI("Команды консоли: players, kick <ник или номер> [причина], say <текст>, quit");

    std::thread input([] {
        std::string line;
        while (std::getline(std::cin, line)) {
            while (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) server::QueueInProcessCommand(line);
        }
    });
    input.detach();

    while (server::RunningInProcess() && !g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    server::StopInProcess();
    return 0;
}
#endif
