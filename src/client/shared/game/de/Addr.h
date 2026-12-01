#pragma once
// DE address layer (docs/de/PORTING.md §2): signature-resolved addresses of GTA SA Definitive Edition (x64) and the
// x64 call helpers. Rows come from docs/de/map_*.tsv through tools/gen_addresses.py (Addresses.inc).
#include <cstddef>
#include <cstdint>

namespace game::de {

enum class Id : uint16_t {
#define DE_ROW(name, ...) name,
#include "shared/game/de/Addresses.inc"
#undef DE_ROW
#ifdef __ANDROID__  // ids of functions and globals only the Android build uses (A_NEW rows of android/*.inc)
#define A_ROW(name, sym, addend)
#define A_NEW(name, sym, addend) name,
#include "shared/game/de/android/all.inc"
#undef A_ROW
#undef A_NEW
#endif
    kIdCount
};

extern uintptr_t g_addr[(size_t)Id::kIdCount + 1];  // +1: no zero-size array while a map is empty

// Once at startup: every row is checked at its hinted RVA, else found by a unique scan of the executable sections.
// Logs `addresses: resolved N/M` and each miss once. True when every row resolved.
bool Resolve();
inline bool Has(Id id) { return g_addr[(size_t)id] != 0; }

}  // namespace game::de

// Code address of a fn/callsite/insn row; for global_ref rows the global's address; 0 = unresolved.
#define DE(name) (::game::de::g_addr[(size_t)::game::de::Id::name])

namespace game {

// x64: one calling convention, `this` is the first argument, floats go in xmm by position: pass the exact argument
// types of the DE function (float, not double).
template <typename R, typename... Args>
inline R Call(uintptr_t fn, Args... args) {
    return reinterpret_cast<R (*)(Args...)>(fn)(args...);
}

// A virtual slot numbered as in the PC (MSVC) vtable, for a class whose first virtual is its destructor: the Android
// (Itanium) vtable has two destructor slots there, so every later slot is one higher (proven on CTask: GetTaskType is
// slot 5 of _ZTV20CTaskComplexSequence, CTaskComplexSequence::GetTaskType() const = 244).
#ifdef __ANDROID__
#define VSLOT(n) ((n) + 1)
#else
#define VSLOT(n) (n)
#endif

template <typename R, typename... Args>
inline R CallVirtual(void* obj, int slot, Args... args) {
    uintptr_t fn = reinterpret_cast<uintptr_t*>(*reinterpret_cast<void**>(obj))[slot];
    return reinterpret_cast<R (*)(void*, Args...)>(fn)(obj, args...);
}

}  // namespace game
