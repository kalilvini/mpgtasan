#include "entities/session/Flow.h"

#ifndef __ANDROID__
#include <windows.h>
#include <tlhelp32.h>
#else
#include <ctime>
#include <sys/stat.h>
#include <unistd.h>
#include "app/server/InProcess.h"
#include "entities/session/PcSave.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>

#include "common/api/nat-traversal/NatTraversal.h"
#include "common/api/protocol/Protocol.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/Script.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/firewall/Firewall.h"
#include "shared/ui/chat/Chat.h"

namespace coop::flow {

using namespace proto;

namespace {
constexpr uint32_t kInfoColor = 0xFFFFC864, kErrorColor = 0xFFFF6464;
void Say(const std::string& text) { core::Notify(text, kInfoColor); }

Phase g_phase = Phase::Idle;
std::string g_error;
int g_hostSlot = 0;          // slot chosen for hosting (0 = current game)
uint16_t g_port = 7788;
std::string g_password, g_hostAddr;
bool g_isHosting = false;
uint64_t g_phaseTime = 0;
int g_connectAttempts = 0;

#ifndef __ANDROID__
HANDLE g_serverProcess = nullptr;
HANDLE g_serverJob = nullptr;
#endif

bool g_worldUploadPending = false;  // host: a partner asked for a fresh world
bool g_keepSent = false;            // host: the stored world goes out meanwhile, a fresh one once it can be saved
bool g_prologue = false;            // host: a new game's prologue runs (it cannot be saved)
bool g_afterPrologue = false;       // host: and is over, no save of this game has gone out yet
bool g_prologueWait = false;        // partner: the host plays a new game's prologue
bool g_worldNone = false;           // partner: the server has no world for us yet (the host is still in the menu)
uint64_t g_gameStartedAt = 0, g_snapshotTriedAt = 0;
#ifdef __ANDROID__
bool g_ownWorld = false;  // partner: the host's save cannot load in this game (a PC host): each plays its own world
#endif
bool g_follower = false;            // partner: in a new game of its own next to the host, until its first save
bool g_progressUpload = false;      // host: the next snapshot goes to the partners in the game as well
std::vector<uint8_t> g_pendingWorld;  // partner: the host's world after its progress, loaded at a safe moment
uint64_t g_pendingSince = 0, g_pendingToldMs = 0;  // partner: when it came, when the log last said what holds it
uint64_t g_reloadFadeMs = 0;                       // partner: when the screen began to go black for that load
SavedSpot g_spot;
bool g_hasSpot = false;

void SetPhase(Phase p) {
    g_phase = p;
    g_phaseTime = NowMs();
}

void Fail(const std::string& why) {
    g_error = why;
    g_hasSpot = false;  // a reload that failed: its spot is no use to the next world
    g_pendingWorld.clear();
    LOGW("Flow error: %s", why.c_str());
    core::Notify(why, kErrorColor);
    Net().Disconnect();
    SetPhase(Phase::Idle);
}

// A server of this install left by an earlier game whose process hung after a crash holds the port: the new server
// cannot open it and this game would join the old one (a wrong password, an old world)
#ifndef __ANDROID__
void StopLeftoverServers(const std::wstring& exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"coop-server.exe")) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
        if (!p) continue;
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsicmp(path, exe.c_str()) && TerminateProcess(p, 0))
            LOGW("A server left by an earlier game was stopped (pid %lu)", pe.th32ProcessID);
        CloseHandle(p);
    }
    CloseHandle(snap);
}
#endif

#ifndef __ANDROID__
// Friends reach the server through Windows Firewall, and many could not ("the server does not answer", on a home
// network too): its "Windows Security Alert" stays behind the full-screen game, and cancelled or unseen it leaves rules
// that block coop-server.exe; ticked for private networks only, it does not let it through on a public one. The host
// is asked for Windows' permission (its UAC prompt) to allow the server on every network instead, at each start of the
// server while it is still kept out.
void LetServerThroughFirewall(const std::wstring& exe) {
    firewall::State state = firewall::Check(exe);
    LOGI("Windows Firewall for the server: %s", state == firewall::State::Allowed   ? "allowed"
                                                : state == firewall::State::Blocked ? "blocked"
                                                : state == firewall::State::NoRule  ? "no rule for it"
                                                                                    : "not readable");
    if ((state != firewall::State::Blocked && state != firewall::State::NoRule) || !Cfg().firewallPrompt) return;
    ui::TheChat().AddSystem(TR("Брандмауэр Windows не пропускает друзей к серверу. Подтвердите запрос Windows, и мод разрешит coop-server.exe.",
                               "Windows Firewall keeps friends from the server. Confirm the Windows prompt and the mod will allow coop-server.exe."));
    if (!firewall::AllowElevated(exe))
        ui::TheChat().AddError(TR("Без этого разрешения друг не подключится. Разрешите coop-server.exe в брандмауэре Windows вручную.",
                                  "Without it your friend cannot connect. Allow coop-server.exe in Windows Firewall yourself."));
}

// Why Windows did not start the server, in words. 4550-4583 are its code integrity policy: on Windows 11 that is Smart
// App Control, which runs no program without a digital signature (error 4551 in a player's report).
std::string StartError(DWORD err) {
    if (err == ERROR_VIRUS_INFECTED || err == ERROR_VIRUS_DELETED || err == ERROR_ACCESS_DENIED)
        return Format(TR("Антивирус не дал запустить coop-server.exe (ошибка %lu). Добавьте папку игры в исключения антивируса.",
                         "An antivirus kept coop-server.exe from starting (error %lu). Add the game folder to the antivirus exclusions."),
                      err);
    if (err >= 4550 && err <= 4583)
        return Format(TR("Windows не дал запустить сервер (ошибка %lu). Интеллектуальное управление приложениями не пускает "
                         "программы без цифровой подписи, а у coop-server.exe её нет. К другу можно подключиться и так: для "
                         "этого сервер не нужен.",
                         "Windows kept the server from starting (error %lu). Smart App Control runs no program without a "
                         "digital signature, and coop-server.exe has none. You can still join a friend: that needs no server."),
                      err);
    if (err == ERROR_ACCESS_DISABLED_BY_POLICY)
        return Format(TR("Запуск coop-server.exe запрещён правилами Windows (ошибка %lu): групповой политикой, AppLocker или "
                         "родительским контролем.",
                         "Windows rules forbid starting coop-server.exe (error %lu): a group policy, AppLocker or parental "
                         "controls."),
                      err);
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND || err == ERROR_BAD_EXE_FORMAT)
        return Format(TR("Файл coop\\coop-server.exe пропал или повреждён (ошибка %lu). Распакуйте архив мода заново.",
                         "The file coop\\coop-server.exe is missing or damaged (error %lu). Unpack the mod again."),
                      err);
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0,
                   (wchar_t*)&text, 0, nullptr);
    std::string why = text ? Trim(WideToUtf8(text)) : std::string();
    if (text) LocalFree(text);
    if (why.empty()) return Format(TR("Не удалось запустить сервер (ошибка %lu).", "Could not start the server (error %lu)."), err);
    return Format(TR("Не удалось запустить сервер (ошибка %lu: %s).", "Could not start the server (error %lu: %s)."), err, why.c_str());
}
#endif

