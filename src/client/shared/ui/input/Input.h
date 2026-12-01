#pragma once
#include <cstdint>
#include <vector>

#ifdef __ANDROID__
#include <string>

// Windows virtual-key codes the touch buttons and the shared key handlers use (values from winuser.h).
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_LWIN 0x5B
#define VK_RWIN 0x5C
#define VK_DIVIDE 0x6F
#define VK_F4 0x73
#define VK_F7 0x76
#define VK_F9 0x78
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5
#endif

namespace coop::ui {

// Window-procedure level input for the UE window of GTA SA Definitive Edition (SkyGfxDE overlay pattern):
//  * keyboard capture = swallowing WM_KEYDOWN/WM_CHAR (UE builds its key events from them) and releasing the keys
//    that are already held;
//  * mouse capture    = swallowing WM_INPUT (UE's raw mouse deltas) and the button/move messages, and freezing the
//    cursor the game sees (it re-centres and clips it every frame).
struct InputState {
    // per-frame event queues (filled by the window procedure, consumed by the UI each frame)
    std::vector<int> keyDowns;   // virtual keys (incl. auto-repeat)
    std::vector<wchar_t> chars;  // typed characters
    float mouseX = 0, mouseY = 0;  // in UI pixels (the renderer's Width()/Height())
    bool lmb = false;
    bool lmbPressed = false;   // went down this frame
    bool lmbReleased = false;
    int wheel = 0;
    bool ctrl = false, shift = false;
};

class Input {
public:
    // Subclasses the window and hooks the cursor APIs. Safe to call every frame until Installed().
    void Install(void* hwnd);
#ifdef __ANDROID__
    bool Installed() const { return m_installed; }
#else
    bool Installed() const { return m_hwnd != nullptr; }
#endif

    // While set, keyboard messages never reach the game.
    void SetKeyboardCapture(bool on);
    // While set, the game does not receive mouse input and the cursor is free.
    void SetMouseCapture(bool on);
    bool KeyboardCaptured() const { return m_kbCapture; }
    bool MouseCaptured() const { return m_mouseCapture; }

    InputState& State() { return m_state; }
    void EndFrame();  // clears per-frame events
    void UpdateMouse(float uiW, float uiH);

    void* Hwnd() const { return m_hwnd; }
    // Called by the window procedure. Returns true if the message must not reach the game.
    bool OnMessage(unsigned msg, uintptr_t wParam, intptr_t lParam);
#ifdef __ANDROID__
    // Touch: a finger that starts inside a zone (UI pixels, set again every frame) is the UI's and never reaches the game.
    void AddTouchZone(float x, float y, float w, float h);
    // Android's text dialog with its keyboard (the game's pause on the lost focus is held back meanwhile): EditText opens
    // it for the box `id`; TakeText gives 1 (out = the text) or -1 (cancelled) once, for that id, else 0.
    // type: 0 text, 1 digits, 4 password.
    void EditText(const char* id, const std::wstring& text, const std::wstring& label, int type = 0);
    int TakeText(const char* id, std::wstring& out);
    struct TextEdit {
        const char* id = nullptr;  // null: no keyboard
        std::wstring text, label;
        int type = 0;
        int result = 0;  // 1 done, -1 cancelled, 0 still typing
    };
    TextEdit& Edit() { return m_edit; }
    void PollEdit();
    std::wstring Clipboard();  // the phone's clipboard text  // takes the dialog's answer (the Java thread's) on the game's thread
    struct TouchZone {
        float x, y, w, h;
    };
#endif

private:
    void ReleaseHeldKeys();  // WM_KEYUP to the game for every key that is down, so nothing stays held under capture

    void* m_hwnd = nullptr;
#ifdef __ANDROID__
    bool m_installed = false;  // Android has no window: Install() marks the input as set up
    std::vector<TouchZone> m_zones;
    TextEdit m_edit;
    InputState m_editState;  // this frame's, in screen pixels
#endif
    bool m_kbCapture = false;
    bool m_mouseCapture = false;
    unsigned m_swallowedDown = 0;  // mouse buttons whose down was swallowed: their up is too
    InputState m_state;
};

Input& In();

}  // namespace coop::ui
