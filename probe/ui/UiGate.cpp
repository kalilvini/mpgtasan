// SACoopUiGate.asi: gate G5 for the DE port. Can the mod draw with the game's OWN 2D pipeline from a hook that runs after
// the HUD (Render2dStuff 0x1411507E0)?  CFont UTF-16 text (Latin + Cyrillic, shadow/outline variants), a solid rect, an
// outlined rect, one named game sprite (weapon icon "%sicon"), plus text-width measurement.
// Log: %TEMP%\SACoopUiGate.log (e2e_ui_gate.py parses it). DE build SHA-256 ed7545eb... only.
// Addresses (VAs, DE 1.0 current): docs/de/map_ui.tsv, IDA names in de_probe db.
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include "MinHook.h"

typedef uint8_t u8;
static u8* B;
#define VA(a) ((u8*)(B + ((uint64_t)(a) - 0x140000000ull)))

enum : uint64_t {
    A_RENDER2D = 0x1411507E0,      // Render2dStuff(): calls HUD, then RenderFontBuffer
    A_FONTSTATE = 0x14563BFA0,     // CFont static block (colour at +0, scale at +4/+8, ...)
    A_SETCOLOR = 0x141272850,      // void(uint32 rgbaBytes)
    A_SETDROPCOLOR = 0x141272980,  // void(uint32 rgbaBytes)
    A_SETSTYLE = 0x1412728B0,      // void(uint8 style)
    A_PRINT = 0x141271330,         // void(float x, float y, wchar_t* text)
    A_WIDTH = 0x141271FE0,         // float(wchar_t*, char wholeString, char)
    A_FLUSH = 0x141270760,         // RenderFontBuffer()
    A_VERTFILL = 0x141285350,      // void(float rect[4], u32* c0, u32* c1, u32* c2, u32* c3): fills quad at A_QUADBUF
    A_QUADSUBMIT = 0x140ADF0B0,    // void(?, quadbuf*): pushes the quad as HUDQuad
    A_QUADBUF = 0x1452FDC70,
    A_CURTEX = 0x145724698,        // current textured sprite (0 = untextured)
    A_TEXQUAD = 0x140C318D0,       // void(FString* texName, u8 rgba[4]*, float rect[4]*): full-UV HUDQuad of a game texture (key without T_/_BC)
    A_WEAPICON = 0x1411E6870,      // TArray<char>*(?, TArray<char>* out, short weaponType): "<name>icon"
    A_VIRT = 0x14531A228,          // int virtual width, +4 height
    A_PLAYERS = 0x1453EA730,
    A_PEDPOOL = 0x14572A598,
};

static FILE* g_log;
static void L(const char* f, ...) {
    va_list a; va_start(a, f);
    vfprintf(g_log, f, a); fputc('\n', g_log); fflush(g_log);
    va_end(a);
}

static float g_W = 1920, g_H = 1080;
static u8* S() { return VA(A_FONTSTATE); }
static void setColor(u8 r, u8 g, u8 b, u8 a) { ((void(__fastcall*)(uint32_t))VA(A_SETCOLOR))(r | g << 8 | b << 16 | (uint32_t)a << 24); }

