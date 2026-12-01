#include "app/server/InProcess.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#include "app/server/Server.h"
#include "common/config/version/Version.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/util/Util.h"

namespace coop::server {
namespace {

std::mutex g_mutex;  // guards g_server and g_thread
std::unique_ptr<Server> g_server;
std::thread g_thread;
std::atomic<bool> g_running{false};

// The same text as coop-server.exe writes (main.cpp), with POSIX line ends.
void WriteDefaultConfig(const std::wstring& path) {
    const char* text =
        "; Настройки сервера SA:COOP\n"
        "[server]\n"
        "name = SA:COOP server\n"
        "port = 7788\n"
        "; Оставьте пустым, если пароль не нужен.\n"
        "password =\n"
        "max_players = 5\n"
        "; Ник игрока, который всегда будет хостом. Если пусто, хостом становится тот, кто зашёл первым.\n"
        "host =\n"
        "motd = Добро пожаловать! Чтобы увидеть список команд, напишите /help.\n"
        "; Поставьте 1, чтобы игроки могли ранить и убивать друг друга.\n"
        "friendly_fire = 0\n"
        "; Поставьте 0, чтобы напарники не могли перемещаться командами /tp и /tphere.\n"
        "partner_teleport = 1\n"
        "; Игра через интернет (UPnP, код приглашения, пробивка NAT). Если поставить 0, останется только локальная сеть.\n"
        "internet = 1\n"
        "; Ретранслятор на случай, если друг не может подключиться по коду.\n"
        "; С бесплатным аккаунтом metered.ca:   turn = metered:<имя приложения>:<API-ключ>\n"
        "; С любым TURN-сервером:               turn = turn:<адрес>:<порт>:<логин>:<пароль>\n"
        "turn =\n";
    WriteFileBytes(path, text, strlen(text));
}

// The defaults and the options of main.cpp: server.ini first, then the command line overrides it.
Config ConfigFromArgs(const std::vector<std::wstring>& args) {
    std::wstring dir = ModuleDir();
    std::wstring configPath = dir + L"server.ini";
    std::wstring dataDir = dir + L"server-data\\";
    for (size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == L"--config") configPath = args[i + 1];
        if (args[i] == L"--data") {
            dataDir = args[i + 1];
            if (!dataDir.empty() && dataDir.back() != L'\\') dataDir += L'\\';
        }
    }
    EnsureDirectory(dataDir);
    if (!FileExists(configPath)) WriteDefaultConfig(configPath);
    Ini ini;
    ini.Load(configPath);
    Config cfg;
    cfg.name = ini.Get("server", "name", cfg.name);
    cfg.port = (uint16_t)ini.GetInt("server", "port", kDefaultPort);
    cfg.password = ini.Get("server", "password", "");
    cfg.maxPlayers = ini.GetInt("server", "max_players", 5);
    cfg.hostName = ini.Get("server", "host", "");
    cfg.motd = ini.Get("server", "motd", cfg.motd);
    cfg.friendlyFire = ini.GetBool("server", "friendly_fire", false);
    cfg.partnerTeleport = ini.GetBool("server", "partner_teleport", true);
    cfg.internet = ini.GetBool("server", "internet", true);
    cfg.turn = Trim(ini.Get("server", "turn", ""));
    cfg.dataDir = dataDir;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        auto next = [&]() -> std::string { return i + 1 < args.size() ? WideToUtf8(args[++i]) : std::string(); };
        if (a == L"--port") cfg.port = (uint16_t)std::atoi(next().c_str());
        else if (a == L"--name") cfg.name = next();
        else if (a == L"--password") cfg.password = next();
        else if (a == L"--host") cfg.hostName = next();
        else if (a == L"--max") cfg.maxPlayers = std::atoi(next().c_str());
        else if (a == L"--world" && i + 1 < args.size()) cfg.worldFile = args[++i];
        else if (a == L"--new-game") cfg.newGame = true;
        else if (a == L"--friendly-fire") cfg.friendlyFire = next() == "1";
        else if (a == L"--partner-teleport") cfg.partnerTeleport = next() == "1";
        else if (a == L"--config" || a == L"--data") ++i;
    }
    return cfg;
}

}  // namespace

bool StartInProcess(const std::vector<std::wstring>& args) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_thread.joinable()) return false;
    auto server = std::make_unique<Server>();
    if (!server->Start(ConfigFromArgs(args))) return false;
    g_server = std::move(server);
    Server* s = g_server.get();
    g_running = true;
    g_thread = std::thread([s] {
        s->Run();
        g_running = false;
    });
    return true;
}

void StopInProcess() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_thread.joinable()) return;
    g_server->Stop();
    g_thread.join();
    g_server.reset();
}

bool RunningInProcess() { return g_running; }

void QueueInProcessCommand(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_server && g_running) g_server->QueueConsoleCommand(line);
}

}  // namespace coop::server
