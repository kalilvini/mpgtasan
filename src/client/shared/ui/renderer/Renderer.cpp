#include "shared/ui/renderer/Renderer.h"

#ifndef __ANDROID__
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/game/de/Addr.h"

namespace coop::ui {

Renderer& Gfx() {
    static Renderer r;
    return r;
}

std::wstring Widen(std::string_view s) { return Utf8ToWide(s); }
std::string Narrow(std::wstring_view s) { return WideToUtf8(s); }

namespace {

// CFont static block (DE: map_ui.tsv `CFont::State`, layout from the widget code sub_1411D71C0/1411D5170/141225B90).
constexpr size_t kScaleX = 0x04, kScaleY = 0x08;        // floats
constexpr size_t kJustify = 0x18, kCentre = 0x19, kRight = 0x1A, kBg = 0x1B, kBgText = 0x1C, kProp = 0x1D;  // bytes
constexpr size_t kWrap = 0x28;                                                                             // float
constexpr size_t kEffectA = 0x3B, kEffectB = 0x3C, kReserved = 0x36;                                        // bytes
constexpr float kCellAspect = 0.54f;  // glyph width : height scale ratio used by every DE widget
constexpr float kAdvanceRef = 37.6f;  // raw UE glyph advance per pixel of line height (see Renderer::Advance)
constexpr float kPxPerScale = 18.0f;  // line height of CFont scale 1 (CFont::GetFontHeight: 32*s/2 + 2*s)

// Style and line height (pixels at 1080p) of the five UI fonts.
struct FontDef {
    int style;
    float px;
};
constexpr FontDef kFonts[FONT_COUNT] = {{1, 30}, {1, 24}, {3, 52}, {2, 36}, {2, 26}};

bool ParseColorCode(std::wstring_view t, size_t i, uint32_t& rgb) {
    if (t[i] != L'{' || i + 7 >= t.size() || t[i + 7] != L'}') return false;
    uint32_t v = 0;
    for (size_t k = 1; k <= 6; ++k) {
        wchar_t c = t[i + k];
        v <<= 4;
        if (c >= L'0' && c <= L'9') v |= c - L'0';
        else if (c >= L'a' && c <= L'f') v |= c - L'a' + 10;
        else if (c >= L'A' && c <= L'F') v |= c - L'A' + 10;
        else return false;
    }
    rgb = v;
    return true;
}

uint32_t Bytes(uint32_t argb) {  // CRGBA in memory: r, g, b, a
    return ((argb >> 16) & 0xFF) | (argb & 0xFF00) | ((argb & 0xFF) << 16) | (argb & 0xFF000000);
}

uint8_t* State() { return reinterpret_cast<uint8_t*>(DE(CFont_State)); }

bool Resolved() {
    using game::de::Has;
    using game::de::Id;
    return Has(Id::CFont_State) && Has(Id::CFont_SetColor) && Has(Id::CFont_SetDropColor) && Has(Id::CFont_SetFontStyle) &&
           Has(Id::CFont_PrintString) && Has(Id::CFont_GetStringWidth) && Has(Id::CFont_RenderFontBuffer) &&
#ifdef __ANDROID__  // the game's own CSprite2d::DrawRect; named sprites only when DrawTexturedQuad resolves
           Has(Id::CSprite2d_DrawRect) && Has(Id::RsGlobal_VirtualScreenWidth);
#else
           Has(Id::CSprite2d_FillRectVertices) && Has(Id::CSprite2d_SubmitQuad) && Has(Id::CSprite2d_QuadVertices) &&
           Has(Id::CSprite2d_CurrentSprite) && Has(Id::CSprite2d_DrawTexturedQuad) && Has(Id::RsGlobal_VirtualScreenWidth);
#endif
}

// The game's own state around our prints is restored: widget code after us (and the game's next frame) assumes it.
struct SavedFont {
    uint8_t bytes[0x40];
    SavedFont() { memcpy(bytes, State(), sizeof bytes); }
    ~SavedFont() { memcpy(State(), bytes, sizeof bytes); }
};

}  // namespace

void Renderer::Invalidate() {
    m_adv.clear();
    m_ready = false;
}

bool Renderer::Begin() {
    if (!Resolved()) return false;
    const int* vs = reinterpret_cast<const int*>(DE(RsGlobal_VirtualScreenWidth));
    float w = (float)vs[0], h = (float)vs[1];
    if (w < 64 || h < 64) return false;
    if (w != m_width || h != m_height || !m_ready) {
        m_adv.clear();
        m_width = w;
        m_height = h;
        m_ready = true;
    }
    m_inFrame = true;
    return true;
}

void Renderer::End() { m_inFrame = false; }

void Renderer::Rect(float x, float y, float w, float h, uint32_t argb) {
    if (!m_inFrame || m_hidden || (argb >> 24) == 0 || w <= 0 || h <= 0) return;
    float rc[4] = {x, y, x + w, y + h};
    uint32_t c = Bytes(argb);
#ifdef __ANDROID__  // static CSprite2d::DrawRect(CRect const&, CRGBA const&)
    game::Call<void, float*, uint32_t*>(DE(CSprite2d_DrawRect), rc, &c);
    return;
#endif
    *reinterpret_cast<uint64_t*>(DE(CSprite2d_CurrentSprite)) = 0;  // untextured
    game::Call<void, float*, uint32_t*, uint32_t*, uint32_t*, uint32_t*>(DE(CSprite2d_FillRectVertices), rc, &c, &c, &c, &c);
    game::Call<void, void*, void*>(DE(CSprite2d_SubmitQuad), nullptr, reinterpret_cast<void*>(DE(CSprite2d_QuadVertices)));
}

void Renderer::RectOutline(float x, float y, float w, float h, uint32_t argb, float t) {
    Rect(x, y, w, t, argb);
    Rect(x, y + h - t, w, t, argb);
    Rect(x, y + t, t, h - 2 * t, argb);
    Rect(x + w - t, y + t, t, h - 2 * t, argb);
}

float Renderer::LineHeight(FontId f) const { return kFonts[f].px * Scale(); }

void Renderer::Print(int style, float lineH, float x, float y, std::wstring_view plain, uint32_t argb) {
    if (plain.empty() || (argb >> 24) == 0) return;
    // the game's PrintString drops a string that starts with '*', and '~' starts its markup tokens
    std::wstring s;
    s.reserve(plain.size() + 1);
    if (plain[0] == L'*') {
        s += L' ';
        x -= Advance(style, lineH, L' ');
    }
    for (wchar_t c : plain) s += c == L'~' ? L'-' : c;  // Limitation: '~' shown as '-', no markup from users
    SavedFont keep;
    uint8_t* f = State();
    game::Call<void, uint8_t>(DE(CFont_SetFontStyle), (uint8_t)style);
    f[kJustify] = f[kCentre] = f[kRight] = 0;
    f[kBg] = f[kBgText] = 0;
    f[kProp] = 1;
    *reinterpret_cast<float*>(f + kWrap) = m_width * 2;  // never wrap: layout is ours
#ifdef __ANDROID__  // CRGBA is not trivially copyable there: a by-value CRGBA is passed by reference (SetDropColor `ldrb w10,[x0]`)
    uint32_t drop = 0xFF000000u;
    game::Call<void, uint32_t*>(DE(CFont_SetDropColor), &drop);
#else
    game::Call<void, uint32_t>(DE(CFont_SetDropColor), 0xFF000000u);
#endif
    f[kReserved] = f[kEffectA] = f[kEffectB] = 0;
#ifdef __ANDROID__
    uint32_t colour = Bytes(argb);
    game::Call<void, uint32_t*>(DE(CFont_SetColor), &colour);
#else
    game::Call<void, uint32_t>(DE(CFont_SetColor), Bytes(argb));
#endif
    float sy = lineH / kPxPerScale;
    *reinterpret_cast<float*>(f + kScaleY) = sy;
    *reinterpret_cast<float*>(f + kScaleX) = sy * kCellAspect;
    game::Call<void, float, float, const game::GxtChar*>(DE(CFont_PrintString), x, y, game::ToGxt(s).c_str());
    game::Call<void>(DE(CFont_RenderFontBuffer));
}

float Renderer::Advance(int style, float lineH, wchar_t c) {
    if (m_icons.count(c)) return IconSize(lineH) + std::max(1.0f, std::floor(lineH / 30.0f));
    uint64_t key = (uint64_t)style << 56 | (uint64_t)(uint32_t)std::lround(lineH * 16) << 16 | c;
    auto it = m_adv.find(key);
    if (it != m_adv.end()) return it->second;
    SavedFont keep;
    uint8_t* f = State();
    game::Call<void, uint8_t>(DE(CFont_SetFontStyle), (uint8_t)style);
    f[kProp] = 1;
    game::GxtChar buf[2] = {(game::GxtChar)(c == L'~' ? L'-' : c), 0};
    // DE: with wholeString=1, bitmap=0 GetStringWidth returns the UE font's raw glyph advance, NOT scaled by the CFont
    // scale (sub_141271FE0 -> sub_1432716C0), so it is constant for any lineH. Printed width = raw * lineH / kAdvanceRef
    // (measured on screen: 10 'W' of style 2 = 157/315/630 px at lineH 16/32/64, raw 370 -> 1/37.6, linear in lineH).
    float w = game::Call<float, const game::GxtChar*, char, char>(DE(CFont_GetStringWidth), buf, 1, 0) * lineH / kAdvanceRef;
    m_adv.emplace(key, w);
    return w;
}

// Styles 0/1 (gothic, subtitles) carry only the game language's glyphs: with the game in English a Cyrillic line
// would print as its punctuation. A line with a non-ASCII glyph the style lacks (zero advance) uses the menu font,
// which has Latin + Cyrillic.
int Renderer::Covering(int style, float lineH, std::wstring_view text) {
    if (style > GAME_FONT_SUBTITLES) return style;
    for (wchar_t c : text)
        if (c > 0x7F && Advance(style, lineH, c) <= 0) return GAME_FONT_MENU;
    return style;
}

float Renderer::Measure(int style, float lineH, std::wstring_view text) {
    style = Covering(style, lineH, text);
    float w = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t rgb;
        if (text[i] == L'{' && ParseColorCode(text, i, rgb)) {
            i += 7;
            continue;
        }
        w += Advance(style, lineH, text[i]);
    }
    return w;
}

