#ifdef __ANDROID__
// arm64: the patching of Memory.h through AML (GlossHook). Sizes are bytes and multiples of 4 here.
#include <mod/amlmod.h>
#include <sys/mman.h>

#include <cstdio>
#include <cstring>

#include "common/lib/log/Log.h"
#include "shared/lib/memory/Memory.h"

extern IAML* aml;

namespace coop::mem {

bool Init() {
    if (!aml) LOGE("mem: no AML interface");
    return aml != nullptr;
}

void Shutdown() {}  // the game's process ends with us in it: nothing is unhooked

void Write(uintptr_t addr, const void* data, size_t size) { aml->Write(addr, (uintptr_t)data, size); }

void Nop(uintptr_t addr, size_t size) { aml->PlaceNOP4(addr, size / 4); }

// 16 bytes (ldr x16, =target; br x16): overwrites 4 instructions at addr and loses x16
void Jump(uintptr_t addr, const void* target) { aml->Redirect(addr, (uintptr_t)target); }

void Ret(uintptr_t addr) { aml->PlaceRET(addr); }

uintptr_t CallTarget(uintptr_t addr) {
    uint32_t ins = Get<uint32_t>(addr);
    if ((ins & 0x7C000000u) != 0x14000000u) return 0;  // B / BL
    return addr + (intptr_t)((int32_t)(ins << 6) >> 6) * 4;
}

// A page of `ldr x16, #8; br x16; .quad dest` within a BL's +-128 MB of addr (AML's HookBL left the BL pointing into
// non-executable heap on the phone). One page per stub: no page is ever writable while another stub in it runs.
static uintptr_t NearStub(uintptr_t addr, const void* dest) {
    constexpr intptr_t kReach = 120 << 20;
    // the free gaps between mappings within reach (libUE4 itself fills most of +-128 MB): a page at a gap's edge
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    uintptr_t prevEnd = 0, found = 0;
    char line[512];
    while (!found && fgets(line, sizeof line, f)) {
        uintptr_t lo = 0, hi = 0;
        if (sscanf(line, "%lx-%lx", &lo, &hi) != 2) continue;
        for (uintptr_t cand : {prevEnd, lo - 4096})  // just after the previous mapping, just before this one
            if (prevEnd && lo - prevEnd >= 4096 && cand >= prevEnd && cand + 4096 <= lo &&
                (intptr_t)(cand - addr) > -kReach && (intptr_t)(cand - addr) < kReach) {
                found = cand;
                break;
            }
        prevEnd = hi;
    }
    fclose(f);
    if (!found) return 0;
    void* p = mmap((void*)found, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED || (uintptr_t)p != found) return 0;
    uint32_t* c = (uint32_t*)p;
    c[0] = 0x58000050u;  // ldr x16, #8
    c[1] = 0xD61F0200u;  // br x16
    memcpy(c + 2, &dest, 8);
    mprotect(p, 4096, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char*)p, (char*)p + 16);
    return (uintptr_t)p;
}

bool RedirectCall(uintptr_t addr, const void* newTarget, void** previous) {
    uint32_t ins = Get<uint32_t>(addr);
    if ((ins & 0xFC000000u) != 0x94000000u) {
        LOGE("RedirectCall: no BL at %llx", (unsigned long long)addr);
        return false;
    }
    uintptr_t stub = NearStub(addr, newTarget);
    if (!stub) {
        LOGE("RedirectCall: no page within reach of %llx", (unsigned long long)addr);
        return false;
    }
    if (previous) *previous = (void*)CallTarget(addr);
    uint32_t bl = 0x94000000u | (uint32_t)(((intptr_t)stub - (intptr_t)addr) >> 2 & 0x03FFFFFF);
    Write(addr, &bl, 4);
    __builtin___clear_cache((char*)addr, (char*)addr + 4);
    return true;
}

bool Hook(uintptr_t addr, void* detour, void** original, const char* name) {
    if (!addr || !aml->Hook((void*)addr, detour, original)) {
        LOGE("Hook failed: %s at %llx", name, (unsigned long long)addr);
        return false;
    }
    return true;
}

void* SwapVTable(void** vtable, int index, void* fn) {
    void* old = vtable[index];
    Write((uintptr_t)&vtable[index], &fn, sizeof fn);  // vtables are read-only after relocation
    return old;
}

bool Check(uintptr_t addr, const void* expected, size_t size) { return memcmp((void*)addr, expected, size) == 0; }

}  // namespace coop::mem
#endif
