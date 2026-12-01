// SACoopInputGate.asi: proves the production ui::Input (src/client/shared/ui/input) blocks game input while typing.
// Hooks Render2dStuff (game thread), installs ui::Input on the game window and runs a state machine driven by the
// harness (probe/ui/e2e_input_gate.py), logging CJ's displacement per phase to %TEMP%\SACoopInputGate.log:
//   A  W already held when the keyboard capture opens (held keys must be released for the game)
//   B  W pressed during the capture (keydown must be swallowed), harness also types "ab" + a Cyrillic char (WM_CHAR)
//   C  control, capture closed, W held: CJ must walk (proves the synthetic keys do reach the game)
// ui::Input needs core::OnKeyDown: stubbed here (no hotkeys).
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <string>

#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/input/Input.h"

namespace coop::core {
bool OnKeyDown(int, bool) { return false; }
bool IsInCoopSession() { return false; }
}  // namespace coop::core

typedef uint8_t u8;
static u8* B;
#define VA(a) ((u8*)(B + ((uint64_t)(a) - 0x140000000ull)))
enum : uint64_t { A_RENDER2D = 0x1411507E0, A_PLAYERS = 0x1453EA730 };

static FILE* g_log;
static void Lg(const char* f, ...) {
    va_list a; va_start(a, f);
    vfprintf(g_log, f, a); fputc('\n', g_log); fflush(g_log);
    va_end(a);
}

static HWND findWindow() {
    struct S { HWND best = nullptr; long area = 0; } s;
    EnumWindows([](HWND h, LPARAM l) -> BOOL {
        DWORD pid; GetWindowThreadProcessId(h, &pid);
        RECT r; GetWindowRect(h, &r);
        S* s = (S*)l; long a = (r.right - r.left) * (r.bottom - r.top);
        if (pid == GetCurrentProcessId() && IsWindowVisible(h) && a > s->area) { s->best = h; s->area = a; }
        return TRUE;
    }, (LPARAM)&s);
    return s.best;
}
static u8* ped0() { return *(u8**)VA(A_PLAYERS); }
static bool pos(float* o) {
    u8* p = ped0(); if (!p) return false;
    u8* m = *(u8**)(p + 0x18); if (!m) return false;
    memcpy(o, m + 0x30, 12); return true;
}
static float dist(const float* a, const float* b) { return hypotf(a[0] - b[0], a[1] - b[1]); }

typedef void(__fastcall* R2D)();
static R2D g_orig;
static int st, settle;
static ULONGLONG until;
static float p0[3], p1[3];
static std::wstring typed;

static void tick() {
    ULONGLONG now = GetTickCount64();
    auto& in = coop::ui::In();
    switch (st) {
    case 0: {  // wait for CJ in gameplay, then install
        float p[3];
        if (pos(p)) { if (++settle >= 900) st = 1; } else settle = 0;
        break; }
    case 1: {
        HWND w = findWindow();
        in.Install(w);
        Lg("INSTALLED hwnd=%d thread_is_window_thread=%d", w != nullptr, w && GetWindowThreadProcessId(w, nullptr) == GetCurrentThreadId());
        Lg("PHASE_A_READY (harness: hold W now)");
        st = 2; until = now + 120000; break; }
    case 2:  // A: wait until the harness reports W held (file flag)
        if (GetFileAttributesA("sacoop_input_go_a") != INVALID_FILE_ATTRIBUTES || now > until) {
            DeleteFileA("sacoop_input_go_a");
            pos(p0); until = now + 1200; st = 3;   // let CJ walk for 1.2 s so W is really held
        }
        break;
    case 3:
        if (now < until) break;
        pos(p1); Lg("A walked_before_capture %.2f m", dist(p0, p1));
        in.SetKeyboardCapture(true); Lg("A capture_open");
        until = now + 700; st = 4; break;   // CJ may coast for 0.7 s
    case 4:
        if (now < until) break;
        pos(p0); until = now + 3000; st = 5; break;  // harness keeps W down for 3 more seconds
    case 5:
        if (now < until) break;
        pos(p1); Lg("A displacement_under_capture %.2f m", dist(p0, p1));
        Lg("PHASE_A_DONE (harness: release W)");
        until = now + 1500; st = 6; break;
    case 6:
        if (now < until) break;
        Lg("PHASE_B_READY (harness: press W + type ab + cyrillic)");
        pos(p0); until = now + 5000; st = 7; break;   // capture still open
    case 7: {
        for (wchar_t c : in.State().chars) typed += c;
        in.EndFrame();
        if (now < until) break;
        pos(p1);
        char buf[128] = {};
        for (size_t i = 0; i < typed.size() && i < 8; i++) sprintf(buf + strlen(buf), "%04X ", typed[i]);
        Lg("B displacement_under_capture %.2f m", dist(p0, p1));
        Lg("B chars_received %s", buf);
        Lg("PHASE_B_DONE (harness: release W)");
        in.SetKeyboardCapture(false); until = now + 1500; st = 8; break; }
    case 8:
        if (now < until) break;
        Lg("PHASE_C_READY (harness: hold W)");
        pos(p0); until = now + 3000; st = 9; break;
    case 9:
        if (now < until) break;
        pos(p1); Lg("C control_walked %.2f m", dist(p0, p1));
        Lg("ALL_DONE"); st = 99; break;
    }
}

static void __fastcall det() {
    g_orig();
    if (st < 99) tick();
}

static DWORD WINAPI init(void*) {
    char tmp[MAX_PATH]; GetTempPathA(MAX_PATH, tmp); strcat(tmp, "SACoopInputGate.log");
    g_log = fopen(tmp, "w"); if (!g_log) return 0;
    B = (u8*)GetModuleHandleA(nullptr);
    if (!coop::mem::Init() || !coop::mem::HookFn(0x1411507E0ull - 0x140000000ull + (uint64_t)B, &det, &g_orig, "Render2dStuff")) Lg("hook failed");
    else Lg("hooked");
    return 0;
}
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void*) {
    if (why == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(h); CreateThread(nullptr, 0, init, nullptr, 0, nullptr); }
    return TRUE;
}