#ifdef __ANDROID__
// the server runs inside the game (libcoop.so): it gets coop-server's arguments, without the program name
bool StartServerProcess(const std::wstring& worldPath, bool newGame) {
    auto& cfg = Cfg();
    std::vector<std::wstring> args = {L"--port", std::to_wstring(g_port), L"--data", cfg.coopDir + Utf8ToWide(cfg.serverData),
                                      L"--name", Utf8ToWide(cfg.nickname), L"--host", Utf8ToWide(cfg.nickname)};
    if (!g_password.empty()) args.insert(args.end(), {L"--password", Utf8ToWide(g_password)});
    if (!worldPath.empty()) args.insert(args.end(), {L"--world", worldPath});
    if (newGame) args.push_back(L"--new-game");
    args.insert(args.end(), {L"--friendly-fire", cfg.friendlyFire ? L"1" : L"0", L"--partner-teleport", cfg.partnerTeleport ? L"1" : L"0"});
    if (!coop::server::StartInProcess(args)) {
        Fail(TR("Не удалось запустить сервер: порт уже занят.", "Could not start the server: the port is taken."));
        return false;
    }
    LOGI("Local server started in the game");
    return true;
}
#else
bool StartServerProcess(const std::wstring& worldPath, bool newGame) {
    auto& cfg = Cfg();
    std::wstring exe = cfg.coopDir + L"coop-server.exe";
    if (!FileExists(exe)) {
        Fail(TR("Нет файла coop\\coop-server.exe. Скорее всего, его удалил антивирус: добавьте папку игры в исключения "
                "антивируса и распакуйте архив мода заново.",
                "The file coop\\coop-server.exe is missing. Most likely an antivirus removed it: add the game folder to the "
                "antivirus exclusions and unpack the mod again."));
        return false;
    }
    StopLeftoverServers(exe);
    LetServerThroughFirewall(exe);
    std::wstring cmd = L"\"" + exe + L"\" --port " + std::to_wstring(g_port) + L" --data \"" + cfg.coopDir +
                       Utf8ToWide(cfg.serverData) + L"\" --name \"" + Utf8ToWide(cfg.nickname) + L"\" --host \"" +
                       Utf8ToWide(cfg.nickname) + L"\"";
    if (!g_password.empty()) cmd += L" --password \"" + Utf8ToWide(g_password) + L"\"";
    if (!worldPath.empty()) cmd += L" --world \"" + worldPath + L"\"";
    if (newGame) cmd += L" --new-game";
    cmd += cfg.friendlyFire ? L" --friendly-fire 1" : L" --friendly-fire 0";  // the checkbox wins over server.ini
    cmd += cfg.partnerTeleport ? L" --partner-teleport 1" : L" --partner-teleport 0";
    cmd += cfg.sharedLife ? L" --shared-life 1" : L" --shared-life 0";
    cmd += L" --max " + std::to_wstring(cfg.maxPlayers);

    if (!g_serverJob) {
        g_serverJob = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_serverJob, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    // Started running, not suspended to be put in the job first: a process made suspended and resumed is how malware
    // hollows one out, and antiviruses watch for it. The server starts no process of its own before the job takes it.
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, cfg.coopDir.c_str(), &si, &pi)) {
        Fail(StartError(GetLastError()));
        return false;
    }
    // the server dies together with the game
    AssignProcessToJobObject(g_serverJob, pi.hProcess);
    CloseHandle(pi.hThread);
    g_serverProcess = pi.hProcess;
    LOGI("Local server started (pid %lu)", pi.dwProcessId);
    return true;
}
#endif

#ifdef __ANDROID__
void StopServerProcess() { coop::server::StopInProcess(); }

bool ServerProcessAlive() { return coop::server::RunningInProcess(); }
#else
void StopServerProcess() {
    if (g_serverProcess) {
        TerminateProcess(g_serverProcess, 0);
        CloseHandle(g_serverProcess);
        g_serverProcess = nullptr;
    }
}

bool ServerProcessAlive() {
    return g_serverProcess && WaitForSingleObject(g_serverProcess, 0) == WAIT_TIMEOUT;
}
#endif

void UploadWorld(const std::vector<uint8_t>& data, const std::string& label) {
    Writer b(C_WORLD_BEGIN);
    b.U32((uint32_t)data.size());
    b.U32(Crc32(data.data(), data.size()));
    b.Str(label, 128);
    Net().Send(CH_BULK, b);
    for (size_t off = 0; off < data.size(); off += kWorldChunk) {
        size_t n = std::min(kWorldChunk, data.size() - off);
        Writer c(C_WORLD_CHUNK);
        c.U32((uint32_t)off);
        c.Bytes(data.data() + off, n);
        Net().Send(CH_BULK, c);
    }
    Writer e(C_WORLD_END);
    Net().Send(CH_BULK, e);
    LOGI("World snapshot uploaded (%u bytes)", (unsigned)data.size());
}