float Renderer::TextWidthW(FontId f, std::wstring_view text) { return Measure(kFonts[f].style, LineHeight(f), text); }
float Renderer::TextWidth(FontId f, std::string_view utf8) { return TextWidthW(f, Widen(utf8)); }

void Renderer::Draw(int style, float lineH, float x, float y, std::wstring_view text, uint32_t argb, uint32_t flags) {
    if (!m_inFrame || m_hidden || text.empty()) return;
    style = Covering(style, lineH, text);
    if (flags & (TEXT_CENTER | TEXT_RIGHT)) {
        float w = Measure(style, lineH, text);
        x -= (flags & TEXT_CENTER) ? w * 0.5f : w;
    }
    x = std::floor(x);
    y = std::floor(y);
    // colour runs; effects (black copies underneath) are drawn per run so a run's shadow never covers its neighbour
    uint32_t shadow = WithAlpha(0xFF000000, (float)(argb >> 24) / 255.0f * 0.85f);
    float one = std::max(1.0f, std::floor(lineH / 30.0f));
    size_t start = 0;
    uint32_t color = argb;
    float pen = x;
    auto flush = [&](size_t end) {
        if (end <= start) return;
        std::wstring_view run = text.substr(start, end - start);
        if (flags & TEXT_OUTLINE) {
            PrintRun(style, lineH, pen - one, y, run, shadow);
            PrintRun(style, lineH, pen + one, y, run, shadow);
            PrintRun(style, lineH, pen, y - one, run, shadow);
            PrintRun(style, lineH, pen, y + one, run, shadow);
        } else if (flags & TEXT_SHADOW) {
            PrintRun(style, lineH, pen + one, y + one, run, shadow);
        }
        PrintRun(style, lineH, pen, y, run, color);
        pen += Measure(style, lineH, run);
    };
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t rgb;
        if (text[i] == L'{' && ParseColorCode(text, i, rgb)) {
            flush(i);
            color = (argb & 0xFF000000) | rgb;
            i += 7;
            start = i + 1;
        }
    }
    flush(text.size());
}

