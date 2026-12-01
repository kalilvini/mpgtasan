#include "common/lib/log/Log.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <algorithm>
#include <ctime>
#include "common/lib/util/Util.h"
#endif

#include <cstdarg>
#include <cstdio>
#include <mutex>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace coop::log {

static std::mutex g_mutex;
static FILE* g_file = nullptr;
static bool g_console = false;
static Level g_min = Level::Debug;
static void (*g_sink)(Level, const char*) = nullptr;

void Open(const std::wstring& path, bool alsoConsole) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) fclose(g_file);
    // the last run's log stays as *.old.log: a game restarted after a crash wrote over the log the report needed
    std::wstring old = path;
    size_t dot = old.rfind(L'.');
    old.insert(dot == std::wstring::npos ? old.size() : dot, L".old");  // coop.log -> coop.old.log
#if defined(_WIN32)
    MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfopen(path.c_str(), L"wb");
#else
    std::string p = WideToUtf8(path), o = WideToUtf8(old);  // '\\' from the shared code is a folder here too
    std::replace(p.begin(), p.end(), '\\', '/'), std::replace(o.begin(), o.end(), '\\', '/');
    rename(p.c_str(), o.c_str());
    g_file = fopen(p.c_str(), "wb");
#endif
    if (g_file) fputs("\xEF\xBB\xBF", g_file);  // UTF-8 BOM so Notepad shows Cyrillic correctly
    g_console = alsoConsole;
}

void SetMinLevel(Level lvl) { g_min = lvl; }
void SetSink(void (*sink)(Level, const char*)) { g_sink = sink; }

void Write(Level lvl, const char* fmt, ...) {
    if (lvl < g_min) return;
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

#if defined(_WIN32)
    SYSTEMTIME st;
    GetLocalTime(&st);
    static const char* names[] = {"DBG", "INF", "WRN", "ERR"};
    char line[4300];
    snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] %s %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             names[(int)lvl], msg);
#else
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    tm t;
    localtime_r(&ts.tv_sec, &t);
    static const char* names[] = {"DBG", "INF", "WRN", "ERR"};
    char line[4300];
    snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] %s %s\n", t.tm_hour, t.tm_min, t.tm_sec,
             (int)(ts.tv_nsec / 1000000), names[(int)lvl], msg);
#endif

    // a fault in here with the lock held, reported by the crash handler on the same thread, waited for itself
    static thread_local bool writing = false;
    if (writing) return;
    writing = true;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) {
        fputs(line, g_file);
        fflush(g_file);
    }
    if (g_console) {
        // Console output in UTF-8 (the server sets the console code page to UTF-8).
        fputs(line, stdout);
        fflush(stdout);
    }
#if defined(__ANDROID__)
    static const int prio[] = {ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR};
    __android_log_write(prio[(int)lvl], "SACOOP", msg);  // logcat: adb logcat -s SACOOP
#endif
    if (g_sink) g_sink(lvl, line);
    writing = false;
}

}  // namespace coop::log
