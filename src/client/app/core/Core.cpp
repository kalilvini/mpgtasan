// Core (GTA SA Definitive Edition, x64): ASI init, module registry, frame hooks, session event dispatch.
#include "shared/lib/core/Core.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <mod/amlmod.h>  // aml: the folders
#endif

#include "app/patches/Patches.h"
#include "app/crash-handler/CrashHandler.h"
#include "common/config/version/Version.h"
#include "common/lib/ini/Ini.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/session/Flow.h"
#include "features/anims/Emotes.h"
#include "pages/anims-menu/AnimsMenu.h"
#include "shared/api/net-session/Session.h"
#include "shared/config/Config.h"
#include "shared/game/Game.h"
#include "shared/game/de/Addr.h"
#include "shared/lib/memory/Memory.h"
#include "pages/connect-menu/ConnectMenu.h"
#include "pages/players-menu/PlayersMenu.h"
#ifdef __ANDROID__
#include "pages/touch-bar/TouchBar.h"
#endif
#include "shared/ui/chat/Chat.h"
#include "shared/ui/input/Input.h"
#include "shared/ui/renderer/Renderer.h"
#include "widgets/overlay/Overlay.h"

namespace coop::core {

namespace {
std::vector<Module*>& Modules() {
    static std::vector<Module*> m;
    return m;
}

using VoidFn = void (*)();
VoidFn g_origGameProcess = nullptr;
VoidFn g_origRender2d = nullptr;
VoidFn g_origShutDownForRestart = nullptr;

uint32_t g_lastCommonFrame = 0xFFFFFFFF;
uint32_t g_frameNo = 0;
bool g_processedSinceRender = false;
uint32_t g_timeSeen = 0;
int g_stillFrames = 0;  // CGame::Process ticks in a row with the game clock standing: the pause menu is up
bool g_firstFrame = true;
bool g_pendingAutoConnect = false;
bool g_gameStarted = false;

bool g_interfaceHidden = false;  // F7
void CommonFrame();

// A frame of over half a second, or over 0.7 s from the last one (the 1-2 s lags players report), goes into the log
// with where its time went: our modules before or after the game's own process, the game's process (its streaming,
// its scripts), or neither (drawing, a world load)
uint64_t g_lastFrameMs = 0;  // when the last CGame::Process began
void RunModules(bool pre, const char*& slowest, uint64_t& slowestMs) {
    for (auto* m : Modules()) {
        uint64_t a = NowMs();
        if (pre) m->OnPreProcess();
        else m->OnPostProcess();
        if (uint64_t d = NowMs() - a; d > slowestMs) slowestMs = d, slowest = m->Name();
    }
}

// CGame::Process: the world tick (game thread).
void HookGameProcess() {
    ++g_frameNo;
    g_processedSinceRender = true;
    uint32_t now = game::TimeMs();
    g_stillFrames = now == g_timeSeen ? g_stillFrames + 1 : 0;
    g_timeSeen = now;
    uint64_t t0 = NowMs(), gap = g_lastFrameMs ? t0 - g_lastFrameMs : 0;
    g_lastFrameMs = t0;
    const char* slowest = "-";
    uint64_t slowestMs = 0;
    CommonFrame();
    RunModules(true, slowest, slowestMs);
    uint64_t t1 = NowMs();
    g_origGameProcess();
    uint64_t t2 = NowMs();
    // The frame a new game's player is made in: the game starts for the modules next frame (OnGameStarted, G_RESYNC),
    // and what they announced in this one was forgotten there and made twice.
    if (g_gameStarted || !IsPlayerReady()) RunModules(false, slowest, slowestMs);
    uint64_t t3 = NowMs();
    if (IsPlayerReady() && (t3 - t0 > 500 || gap > 700))
        LOGW("Long frame: %u ms from the last one, %u ms its process: ours %u before the game's and %u after (slowest %s %u), "
             "the game's %u",
             (unsigned)gap, (unsigned)(t3 - t0), (unsigned)(t1 - t0), (unsigned)(t3 - t2), slowest, (unsigned)slowestMs,
             (unsigned)(t2 - t1));
}

// Render2dStuff: the 2D phase of the frame, after the HUD is queued (it also runs on frames without a CGame::Process:
// loading, menus, so the session keeps being served there).
void HookRender2d() {
    g_origRender2d();
    if (!g_processedSinceRender) {
        ++g_frameNo;
        CommonFrame();
    }
    g_processedSinceRender = false;
    static bool menuWas = false;
    if (menuWas != GameMenuOpen()) LOGD("game menu: %s", (menuWas = !menuWas) ? "open" : "closed");
    auto& g = ui::Gfx();
    if (!g.Begin()) return;  // everything draws only through the Renderer, inside Begin/End
    bool clean = Cfg().cleanScreen;
    g.SetHidden(clean || g_interfaceHidden);
    ui::In().UpdateMouse(g.Width(), g.Height());
    if (IsPlayerReady())
        for (auto* m : Modules()) m->OnRender();
    g.SetHidden(clean || (g_interfaceHidden && !ui::TheChat().IsOpen()));  // typed into after T: seen
    ui::TheChat().Render();
    g.SetHidden(clean || g_interfaceHidden);
    ui::RenderOverlay();  // after the chat: the contest's board on top hides the ends of its longest lines
    g.SetHidden(clean);   // the windows a key opens are drawn under F7 too
    ui::RenderPlayersMenu();
    ui::RenderAnimsMenu();
    ui::RenderConnectMenu();
#ifdef __ANDROID__
    ui::RenderTouchBar();  // last: on top, and its touches are taken before the menus' own
#endif
    g.End();
    ui::In().EndFrame();
}

// CGame::ShutDownForRestart: the world is torn down (a load, a new game, the host's world arriving). The modules hear
// of it before the old world goes.
void HookShutDownForRestart() {
    LOGI("CGame::ShutDownForRestart");
    if (g_gameStarted) {
        g_gameStarted = false;
        LOGI("Game shutdown");
        for (auto* m : Modules()) m->OnGameShutdown();
        flow::OnGameShutdown();
    }
    g_origShutDownForRestart();
}

void CommonFrame() {
#ifndef __ANDROID__  // the hang detector's (CrashHandler.cpp, Windows only)
    Heartbeat();
#endif
    if (g_lastCommonFrame == g_frameNo) return;
    g_lastCommonFrame = g_frameNo;

    if (g_firstFrame) {  // on the game thread: the plugins are loaded now
        g_firstFrame = false;
#ifndef __ANDROID__  // Android: AML logs the crashes
        ReclaimCrashFilter();
        // for everyone, not only with verbose_log: the reports of a game frozen on a black screen came without the place it
        // stood, and the main thread's stack 15 s into a freeze goes to crash.log
        StartHangDetector(15);  // the thread whose heartbeat it watches is this one
#endif
    }

#ifdef __ANDROID__
    if (!ui::In().Installed()) ui::In().Install(nullptr);  // the touch hook: no window
#else
    if (!ui::In().Installed())
        if (void* hwnd = game::GameWindow()) ui::In().Install(hwnd);
#endif

    if (g_pendingAutoConnect) {
        g_pendingAutoConnect = false;
        auto& cfg = Cfg();
        if (cfg.wantsHost) flow::Host(cfg.loadSlot, (uint16_t)cfg.port, cfg.password);
        else flow::Join(cfg.host, (uint16_t)cfg.port, cfg.password);
    }

    // "game became playable" is told to the modules before this frame's messages: handled first, they made copies (trains,
    // peds, cars, fires) that every module's OnGameStarted then forgot, left in the world untracked. The end of a game is
    // CGame::ShutDownForRestart (hook above).
    if (!g_gameStarted && IsPlayerReady()) {
        g_gameStarted = true;
        LOGI("Game started (player ready)");
        flow::OnGameStarted();
        for (auto* m : Modules()) m->OnGameStarted();
#ifdef __ANDROID__  // tools/android/device_smoke.py --selftest leaves this file: the layout self-test runs once (it spawns a car)
        if (std::string flag = WideToUtf8(Cfg().coopDir) + "selftest"; access(flag.c_str(), F_OK) == 0) {
            unlink(flag.c_str());
            game::SelfTest(true);
        }
#endif
    }

    Net().Update();
    flow::Update();
    ui::TheChat().ProcessInput();
}

#ifndef __ANDROID__
std::wstring CoopDirFromModule(void* hModule) {
    std::wstring dir = ModuleDir(hModule);
    std::wstring lower = dir;
    CharLowerBuffW(lower.data(), (DWORD)lower.size());
    if (lower.size() >= 6 && lower.compare(lower.size() - 6, 6, L"\\coop\\") == 0) return dir;
    return dir + L"coop\\";
}
#endif

void WriteDefaultConfig(const std::wstring& path) {
#ifdef __ANDROID__
    bool ru = false;  // shortcut: English for a new install; the F9 window switches it
#else
    bool ru = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;  // a new install speaks the language of Windows
#endif
    std::string text =
        std::string("; Настройки SA:COOP (файл в кодировке UTF-8). Ник, адрес и пароль проще менять в игре, в окне F9.\r\n"
                    "\r\n"
                    "[player]\r\n"
                    "; Ник: до 20 символов (буквы, цифры, знаки _-.[])\r\n") +
        (ru ? "name = Игрок\r\n" : "name = Player\r\n") +
        "; Язык окна F9, чата и подсказок: ru или en. Переключается и в окне F9.\r\n"
        "language = " + (ru ? "ru" : "en") + "\r\n"
        "\r\n"
        "[connect]\r\n"
        "; Поставьте 1, чтобы подключаться сразу при запуске игры, без окна F9.\r\n"
        "auto_connect = 0\r\n"
        "; Режим: join (подключиться к другу) или host (создать свой сервер)\r\n"
        "mode = join\r\n"
        "; Адрес друга (IP или имя компьютера) или код приглашения вида XXXX-XXXX-XXXX\r\n"
        "host = 127.0.0.1\r\n"
        "port = 7788\r\n"
        "password =\r\n"
        "; Для хоста: номер сохранения (1–8), которое загрузится при автозапуске. Если 0, сохранение выбирается в меню.\r\n"
        "load_slot = 0\r\n"
        "; Для хоста: поставьте 1, чтобы игроки могли ранить и убивать друг друга. Это галочка в окне F9.\r\n"
        "friendly_fire = 0\r\n"
        "; Для хоста: поставьте 0, чтобы напарники не могли перемещаться командами /tp и /tphere. Это галочка в окне F9.\r\n"
        "partner_teleport = 1\r\n"
        "\r\n"
        "[voice]\r\n"
        "enabled = 1\r\n"
        "; Клавиша голосовой связи (код клавиши Windows, 66 = B)\r\n"
        "push_to_talk_key = 66\r\n"
        "; Поставьте 1, чтобы микрофон работал всегда, без клавиши.\r\n"
        "always_on = 0\r\n"
        "; Громкость напарника и усиление микрофона. Значение 1.0 оставляет их без изменений.\r\n"
        "volume = 1.0\r\n"
        "mic_gain = 1.0\r\n"
        "; Чем дальше напарник, тем тише его слышно, но совсем он не пропадает.\r\n"
        "proximity = 1\r\n"
        "\r\n"
        "[keys]\r\n"
        "; Коды клавиш Windows: чат (84 = T), сесть пассажиром (71 = G), список игроков (113 = F2)\r\n"
        "chat = 84\r\n"
        "enter_as_passenger = 71\r\n"
        "player_list = 113\r\n"
        "\r\n"
        "[debug]\r\n"
        "; Отладочная информация на экране и подробный лог. Включайте, если вас попросили прислать лог.\r\n"
        "overlay = 0\r\n"
        "verbose_log = 0\r\n";
    WriteFileBytes(path, text.data(), text.size());
}

// A chat line: "/cmd args" is a command (the modules' first), anything else goes to the server.
void HandleChatSubmit(const std::string& text) {
    if (!text.empty() && text[0] == '/') {
        auto parts = Split(text.substr(1), ' ');
        std::vector<std::string> args;
        for (size_t i = 1; i < parts.size(); ++i)
            if (!parts[i].empty()) args.push_back(parts[i]);
        std::string cmd = parts.empty() ? "" : ToLower(parts[0]);
        if (cmd == "disconnect" || cmd == "quitcoop") {
            flow::Leave();
            return;
        }
        if (cmd == "coop" || cmd == "menu") {
            ui::SetConnectMenuVisible(true);
            return;
        }
        if (cmd == "anims") {  // the U window, or the animation of that number
            if (args.empty()) {
                if (!ui::IsAnimsMenuVisible()) ui::ToggleAnimsMenu();
                return;
            }
            const anims::Emote* e = anims::Find((uint16_t)std::clamp(atoi(args[0].c_str()), 0, 65535));
            std::string why;
            if (!e) ui::TheChat().AddError(Format(TR("Анимации с номером %s нет.", "There is no animation number %s."), args[0].c_str()));
            else if (!anims::Play(*e, why)) ui::TheChat().AddError(why);
            return;
        }
        if (cmd == "debug") {
            Cfg().debugOverlay = !Cfg().debugOverlay;
            return;
        }
        if (cmd == "autosave") {  // E2E: what the game's autosave does (SaveLoadSlot slot 9 = GTASAsf10)
            core::DebugAutosave();
            return;
        }
        for (auto* m : Modules())
            if (m->OnCommand(cmd, args)) return;
        if (Net().Online()) Net().SendChat(text);
        else ui::TheChat().AddError(TR("Вы не подключены к серверу.", "You are not connected to a server."));
        return;
    }
    if (Net().Online()) Net().SendChat(text);
    else ui::TheChat().AddError(TR("Вы не подключены. Окно SA:COOP открывается клавишей F9.",
                                   "You are not connected. Press F9 to open the SA:COOP window."));
}

}  // namespace

void RegisterModule(Module* m) { Modules().push_back(m); }

bool IsInCoopSession() { return Net().Online(); }

bool IsInGame() { return game::InGame(); }

bool IsPlayerReady() { return IsInGame() && game::FindPlayerPed(0) != nullptr; }

void PeerResynced(uint8_t id) {
    for (auto* m : Modules()) m->OnPeerResync(id);
}

void Notify(const std::string& utf8, uint32_t argb) { ui::TheChat().Add(utf8, argb); }

bool GameMenuOpen() { return g_stillFrames > 3; }

void ShowConnectMenu(bool show) { ui::SetConnectMenuVisible(show); }
bool ConnectMenuVisible() { return ui::IsConnectMenuVisible(); }
bool InterfaceHidden() { return g_interfaceHidden; }


bool OnKeyDown(int vk, bool repeat) {
    auto& cfg = Cfg();
    if (ui::IsConnectMenuVisible()) {
        if (!repeat && ui::ConnectMenuKey(vk)) return true;  // its keys page waits for a key
        if ((vk == VK_ESCAPE || vk == VK_F9) && !repeat) ui::SetConnectMenuVisible(false);
        return true;
    }
    if (ui::IsPlayersMenuVisible()) {
        if ((vk == VK_ESCAPE || vk == cfg.playerListKey) && !repeat) ui::SetPlayersMenuVisible(false);
        return true;  // its amount box takes the keys while it is open
    }
    if (ui::IsAnimsMenuVisible()) {
        if (!repeat && (vk == 'Y' || vk == 'N') && anims::Key(vk == 'Y')) return true;  // the other player's call
        if ((vk == VK_ESCAPE || vk == 'U') && !repeat) ui::SetAnimsMenuVisible(false);
        return true;  // its list takes the keys while it is open
    }
    if (ui::TheChat().IsOpen()) return true;
    if (repeat) return false;
    // a call or a request is answered (Y, N) and a contest challenged (U) in the game, not in the pause menu
    if ((vk == 'Y' || vk == 'N') && !GameMenuOpen() && anims::Key(vk == 'Y')) return true;  // a pair animation's call
    if (!((vk == 'Y' || vk == 'N' || vk == 'U') && GameMenuOpen()))
        for (auto* m : Modules())
            if (m->OnKeyDown(vk)) return true;
    if (vk == VK_F9) {
        ui::SetConnectMenuVisible(true);
        return true;
    }
    if (vk == 'U' && !GameMenuOpen() && IsPlayerReady()) {
        ui::ToggleAnimsMenu();
        return false;  // U reaches the game too: a cheat code beginning with it goes on
    }
    if (vk == cfg.chatKey && !GameMenuOpen() && (IsPlayerReady() || Net().Online())) {
        ui::TheChat().Open();
#ifndef __ANDROID__
        MSG m;  // the key's own letter, queued already by TranslateMessage ("t", or "е" in a Russian layout)
        PeekMessageW(&m, nullptr, WM_CHAR, WM_CHAR, PM_REMOVE);
#endif
        return true;
    }
    if (vk == cfg.playerListKey && Net().Online()) {
        ui::TogglePlayersMenu();
        return true;
    }
    if (vk == VK_F7 && IsPlayerReady()) {  // last: a key of the F9 window set to F7 is its own
        g_interfaceHidden = !g_interfaceHidden;
        LOGI("F7: the interface %s", g_interfaceHidden ? "hidden" : "shown");
        return true;
    }
    return false;
}

void Init(void* hModule) {
    auto& cfg = Cfg();
#ifdef __ANDROID__  // the folders of Config::Load: data under AML's data root, coop.ini beside AML's config
    std::wstring coopDir = Utf8ToWide(std::string(aml->GetAndroidDataRootPath()) + "/coop/");
    std::wstring ini = Utf8ToWide(std::string(aml->GetConfigPath()) + "/coop.ini");
    EnsureDirectory(coopDir);
    if (!FileExists(ini)) WriteDefaultConfig(ini);
#else
    std::wstring coopDir = CoopDirFromModule(hModule);
    EnsureDirectory(coopDir);
    if (!FileExists(coopDir + L"coop.ini")) WriteDefaultConfig(coopDir + L"coop.ini");
#endif
    cfg.Load(coopDir);  // reads SACOOP_CONFIG / -coopcfg; does not log
    std::wstring logPath = cfg.iniPath.substr(0, cfg.iniPath.size() - 4) + L".log";
    log::Open(logPath);
    LOGI("%s %s (protocol %u) loaded, coop dir: %s, config: %s", COOP_NAME, COOP_VERSION_STR, kProtocolVersion,
         WideToUtf8(coopDir).c_str(), WideToUtf8(cfg.iniPath).c_str());
    if (!cfg.verboseLog) log::SetMinLevel(log::Level::Info);
#ifndef __ANDROID__
    InstallCrashHandler(coopDir);

    wchar_t exePath[MAX_PATH];
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    GetFileAttributesExW(exePath, GetFileExInfoStandard, &fad);
    LOGI("game exe: %s, size %llu", WideToUtf8(exePath).c_str(),
         ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow);
#endif

    // every address is signature-driven (docs/de/PORTING.md §2). Modules gate their own rows and switch off alone; the
    // rows of the shared layer (Game, Script, Flow, SaveGame) are used by every module, so without one the mod stays off
    game::de::Resolve();
    using game::de::Id;
    bool ok = true;
    for (Id id : {Id::CGame_Process, Id::Render2dStuff, Id::CGame_ShutDownForRestart, Id::CCutsceneMgr_ms_running,
                  Id::CEntity_UpdateRwFrame, Id::CEntryExitManager_mp_poolEntryExits, Id::CModelInfo_ms_modelInfoPtrs,
                  Id::CPools_ms_pPedPool, Id::CRunningScript_CommandGroupAbove2699, Id::CRunningScript_Init,
                  Id::CStreaming_LoadAllRequestedModels, Id::CStreaming_RequestModel, Id::CStreaming_SetMissionDoesntRequireModel,
                  Id::CStreaming_ms_aInfoForModel, Id::CTheScripts_MainScriptSize, Id::CTheScripts_OnAMissionFlag,
                  Id::CTheScripts_OpcodeHandlerTable, Id::CTheScripts_ScriptParams, Id::CTheScripts_ScriptSpace,
                  Id::CTheScripts_pActiveScripts, Id::CWorld_Add, Id::CWorld_Players, Id::CWorld_Remove,
                  Id::RsGlobal_VirtualScreenWidth, Id::TheCamera})
        ok &= game::de::Has(id);
    if (!ok) {
        LOGE("Unsupported SanAndreas.exe: core addresses were not found (see 'unresolved' above). SA:COOP stays off.");
#ifndef __ANDROID__
        MessageBoxW(nullptr,
                    TR(L"SA:COOP не поддерживает эту версию GTA San Andreas Definitive Edition.\nПока мод выключен.",
                       L"SA:COOP does not support this version of GTA San Andreas Definitive Edition.\n"
                       L"The mod stays off for now."),
                    L"SA:COOP", MB_ICONWARNING);
#endif
        return;
    }

    if (!mem::Init()) return;
    patches::Apply();
    mem::HookFn(DE(CGame_Process), &HookGameProcess, &g_origGameProcess, "CGame::Process");
    mem::HookFn(DE(Render2dStuff), &HookRender2d, &g_origRender2d, "Render2dStuff");
    mem::HookFn(DE(CGame_ShutDownForRestart), &HookShutDownForRestart, &g_origShutDownForRestart, "CGame::ShutDownForRestart");

    for (auto* m : Modules()) {
        LOGI("Module: %s", m->Name());
        m->OnInstallHooks();
    }
    ui::TheChat().onSubmit = HandleChatSubmit;

    auto& net = Net();
    net.onOnline = [] {
        LOGI("session: handshake complete, I am peer %u", (unsigned)Net().MyId());
        for (auto* m : Modules()) m->OnSessionStart();
    };
    net.onOffline = [](const std::string& reason) {
        if (!reason.empty()) Notify(reason, 0xFFFF6464);
        for (auto* m : Modules()) m->OnSessionEnd();
    };
    net.onPeerJoin = [](uint8_t id) {
        Notify(Format(TR("%s подключается...", "%s is connecting..."), Net().PeerName(id).c_str()), 0xFFFFC864);
        for (auto* m : Modules()) m->OnPeerJoin(id);
    };
    net.onPeerLeave = [](uint8_t id) {
        for (auto* m : Modules()) m->OnPeerLeave(id);
    };
    net.onHostChanged = [](uint8_t id) {
        for (auto* m : Modules()) m->OnHostChanged(id);
    };
    net.onWorld = [](const std::vector<uint8_t>& data, const std::string&) { flow::OnWorldReceived(data); };
    net.onWorldWanted = [] { flow::RequestFreshWorld(); };
    net.onWorldNewGame = [] { flow::OnNewGameFromHost(); };
    net.onWorldWait = [] { flow::OnHostInPrologue(); };
    net.onWorldNone = [] { flow::OnWorldNone(); };
    net.onInvite = [](const std::string& code) {
        if (Net().IsHost())
            Notify(Format(TR("Код для друга: %s. Скопировать его можно в окне F9.",
                             "Code for your friend: %s. You can copy it in the F9 window."),
                          code.c_str()),
                   0xFFFFC864);
    };

    // auto-connect (launcher / test setups) happens on the first frame hook: the network stack is not ready in DllMain
    g_pendingAutoConnect = cfg.autoConnect;
    LOGI("Initialisation complete");
}

}  // namespace coop::core