void Renderer::TextW(FontId f, float x, float y, std::wstring_view text, uint32_t argb, uint32_t flags) {
    Draw(kFonts[f].style, LineHeight(f), x, y, text, argb, flags);
}

void Renderer::Text(FontId f, float x, float y, std::string_view utf8, uint32_t argb, uint32_t flags) {
    TextW(f, x, y, Widen(utf8), argb, flags);
}

std::vector<std::wstring> Renderer::Wrap(FontId fid, std::wstring_view text, float maxWidth) {
    std::vector<std::wstring> lines;
    std::wstring cur;
    std::wstring lastColor;
    float curW = 0;
    int style = Covering(kFonts[fid].style, LineHeight(fid), text);
    float lh = LineHeight(fid);
    size_t lastSpace = std::wstring::npos;
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t rgb;
        if (text[i] == L'{' && ParseColorCode(text, i, rgb)) {
            lastColor = std::wstring(text.substr(i, 8));
            cur += lastColor;
            i += 7;
            continue;
        }
        wchar_t ch = text[i];
        float adv = Advance(style, lh, ch);
        if (curW + adv > maxWidth && !cur.empty()) {
            if (lastSpace != std::wstring::npos && lastSpace > 0) {
                std::wstring rest = cur.substr(lastSpace + 1);
                cur.resize(lastSpace);
                lines.push_back(cur);
                cur = lastColor + rest;
                curW = Measure(style, lh, rest);
            } else {
                lines.push_back(cur);
                cur = lastColor;
                curW = 0;
            }
            lastSpace = std::wstring::npos;
        }
        if (ch == L' ') lastSpace = cur.size();
        cur += ch;
        curW += adv;
    }
    if (!cur.empty()) lines.push_back(cur);
    if (lines.empty()) lines.emplace_back();
    return lines;
}

