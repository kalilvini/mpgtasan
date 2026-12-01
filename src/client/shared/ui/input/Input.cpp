#include "shared/ui/input/Input.h"

#include <windows.h>

#include "common/lib/log/Log.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"

namespace coop::ui {

Input& In() {
    static Input i;
    return i;
}

namespace {

WNDPROC g_origProc = nullptr;

// While the mouse is captured the game sees a frozen cursor: UE re-centres it (SetCursorPos) and clips it (ClipCursor)
// every frame. Its calls only update these copies; releasing the capture puts the real cursor and clip back.
using SetCursorPosFn = BOOL(WINAPI*)(int, int);
using GetCursorPosFn = BOOL(WINAPI*)(POINT*);
using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
SetCursorPosFn g_setCursorPos = nullptr;
GetCursorPosFn g_getCursorPos = nullptr;
ClipCursorFn g_clipCursor = nullptr;
POINT g_gameCursor{};
RECT g_gameClip{};
bool g_gameClipped = false;
volatile bool g_frozen = false;

BOOL WINAPI HookSetCursorPos(int x, int y) {
    if (g_frozen) {
        g_gameCursor = POINT{x, y};
        return TRUE;
    }
    return g_setCursorPos(x, y);
}
BOOL WINAPI HookGetCursorPos(POINT* p) {
    if (g_frozen && p) {
        *p = g_gameCursor;
        return TRUE;
    }
    return g_getCursorPos(p);
}
BOOL WINAPI HookClipCursor(const RECT* r) {
    g_gameClipped = r != nullptr;
    if (r) g_gameClip = *r;
    return g_clipCursor(g_frozen ? nullptr : r);
}

LRESULT CALLBACK CoopWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (In().OnMessage(msg, wp, lp)) return msg == WM_INPUT ? DefWindowProcW(hwnd, msg, wp, lp) : msg == WM_SETCURSOR ? TRUE : 0;
    return CallWindowProcW(g_origProc, hwnd, msg, wp, lp);
}

}  // namespace

void Input::Install(void* hwnd) {
    if (m_hwnd || !hwnd) return;
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    bool ok = mem::HookFn((uintptr_t)GetProcAddress(u32, "SetCursorPos"), &HookSetCursorPos, &g_setCursorPos, "SetCursorPos") &&
              mem::HookFn((uintptr_t)GetProcAddress(u32, "GetCursorPos"), &HookGetCursorPos, &g_getCursorPos, "GetCursorPos") &&
              mem::HookFn((uintptr_t)GetProcAddress(u32, "ClipCursor"), &HookClipCursor, &g_clipCursor, "ClipCursor");
    if (!ok) LOGW("Input: cursor hooks failed, the mouse stays with the game while a menu is open");
    m_hwnd = hwnd;
    g_origProc = (WNDPROC)SetWindowLongPtrW((HWND)hwnd, GWLP_WNDPROC, (LONG_PTR)&CoopWndProc);
    LOGI("Window procedure subclassed (hwnd %p)", hwnd);
}

void Input::ReleaseHeldKeys() {
    // Released keys are sent as the game's own WM_KEYUP; the physical release arrives later as one more, harmless up.
    for (int vk = 8; vk < 255; ++vk) {
        if (vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2) continue;
        if (!(GetAsyncKeyState(vk) & 0x8000)) continue;
        UINT sc = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
        CallWindowProcW(g_origProc, (HWND)m_hwnd, WM_KEYUP, (WPARAM)vk, (LPARAM)(1 | (sc << 16) | (3u << 30)));
    }
}

void Input::SetKeyboardCapture(bool on) {
    if (on && !m_kbCapture && m_hwnd) ReleaseHeldKeys();
    m_kbCapture = on;
}

