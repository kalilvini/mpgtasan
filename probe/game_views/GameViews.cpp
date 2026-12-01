// GameViews.asi: runs game::SelfTest (src/client/shared/game/Game.cpp) inside DE. Hooks CGame::Process, waits until the
// local player has been alive for a while, runs SelfTest(true) (spawns and removes one car), 120 frames later runs
// SelfTest(false) again (the clock must have advanced), then logs ALL_DONE. Log: %TEMP%\GameViews.log
// (tools/e2e/game_views.py parses the SELFTEST lines). Build: py -3.12 probe/game_views/build.py
#include <windows.h>

#include <cstdlib>
#include <string>

#include "MinHook.h"
#include "common/lib/log/Log.h"
#include "shared/game/Anim.h"
#include "shared/game/Game.h"

namespace {
using ProcessFn = void (*)();
ProcessFn g_orig, g_origRender;
int g_renderDump;
void LogView(const char* where);
int g_state, g_frames, g_stable;

void Detour() {
    g_orig();
    if (g_state >= 3) return;
    ++g_frames;
    switch (g_state) {
        case 0:  // wait for a settled game world
            g_stable = game::InGame() ? g_stable + 1 : 0;
            if (g_stable >= 600) {
                LogView("after CGame::Process");
                bool ok = game::SelfTest(true);
                LOGI("SELFTEST_ROUND1 %s", ok ? "OK" : "FAILED");
                g_frames = 0;
                g_state = 1;
            }
            break;
        case 1:
            if (g_frames >= 120) {
                bool ok = game::SelfTest(false);
                LOGI("SELFTEST_ROUND2 %s", ok ? "OK" : "FAILED");
                g_state = 2;
                g_frames = 0;
            }
            break;
        case 2:
            if (g_frames >= 30) {
                LOGI("ALL_DONE");
                g_state = 3;
            }
            break;
    }
}

// The view matrix block read by CSprite::CalcScreenCoors (TheCamera + 0x8D0, i.e. 0x1453E1CB0): log it where it is written/valid.
void LogView(const char* where) {
    const float* m = reinterpret_cast<const float*>(DE(TheCamera) + 0x8D0);
    LOGI("VIEWBLOCK %s: %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f", where, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11]);
}
void RenderDetour() {
    if (g_state >= 1 && g_renderDump < 3) {
        ++g_renderDump;
        LogView("in Render2dStuff before");
        game::CVector a = game::cam::Source() + game::cam::Front() * 10.0f;
        float sx = 0, sy = 0, d = 0;
        bool in = game::WorldToScreen(a, sx, sy, d);
        LOGI("PROJECT in Render2dStuff: in=%d sx=%.1f sy=%.1f depth=%.2f", in, sx, sy, d);
    }
    g_origRender();
}

DWORD WINAPI Init(LPVOID) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    coop::log::Open(std::wstring(tmp) + L"GameViews.log");
    coop::log::SetMinLevel(coop::log::Level::Info);
    LOGI("GameViews: loaded");
    bool all = game::de::Resolve();
    LOGI("GameViews: addresses %s", all ? "all resolved" : "INCOMPLETE");
    if (!game::de::Has(game::de::Id::CGame_Process)) return 1;
    if (MH_Initialize() != MH_OK) return 1;
    if (MH_CreateHook((void*)DE(CGame_Process), (void*)&Detour, (void**)&g_orig) != MH_OK || MH_EnableHook((void*)DE(CGame_Process)) != MH_OK) {
        LOGE("GameViews: hooking CGame::Process failed");
        return 1;
    }
    LOGI("GameViews: hooked CGame::Process");
    if (MH_CreateHook((void*)DE(Render2dStuff), (void*)&RenderDetour, (void**)&g_origRender) != MH_OK || MH_EnableHook((void*)DE(Render2dStuff)) != MH_OK)
        LOGE("GameViews: hooking Render2dStuff failed");
    return 0;
}
}  // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        CreateThread(nullptr, 0, Init, nullptr, 0, nullptr);
    }
    return TRUE;
}
