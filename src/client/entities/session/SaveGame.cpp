// Game flow on GTA SA Definitive Edition (docs/de/map_session.tsv): load a save, start a new game, serialise the world,
// on-mission / prologue checks. Everything goes through the game's own save pipeline, but the user's save files are
// never involved: DE saves through UE's ISaveGameSystem (name L"GTASAsf<slot+1>", file <Documents>\Rockstar Games\
// GTA San Andreas Definitive Edition\SaveGames\*.sav), and for ONE private slot (flow::kRedirectSlot) that system is
// answered from memory: a load is fed our bytes, a save is captured instead of written. A coop world therefore never
// touches SaveGames; the only copies on disk are the ones the mod writes into its own coop\world\ directory.
#ifndef __ANDROID__
#include <windows.h>
#include <shlobj.h>
#endif

#include <atomic>
#include <cstring>
#include <mutex>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "entities/session/Flow.h"
#include "shared/game/Game.h"
#include "shared/api/net-session/Session.h"
#include "shared/game/de/Addr.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::core {

namespace {

constexpr const game::GxtChar* kSlotName = GXT("GTASAsf8");  // = "GTASAsf%d" of flow::kRedirectSlot + 1

// UE TArray<uint8_t>
struct ByteArray {
    uint8_t* data;
    int32_t num, max;
};

// DE: ISaveGameSystem vtable (CPlatformFeatures::Get notes): +0x18 SaveGame, +0x20 LoadGame, both (this, bool ui, name, user, array)
using SaveGameFn = bool (*)(void*, bool, const game::GxtChar*, int, const ByteArray*);
using LoadGameFn = bool (*)(void*, bool, const game::GxtChar*, int, ByteArray*);
#ifdef __ANDROID__  // the row is CGenericGameStorage::CheckSlotDataValid(int, bool): the bool is passed on
using SlotValidFn = bool (*)(uint32_t, bool);
#else
using SlotValidFn = bool (*)(uint32_t);
#endif
SaveGameFn g_origSaveGame = nullptr;
LoadGameFn g_origLoadGame = nullptr;
SlotValidFn g_origSlotValid = nullptr;
bool g_hooked = false;

// load: the world to hand to the game's next LoadGame of the private slot (game thread only)
std::vector<uint8_t> g_loadBytes;
bool g_loadArmed = false;

// snapshot: SaveGame of the private slot runs in a job (any thread), the game thread polls
std::mutex g_capMu;
bool g_capWant = false;  // a snapshot was requested: the next SaveGame of the private slot is ours
std::vector<uint8_t> g_capData;
bool g_capReady = false;
uint64_t g_capStart = 0, g_capAt = 0;
bool g_snapshot = false;

bool IsOurs(const game::GxtChar* name) { return name && game::GxtString(name) == kSlotName; }

bool HookSaveGame(void* self, bool ui, const game::GxtChar* name, int user, const ByteArray* data) {
    if (IsOurs(name)) {
        std::lock_guard lk(g_capMu);
        if (g_capWant && data && data->num > 0) {
            g_capData.assign(data->data, data->data + data->num);
            g_capReady = true;
            g_capAt = NowMs();
            g_capWant = false;
            return true;  // never written to SaveGames
        }
    }
    // the partner's own save in a session (autosave GTASAsf10, save point, menu) never reaches SaveGames: it would put the
    // host's world into the partner's story slot; its progress goes to the host's server as its profile (Progress). The
    // host's save is the co-op save (1.0, README): written to its slot as usual, and Progress's SaveLoadSlot hook refreshes
    // the server's world and the partners' profiles with it.
    if (name && !IsOurs(name) && Net().Online() && !Net().IsHost()) return true;
    return g_origSaveGame(self, ui, name, user, data);
}

bool HookLoadGame(void* self, bool ui, const game::GxtChar* name, int user, ByteArray* out) {
    if (!g_loadArmed || !IsOurs(name)) return g_origLoadGame(self, ui, name, user, out);
    g_loadArmed = false;  // one load per request
    // the game frees the array with its own allocator: allocate through the game's ResizeGrow, as its save code does
    ByteArray a{nullptr, (int32_t)g_loadBytes.size(), 0};
    game::Call<void>(DE(TArray_ResizeGrow), &a, a.num, 0);
    if (!a.data) return false;
    memcpy(a.data, g_loadBytes.data(), g_loadBytes.size());
    *out = a;
    g_loadBytes.clear();
    return true;
}

// the menu's "is there a save in this slot" (RequestLoadSlot asks it): the private slot has a world while one is armed
#ifdef __ANDROID__
bool HookSlotValid(uint32_t slot, bool b) { return (g_loadArmed && (int)slot == flow::kRedirectSlot) || g_origSlotValid(slot, b); }
#else
bool HookSlotValid(uint32_t slot) { return (g_loadArmed && (int)slot == flow::kRedirectSlot) || g_origSlotValid(slot); }
#endif

bool EnsureHooks() {
    if (g_hooked) return true;
    using game::de::Has;
    using game::de::Id;
    if (!Has(Id::CPlatformFeatures_Get) || !Has(Id::CGenericGameStorage_SaveLoadSlot) || !Has(Id::CMenuManager_RequestLoadSlot) ||
        !Has(Id::CMenuManager_IsSlotValid) || !Has(Id::TArray_ResizeGrow) || !Has(Id::CMenuManager_m_nSelectedSlot)) {
        LOGE("save flow: addresses missing");
        return false;
    }
    void* platform = game::Call<void*>(DE(CPlatformFeatures_Get));
#ifdef __ANDROID__  // the row is IPlatformFeaturesModule::GetSaveGameSystem itself (returns the object at 0x0a970210)
    void* saves = platform;
#else
    void* saves = platform ? game::CallVirtual<void*>(platform, 8) : nullptr;  // DE: +0x40, see the row notes
#endif
    if (!saves) {
        LOGE("save flow: no ISaveGameSystem");
        return false;
    }
    void** vt = *(void***)saves;
    // Android too: slot 4 is LoadGame (0x928e268 calls FFileHelper::LoadFileToArray), 3 SaveGame before it
    g_hooked = mem::HookFn((uintptr_t)vt[3], &HookSaveGame, &g_origSaveGame, "ISaveGameSystem::SaveGame") &&
               mem::HookFn((uintptr_t)vt[4], &HookLoadGame, &g_origLoadGame, "ISaveGameSystem::LoadGame") &&
               mem::HookFn(DE(CMenuManager_IsSlotValid), &HookSlotValid, &g_origSlotValid, "CMenuManager::IsSlotValid");
    return g_hooked;
}

}  // namespace

