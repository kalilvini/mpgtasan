#include "shared/game/de/Addr.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "common/lib/log/Log.h"

namespace game::de {

uintptr_t g_addr[(size_t)Id::kIdCount + 1] = {};

namespace {

enum Kind { K_FN, K_GLOBAL_REF, K_CALLSITE, K_INSN };

struct Row {
    const char* name;
    Kind kind;
    uint32_t rva;
    const char* sig;
    int sigOff;
    int dispOff, insnLen, absDisp;
};

const Row kRows[] = {
#define DE_ROW(name, kind, rva, sig, sigOff, dispOff, insnLen, absDisp) \
    {#name, (Kind)kind, rva, sig, sigOff, dispOff, insnLen, absDisp},
#include "shared/game/de/Addresses.inc"
#undef DE_ROW
    {nullptr, K_FN, 0, nullptr, 0, 0, 0, 0}  // no zero-size array while a map is empty
};
constexpr size_t kRowCount = sizeof(kRows) / sizeof(kRows[0]) - 1;
static_assert(kRowCount == (size_t)Id::kIdCount);

struct Pattern {
    std::vector<uint8_t> bytes, mask;  // mask 0 = wildcard
};

Pattern Parse(const char* sig) {
    Pattern p;
    for (const char* s = sig; *s;) {
        if (*s == ' ') { ++s; continue; }
        bool wild = s[0] == '?';
        p.bytes.push_back(wild ? 0 : (uint8_t)strtoul(std::string(s, 2).c_str(), nullptr, 16));
        p.mask.push_back(wild ? 0 : 1);
        s += 2;
    }
    return p;
}

bool MatchAt(const uint8_t* at, const Pattern& p) {
    for (size_t i = 0; i < p.bytes.size(); ++i)
        if (p.mask[i] && at[i] != p.bytes[i]) return false;
    return true;
}

// At the hinted RVA only: a function another mod already hooked starts with its `jmp rel32` / `jmp [rip+x]` (MinHook
// patches 5/6 bytes), the rest of the sig must still match. Limitation: needs a sig longer than the patch; a hook of
// another kind (mov rax,imm; jmp rax) is not recognised and falls back to the unique scan, which fails.
bool MatchHinted(const uint8_t* at, const Pattern& p) {
    if (MatchAt(at, p)) return true;
    size_t skip = at[0] == 0xE9 ? 5 : (at[0] == 0xFF && at[1] == 0x25) ? 6 : 0;
    if (!skip || p.bytes.size() <= skip) return false;
    for (size_t i = skip; i < p.bytes.size(); ++i)
        if (p.mask[i] && at[i] != p.bytes[i]) return false;
    return true;
}

struct Range { const uint8_t* begin; size_t size; };

std::vector<Range> ExecutableSections(HMODULE mod) {
    std::vector<Range> out;
    auto* base = (const uint8_t*)mod;
    auto* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        if (sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)
            out.push_back({base + sec[i].VirtualAddress, sec[i].Misc.VirtualSize});
    return out;
}

// the unique match start in the executable sections, or null (0 or several hits)
const uint8_t* UniqueScan(const std::vector<Range>& secs, const Pattern& p, int* hits) {
    const uint8_t* found = nullptr;
    *hits = 0;
    size_t n = p.bytes.size();
    size_t lead = 0;  // first literal byte: memchr skips to it
    while (lead < n && !p.mask[lead]) ++lead;
    if (lead == n) return nullptr;
    for (const auto& r : secs) {
        if (r.size < n) continue;
        const uint8_t* last = r.begin + r.size - n + lead;  // the lead byte of the last possible match
        for (const uint8_t* s = r.begin + lead; s <= last;) {
            s = (const uint8_t*)memchr(s, p.bytes[lead], (size_t)(last - s) + 1);
            if (!s) break;
            if (MatchAt(s - lead, p) && ++*hits == 1) found = s - lead;
            ++s;
        }
    }
    return *hits == 1 ? found : nullptr;
}

// `at`: where the sig's bytes are read (memory, or the exe file's copy of them); `start`: the address they have in memory
uintptr_t Target(const Row& r, uintptr_t base, uintptr_t start, const uint8_t* at) {
    uintptr_t insn = start + r.sigOff;
    if (r.kind != K_GLOBAL_REF) return insn;
    int32_t disp;
    memcpy(&disp, at + r.sigOff + r.dispOff, 4);
    return r.absDisp ? base + (uint32_t)disp : insn + r.insnLen + disp;
}

// The exe as it is on disk: another mod loaded before us (CLEO Redux, an ASI that sorts first) has hooked functions in
// memory, and a hooked entry no longer matches its sig anywhere. The file's executable sections are untouched; a hit there
// is at the same RVA in memory.
struct FileImage {
    std::vector<uint8_t> bytes;
    std::vector<Range> secs;
    std::vector<uint32_t> secRva;  // per range: its section's RVA
};
bool LoadFileImage(HMODULE mod, FileImage& f) {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(mod, path, MAX_PATH)) return false;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    DWORD got = 0;
    bool read = GetFileSizeEx(h, &size) && size.QuadPart < (1ll << 31) && (f.bytes.resize((size_t)size.QuadPart), true) &&
                ReadFile(h, f.bytes.data(), (DWORD)size.QuadPart, &got, nullptr) && got == size.QuadPart;
    CloseHandle(h);
    if (!read || f.bytes.size() < sizeof(IMAGE_DOS_HEADER)) return false;
    auto* nt = (const IMAGE_NT_HEADERS*)(f.bytes.data() + ((const IMAGE_DOS_HEADER*)f.bytes.data())->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || sec[i].PointerToRawData + sec[i].SizeOfRawData > f.bytes.size()) continue;
        f.secs.push_back({f.bytes.data() + sec[i].PointerToRawData, std::min<size_t>(sec[i].SizeOfRawData, sec[i].Misc.VirtualSize)});
        f.secRva.push_back(sec[i].VirtualAddress);
    }
    return !f.secs.empty();
}
// the hit's RVA from its place in the file image, 0 if outside it
uint32_t FileRva(const FileImage& f, const uint8_t* hit) {
    for (size_t i = 0; i < f.secs.size(); ++i)
        if (hit >= f.secs[i].begin && hit < f.secs[i].begin + f.secs[i].size) return f.secRva[i] + (uint32_t)(hit - f.secs[i].begin);
    return 0;
}

}  // namespace

