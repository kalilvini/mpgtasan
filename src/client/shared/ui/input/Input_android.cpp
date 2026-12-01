// Android: touch instead of the window procedure. FAndroidInputInterface::QueueTouchInput (the Java input thread) hands
// every touch to UE: the hook keeps the fingers that start on our UI (or any finger while a menu is open) away from the
// game, and the UI's "mouse" follows the latest of them. Text comes from a small Java text box (TextInput.java).
#include "shared/ui/input/Input.h"

#include <jni.h>
#include <mod/amlmod.h>

#include <algorithm>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"
#include "shared/config/Config.h"
#include "shared/game/de/Addr.h"
#include "shared/lib/core/Core.h"
#include "shared/lib/memory/Memory.h"
#include "shared/ui/renderer/Renderer.h"

namespace coop::ui {

Input& In() {
    static Input i;
    return i;
}

namespace {

struct Touch {  // UE4.26 TouchInput (QueueTouchInput copies 0x1C each)
    int32_t device, handle;
    uint8_t type;  // 0 began, 1 moved, 2 ended
    float lastX, lastY, x, y;
};
static_assert(sizeof(Touch) == 0x1C, "TouchInput");
struct Touches {
    Touch* data;
    int32_t num, max;
};
struct Event {
    uint8_t type;
    float x, y;
};

std::mutex g_mu;  // the input thread against the game's
std::vector<Input::TouchZone> g_zones;  // screen pixels, last frame's
std::vector<Event> g_events;
std::set<int32_t> g_mine;  // fingers the UI holds
bool g_grab = false;       // a menu is open: every finger is the UI's
void (*g_origQueue)(const Touches*) = nullptr;

void HookQueueTouch(const Touches* in) {
    std::vector<Touch> pass;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (int i = 0; i < in->num; ++i) {
            const Touch& t = in->data[i];
            bool mine = g_mine.count(t.handle) != 0;
            if (t.type == 0 && !mine) {
                mine = g_grab || std::any_of(g_zones.begin(), g_zones.end(), [&](const Input::TouchZone& z) {
                           return t.x >= z.x && t.y >= z.y && t.x < z.x + z.w && t.y < z.y + z.h;
                       });
                if (mine) g_mine.insert(t.handle);
            }
            if (!mine) {
                pass.push_back(t);
                continue;
            }
            g_events.push_back({t.type, t.x, t.y});
            if (t.type == 2) g_mine.erase(t.handle);
        }
    }
    if (pass.empty()) return;
    Touches out{pass.data(), (int32_t)pass.size(), (int32_t)pass.size()};
    g_origQueue(&out);
}

// The text box: net.sacoop.TextInput (android/java), a dex in libcoop.so loaded through InMemoryDexClassLoader. It builds
// an AlertDialog + EditText on the UI thread, so the phone's keyboard attaches to it; its answer (onResult, on the UI
// thread) waits here for the game's thread.
extern "C" const char rc_textinput_dex[], rc_textinput_dex_end[];
bool g_imeOpen = false;      // ours is up
int g_imeDone = 0;           // 1 OK, -1 cancelled
std::wstring g_imeText;
uint64_t g_imeClosedMs = 0;  // the game's window gets its focus back a little after the answer
jclass g_textInput = nullptr;
jmethodID g_textInputShow = nullptr, g_textInputClip = nullptr;
jobject g_activity = nullptr;

void JNICALL OnTextResult(JNIEnv* env, jclass, jboolean ok, jstring t) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_imeOpen) return;
    const jchar* c = t ? env->GetStringChars(t, nullptr) : nullptr;
    g_imeText = c ? std::wstring(c, c + env->GetStringLength(t)) : std::wstring();
    if (c) env->ReleaseStringChars(t, c);
    g_imeDone = ok ? 1 : -1;
}