bool IsOnMission() {
    uint32_t off = game::Ref<uint32_t>(DE(CTheScripts_OnAMissionFlag));  // offset of the ONMISSION variable in script space
    if (!off || off > 200000) return false;
    return game::Ref<uint32_t>(DE(CTheScripts_ScriptSpace) + off) != 0;
}

// a new game's first mission ("INTRO") starts by itself and ends once CJ gets on the bike
bool InPrologue() {
    for (void* s = game::Ref<void*>(DE(CTheScripts_pActiveScripts)); s; s = game::Field<void*>(s, 0x00))
        // DE: CRunningScript next +0, name +0x10, m_bIsMission +0x12C (1.0 +0xDC, every field after the pointers is +0x50)
        if (game::Field<uint8_t>(s, 0x12C) && !_strnicmp((const char*)s + 0x10, "intro", 8)) return true;
    return false;
}

bool SavingSnapshot() { return g_snapshot; }

// E2E (tools/e2e/session.py): SACOOP_E2E_AUTOSAVE=1 enables the /autosave chat command
void DebugAutosave() {
    static const bool on = getenv("SACOOP_E2E_AUTOSAVE") != nullptr;
    if (on && EnsureHooks()) game::Call<bool>(DE(CGenericGameStorage_SaveLoadSlot), 9, true);
}

