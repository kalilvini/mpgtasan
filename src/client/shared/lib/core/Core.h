#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace coop {

// Base class for sync subsystems. All callbacks run on the game thread.
class Module {
public:
    virtual ~Module() = default;
    virtual const char* Name() const = 0;
    virtual void OnInstallHooks() {}            // once at startup (before the game initialises)
    virtual void OnSessionStart() {}            // handshake completed
    virtual void OnSessionEnd() {}              // disconnected
    virtual void OnPeerJoin(uint8_t id) {}
    virtual void OnPeerLeave(uint8_t id) {}
    virtual void OnPeerResync(uint8_t id) {}   // its game (re)started: what it had of ours is gone there
    virtual void OnHostChanged(uint8_t newHost) {}
    virtual void OnGameStarted() {}             // a game (new or loaded) became playable
    virtual void OnGameShutdown() {}            // restarting / loading another save
    virtual void OnPreProcess() {}              // before CGame::Process
    virtual void OnPostProcess() {}             // after CGame::Process
    virtual void OnRender() {}                  // HUD overlay (renderer is active)
    // Local chat command (without the leading '/'). Return true if handled.
    virtual bool OnCommand(const std::string& cmd, const std::vector<std::string>& args) { return false; }
    // A key went down in the game window (not while chat or the F9 menu own the keyboard, never auto-repeats). Return
    // true to swallow it, false to let it reach the game too.
    virtual bool OnKeyDown(int vk) { return false; }
};

namespace core {

void Init(void* hModule);
void RegisterModule(Module* m);
void PeerResynced(uint8_t id);  // dispatches Module::OnPeerResync

// Hotkey routing from the window procedure. Returns true if the key must not reach the game.
bool OnKeyDown(int vk, bool repeat);
bool IsInCoopSession();
bool IsInGame();          // a game is loaded and running (not the main menu)
bool IsPlayerReady();     // local CPlayerPed exists and a game is running

// UI helpers
void Notify(const std::string& utf8, uint32_t argb = 0xFFFFFFFF);  // message in the chat area
bool GameMenuOpen();  // the game's pause menu is up (the world is not ticking): no chat, no hotkeys
void ShowConnectMenu(bool show);
bool ConnectMenuVisible();
bool InterfaceHidden();  // F7: the game's HUD and our chat and labels are not drawn (the windows a key opens are)
// Game flow (entities/session/SaveGame.cpp): the game's own save pipeline, the user's saves are never written
bool LoadSaveFile(const std::wstring& path);   // loads an arbitrary save file (from menu or in game)
bool StartNewGame();                           // as the menu's "Start new game" (from menu or in game)
bool SaveWorldSnapshot(std::vector<uint8_t>& out);  // host: non-blocking; true once the bytes of a snapshot started by an earlier call are in out
void DebugAutosave();  // E2E: SaveLoadSlot(9, save) as the game's autosave does; in a session it must not reach SaveGames
bool SavingSnapshot();  // that save is going on (the player saves nothing: it is the partners' copy)
bool IsOnMission();
bool InPrologue();  // a new game's first mission runs (main.scm "INTRO", until CJ gets on the bike)
std::wstring UserFilesDir();
std::wstring SlotPath(int slot);  // 1..8

}  // namespace core
}  // namespace coop
