// Startup diagnostics: frame-hook tick counters, logged every 5 s ("frames: pre=.. post=.. render=.."), which makes
// "the hooks never fire" problems traceable (and is what tools/e2e/foundation.py reads).
#ifndef __ANDROID__
#include <windows.h>
#endif

#include <cstring>
#include <string>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/lib/core/Core.h"

namespace coop {

namespace {
uint32_t g_pre = 0, g_post = 0, g_render = 0;

// The game runs 96 scripts at most (CTheScripts::Init makes 96 nodes of 0x130 bytes for the idle list): a new one with every
// slot taken crashed the partner's game at the end of a host's cutscene (CTheScripts::StartNewScript read the empty free list,
// #15). Nearly full, the log tells which ones run, once each time it gets there.
// DE: pActiveScripts is the list head, node next +0, name[8] +0x10 (map_scriptsave.tsv).
uint64_t g_scriptsCheckMs = 0;
bool g_scriptsFull = false;
void CheckScripts() {
    if (NowMs() - g_scriptsCheckMs < 2000) return;
    g_scriptsCheckMs = NowMs();
    int n = 0;
    std::string names;
    for (void* s = game::Ref<void*>(DE(CTheScripts_pActiveScripts)); s && n < 200; s = game::Field<void*>(s, 0x00)) {
        ++n;
        names += std::string(game::Field<char[8]>(s, 0x10), strnlen(game::Field<char[8]>(s, 0x10), 8)) + ' ';
    }
    bool full = n > 85;
    if (full && !g_scriptsFull) LOGW("%d of 96 scripts run: %s", n, names.c_str());
    g_scriptsFull = full;
}

class DiagModule : public Module {
public:
    const char* Name() const override { return "Diagnostics"; }
    void OnPreProcess() override { ++g_pre; Report(); }
    void OnPostProcess() override {
        ++g_post;
        if (core::IsPlayerReady()) CheckScripts();
    }
    void OnRender() override { ++g_render; }

private:
    static void Report() {
#ifdef __ANDROID__
        static uint64_t last = NowMs();
        if (NowMs() - last < 5000) return;
        last = NowMs();
#else
        static ULONGLONG last = GetTickCount64();
        if (GetTickCount64() - last < 5000) return;
        last = GetTickCount64();
#endif
        LOGI("frames: pre=%u post=%u render=%u", g_pre, g_post, g_render);
    }
};

DiagModule g_diag;
struct Reg {
    Reg() { core::RegisterModule(&g_diag); }
} g_reg;
}  // namespace

void LogShutdownState() { LOGI("Process detach: frames pre=%u post=%u render=%u", g_pre, g_post, g_render); }

}  // namespace coop