JNIEnv* Env() {
    JavaVM* vm = aml->GetJavaVM();
    JNIEnv* env = nullptr;
    return vm && vm->AttachCurrentThread(&env, nullptr) == JNI_OK ? env : nullptr;
}
bool Failed(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionDescribe();
    env->ExceptionClear();
    return true;
}
jclass LoadClass(JNIEnv* env, jobject loader, const char* name) {
    jmethodID load = env->GetMethodID(env->GetObjectClass(loader), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jstring n = env->NewStringUTF(name);
    jclass c = (jclass)env->CallObjectMethod(loader, load, n);
    env->DeleteLocalRef(n);
    return Failed(env) ? nullptr : c;
}

// Once: the dex in, its native registered, GameActivity.Get() kept (the Activity the dialog needs)
bool LoadTextInput() {
    JNIEnv* env = Env();
    jobject ctx = aml->GetAppContextObject();
    if (!env || !ctx) return false;
    jobject appLoader =
        env->CallObjectMethod(ctx, env->GetMethodID(env->GetObjectClass(ctx), "getClassLoader", "()Ljava/lang/ClassLoader;"));
    jclass dexLoader = env->FindClass("dalvik/system/InMemoryDexClassLoader");  // a system class: FindClass sees it here
    if (!appLoader || !dexLoader || Failed(env)) return false;
    jobject buf = env->NewDirectByteBuffer((void*)rc_textinput_dex, rc_textinput_dex_end - rc_textinput_dex);
    jobject loader = env->NewObject(dexLoader, env->GetMethodID(dexLoader, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V"),
                                    buf, appLoader);
    if (!loader || Failed(env)) return false;
    jclass ti = LoadClass(env, loader, "net.sacoop.TextInput");
    jclass ga = LoadClass(env, appLoader, "com.epicgames.ue4.GameActivity");
    if (!ti || !ga) return false;
    JNINativeMethod m{(char*)"onResult", (char*)"(ZLjava/lang/String;)V", (void*)&OnTextResult};
    if (env->RegisterNatives(ti, &m, 1) != 0 || Failed(env)) return false;
    jmethodID get = env->GetStaticMethodID(ga, "Get", "()Lcom/epicgames/ue4/GameActivity;");
    jobject act = get && !Failed(env) ? env->CallStaticObjectMethod(ga, get) : nullptr;
    g_textInputShow = env->GetStaticMethodID(
        ti, "show", "(Landroid/app/Activity;Ljava/lang/String;ILjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!act || !g_textInputShow || Failed(env)) return false;
    g_textInputClip = env->GetStaticMethodID(ti, "clipboard", "(Landroid/app/Activity;)Ljava/lang/String;");
    if (Failed(env)) g_textInputClip = nullptr;
    g_textInput = (jclass)env->NewGlobalRef(ti);
    g_activity = env->NewGlobalRef(act);
    return true;
}

jstring JStr(JNIEnv* env, const std::wstring& w) {
    std::u16string u(w.begin(), w.end());
    return env->NewString((const jchar*)u.data(), (jsize)u.size());
}

// the box takes the window's focus: the game would open its pause menu
using PauseFn = bool (*)(void*, void*);
PauseFn g_origPauseOnFocus = nullptr;
bool HookPauseOnFocus(void* self, void* viewport) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_imeOpen || NowMs() - g_imeClosedMs < 2000) return false;
    }
    return g_origPauseOnFocus(self, viewport);
}

// Touch positions are in the render surface's pixels (GSystemResolution), which is smaller than the display on phones.
void ScreenSize(float& w, float& h) {
    const uint32_t* r = game::de::Has(game::de::Id::GSystemResolution) ? (const uint32_t*)DE(GSystemResolution) : nullptr;
    w = r ? (float)r[0] : 0, h = r ? (float)r[1] : 0;
}

}  // namespace

void Input::Install(void*) {
    m_installed = true;
    using game::de::Id;
    if (!game::de::Has(Id::FAndroidInputInterface_QueueTouchInput) ||
        !mem::HookFn(DE(FAndroidInputInterface_QueueTouchInput), &HookQueueTouch, &g_origQueue, "QueueTouchInput"))
        LOGE("Input: no touch hook, the co-op menus can't be used");
    if (!LoadTextInput()) LOGE("Input: the text box did not load: typing in the co-op windows is off");
    if (game::de::Has(Id::UGameterface_StartPauseMenuFromFocusLoss))
        mem::HookFn(DE(UGameterface_StartPauseMenuFromFocusLoss), &HookPauseOnFocus, &g_origPauseOnFocus, "StartPauseMenuFromFocusLoss");
}

