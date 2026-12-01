#pragma once
// POSIX (Android, macOS) counterparts of the Win32 calls the server makes. Included only where _WIN32 is not defined.
#include <dirent.h>
#include <sys/stat.h>

#include <chrono>
#include <cstring>
#include <cstdio>
#include <cwchar>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include "common/lib/util/Util.h"

namespace coop::server::posix {

// Server paths are wide strings with backslashes (as on Windows); POSIX calls take UTF-8 with slashes.
inline std::string NativePath(const std::wstring& path) {
    std::string s = WideToUtf8(path);
    for (char& c : s)
        if (c == '\\') c = '/';
    return s;
}

inline void SleepMs(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

inline void RemoveFile(const std::wstring& path) { std::remove(NativePath(path).c_str()); }

// Local date and time as YYYY-MM-DD_hhmmss (the stamp of profiles\old\<stamp>).
inline std::wstring LocalStamp() {
    time_t now = time(nullptr);
    tm t{};
    localtime_r(&now, &t);
    wchar_t stamp[32];
    swprintf(stamp, 32, L"%04d-%02d-%02d_%02d%02d%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
             t.tm_sec);
    return stamp;
}

// Moves every *.bin file of dir into dest (created on the first move). Returns how many moved.
inline int MoveBins(const std::wstring& dir, const std::wstring& dest) {
    std::string from = NativePath(dir), to = NativePath(dest);
    DIR* d = opendir(from.c_str());
    if (!d) return 0;
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".bin") == 0) names.push_back(n);
    }
    closedir(d);
    if (names.empty()) return 0;
    for (size_t i = 1; i <= to.size(); ++i)  // mkdir -p
        if (i == to.size() || to[i] == '/') mkdir(to.substr(0, i).c_str(), 0755);
    int moved = 0;
    for (const std::string& n : names)
        if (rename((from + n).c_str(), (to + n).c_str()) == 0) ++moved;
    return moved;
}

}  // namespace coop::server::posix