// The viewBox and every path's "d" of an SVG, as absolute moves, lines, cubic curves and closes
bool Renderer::ParseIcon(std::string_view svg, Icon& out) {
    auto space = [](char c) { return c == ' ' || c == ',' || c == '\n' || c == '\r' || c == '\t'; };
    auto attr = [&](std::string_view name, size_t from, size_t& end) -> std::string_view {
        size_t at = svg.find(name, from);
        end = at == std::string_view::npos ? at : svg.find('"', at + name.size());
        return end == std::string_view::npos ? std::string_view{} : svg.substr(at + name.size(), end - at - name.size());
    };
    auto numbers = [&](std::string_view s, size_t& i, float* to, int n) {
        for (int k = 0; k < n; ++k) {
            while (i < s.size() && space(s[i])) ++i;
            std::string num;  // strtof would read past the attribute: the number is copied out first
            while (i < s.size() && (isdigit((unsigned char)s[i]) || s[i] == '.' || s[i] == 'e' || s[i] == 'E' ||
                                    ((s[i] == '-' || s[i] == '+') && (num.empty() || num.back() == 'e' || num.back() == 'E'))))
                num += s[i++];
            if (num.empty()) return false;
            to[k] = strtof(num.c_str(), nullptr);
        }
        return true;
    };
    size_t end = 0, bi = 0;
    std::string_view box = attr("viewBox=\"", 0, end);
    float v[4];
    if (box.empty() || !numbers(box, bi, v, 4) || v[2] <= 0 || v[3] <= 0) return false;
    out.minX = v[0], out.minY = v[1], out.w = v[2], out.h = v[3];
    for (size_t from = 0;;) {
        std::string_view d = attr(" d=\"", from, end);
        if (end == std::string_view::npos) break;
        from = end;
        float cx = 0, cy = 0, sx = 0, sy = 0;  // the pen and its figure's start
        char op = 0;
        for (size_t i = 0; i < d.size();) {
            if (space(d[i])) {
                ++i;
                continue;
            }
            if (isalpha((unsigned char)d[i])) op = d[i++];
            else if (!op) return false;  // numbers before any command
            bool rel = islower((unsigned char)op);
            char up = (char)toupper((unsigned char)op);
            float p[6];
            if (up == 'M' || up == 'L') {
                if (!numbers(d, i, p, 2)) return false;
                if (rel) p[0] += cx, p[1] += cy;
                out.path.push_back({up, {p[0], p[1]}});
                cx = p[0], cy = p[1];
                if (up == 'M') sx = cx, sy = cy, op = rel ? 'l' : 'L';  // its next pairs are lines
            } else if (up == 'H' || up == 'V') {
                if (!numbers(d, i, p, 1)) return false;
                float& c = up == 'H' ? cx : cy;
                c = p[0] + (rel ? c : 0.0f);
                out.path.push_back({'L', {cx, cy}});
            } else if (up == 'C') {
                if (!numbers(d, i, p, 6)) return false;
                if (rel)
                    for (int k = 0; k < 6; k += 2) p[k] += cx, p[k + 1] += cy;
                out.path.push_back({'C', {p[0], p[1], p[2], p[3], p[4], p[5]}});
                cx = p[4], cy = p[5];
            } else if (up == 'Z') {
                out.path.push_back({'Z', {}});
                cx = sx, cy = sy;
                op = 0;
            } else {
                return false;  // S, Q, T, A: not read
            }
        }
    }
    return !out.path.empty();
}