void Input::ReleaseHeldKeys() {}

void Input::SetKeyboardCapture(bool on) { m_kbCapture = on; }

void Input::SetMouseCapture(bool on) {
    m_mouseCapture = on;
    std::lock_guard<std::mutex> lk(g_mu);
    g_grab = on || (m_edit.id && !m_edit.result);
}

void Input::AddTouchZone(float x, float y, float w, float h) {
    float sw, sh;
    ScreenSize(sw, sh);
    float k = sw / std::max(1.0f, ui::Gfx().Width()), kh = sh / std::max(1.0f, ui::Gfx().Height());
    m_zones.push_back({x * k, y * kh, w * k, h * kh});
}

void Input::EndFrame() {
    m_state.keyDowns.clear();
    m_state.chars.clear();
    m_state.lmbPressed = false;
    m_state.lmbReleased = false;
    m_state.wheel = 0;
    std::lock_guard<std::mutex> lk(g_mu);
    g_zones.swap(m_zones);  // what was drawn this frame takes the next touches
    m_zones.clear();
}

void Input::UpdateMouse(float uiW, float uiH) {
    float sw, sh;
    ScreenSize(sw, sh);
    if (sw <= 0 || sh <= 0) return;
    std::vector<Event> events;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        events.swap(g_events);
    }
    PollEdit();
    InputState& st = m_state;
    st.lmbPressed = st.lmbReleased = false;
    for (const Event& e : events) {
        st.mouseX = e.x * uiW / sw;
        st.mouseY = e.y * uiH / sh;
        if (e.type == 0 && !st.lmb) st.lmbPressed = true;
        if (e.type == 2 && st.lmb) st.lmbReleased = true;
        st.lmb = e.type != 2;
    }
}

bool Input::OnMessage(unsigned, uintptr_t, intptr_t) { return false; }

void Input::EditText(const char* id, const std::wstring& text, const std::wstring& label, int type) {
    JNIEnv* env = g_textInput ? Env() : nullptr;
    if ((m_edit.id && !m_edit.result) || !env) return;
    m_edit = {id, text, label, type, 0};
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_grab = true;
        g_imeOpen = true, g_imeDone = 0;
    }
    jstring t = JStr(env, text), l = JStr(env, label), ok = JStr(env, L"OK"), cancel = JStr(env, Utf8ToWide(TR("Отмена", "Cancel")));
    env->CallStaticVoidMethod(g_textInput, g_textInputShow, g_activity, t, type, l, ok, cancel);
    if (Failed(env)) {
        std::lock_guard<std::mutex> lk(g_mu);
        g_imeDone = -1;
    }
    for (jstring j : {t, l, ok, cancel}) env->DeleteLocalRef(j);
}

void Input::PollEdit() {
    if (!m_edit.id || m_edit.result) return;
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_imeDone) return;
    if (g_imeDone > 0) m_edit.text = g_imeText;
    m_edit.result = g_imeDone;
    g_grab = m_mouseCapture;
    g_imeOpen = false;
    g_imeClosedMs = NowMs();
}

std::wstring Input::Clipboard() {
    JNIEnv* env = g_textInputClip ? Env() : nullptr;
    jstring s = env ? (jstring)env->CallStaticObjectMethod(g_textInput, g_textInputClip, g_activity) : nullptr;
    if (!env || Failed(env) || !s) return {};
    const jchar* c = env->GetStringChars(s, nullptr);
    std::wstring w(c, c + env->GetStringLength(s));
    env->ReleaseStringChars(s, c);
    env->DeleteLocalRef(s);
    return w;
}

int Input::TakeText(const char* id, std::wstring& out) {
    if (m_edit.id != id || !m_edit.result) return 0;
    int r = m_edit.result;
    out = std::move(m_edit.text);
    m_edit = {};
    return r;
}

}  // namespace coop::ui
