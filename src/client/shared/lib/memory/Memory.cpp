#include "shared/lib/memory/Memory.h"

#include <MinHook.h>
#include <windows.h>

#include <vector>

#include "common/lib/log/Log.h"

#define LL(x) ((unsigned long long)(x))

namespace coop::mem {

namespace {

bool Reaches(uintptr_t from, uintptr_t to) {  // rel32 from the end of a 5-byte jmp/call at `from`
    int64_t d = (int64_t)to - (int64_t)(from + 5);
    return d >= INT32_MIN && d <= INT32_MAX;
}

// ---- relay stubs: "jmp [rip+0]; .quad target" (14 bytes, 16 per slot) in pages near the patched site ----
struct Arena {
    uint8_t* base;
    size_t used;
};
constexpr size_t kArenaSize = 0x10000;
std::vector<Arena> g_arenas;

uint8_t* AllocNear(uintptr_t addr) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity, span = 0x7FFF0000;
    for (int dir = 0; dir < 2; ++dir) {  // free regions above the site, then below
        uintptr_t p = dir == 0 ? (addr & ~(gran - 1)) + gran : (addr & ~(gran - 1));
        uintptr_t lo = addr > span ? addr - span : gran;
        while (dir == 0 ? p < addr + span : p > lo) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((void*)(dir == 0 ? p : p - 1), &mbi, sizeof(mbi))) break;
            uintptr_t rb = (uintptr_t)mbi.BaseAddress, re = rb + mbi.RegionSize;
            if (mbi.State == MEM_FREE) {
                uintptr_t at = dir == 0 ? (rb + gran - 1) & ~(gran - 1) : (re & ~(gran - 1)) - kArenaSize;
                if (at >= rb && at + kArenaSize <= re && at >= lo && at + kArenaSize <= addr + span)
                    if (void* m = VirtualAlloc((void*)at, kArenaSize, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))
                        return (uint8_t*)m;
            }
            p = dir == 0 ? re : rb;
        }
    }
    return nullptr;
}

// A relay within rel32 reach of `site`, jumping to `target`; null when no memory is free that near.
uint8_t* Relay(uintptr_t site, uintptr_t target) {
    Arena* a = nullptr;
    for (auto& x : g_arenas)
        if (x.used + 16 <= kArenaSize && Reaches(site, (uintptr_t)x.base) && Reaches(site, (uintptr_t)x.base + kArenaSize)) {
            a = &x;
            break;
        }
    if (!a) {
        uint8_t* m = AllocNear(site);
        if (!m) return nullptr;
        g_arenas.push_back({m, 0});
        a = &g_arenas.back();
    }
    uint8_t* s = a->base + a->used;
    a->used += 16;
    const uint8_t stub[6] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(s, stub, 6);
    memcpy(s + 6, &target, 8);
    return s;
}

// target of a rel32 branch placed at `site`: itself when in reach, else its relay
bool NearTarget(uintptr_t site, uintptr_t target, uintptr_t* out) {
    if (Reaches(site, target)) {
        *out = target;
        return true;
    }
    uint8_t* r = Relay(site, target);
    *out = (uintptr_t)r;
    return r != nullptr;
}

}  // namespace

bool Init() {
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) {
        LOGE("MinHook init failed: %s", MH_StatusToString(s));
        return false;
    }
    return true;
}

void Shutdown() {
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
}

void Write(uintptr_t addr, const void* data, size_t size) {
    DWORD old;
    VirtualProtect((void*)addr, size, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)addr, data, size);
    VirtualProtect((void*)addr, size, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)addr, size);
}

void Nop(uintptr_t addr, size_t size) {
    DWORD old;
    VirtualProtect((void*)addr, size, PAGE_EXECUTE_READWRITE, &old);
    memset((void*)addr, 0x90, size);
    VirtualProtect((void*)addr, size, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)addr, size);
}

void Jump(uintptr_t addr, const void* target) {
    uintptr_t to;
    if (!NearTarget(addr, (uintptr_t)target, &to)) {
        LOGE("Jump @%llX: no memory for a relay within 2 GB", LL(addr));
        return;
    }
    uint8_t code[5];
    code[0] = 0xE9;
    int32_t rel = (int32_t)(to - (addr + 5));
    memcpy(code + 1, &rel, 4);
    Write(addr, code, 5);
}

void Ret(uintptr_t addr) { Put<uint8_t>(addr, 0xC3); }

uintptr_t CallTarget(uintptr_t addr) {
    uint8_t op = *(uint8_t*)addr;
    if (op != 0xE8 && op != 0xE9) return 0;
    return addr + 5 + *(int32_t*)(addr + 1);
}

bool RedirectCall(uintptr_t addr, const void* newTarget, void** previous) {
    if (*(uint8_t*)addr != 0xE8) {
        LOGE("RedirectCall: no call instruction at %llX (byte %02X)", LL(addr), *(uint8_t*)addr);
        return false;
    }
    uintptr_t to;
    if (!NearTarget(addr, (uintptr_t)newTarget, &to)) {
        LOGE("RedirectCall @%llX: no memory for a relay within 2 GB", LL(addr));
        return false;
    }
    if (previous) *previous = (void*)CallTarget(addr);
    int32_t rel = (int32_t)(to - (addr + 5));
    Write(addr + 1, &rel, 4);
    return true;
}

bool Hook(uintptr_t addr, void* detour, void** original, const char* name) {
    MH_STATUS s = MH_CreateHook((void*)addr, detour, original);
    if (s != MH_OK) {
        LOGE("Hook %s @%llX: create failed: %s", name, LL(addr), MH_StatusToString(s));
        return false;
    }
    s = MH_EnableHook((void*)addr);
    if (s != MH_OK) {
        LOGE("Hook %s @%llX: enable failed: %s", name, LL(addr), MH_StatusToString(s));
        return false;
    }
    LOGD("Hooked %s @%llX", name, LL(addr));
    return true;
}

void* SwapVTable(void** vtable, int index, void* fn) {
    void* old = vtable[index];
    Write((uintptr_t)&vtable[index], &fn, sizeof(fn));
    return old;
}

bool Check(uintptr_t addr, const void* expected, size_t size) { return memcmp((void*)addr, expected, size) == 0; }

}  // namespace coop::mem