void OnOnline() {
    auto& net = Net();
    if (net.IsHost()) {
        // DE: the hooks tick only in a world, so a game is running here: a chosen save or a new game replaces it
        if (g_hostSlot > 0) {
            Say(Format(TR("Загружаем сохранение из слота %d...", "Loading the save from slot %d..."), g_hostSlot));
            if (!core::LoadSaveFile(core::SlotPath(g_hostSlot))) {
                Fail(Format(TR("Не удалось загрузить сохранение из слота %d.", "Could not load the save from slot %d."), g_hostSlot));
                return;
            }
            SetPhase(Phase::LoadingWorld);
        } else if (g_hostSlot < 0) {
            Say(TR("Сервер создан. Начинаем новую игру...", "The server is up. Starting a new game..."));
            core::StartNewGame();
            SetPhase(Phase::LoadingWorld);
        } else {
            SetPhase(core::IsInGame() ? Phase::Playing : Phase::Idle);
            if (!core::IsInGame())
                Say(TR("Сервер создан. Начните новую игру или загрузите сохранение.",
                       "The server is up. Start a new game or load a save."));
            else g_worldUploadPending = true;  // give the server a fresh world
        }
    } else {
#ifdef __ANDROID__
        g_ownWorld = false;
#endif
        g_follower = g_prologueWait = g_worldNone = false;  // a new session: the server says again whether the host is in a prologue
        // what was waiting from a session that dropped is older than the world asked for now (it was loaded over it)
        g_pendingWorld.clear();
        g_hasSpot = false;
        Say(TR("Запрашиваем мир у хоста...", "Asking the host for the world..."));
        Writer w(C_WORLD_REQUEST);
        net.Send(CH_BULK, w);
        SetPhase(Phase::WaitingWorld);
    }
}

}  // namespace

void SaveConnectSettings() {
    auto& cfg = Cfg();
    Ini ini;
    ini.Load(cfg.iniPath);
    ini.Set("player", "name", cfg.nickname);
    ini.Set("player", "language", cfg.english ? "en" : "ru");
    ini.Set("connect", "mode", cfg.wantsHost ? "host" : "join");  // the menu opens on the same tab next time
    ini.Set("connect", "host", cfg.host);
    ini.SetInt("connect", "port", cfg.port);
    ini.Set("connect", "password", cfg.password);
    ini.SetInt("connect", "friendly_fire", cfg.friendlyFire);
    ini.SetInt("connect", "partner_teleport", cfg.partnerTeleport);
    ini.SetInt("connect", "shared_life", cfg.sharedLife);
    ini.SetInt("connect", "dynamic_difficulty", cfg.dynamicDifficulty);
    ini.SetInt("connect", "max_players", cfg.maxPlayers);
    ini.SetInt("keys", "chat", cfg.chatKey);  // the keys page
    ini.SetInt("keys", "enter_as_passenger", cfg.passengerKey);
    ini.SetInt("keys", "player_list", cfg.playerListKey);
    ini.SetInt("voice", "push_to_talk_key", cfg.voiceKey);
    ini.SetInt("voice", "enabled", cfg.voiceEnabled);
    ini.SetInt("voice", "always_on", cfg.voiceAlwaysOn);
    ini.SetInt("voice", "toggle", cfg.voiceToggle);
    // the radar's route switch for those whose coop.ini was made before it had one (a player looked for it, 07.11); only
    // when missing: the file's value is read at the start, an edit made since would be undone
    if (ini.Get("game", "gps").empty()) ini.SetInt("game", "gps", cfg.gps);
    ini.Save(cfg.iniPath);
}

Phase GetPhase() { return g_phase; }
const std::string& LastError() { return g_error; }
Providers& Link() {
    static Providers p;
    return p;
}

#ifdef __ANDROID__
std::wstring PartnerWorldPath() { return Cfg().coopDir + L"world/partner_world.b"; }
#else
std::wstring PartnerWorldPath() { return Cfg().coopDir + L"world\\partner_world.b"; }
#endif

std::string StatusText() {
    auto& net = Net();
    switch (g_phase) {
        case Phase::Idle:
            if (net.Online()) return net.IsHost() ? TR("Сервер работает", "Server running") : TR("Подключено", "Connected");
            return g_error.empty() ? TR("Нет подключения", "Not connected") : g_error;
        case Phase::StartingServer:
            return TR("Запускаем сервер...", "Starting the server...");
        case Phase::Connecting: {
            if (g_isHosting) return TR("Запускаем сервер...", "Starting the server...");
            nat::Endpoint ep;
            uint8_t key = 0;
            if (nat::ParseInviteCode(g_hostAddr, ep, key)) return TR("Подключаемся по коду...", "Connecting by code...");
            return Format(TR("Подключаемся к %s:%u...", "Connecting to %s:%u..."), g_hostAddr.c_str(), g_port);
        }
        case Phase::WaitingWorld: {
            float p = net.WorldProgress();
            if (p >= 0) return Format(TR("Получаем мир хоста: %d%%", "Receiving the host's world: %d%%"), (int)(p * 100));
#ifdef __ANDROID__
            if (g_ownWorld) return TR("Свой мир: игроки и машины общие, сюжет нет", "Own world: players and cars are shared, the story is not");
#endif
            return g_prologueWait ? TR("Хост проходит пролог", "The host plays the prologue")
                                  : TR("Ждём мир от хоста...", "Waiting for the host's world...");
        }
        case Phase::LoadingWorld:
            return TR("Загружаем мир...", "Loading the world...");
        case Phase::Playing:
            return net.IsHost() ? TR("Вы хост", "You are the host") : TR("Вы в мире хоста", "You are in the host's world");
    }
    return "";
}