// The icon as quarters of coverage in a size x size square: filled by GDI (which has no smoothing of its own) 4 times bigger
// and averaged down
Renderer::Coverage Renderer::Rasterize(const Icon& icon, int size) {
    Coverage out;
    out.size = size;
    out.level.assign((size_t)size * size, 0);
#ifdef __ANDROID__
    (void)icon;
    return out;
#else
    constexpr int kS = 4;
    int big = size * kS;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = big;
    bi.bmiHeader.biHeight = -big;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = CreateCompatibleDC(nullptr);
    void* px = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &px, nullptr, 0);
    if (!bmp) {
        DeleteDC(dc);
        return out;
    }
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    memset(px, 0, (size_t)big * big * 4);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(WHITE_BRUSH));
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    SetPolyFillMode(dc, WINDING);  // an SVG's nonzero rule
    float k = big / std::max(icon.w, icon.h), ox = (big - icon.w * k) / 2, oy = (big - icon.h * k) / 2;
    auto at = [&](float x, float y) {
        return POINT{(LONG)std::lround(ox + (x - icon.minX) * k), (LONG)std::lround(oy + (y - icon.minY) * k)};
    };
    BeginPath(dc);
    for (const PathStep& s : icon.path) {
        if (s.op == 'M') {
            POINT a = at(s.p[0], s.p[1]);
            MoveToEx(dc, a.x, a.y, nullptr);
        } else if (s.op == 'L') {
            POINT a = at(s.p[0], s.p[1]);
            LineTo(dc, a.x, a.y);
        } else if (s.op == 'C') {
            POINT c[3] = {at(s.p[0], s.p[1]), at(s.p[2], s.p[3]), at(s.p[4], s.p[5])};
            PolyBezierTo(dc, c, 3);
        } else {
            CloseFigure(dc);
        }
    }
    EndPath(dc);
    FillPath(dc);
    GdiFlush();
    const uint32_t* src = (const uint32_t*)px;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            uint32_t sum = 0;
            for (int j = 0; j < kS; ++j)
                for (int i = 0; i < kS; ++i) sum += (src[(y * kS + j) * big + x * kS + i] >> 16) & 0xFF;
            out.level[(size_t)y * size + x] = (uint8_t)((sum / (kS * kS) * 3 + 127) / 255);
        }
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    return out;
#endif
}

bool Renderer::SetIcon(wchar_t ch, std::string_view svg) {
    Icon icon;
    if (!ParseIcon(svg, icon)) return false;
    m_icons[ch] = std::move(icon);
    for (auto it = m_coverage.begin(); it != m_coverage.end();)  // rasters of an icon this one replaces
        it = (wchar_t)(it->first >> 32) == ch ? m_coverage.erase(it) : std::next(it);
    return true;
}

