#ifdef __ANDROID__
// Android (arm64) address layer: libUE4.so exports the game's functions and globals by name, so a row is a mangled
// symbol and an addend (a call site is its function's symbol + the offset of the BL). Rows: android/*.inc.
#include <dlfcn.h>

#include "common/lib/log/Log.h"
#include "shared/game/de/Addr.h"

namespace game::de {

uintptr_t g_addr[(size_t)Id::kIdCount + 1] = {};

namespace {
struct Row {
    Id id;
    const char* name;
    const char* sym;
    int addend;
};
const Row kRows[] = {
#define A_ROW(name, sym, addend) {Id::name, #name, sym, addend},
#define A_NEW(name, sym, addend) {Id::name, #name, sym, addend},
#include "shared/game/de/android/all.inc"
#undef A_ROW
#undef A_NEW
};
}  // namespace

bool Resolve() {
    void* ue = dlopen("libUE4.so", RTLD_NOW | RTLD_NOLOAD);
    if (!ue) {
        LOGE("addresses: libUE4.so is not loaded (%s)", dlerror());
        return false;
    }
    size_t ok = 0;
    for (const Row& r : kRows) {
        auto p = (uintptr_t)dlsym(ue, r.sym);
        if (!p) {
            LOGE("addresses: %s unresolved (no symbol %s)", r.name, r.sym);
            continue;
        }
        g_addr[(size_t)r.id] = p + r.addend;
        ++ok;
    }
    size_t rows = sizeof(kRows) / sizeof(kRows[0]);
    LOGI("addresses: resolved %zu of %zu rows, %zu ids", ok, rows, (size_t)Id::kIdCount);
    return ok == rows;
}

}  // namespace game::de
#endif