// The title of the mission a save was made after, by its GXT key, as the English game names it (a translated game's own
// name is in its font's codes, which our fonts cannot show). DE: the slot file's header carries that key as ASCII at 0x24
// (ListSaveSlots); 1.0 dug it out of the stats block, which DE's save format has no such block for. [INFERENCE: the header
// key is CStats::LastMissionPassedName, so it equals these 1.0 keys; a key not in the table is shown as it is]
const std::pair<const char*, const char*> kMissionTitles[] = {
    {"ITBEG", "In the Beginning"}, {"INTRO_1", "Big Smoke"}, {"INTRO_2", "Ryder"}, {"SWEET_1", "Tagging up Turf"},
    {"SWEET1B", "Cleaning the Hood"}, {"SWEET_3", "Drive-Thru"}, {"SWEET_2", "Nines and AK's"},
    {"SWEET_4", "Drive-By"}, {"SWEET_5", "Sweet's Girl"}, {"SWEET_6", "Cesar Vialpando"}, {"SWEET_7", "Los Sepulcros"},
    {"CRASH_2", "Doberman"}, {"CRASH_1", "Burning Desire"}, {"CRASH_3", "Gray Imports"}, {"RYDER_1", "Home Invasion"},
    {"RYDER_3", "Catalyst"}, {"RYDER_2", "Robbing Uncle Sam"}, {"SMOKE_1", "OG Loc"}, {"SMOKE_2", "Running Dog"},
    {"SMOKE_3", "Wrong Side of the Tracks"}, {"SMOKE_4", "Just Business"}, {"STRAP_1", "Life's a Beach"},
    {"STRAP_2", "Madd Dogg's Rhymes"}, {"STRAP_3", "Management Issues"}, {"STRAP_4", "House Party"},
    {"CESAR_1", "High Stakes, Low-rider"}, {"LA1FIN1", "Reuniting the Families"}, {"LA1FIN2", "The Green Sabre"},
    {"BCRASH1", "Badlands"}, {"BCESAR4", "Wu Zi Mu"}, {"BCES4_2", "Farewell, my love..."},
    {"TRAILER", "King in Exile"}, {"TRUTH_1", "Body Harvest"}, {"TRUTH_2", "Are you going to San Fierro?"},
    {"GAR_1", "Wear Flowers in your Hair"}, {"GAR_2", "Deconstruction"}, {"SCRA_1", "555 WE TIP"},
    {"SCRA_2", "Snail Trail"}, {"WUZI_1", "Mountain Cloud Boys"}, {"FAR_4", "Ran Fa Li"}, {"FAR_5", "Lure"},
    {"WUZI_2", "Amphibious Assault"}, {"WUZI_4", "The Da Nang Thang"}, {"SYND_1", "Photo Opportunity"},
    {"SYND_2", "Jizzy"}, {"SYND_3", "Outrider"}, {"SYND_4", "Ice Cold Killa"}, {"SYND_6", "Toreno's Last Flight"},
    {"SYND_7", "Yay Ka-Boom-Boom"}, {"SYND_5", "Pier 69"}, {"FAR_2", "T-Bone Mendez"}, {"FAR_3", "Mike Toreno"},
    {"STEAL_1", "Zeroing In"}, {"STEAL_2", "Test Drive"}, {"STEAL_4", "Customs Fast Track"},
    {"STEAL_5", "Puncture Wounds"}, {"FAR_1", "Back to School"}, {"ZERO_1", "Air Raid"}, {"ZERO_2", "Supply Lines..."},
    {"ZERO_4", "New Model Army"}, {"BEEFY", "Beefy Baron"}, {"DESERT1", "Monster"}, {"DESERT2", "Highjack"},
    {"DESERT3", "Interdiction"}, {"DESERT4", "Verdant Meadows"}, {"DESERT6", "N.O.E."}, {"DESERT9", "Stowaway"},
    {"DESERT8", "Black Project"}, {"DESER10", "Green Goo"}, {"DESERT5", "Learning to Fly"},
    {"CASINO1", "Fender Ketchup"}, {"CASEEN2", "Explosive Situation"}, {"CASINO3", "You've had your Chips"},
    {"CASINO7", "Fish in a Barrel"}, {"CASINO4", "Don Peyote"}, {"CASINO5", "Intensive Care"},
    {"CASINO6", "The Meat Business"}, {"CASINO9", "Freefall"}, {"CASIN10", "Saint Mark's Bistro"},
    {"VCRASH1", "Misappropriation"}, {"VCRASH2", "High Noon"}, {"DOC_2", "Madd Dogg"},
    {"HEIST_1", "Architectural Espionage"}, {"HEIST_3", "Key to her Heart"}, {"HEIST_2", "Dam and Blast"},
    {"HEIST_4", "Cop Wheels"}, {"HEIST_5", "Up, Up and Away!"}, {"HEIST_9", "Breaking the Bank at Caligula's"},
    {"MAN_1", "A Home in the Hills"}, {"MAN_2", "Vertical Bird"}, {"MAN_3", "Home Coming"},
    {"MAN_5", "Cut Throat Business"}, {"GROVE_1", "Beat Down on B Dup"}, {"GROVE_2", "Grove 4 Life"},
    {"RIOT_1", "Riot"}, {"RIOT_2", "Los Desperados"}, {"RIOT_4", "End of the Line"}, {"TRUCK", "Trucking"},
    {"QUARRY", "Quarry"}, {"TAXI_M", "Taxi Driver"}, {"AMBUL_M", "Paramedic"}, {"FIRE_M", "Firefighter"},
    {"COP_M", "Vigilante"}, {"BURGLAR", "Burglar"}, {"PIMP", "Pimping"}, {"STAD_01", "Dirt Track"},
    {"STAD_02", "Kickstart"}, {"STAD_03", "8-Track"}, {"STAD_04", "Blood Ring"}, {"TRACE_1", "Race Tournament"},
    {"BOTTY", "Beat the Cock!"}, {"COUR1", "Courier"}, {"MOUNTN", "The Chiliad Challenge"}, {"BMX", "BMX"},
    {"NRG500", "NRG-500"},
};
const char* TitleOf(const std::string& key) {
    for (auto& [k, title] : kMissionTitles)
        if (key == k) return title;
    return nullptr;
}