void Input::SetMouseCapture(bool on) {
    if (on == m_mouseCapture) return;
    m_mouseCapture = on;
    if (!m_hwnd || !g_getCursorPos) return;
    if (on) {
        g_getCursorPos(&g_gameCursor);  // what the game sees until the capture ends
        g_clipCursor(nullptr);
        g_frozen = true;
        // put the cursor in the middle so the user sees it
        RECT rc;
        if (GetClientRect((HWND)m_hwnd, &rc)) {
            POINT p{(rc.right - rc.left) / 2, (rc.bottom - rc.top) / 2};
            ClientToScreen((HWND)m_hwnd, &p);
            g_setCursorPos(p.x, p.y);
        }
    } else {
        g_frozen = false;
        if (g_gameClipped) g_clipCursor(&g_gameClip);
        g_setCursorPos(g_gameCursor.x, g_gameCursor.y);
    }
}

void Input::EndFrame() {
    m_state.keyDowns.clear();
    m_state.chars.clear();
    m_state.lmbPressed = false;
    m_state.lmbReleased = false;
    m_state.wheel = 0;
}

void Input::UpdateMouse(float uiW, float uiH) {
    if (!m_hwnd || !g_getCursorPos) return;
    POINT p;
    g_getCursorPos(&p);
    ScreenToClient((HWND)m_hwnd, &p);
    RECT rc;
    GetClientRect((HWND)m_hwnd, &rc);
    float cw = (float)(rc.right - rc.left), ch = (float)(rc.bottom - rc.top);
    if (cw <= 0 || ch <= 0) return;
    m_state.mouseX = (float)p.x * uiW / cw;
    m_state.mouseY = (float)p.y * uiH / ch;
    m_state.ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    m_state.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 && GetForegroundWindow() == (HWND)m_hwnd;
    if (down && !m_state.lmb) m_state.lmbPressed = true;
    if (!down && m_state.lmb) m_state.lmbReleased = true;
    m_state.lmb = down;
}

bool Input::OnMessage(unsigned msg, uintptr_t wParam, intptr_t lParam) {
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            int vk = (int)wParam;
            m_state.keyDowns.push_back(vk);
            // Global hotkeys are handled by the core; it tells us whether to swallow the key.
            bool consumed = core::OnKeyDown(vk, (lParam & (1 << 30)) != 0);
            if (consumed) return true;
            if (m_kbCapture) {
                // keep Alt+F4 / Alt+Tab working
                if (msg == WM_SYSKEYDOWN && (vk == VK_F4 || vk == VK_TAB)) return false;
                return true;
            }
            return false;
        }
        case WM_KEYUP:
        case WM_SYSKEYUP:
            return false;  // releases reach the game even while we type: nothing it does starts on a release
        case WM_CHAR:
            if (m_kbCapture) {
                wchar_t c = (wchar_t)wParam;
                if (c >= 0x20 && c != 0x7F) m_state.chars.push_back(c);
                return true;
            }
            return false;
        case WM_SYSCHAR:
        case WM_DEADCHAR:
            return m_kbCapture;
        case WM_INPUT:  // UE's raw mouse deltas (camera, aim)
            return m_mouseCapture;
        case WM_MOUSEMOVE:
            return m_mouseCapture;
        case WM_MOUSEWHEEL:
            m_state.wheel += GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
            return m_mouseCapture;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDBLCLK: {
            if (!m_mouseCapture) return false;
            m_swallowedDown |= (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) ? 1 : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK) ? 2 : 4;
            return true;
        }
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP: {
            // An up reaching UE without its down ends a capture UE's viewport never started and spins the camera.
            unsigned b = msg == WM_LBUTTONUP ? 1 : msg == WM_RBUTTONUP ? 2 : 4;
            if (!(m_swallowedDown & b)) return false;
            m_swallowedDown &= ~b;
            return true;
        }
        case WM_SETCURSOR:
            if (m_mouseCapture && LOWORD(lParam) == HTCLIENT) {
                SetCursor(nullptr);  // we draw our own cursor
                return true;
            }
            return false;
        default:
            return false;
    }
}

}  // namespace coop::ui