bool Resolve() {
    auto mod = GetModuleHandleW(nullptr);
    auto base = (uintptr_t)mod;
    std::vector<Range> secs;  // scanned only when a hint misses
    FileImage file;           // read only when the memory scan misses
    bool fileTried = false;
    size_t ok = 0, hinted = 0, fromFile = 0;
    for (size_t i = 0; i < kRowCount; ++i) {
        const Row& r = kRows[i];
        Pattern p = Parse(r.sig);
        uintptr_t start = base + r.rva - r.sigOff;
        const uint8_t* at = (const uint8_t*)start;
        const char* how = "hint";
        if (!MatchHinted(at, p)) {
            if (secs.empty()) secs = ExecutableSections(mod);
            int hits = 0;
            const uint8_t* hit = UniqueScan(secs, p, &hits);
            how = "scan";
            if (!hit && !hits) {  // hooked in memory by another mod: the exe file still has it
                if (!fileTried) fileTried = true, LoadFileImage(mod, file);
                if (!file.secs.empty()) hit = UniqueScan(file.secs, p, &hits);
                if (hit) start = base + FileRva(file, hit), at = hit, how = "file", ++fromFile;
            } else if (hit) {
                start = (uintptr_t)hit, at = hit;
            }
            if (!hit) {
                LOGE("addresses: %s unresolved (%s)", r.name, hits ? "ambiguous sig" : "sig not found");
                continue;
            }
        }
        g_addr[i] = Target(r, base, start, at);
        hinted += how[0] == 'h';
        ++ok;
        if (how[0] != 'h') LOGW("addresses: %s moved to RVA %llX%s", r.name, (unsigned long long)(g_addr[i] - base),
                                how[0] == 'f' ? " (found in the exe file: hooked in memory by another mod)" : "");
    }
    LOGI("addresses: resolved %zu/%zu (%zu at the hinted RVA, %zu from the exe file)", ok, kRowCount, hinted, fromFile);
    return ok == kRowCount;
}

}  // namespace game::de