std::vector<SaveSlotInfo> ListSaveSlots() {
    std::vector<SaveSlotInfo> out;
    for (int s = 1; s <= 8; ++s) {
        SaveSlotInfo info;
        info.slot = s;
        std::wstring path = core::SlotPath(s);
        // DE .sav: 00 FF 00 FF magic, then the save's mission key as a length-prefixed string at 0x24
        uint8_t head[0x80] = {};
#ifdef __ANDROID__
        FILE* f = fopen(WideToUtf8(path).c_str(), "rb");
#else
        FILE* f = _wfopen(path.c_str(), L"rb");
#endif
        size_t got = f ? fread(head, 1, sizeof head, f) : 0;
        if (f) fclose(f);
        if (got == sizeof head && !memcmp(head, "\x00\xFF\x00\xFF", 4)) {
            info.exists = true;
            std::string name;
            uint32_t len = *(uint32_t*)(head + 0x24);
            for (uint32_t i = 0; i + 1 < len && 0x28 + i < sizeof head && head[0x28 + i]; ++i) name += (char)head[0x28 + i];
            bool ascii = !name.empty();
            for (char c : name)
                if ((uint8_t)c < 0x20 || (uint8_t)c > 0x7E) ascii = false;
#ifdef __ANDROID__
            struct stat sb{};
            stat(WideToUtf8(path).c_str(), &sb);
            tm lt = *localtime(&sb.st_mtime);
            info.title = Format(TR("Слот %d · %02d.%02d.%04d, %02d:%02d", "Slot %d · %02d.%02d.%04d, %02d:%02d"), s, lt.tm_mday,
                                lt.tm_mon + 1, lt.tm_year + 1900, lt.tm_hour, lt.tm_min);
#else
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad);
            SYSTEMTIME st{};
            FILETIME local;
            FileTimeToLocalFileTime(&fad.ftLastWriteTime, &local);
            FileTimeToSystemTime(&local, &st);
            info.title = Format(TR("Слот %d · %02d.%02d.%04d, %02d:%02d", "Slot %d · %02d.%02d.%04d, %02d:%02d"), s, st.wDay,
                                st.wMonth, st.wYear, st.wHour, st.wMinute);
#endif
            if (const char* title = ascii ? TitleOf(name) : nullptr) info.title += std::string(" · ") + title;
            else if (ascii) info.title += " · " + name;
        } else {
            info.title = Format(TR("Слот %d · пусто", "Slot %d · empty"), s);
        }
        out.push_back(info);
    }
    return out;
}

void Host(int slot, uint16_t port, const std::string& password) {
    auto& cfg = Cfg();
    g_error.clear();
    g_isHosting = true;
    g_hostSlot = slot;
    g_port = port;
    g_password = password;
    cfg.wantsHost = true;
    cfg.port = port;
    cfg.password = password;
    SaveConnectSettings();
    std::wstring world;
    if (slot > 0) {
        world = core::SlotPath(slot);
        if (!FileExists(world)) {
            Fail(Format(TR("Слот %d пуст.", "Slot %d is empty."), slot));
            return;
        }
    } else if (slot == 0 && core::IsPlayerReady()) {
        std::vector<uint8_t> snap;  // started here, finished in Update: the server starts without a world, it gets one at once
        if (core::SaveWorldSnapshot(snap)) {
            EnsureDirectory(Cfg().coopDir + L"world");
#ifdef __ANDROID__
            world = Cfg().coopDir + L"world/host_snapshot.b";
#else
            world = Cfg().coopDir + L"world\\host_snapshot.b";
#endif
            if (!WriteFileBytes(world, snap.data(), snap.size())) world.clear();
        }
    }
    StopServerProcess();
    if (!StartServerProcess(world, slot < 0)) return;
    SetPhase(Phase::StartingServer);
    g_connectAttempts = 0;
}

void Join(const std::string& hostArg, uint16_t port, const std::string& password) {
    auto& cfg = Cfg();
    // "file:<path>": the invite code written by a server (dedicated servers, test setups)
    std::string host = hostArg;
    if (host.rfind("file:", 0) == 0) {
        std::vector<uint8_t> data;
        std::wstring path = Utf8ToWide(host.substr(5));
#ifdef __ANDROID__
        if (path.empty() || path[0] != L'/') path = cfg.coopDir + path;
#else
        if (path.size() < 2 || path[1] != L':') path = cfg.coopDir + path;
#endif
        if (ReadFileBytes(path, data)) host = Trim(std::string(data.begin(), data.end()));
    }
    g_error.clear();
    g_isHosting = false;
    g_hostAddr = host;
    g_port = port;
    g_password = password;
    cfg.host = hostArg;  // keep "file:" so the next start reads a fresh code
    cfg.wantsHost = false;
    cfg.port = port;
    cfg.password = password;
    SaveConnectSettings();
    if (core::IsInGame()) {
        Say(TR("Подключаемся. Вместо текущей игры загрузится мир хоста.",
               "Connecting. The host's world will load instead of your current game."));
    }
    Net().Connect(host, port, cfg.nickname, password, false);
    SetPhase(Phase::Connecting);
    g_connectAttempts = 1;
}

void Leave() {
    if (Link().saveProfile) Link().saveProfile();  // saved every 30 s otherwise: up to that much of the partner's progress was lost on leaving
    Net().Disconnect();
    StopServerProcess();
    g_isHosting = g_follower = g_prologueWait = g_worldNone = g_progressUpload = g_hasSpot = false;
#ifdef __ANDROID__
    g_ownWorld = false;
#endif
    g_pendingWorld.clear();
    SetPhase(Phase::Idle);
    Say(TR("Вы вышли из совместной игры.", "You left the co-op game."));
}