// One text call through the game's CFont, mimicking widget code (sub_1411D5170/1411D71C0): style, scale, colour, alignment.
// effect: 0 none, 1 BFDB=1 ("shadow"), 2 BFDC=1 ("outline")
static void text(int style, float lineH, float x, float y, const wchar_t* s, u8 r, u8 g, u8 b, int effect, int align) {
    u8* f = S();
    ((void(__fastcall*)(uint8_t))VA(A_SETSTYLE))((uint8_t)style);
    f[0x19] = f[0x1A] = f[0x18] = 0; f[0x1B] = f[0x1C] = 0; f[0x1D] = 1;       // BFB9/BFBA/BFB8, BFBB/BFBC, proportional
    if (align == 1) { f[0x19] = 1; *(float*)(f + 0x2C) = g_W; }               // BFCC centre size
    else if (align == 2) { f[0x1A] = 1; *(float*)(f + 0x30) = 0; }            // BFD0 right wrap
    else *(float*)(f + 0x28) = g_W;                                           // BFC8 wrap right edge
    ((void(__fastcall*)(uint32_t))VA(A_SETDROPCOLOR))(0xFF000000);
    f[0x36] = 0; f[0x3B] = 0; f[0x3C] = 0;                                    // BFD6, BFDB, BFDC
    if (effect == 1) f[0x3B] = 1; else if (effect == 2) f[0x3C] = 1;
    setColor(r, g, b, 255);
    *(float*)(f + 8) = lineH / 18.0f; *(float*)(f + 4) = lineH / 18.0f * 0.54f;
    ((void(__fastcall*)(float, float, const wchar_t*))VA(A_PRINT))(x, y, s);
    ((void(__fastcall*)())VA(A_FLUSH))();
}
static float width(int style, float lineH, const wchar_t* s) {
    u8* f = S();
    ((void(__fastcall*)(uint8_t))VA(A_SETSTYLE))((uint8_t)style);
    *(float*)(f + 8) = lineH / 18.0f; *(float*)(f + 4) = lineH / 18.0f * 0.54f;
    return ((float(__fastcall*)(const wchar_t*, char, char))VA(A_WIDTH))(s, 1, 0);
}
static void rect(float x, float y, float w, float h, u8 r, u8 g, u8 b, u8 a) {
    float rc[4] = {x, y, x + w, y + h}; uint32_t c = r | g << 8 | b << 16 | (uint32_t)a << 24;
    *(uint64_t*)VA(A_CURTEX) = 0;
    ((void(__fastcall*)(float*, uint32_t*, uint32_t*, uint32_t*, uint32_t*))VA(A_VERTFILL))(rc, &c, &c, &c, &c);
    ((void(__fastcall*)(void*, void*))VA(A_QUADSUBMIT))(nullptr, VA(A_QUADBUF));
}

static char g_icon[64];
// FString {wchar_t* data, int num (with the terminator), int max}: only read by the texture lookup
static void sprite(const char* name, float x, float y, float h) {
    wchar_t w[64]; int n = 0;
    for (; name[n] && n < 63; n++) w[n] = (u8)name[n];
    w[n] = 0;
    struct { wchar_t* p; int num, max; } s = {w, n + 1, n + 1};
    u8 c[4] = {255, 255, 255, 255}; float rc[4] = {x, y, x + h, y + h};
    ((void(__fastcall*)(void*, u8*, float*))VA(A_TEXQUAD))(&s, c, rc);
}
static void drawAll() {
    float W = g_W, H = g_H, u = H / 1080.0f;
    const wchar_t* cyr = L"\x041F\x0440\x0438\x0432\x0435\x0442, CJ \x0451\x042F";
    rect(0.03f * W, 0.15f * H, 0.50f * W, 0.52f * H, 20, 20, 20, 255);   // dark backdrop: text contrast, known pixels
    text(1, 34 * u, 0.05f * W, 0.16f * H, L"SA:COOP native text - Latin line", 255, 255, 255, 0, 0);
    text(1, 34 * u, 0.05f * W, 0.21f * H, cyr, 255, 220, 80, 0, 0);       // cyrillic, style 1 (subtitles)
    text(0, 34 * u, 0.05f * W, 0.26f * H, cyr, 255, 220, 80, 0, 0);       // style 0
    text(2, 34 * u, 0.05f * W, 0.31f * H, cyr, 255, 220, 80, 0, 0);       // style 2
    text(3, 34 * u, 0.05f * W, 0.36f * H, cyr, 255, 220, 80, 0, 0);       // style 3
    text(1, 34 * u, 0.05f * W, 0.41f * H, L"effect A (BFDB=1)", 255, 255, 255, 1, 0);
    text(1, 34 * u, 0.05f * W, 0.46f * H, L"effect B (BFDC=1)", 255, 255, 255, 2, 0);
    text(1, 34 * u, 0.05f * W, 0.51f * H, L"WWWWWWWWWW", 255, 255, 255, 0, 0);       // width calibration
    text(1, 68 * u, 0.25f * W, 0.50f * H, L"WWWWWWWWWW", 255, 255, 255, 0, 0);
    text(2, 44 * u, 0.05f * W, 0.56f * H, L"MENU FONT STYLE 2", 230, 230, 230, 0, 0);
    text(3, 44 * u, 0.05f * W, 0.61f * H, L"PRICEDOWN 3", 120, 200, 80, 0, 0);
    text(1, 34 * u, 0.30f * W, 0.41f * H, L"LAYER TEST text first", 255, 255, 255, 0, 0);
    rect(0.30f * W, 0.41f * H, 0.06f * W, 0.04f * H, 255, 0, 0, 255);      // drawn AFTER the text: covers it if layered
    // rects (right column, known positions)
    rect(0.60f * W, 0.20f * H, 0.10f * W, 0.06f * H, 255, 0, 255, 255);  // solid magenta
    float x = 0.75f * W, y = 0.20f * H, w = 0.10f * W, h = 0.06f * H, t = 3 * u;
    rect(x, y, w, t, 0, 255, 255, 255); rect(x, y + h - t, w, t, 0, 255, 255, 255);
    rect(x, y, t, h, 0, 255, 255, 255); rect(x + w - t, y, t, h, 0, 255, 255, 255);   // outlined cyan
    rect(0.60f * W, 0.30f * H, 0.10f * W, 0.06f * H, 255, 0, 0, 128);     // half alpha red
    if (g_icon[0]) sprite(g_icon, 0.60f * W, 0.40f * H, 96 * u);
    sprite("colt45icon", 0.75f * W, 0.40f * H, 96 * u);
    ((void(__fastcall*)())VA(A_FLUSH))();
}

