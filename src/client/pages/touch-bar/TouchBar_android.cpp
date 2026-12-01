// Android: the PC's hotkeys as buttons along the top of the screen. A tap goes through core::OnKeyDown as the key would, so
// every window and module answers it as on PC; the menus themselves take taps through Input's touch "mouse".
#include "pages/touch-bar/TouchBar.h"

#include <string>
#include <vector>

#include "features/anims/Emotes.h"
#include "features/voice/Voice.h"
#include "shared/api/net-session/Session.h"
#include "common/lib/util/Util.h"
#include "shared/config/Config.h"
#include "shared/lib/core/Core.h"
#include "shared/ui/chat/Chat.h"
#include "shared/ui/input/Input.h"
#include "shared/ui/renderer/Renderer.h"
#include "shared/ui/widgets/Widgets.h"

namespace coop::ui {

namespace {

bool g_open = false;  // the row unfolded

// One button: drawn, its touch zone set; true when tapped. held: the finger is on it now.
bool Key(float& x, float y, float h, const std::string& label, bool* held = nullptr) {
    auto& g = Gfx();
    float s = g.Scale();
    float w = std::max(h * 1.6f, g.TextWidth(FONT_MENU_SMALL, label) + 32 * s);
    auto& st = In().State();
    bool on = st.mouseX >= x && st.mouseY >= y && st.mouseX < x + w && st.mouseY < y + h;
    bool down = on && st.lmb;
    if (held) *held = down;
    g.Rect(x, y, w, h, down ? 0xC04A5A6B : 0x90000000);
    g.RectOutline(x, y, w, h, w::kSaBlue, std::max(1.0f, 2 * s));
    g.Text(FONT_MENU_SMALL, x + w / 2, y + (h - g.LineHeight(FONT_MENU_SMALL)) / 2, label, w::kSaBlue, TEXT_CENTER | TEXT_SHADOW);
    In().AddTouchZone(x, y, w, h);
    x += w + 12 * s;
    return on && st.lmbPressed;
}

void Press(int vk) { core::OnKeyDown(vk, false); }

}  // namespace

void RenderTouchBar() {
    if (auto& e = In().Edit(); e.id && !e.result) return;  // Android's text dialog is up
    auto& g = Gfx();
    auto& cfg = Cfg();
    float s = g.Scale();
    float h = 96 * s;  // ~6 mm on a phone: a thumb's target
    float y = 12 * s;
    bool online = Net().Online(), ready = core::IsPlayerReady();
    bool talk = false;
    std::vector<std::pair<std::string, int>> keys;  // label, the PC key
    if (g_open) {
        keys.push_back({TR("Меню", "Menu"), 0x78});  // F9
        if (ready || online) keys.push_back({TR("Чат", "Chat"), cfg.chatKey});
        if (online) keys.push_back({TR("Игроки", "Players"), cfg.playerListKey});
        if (ready) keys.push_back({TR("Анимации", "Anims"), 'U'});
        if (ready) keys.push_back({TR("Скрыть", "Hide"), 0x76});  // F7
    }
    bool emote = ready && anims::Playing();
    if (online && ready) {
        keys.push_back({TR("В машину", "Ride"), cfg.passengerKey});  // always out: a quick tap by the partner's car
        keys.push_back({TR("Да", "Yes"), 'Y'});
        keys.push_back({TR("Нет", "No"), 'N'});
    }
    // centred: the radar is top left, the weapon and money top right
    float total = 0;
    for (auto& k : keys) total += std::max(h * 1.6f, g.TextWidth(FONT_MENU_SMALL, k.first) + 32 * s) + 12 * s;
    total += h * 1.6f + 12 * s;  // the fold button
    bool voice = online && cfg.voiceEnabled && !cfg.voiceAlwaysOn;
    if (voice) total += std::max(h * 1.6f, g.TextWidth(FONT_MENU_SMALL, TR("Говорить", "Talk")) + 32 * s) + 12 * s;
    if (emote) total += std::max(h * 1.6f, g.TextWidth(FONT_MENU_SMALL, TR("Стоп", "Stop")) + 32 * s) + 12 * s;
    float x = (g.Width() - total) / 2;
    if (Key(x, y, h, g_open ? "<" : "SA:COOP")) g_open = !g_open;
    for (auto& k : keys)
        if (Key(x, y, h, k.first)) Press(k.second);
    if (emote && Key(x, y, h, TR("Стоп", "Stop"))) anims::TouchStop();
    if (voice) Key(x, y, h, TR("Говорить", "Talk"), &talk);
    voice::SetTalking(talk);  // held: push to talk
}

}  // namespace coop::ui