namespace {
void LoadHostWorld(const std::vector<uint8_t>& data);

// a reload must not cut into anything: on foot, alive, no cutscene, no mission here or at the host's
int WantedLevel() {
    game::CPlayerPed* me = game::FindPlayerPed(0);
    void* wanted = me ? me->Wanted() : nullptr;
    return wanted ? game::Field<int32_t>(wanted, 0x2C) : 0;  // DE: CWanted::m_nWantedLevel (Players.cpp WantedLevel)
}

// DE: the local player's pad word +0x30 (CPad::DisablePlayerControls): CPlayerInfo::MakePlayerSafe 0x14116F3C0 (SET_PLAYER_CONTROL,
// opcode 0x1B4) sets bit 0x20 in it for a safe player, and every CPad getter returns early while it is non-zero
bool ControlOff() { return game::Ref<uint16_t>(DE(CPad_DisablePlayerControls_0)) != 0; }

// The type of the ped's first primary task (CTaskManager = intelligence + 8, five pointers: map_peds.tsv, CTask::GetTaskType is
// vtable slot 4), -1 when there is none
int PrimaryTaskType(game::CPed* ped) {
    void* intel = ped ? ped->Intelligence() : nullptr;
    if (!intel) return -1;
    for (int i = 0; i < 5; ++i)
        if (void* task = game::Field<void*>(intel, 8 + i * 8)) return game::CallVirtual<int>(task, VSLOT(4));
    return -1;
}

// Casino tables, the barber's chair, a meal, the gym's machines, basketball and the dance raise no mission flag: the
// world reloaded under them. The player's own control and its plain on-foot task (type 0) say it does nothing of that.
// What keeps the host's world from loading now, or null. Stars wait (the host's world wipes the stars of a chase) unless
// anyStars: the forbidden territories of an old world give 4 that never fade.
const char* ReloadBlocker(bool anyStars) {
    game::CPlayerPed* me = game::FindPlayerPed(0);
    if (!core::IsPlayerReady() || !me) return "no player";
    if (me->InVehicle()) return "in a vehicle";
    if (me->Health() <= 0.0f) return "dead";
    if (game::Ref<uint8_t>(DE(CCutsceneMgr_ms_running))) return "a cutscene";
    if (core::IsOnMission()) return "a mission here";
    if (auto recent = Link().hostMissionRecent; recent && recent(5000)) return "the host's mission";
    if (auto contest = Link().contestActivity; contest && contest()) return "a contest";
    if (auto sideLeader = Link().sideLeader; sideLeader && sideLeader() != 0xFF) return "the other player's side job";
    if (ControlOff()) return "no control";
    if (PrimaryTaskType(me) != 0) return "busy";
    if (!anyStars && WantedLevel() != 0) return "wanted";
    return nullptr;
}

void SaveSpot() {
    game::CPlayerPed* me = game::FindPlayerPed(0);
    game::CVector p = me->GetPosition();
    g_spot = {};
    g_spot.x = p.x, g_spot.y = p.y, g_spot.z = p.z;
    g_spot.heading = me->CurrentRotation();
    g_spot.area = me->AreaCode();
    g_spot.health = me->Health();
    g_spot.armour = me->Armour();
    g_spot.activeWeapon = me->ActiveWeapon().type;
    for (int i = 0; i < 13; ++i) g_spot.weapons[i] = me->Weapons()[i].type, g_spot.ammo[i] = me->Weapons()[i].ammoTotal;
    if (Link().saveSpotCar) Link().saveSpotCar(g_spot);  // the car comes back only if it is free, whole, this game's and near
    g_hasSpot = true;
}
}  // namespace

