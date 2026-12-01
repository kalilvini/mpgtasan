#pragma once
// Immediate-mode 2D renderer on DE's own HUD pipeline (docs/de/PORTING.md §6): text goes through the game's CFont
// (UTF-16, the game's fonts), rectangles and sprites through its quad path (UE HUDQuad). Everything must be drawn on the
// game thread from the 2D phase after the HUD (core hooks Render2dStuff and calls Begin/End around the modules).
// Coordinates are the game's virtual screen (Width()/Height(), the 1:1 pixel space of CFont and the HUD).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace coop::ui {

// NORMAL/SMALL: the game's subtitle font (chat, labels); BIG: Pricedown (titles); MENU/MENU_SMALL: the menu font.
enum FontId { FONT_NORMAL = 0, FONT_SMALL = 1, FONT_BIG = 2, FONT_MENU = 3, FONT_MENU_SMALL = 4, FONT_COUNT };

// The game's own fonts (CFont styles).
enum GameFont { GAME_FONT_GOTHIC = 0, GAME_FONT_SUBTITLES = 1, GAME_FONT_MENU = 2, GAME_FONT_PRICEDOWN = 3 };

enum TextFlags : uint32_t {
    TEXT_SHADOW = 1,
    TEXT_OUTLINE = 2,
    TEXT_CENTER = 4,   // x is the centre
    TEXT_RIGHT = 8,    // x is the right edge
};

// ARGB helpers
constexpr uint32_t Argb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}
inline uint32_t RgbaToArgb(uint32_t rgba) { return (rgba >> 8) | ((rgba & 0xFF) << 24); }
inline uint32_t WithAlpha(uint32_t argb, float a) {
    uint32_t al = (uint32_t)((float)(argb >> 24) * (a < 0 ? 0 : a > 1 ? 1 : a));
    return (argb & 0x00FFFFFF) | (al << 24);
}

class Renderer {
public:
    // Must be called inside the 2D phase (after the HUD). False when the game's drawing functions are not resolved.
    bool Begin();
    void End();

    // what is drawn until ClipEnd stays inside the rectangle (DE: no-op stub)
    void Clip(float x, float y, float w, float h);
    void ClipEnd();
    void Rect(float x, float y, float w, float h, uint32_t argb);
    void RectOutline(float x, float y, float w, float h, uint32_t argb, float t = 1.0f);
    // a picture stretched over the rectangle (DE: no-op stub)
    void Image(void* texture, float x, float y, float w, float h, uint32_t argb = 0xFFFFFFFF);
    // Text in UTF-8. Supports inline colour codes {RRGGBB}.
    void Text(FontId f, float x, float y, std::string_view utf8, uint32_t argb, uint32_t flags = TEXT_SHADOW);
    void TextW(FontId f, float x, float y, std::wstring_view text, uint32_t argb, uint32_t flags = TEXT_SHADOW);
    float TextWidth(FontId f, std::string_view utf8);
    float TextWidthW(FontId f, std::wstring_view text);
    float LineHeight(FontId f) const;
    // Splits text into lines not wider than maxWidth (colour codes are kept).
    std::vector<std::wstring> Wrap(FontId f, std::wstring_view text, float maxWidth);
    // Text in one of the game's fonts, black outline. height = character cell height in pixels.
    void GameText(GameFont font, float x, float y, std::string_view ascii, float height, uint32_t argb, uint32_t flags = 0);
    float GameTextWidth(GameFont font, std::string_view ascii, float height);
    // A picture drawn as one more character of the text (a private-use code point, U+E000 and on) from an SVG's path: it
    // takes the text's colour as a letter does and stands about as high as a capital. False: no path it can read (the
    // commands M L H V C Z only). DE: drawn as spans of quads, the game's font has no such glyph.
    bool SetIcon(wchar_t ch, std::string_view svg);
    bool HasIcon(wchar_t ch) const { return m_icons.count(ch) != 0; }
    // A named game sprite (UE texture T_<name>_BC, e.g. "colt45icon"), h pixels tall.
    void Sprite(const char* name, float x, float y, float h);
    // The weapon's HUD icon (the game's "%sicon" name for a CWeaponInfo type). False if the game has none.
    bool WeaponIcon(int weaponType, float x, float y, float h);

    float Width() const { return m_width; }
    float Height() const { return m_height; }
    // UI scale relative to 1080p.
    float Scale() const { return m_height / 1080.0f; }
    bool Ready() const { return m_ready; }
    // nothing drawn shows (the frame's callers still run): a clean picture to record
    void SetHidden(bool hidden) { m_hidden = hidden; }

    void Invalidate();  // forget cached metrics (resolution change / shutdown)

private:
    struct PathStep {
        char op;  // M, L, C (two control points and the end), Z
        float p[6];
    };
    struct Icon {
        float minX = 0, minY = 0, w = 0, h = 0;  // the SVG's viewBox
        std::vector<PathStep> path;              // absolute
    };
    struct Coverage {
        int size = 0;
        std::vector<uint8_t> level;  // size x size, 0..3 quarters covered
    };
    static bool ParseIcon(std::string_view svg, Icon& out);
    static Coverage Rasterize(const Icon& icon, int size);
    float IconSize(float lineH) const { return std::max(1.0f, std::floor(lineH * 0.7f)); }
    void DrawIcon(wchar_t ch, float lineH, float x, float y, uint32_t argb);
    // Print, with the icon characters of the run drawn as pictures
    void PrintRun(int style, float lineH, float x, float y, std::wstring_view run, uint32_t argb);
    struct Style {
        int style;       // CFont style
        float px1080;    // line height in pixels at 1080p
    };
    // One CFont print at (x, y) with the given style/size; no colour codes, no effects.
    void Print(int style, float lineH, float x, float y, std::wstring_view plain, uint32_t argb);
    float Advance(int style, float lineH, wchar_t c);
    float Measure(int style, float lineH, std::wstring_view text);  // colour codes skipped
    int Covering(int style, float lineH, std::wstring_view text);  // style, or the menu font if style lacks text's glyphs
    void Draw(int style, float lineH, float x, float y, std::wstring_view text, uint32_t argb, uint32_t flags);

    float m_width = 1920, m_height = 1080;
    bool m_ready = false;
    bool m_inFrame = false;
    bool m_hidden = false;
    std::unordered_map<wchar_t, Icon> m_icons;
    std::unordered_map<uint64_t, Coverage> m_coverage;  // (icon, size) -> its raster
    std::unordered_map<uint64_t, float> m_adv;  // (style, lineH, char) -> advance
};

Renderer& Gfx();

// The microphone's picture among the text's characters (Voice reads it from ui/microphone.svg), and in UTF-8
constexpr wchar_t kMicIcon = 0xE000;
constexpr const char* kMicIconUtf8 = "\xEE\x80\x80";
// "talking" before a name: the microphone in yellow ("((•))" while the picture is not loaded)
std::string TalkingMark();

// UTF-8 <-> wide helpers used by the UI
std::wstring Widen(std::string_view s);
std::string Narrow(std::wstring_view s);

}  // namespace coop::ui