// Limitation: quarters of coverage as runs of quads (alpha 1/3..3/3) per row, ~2 quads a row: fine for a mark of ~20 px
void Renderer::DrawIcon(wchar_t ch, float lineH, float x, float y, uint32_t argb) {
    int size = (int)IconSize(lineH);
    uint64_t key = (uint64_t)ch << 32 | (uint32_t)size;
    auto it = m_coverage.find(key);
    if (it == m_coverage.end()) it = m_coverage.emplace(key, Rasterize(m_icons[ch], size)).first;
    const Coverage& cov = it->second;
    float top = y + std::floor(lineH * 0.18f);  // the capitals' top in the game's fonts [INFERENCE: measured by eye, not RE]
    for (int row = 0; row < cov.size; ++row)
        for (int col = 0; col < cov.size;) {
            uint8_t level = cov.level[(size_t)row * cov.size + col];
            int end = col + 1;
            while (end < cov.size && cov.level[(size_t)row * cov.size + end] == level) ++end;
            if (level) Rect(x + col, top + row, (float)(end - col), 1.0f, WithAlpha(argb, level / 3.0f));
            col = end;
        }
}

void Renderer::PrintRun(int style, float lineH, float x, float y, std::wstring_view run, uint32_t argb) {
    size_t from = 0;
    for (size_t i = 0; i <= run.size(); ++i) {
        bool icon = i < run.size() && m_icons.count(run[i]);
        if (i < run.size() && !icon) continue;
        std::wstring_view text = run.substr(from, i - from);
        if (!text.empty()) {
            Print(style, lineH, x, y, text, argb);
            x += Measure(style, lineH, text);
        }
        if (icon) {
            DrawIcon(run[i], lineH, x, y, argb);
            x += Advance(style, lineH, run[i]);
        }
        from = i + 1;
    }
}

std::string TalkingMark() {
    return Gfx().HasIcon(kMicIcon) ? std::string("{FFDC50}") + kMicIconUtf8 + "{FFFFFF} " : "{FFDC50}((•)){FFFFFF} ";
}

float Renderer::GameTextWidth(GameFont font, std::string_view ascii, float height) {
    return Measure((int)font, height, Widen(ascii));
}

void Renderer::GameText(GameFont font, float x, float y, std::string_view ascii, float height, uint32_t argb, uint32_t flags) {
    Draw((int)font, height, x, y, Widen(ascii), argb, flags | TEXT_OUTLINE);
}

void Renderer::Sprite(const char* name, float x, float y, float h) {
    if (!m_inFrame || m_hidden || !name || !*name) return;
#ifdef __ANDROID__
    if (!game::de::Has(game::de::Id::CSprite2d_DrawTexturedQuad)) return;  // shortcut: no named sprites until a by-name draw is found
#endif
    wchar_t w[64];
    int n = 0;
    for (; name[n] && n < 63; n++) w[n] = (unsigned char)name[n];
    w[n] = 0;
    struct {  // UE FString, only read by the texture lookup
        wchar_t* data;
        int num, max;
    } s{w, n + 1, n + 1};
    uint8_t c[4] = {255, 255, 255, 255};
    float rc[4] = {x, y, x + h, y + h};
    game::Call<void, void*, uint8_t*, float*>(DE(CSprite2d_DrawTexturedQuad), &s, c, rc);
}

bool Renderer::WeaponIcon(int weaponType, float x, float y, float h) {
    if (m_hidden) return true;  // nothing is drawn, and the caller's text fallback is not wanted either
    if (!game::de::Has(game::de::Id::CWeaponIcon_GetTextureName) || !game::de::Has(game::de::Id::FMemory_Free)) return false;
    struct Name {  // UE FString (TArray<TCHAR>), num counts the terminator
        wchar_t* data;
        int num, max;
    } n{};
    game::Call<void*, void*, Name*, int16_t>(DE(CWeaponIcon_GetTextureName), nullptr, &n, (int16_t)weaponType);
    if (!n.data) return false;
    bool ok = n.num > 1 && n.num <= 60;
    char buf[64];
    if (ok) {
        for (int i = 0; i < n.num; ++i) buf[i] = (char)n.data[i];  // texture names are ASCII
        buf[n.num] = 0;
    }
    game::Call<void, void*>(DE(FMemory_Free), n.data);  // the name is a UE TArray: its buffer is ours to free
    if (!ok) return false;
    Sprite(buf, x, y, h);
    return true;
}
void Renderer::Clip(float /*x*/, float /*y*/, float /*w*/, float /*h*/) {}
void Renderer::ClipEnd() {}
void Renderer::Image(void* /*texture*/, float /*x*/, float /*y*/, float /*w*/, float /*h*/, uint32_t /*argb*/) {}

}  // namespace coop::ui