void Update() {
    auto& net = Net();
    // report our status to the server (used for world hand-over and the player list)
    static int lastStatus = -1;
    int status = core::IsPlayerReady() ? STATUS_INGAME : STATUS_LOADING;  // the hooks do not tick in the menu
    if (net.Online() && status != lastStatus) {
        Writer w(C_STATUS);
        w.U8((uint8_t)status);
        net.Send(CH_RELIABLE, w);
        lastStatus = status;
    }
    if (!net.Online()) lastStatus = -1;
    static bool wasOnline = false;
    bool online = net.Online();
    if (online && !wasOnline) OnOnline();
    if (!online && wasOnline && g_phase != Phase::Idle) {
        SetPhase(Phase::Idle);
        g_error = net.FailReason();
    }
    wasOnline = online;
    // the screen went black for a reload of the host's world that is off now (the session dropped): back from black
    if (g_reloadFadeMs && (g_pendingWorld.empty() || g_phase != Phase::Playing) && core::IsPlayerReady()) {
        g_reloadFadeMs = 0;
        game::script::Cmd(0x016A).I(300).I(1).Run();  // DO_FADE in
    }

    switch (g_phase) {
        case Phase::StartingServer:
            if (!ServerProcessAlive()) {
#ifdef __ANDROID__
                Fail(TR("Сервер не запустился: порт уже занят. Подробности в файле coop/server-data/server.log.",
                        "The server did not start: the port is taken. See coop/server-data/server.log."));
#else
                Fail(TR("Сервер не запустился: порт уже занят, или его остановил антивирус. Подробности в файле "
                        "coop\\server-data\\server.log (если игра стоит в Program Files, то в %LOCALAPPDATA%\\SA-COOP\\server-data), "
                        "а если он пустой, добавьте папку игры в исключения антивируса.",
                        "The server did not start: the port is taken, or an antivirus stopped it. See coop\\server-data\\server.log "
                        "(%LOCALAPPDATA%\\SA-COOP\\server-data for a game in Program Files), and if it is empty, add the game "
                        "folder to the antivirus exclusions."));
#endif
                break;
            }
            if (NowMs() - g_phaseTime > 400) {
                net.Connect("127.0.0.1", g_port, Cfg().nickname, g_password, true);
                SetPhase(Phase::Connecting);
                g_connectAttempts = 1;
            }
            break;
        case Phase::Connecting:
            if (net.GetState() == Session::State::Failed) {
                if (g_isHosting && g_connectAttempts < 5 && ServerProcessAlive()) {
                    ++g_connectAttempts;
                    net.Connect("127.0.0.1", g_port, Cfg().nickname, g_password, true);
                } else {
                    Fail(net.FailReason());
                }
            }
            break;
        case Phase::WaitingWorld:
#ifdef __ANDROID__
            if (g_ownWorld) break;
#endif
            if (NowMs() - g_phaseTime > 120000 && net.WorldProgress() < 0 && !g_prologueWait && !g_worldNone)
                Fail(TR("Хост так и не прислал мир.", "The host never sent the world."));
            break;
        case Phase::LoadingWorld:  // frames stop while a world loads: ticking on means the game never started the load
            if (NowMs() - g_phaseTime > 30000) Fail(TR("Игра не начала загрузку мира.", "The game did not start loading the world."));
            break;
        case Phase::Playing:
            if (!g_pendingWorld.empty() && !net.IsHost()) {
                // The load holds the picture still for a second or so: players took it for a lag after every passed mission,
                // and behind a fade for a black screen out of nowhere. It waits for the next mission's start point, where the
                // screen goes dark for the mission anyway and the host's start waits for it, or ten minutes with no mission.
                const char* why = ReloadBlocker(NowMs() - g_pendingSince > 60000);
                if (auto atMarker = Link().atMissionMarker; !why && atMarker && !atMarker() && NowMs() - g_pendingSince < 600000) why = "the next mission's start point";
                if (why) {
                    if (g_reloadFadeMs) g_reloadFadeMs = 0, game::script::Cmd(0x016A).I(300).I(1).Run();  // DO_FADE: not now
                    if (NowMs() - g_pendingToldMs > 30000) {
                        g_pendingToldMs = NowMs();
                        LOGI("The host's world waits: %s", why);
                    }
                    break;
                }
                // into black first: the load holds the picture still for a second or so, which players took for a lag
                if (!g_reloadFadeMs) {
                    g_reloadFadeMs = NowMs();
                    game::script::Cmd(0x016A).I(300).I(0).Run();  // DO_FADE out
                    break;
                }
                if (NowMs() - g_reloadFadeMs < 350) break;
                g_reloadFadeMs = 0;
                std::vector<uint8_t> data = std::move(g_pendingWorld);
                g_pendingWorld.clear();
                SaveSpot();
                if (Link().saveProfile) Link().saveProfile();  // money, skills and look as they are now go on top of the new world
                Say(TR("Хост продвинулся по сюжету. Загружаем его мир, вы останетесь на своём месте...",
                       "The host moved on in the story. Loading their world, you stay where you are..."));
                LoadHostWorld(data);
                if (g_phase != Phase::LoadingWorld) game::script::Cmd(0x016A).I(300).I(1).Run();  // it failed: back from black
            }
            break;
        default:
            break;
    }

    // host: deliver a fresh snapshot of the world when someone needs it. A new game's prologue is a mission and cannot
    // be saved: the host plays it alone, partners wait. Once it is over (CJ gets on the bike, still unsaveable) they
    // join in a new game of their own, and the first save goes to them.
    if (online && net.IsHost() && core::IsPlayerReady()) {
        bool prologue = core::InPrologue();
        if (prologue != g_prologue) {
            g_prologue = prologue;
            Writer w(prologue ? C_WORLD_NEWGAME : C_WORLD_FOLLOW);  // NEWGAME: the server's world is an older game's
            net.Send(CH_BULK, w);
            if (!prologue) g_worldUploadPending = g_afterPrologue = true;
            LOGI(prologue ? "New game: its prologue runs, partners wait for its end" : "The prologue is over: partners join");
        }
        // a new game launches its prologue in the first frames: no snapshot before it does
        if (g_worldUploadPending && !prologue && NowMs() - g_gameStartedAt > 5000 && NowMs() - g_snapshotTriedAt > 1000) {
            g_snapshotTriedAt = NowMs();
            std::vector<uint8_t> snap;
            if (core::SaveWorldSnapshot(snap)) {
                UploadWorld(snap, g_progressUpload ? "progress" : "host snapshot");  // the server passes "progress" on
                g_progressUpload = false;
                g_worldUploadPending = g_keepSent = g_afterPrologue = false;
            } else if (g_afterPrologue && !g_keepSent) {  // the prologue's bike: who asks now joins in a new game
                Writer w(C_WORLD_FOLLOW);
                net.Send(CH_BULK, w);
                g_keepSent = true;
            } else if (!g_keepSent && (core::IsOnMission() || game::FindPlayerPed(0)->InVehicle())) {
                // no snapshot during a mission or in a vehicle: the stored world now, a fresh one once possible
                Writer w(C_WORLD_KEEP);
                net.Send(CH_BULK, w);
                g_keepSent = true;
            }
        }
    }
}

void RequestFreshWorld() {
    g_worldUploadPending = true;
    g_keepSent = false;  // a new request gets its own answer
}

// The server keeps us waiting for the host's game (it gives no stored world while the host is in the menu): no time
// limit then, as in the prologue. The partner gave up after 2 minutes, "the host never sent the world".
void OnWorldNone() {
    if (Net().IsHost()) return;
    g_worldNone = true;
    g_phaseTime = NowMs();
}

void OnHostInPrologue() {
    if (Net().IsHost() || g_prologueWait) return;
    g_prologueWait = true;
    g_pendingWorld.clear();  // the old game's progress is no world to load any more
    g_hasSpot = false;
    g_phaseTime = NowMs();
    Say(TR("Хост проходит пролог. Вы появитесь рядом с ним, когда CJ сядет на велосипед.",
           "The host plays the prologue. You will appear next to them when CJ gets on the bike."));
}

void OnNewGameFromHost() {
    if (Net().IsHost()) return;
    Say(TR("Хост прошёл пролог. Загружаемся, вы появитесь рядом с ним...",
           "The host finished the prologue. Loading, you will appear next to them..."));
    g_follower = true;
    g_prologueWait = false;
    core::StartNewGame();
    SetPhase(Phase::LoadingWorld);
}

bool IsFollower() { return g_follower && Net().Online() && !Net().IsHost(); }

bool InHostWorld() { return Net().Online() && g_phase == Phase::Playing && !g_prologueWait; }
bool HostWorldWaiting() { return !g_pendingWorld.empty(); }
bool HostWorldLoading() { return g_reloadFadeMs != 0 || g_phase == Phase::LoadingWorld; }

bool InSharedWorld() { return Net().Online() && (Net().IsHost() || InHostWorld()); }

// The story moved on in the host's game (a mission passed, the call that unlocks something after it): a new
// snapshot goes to the partners already playing, who load it, staying where they are.
void WorldProgressed() {
    if (!Net().Online() || !Net().IsHost()) return;
    g_worldUploadPending = g_progressUpload = true;
    LOGI("Story progress: the partners get the world again");
}

bool TakeSavedSpot(SavedSpot& out) {
    if (!g_hasSpot) return false;
    out = g_spot;
    g_hasSpot = false;
    return true;
}