typedef void(__fastcall* R2D)();
static R2D g_orig;
static int g_frames, g_inGame, g_wait; static bool g_started, g_measured;
static u8* players0() { return *(u8**)VA(A_PLAYERS); }
static void __fastcall det() {
    g_orig();
    if (!g_started) {
        u8* p = players0(); u8* pool = *(u8**)VA(A_PEDPOOL);
        if (p && pool && *(u8**)(p + 0x18)) g_inGame++; else g_inGame = 0;
        if (g_inGame < 600) return;
        g_started = true;
        g_W = (float)*(int*)VA(A_VIRT); g_H = (float)*(int*)VA(A_VIRT + 4);
        L("UI virtual screen %.0f x %.0f", g_W, g_H);
        struct { wchar_t* p; int n, m; } a = {};  // TArray<TCHAR>, n with the terminator
        __try { ((void*(__fastcall*)(void*, void*, short))VA(A_WEAPICON))(nullptr, &a, 22); } __except (1) { L("weapon icon name EXCEPTION"); }  // eWeaponType 22 = pistol (colt45)
        if (a.p && a.n > 0 && a.n < 60) { for (int i = 0; i < a.n; i++) g_icon[i] = (char)a.p[i]; g_icon[a.n] = 0; }
        L("UI weapon type 22 icon name '%s' (n=%d)", g_icon, a.n);
    }
    if (g_wait < 300) { if (++g_wait == 1) L("UI_BASELINE"); return; }  // harness grabs a screenshot without UI
    __try {
        if (!g_measured) {
            g_measured = true;
            float u = g_H / 1080.0f;
            float wl = width(1, 34 * u, L"SA:COOP native text - Latin line"), wc = width(1, 34 * u, L"\x041F\x0440\x0438\x0432\x0435\x0442, CJ");
            float w1 = width(1, 34 * u, L"WWWWWWWWWW"), w2 = width(1, 68 * u, L"WWWWWWWWWW");
            L("UI width latin %.1f cyr %.1f W10@34 %.1f W10@68 %.1f (virtual px)", wl, wc, w1, w2);
        }
        drawAll();
        if (++g_frames == 120) L("UI_DRAWING frames=%d", g_frames);
    } __except (EXCEPTION_EXECUTE_HANDLER) { if (g_frames >= 0) L("UI draw EXCEPTION 0x%lx", GetExceptionCode()); g_frames = -1000000; }
}

static DWORD WINAPI init(void*) {
    char tmp[MAX_PATH]; GetTempPathA(MAX_PATH, tmp); strcat(tmp, "SACoopUiGate.log");
    g_log = fopen(tmp, "w"); if (!g_log) return 0;
    B = (u8*)GetModuleHandleA(nullptr);
    L("SACoopUiGate start base %p", B);
    if (MH_Initialize() != MH_OK || MH_CreateHook(VA(A_RENDER2D), (void*)det, (void**)&g_orig) != MH_OK || MH_EnableHook(VA(A_RENDER2D)) != MH_OK) { L("hook failed"); return 0; }
    L("hooked Render2dStuff");
    return 0;
}
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void*) {
    if (why == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(h); CreateThread(nullptr, 0, init, nullptr, 0, nullptr); }
    return TRUE;
}