// Limitation: the save directory is derived from Documents like the game does; a profile folder layout would need the
// game's own path (the SaveGame* calls take only the name)
std::wstring UserFilesDir() {
#ifdef __ANDROID__
    // Android: UE's Saved/SaveGames of the app (seen on the phone: GTASAsf1.sav ... same names as PC)
    return L"/data/data/com.rockstargames.gtasa.de/files/UE4Game/Gameface/Gameface/Saved/SaveGames/";
#else
    PWSTR docs = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs))) return L"";
    std::wstring dir = std::wstring(docs) + L"\\Rockstar Games\\GTA San Andreas Definitive Edition\\SaveGames\\";
    CoTaskMemFree(docs);
    return dir;
#endif
}

std::wstring SlotPath(int slot) { return UserFilesDir() + L"GTASAsf" + std::to_wstring(slot) + L".sav"; }

bool LoadSaveFile(const std::wstring& path) {
    std::vector<uint8_t> bytes;
    if (!ReadFileBytes(path, bytes) || bytes.size() < 1024) {
        LOGE("LoadSaveFile: no usable file %s", WideToUtf8(path).c_str());
        return false;
    }
    if (!EnsureHooks()) return false;
    g_loadBytes = std::move(bytes);
    g_loadArmed = true;
    // the next menu tick runs CGame::ShutDownForRestart + the load of the selected slot (RequestLoadSlot's flags)
    game::Ref<int32_t>(DE(CMenuManager_m_nSelectedSlot)) = flow::kRedirectSlot;
    if (!game::Call<bool>(DE(CMenuManager_RequestLoadSlot), (uint32_t)flow::kRedirectSlot)) {
        g_loadArmed = false;
        g_loadBytes.clear();
        LOGE("LoadSaveFile: the game refused the load request");
        return false;
    }
    // in the world the menu is not up: set the start-game flag the menu tick tests (RequestLoadSlot does it only from the pause menu)
    game::Call<void>(DE(CMenuManager_DoSettingsBeforeStartingAGame));
    LOGI("Loading save %s (%zu bytes)", WideToUtf8(path).c_str(), g_loadBytes.size());
    return true;
}

bool StartNewGame() {  // what the menu's "New game" does (0x141296BF0: menu mode 0, DoSettingsBeforeStartingAGame)
    if (!game::de::Has(game::de::Id::CMenuManager_DoSettingsBeforeStartingAGame)) return false;
    g_loadArmed = false;
    g_loadBytes.clear();
    game::Call<void>(DE(CMenuManager_DoSettingsBeforeStartingAGame));
    LOGI("Starting a new game");
    return true;
}

// Non-blocking: true once the bytes of the snapshot are in `out`. A call that starts one returns false; the caller asks
// again later (the game queues the write as a job).
bool SaveWorldSnapshot(std::vector<uint8_t>& out) {
    {
        std::lock_guard lk(g_capMu);
        if (g_capReady) {
            g_capReady = false;
            if (NowMs() - g_capAt < 4000) {
                out = std::move(g_capData);
                return true;
            }
            g_capData.clear();  // too old: the world moved on, take a new one
        } else if (g_capWant && NowMs() - g_capStart < 5000) {
            return false;  // still being written
        }
        g_capWant = false;
    }
    // the game never saves with the player in a vehicle: loading such a save leaves no player
    if (!IsPlayerReady() || IsOnMission() || game::FindPlayerPed(0)->InVehicle() || !EnsureHooks()) return false;
    {
        std::lock_guard lk(g_capMu);
        g_capWant = true;
        g_capStart = NowMs();
    }
    int32_t& selected = game::Ref<int32_t>(DE(CMenuManager_m_nSelectedSlot));
    int32_t keep = selected;
    g_snapshot = true;
    bool ok = game::Call<bool>(DE(CGenericGameStorage_SaveLoadSlot), (int)flow::kRedirectSlot, true);
    g_snapshot = false;
    selected = keep;
    if (!ok) {
        LOGW("SaveLoadSlot failed");
        std::lock_guard lk(g_capMu);
        g_capWant = false;
        return false;
    }
    std::lock_guard lk(g_capMu);  // the job may have run already
    if (!g_capReady) return false;
    g_capReady = false;
    out = std::move(g_capData);
    return true;
}

}  // namespace coop::core