namespace {
// The game puts a save's running scripts at their places in main.scm and never checks that the save comes from the same
// main.scm (CTheScripts::Load reads the sizes and drops them): a save of another main.scm crashes it in the first
// scripts it runs. The host's save must carry this game's main script size. DE keeps main.scm in the paks (no file to
// consult), so only the loaded script's size is compared.
bool SameMainScm(const std::vector<uint8_t>& save) {
    uint32_t size = game::Ref<uint32_t>(DE(CTheScripts_MainScriptSize));
    if (!size) return true;  // no main script loaded: nothing to compare with
    auto b = (const uint8_t*)&size;
    return std::search(save.begin(), save.end(), b, b + sizeof size) != save.end();
}

void LoadHostWorld(const std::vector<uint8_t>& data) {
#ifdef __ANDROID__
    // A PC host's world (format 41) is rewritten to this game's format 35 (PcSave_android.cpp); the game itself moves its
    // script positions to this main.scm. One that cannot be rewritten, or another game's world, leaves the partner in its
    // own world, like in a prologue: players and vehicles are synced, the story, money and pickups
    // (InHostWorld/InSharedWorld) are not.
    static bool converted = false;
    if (IsPcSave(data)) {
        std::vector<uint8_t> copy = data;
        std::string why;
        if (ConvertPcSave(copy, why)) {
            LOGI("The PC host's world was rewritten for this game (%zu -> %zu bytes)", data.size(), copy.size());
            converted = true;
            LoadHostWorld(copy);
            converted = false;
            return;
        }
        LOGW("The PC host's world could not be rewritten: %s", why.c_str());
    }
    constexpr uint32_t kSaveVersion = 35;
    uint32_t version = data.size() >= 8 ? data[4] | data[5] << 8 | data[6] << 16 | (uint32_t)data[7] << 24 : 0;
    if (data.size() < 8 || version > kSaveVersion || (!converted && !SameMainScm(data))) {
        LOGW("The host's world cannot load here (save format %u, this game %u): own world", version, kSaveVersion);
        g_pendingWorld.clear();
        if (!g_ownWorld)
            Say(TR("Мир хоста из другой версии игры и здесь не загрузится. Вы играете в своём мире: игроки и машины "
                   "общие, сюжет у каждого свой.",
                   "The host's world comes from another game version and cannot load here. You play in your own world: "
                   "players and vehicles are shared, each keeps their own story."));
        g_ownWorld = true;
        g_follower = false;
        SetPhase(Phase::WaitingWorld);
        return;
    }
#else
    if (!SameMainScm(data)) {
        Fail(TR("Мир хоста не загрузится, потому что ваш файл data\\script\\main.scm не такой, как у хоста. Нужны "
                "одинаковые версия игры и моды, которые меняют сюжет.",
                "The host's world cannot load because your data\\script\\main.scm differs from the host's. You both "
                "need the same game version and the same mods that change the story."));
        return;
    }
#endif
    EnsureDirectory(Cfg().coopDir + L"world");
    std::wstring path = PartnerWorldPath();
    // An antivirus holding the file a moment, a folder with no write access (a game in Program Files, Windows' controlled
    // folder access): a few tries, then the user's own folder.
    bool written = false;
    for (int i = 0; i < 5 && !written; ++i) {
        written = WriteFileBytes(path, data.data(), data.size());
        if (!written) {
#ifdef __ANDROID__
            LOGW("The world save did not go to %s", WideToUtf8(path).c_str());
            usleep(100000);
#else
            LOGW("The world save did not go to %s (error %lu)", WideToUtf8(path).c_str(), GetLastError());
            Sleep(100);
#endif
        }
    }
#ifndef __ANDROID__
    wchar_t local[MAX_PATH];
    if (DWORD n = written ? 0 : GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH); n && n < MAX_PATH) {
        std::wstring dir = std::wstring(local) + L"\\SA-COOP\\world\\";
        EnsureDirectory(dir);
        path = dir + L"partner_world.b";
        written = WriteFileBytes(path, data.data(), data.size());
        LOGI("The world save goes to %s instead: %s", WideToUtf8(path).c_str(), written ? "written" : "failed too");
    }
#endif
    if (!written) {
        Fail(TR("Не удалось записать сохранение мира на диск.", "Could not write the world save to disk."));
        return;
    }
    Say(g_follower ? TR("Пролог позади. Загружаем мир хоста...", "The prologue is over. Loading the host's world...")
                   : TR("Мир хоста получен. Загружаем...", "Got the host's world. Loading..."));
    g_follower = g_prologueWait = false;
    if (!core::LoadSaveFile(path)) {
        Fail(TR("Мир хоста не загрузился. Скорее всего, у вас разные версии игры или модов.",
                "The host's world did not load. Most likely your game or mod versions differ."));
        return;
    }
    SetPhase(Phase::LoadingWorld);
}
}  // namespace

void OnWorldReceived(const std::vector<uint8_t>& data) {
    if (Net().IsHost()) return;
    g_worldNone = false;
    if (g_phase == Phase::Playing && core::IsPlayerReady() && !g_follower) {  // the host's progress: at the next start point
        g_pendingWorld = data;
        g_pendingSince = g_pendingToldMs = NowMs();
        LOGI("The host's world after its progress came: kept for the next mission's start point");
        return;
    }
    LoadHostWorld(data);
}

void OnGameStarted() {
    g_gameStartedAt = NowMs();
    if (game::CPlayerPed* me = game::FindPlayerPed(0)) {  // what the E2E and a bug report compare: host's world vs partner's copy
        game::CVector p = me->GetPosition();
        LOGI("world state: pos %.1f %.1f %.1f money %d", p.x, p.y, p.z, game::PlayerInfo(0)->money);
    }
    g_prologue = g_afterPrologue = false;  // another world: its own story
    if (g_phase == Phase::LoadingWorld || (Net().Online() && g_phase != Phase::Playing)) SetPhase(Phase::Playing);
    // the host's save carries the host's wanted level: the partner starts without it
    if (Net().Online() && !Net().IsHost()) game::script::Cmd(0x0110).I(0).Run();  // CLEAR_WANTED_LEVEL
    if (Net().Online() && Net().IsHost()) g_worldUploadPending = true;
}

void OnGameShutdown() {
    if (g_phase == Phase::Playing) SetPhase(Phase::LoadingWorld);
}

}  // namespace coop::flow
