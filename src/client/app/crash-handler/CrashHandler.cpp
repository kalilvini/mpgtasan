#include "app/crash-handler/CrashHandler.h"

#include <windows.h>
#include <psapi.h>
#include <dbghelp.h>

#include <algorithm>
#include <cstdlib>
#include <cstdio>

#include "common/config/version/Version.h"
#include "common/lib/log/Log.h"
#include "common/lib/util/Util.h"
#include "shared/game/Game.h"

namespace coop {

namespace {
std::wstring g_crashPath;
LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
volatile LONG g_firstChanceReports = 0, g_unhandledReports = 0;  // apart: first-chance ones used up the real crash's
volatile LONG g_inFilter = 0;
volatile LONG g_heartbeat = 0;
uintptr_t g_exeBase = 0, g_exeEnd = 0, g_selfBase = 0, g_selfEnd = 0;
DWORD g_mainThreadId = 0;
unsigned g_hangSeconds = 15;

// coop\crash.dmp, once per run: a stack alone does not say which object was dead (a pure virtual call: a freed task)
using MiniDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                 PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
MiniDumpFn g_miniDump = nullptr;  // loaded at install: a hang may hold the loader lock
std::wstring g_dumpPath;
volatile LONG g_dumped = 0;

void WriteDump(EXCEPTION_POINTERS* ep) {
    if (!g_miniDump || InterlockedExchange(&g_dumped, 1)) return;
    HANDLE f = CreateFileW(g_dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION mei{GetCurrentThreadId(), ep, FALSE};
    g_miniDump(GetCurrentProcess(), GetCurrentProcessId(), f, (MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory),
               ep ? &mei : nullptr, nullptr, nullptr);
    CloseHandle(f);
}

bool DescribeAddress(uintptr_t addr, char* out, size_t outSize) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)addr, &mod) ||
        !mod) {
        snprintf(out, outSize, "%016llX", (unsigned long long)addr);
        return false;
    }
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(mod, path, MAX_PATH);
    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    std::string n = WideToUtf8(name);
    snprintf(out, outSize, "%016llX (%s+%llX)", (unsigned long long)addr, n.c_str(), (unsigned long long)(addr - (uintptr_t)mod));
    return true;
}

bool IsExecutable(uintptr_t addr) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((void*)addr, &mbi, sizeof(mbi))) return false;
    DWORD p = mbi.Protect & 0xFF;
    return mbi.State == MEM_COMMIT &&
           (p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY);
}

// Writes return-address-looking values of a stack (from its top at rsp).
void WriteStack(FILE* f, const uint8_t* stack, size_t size) {
    int found = 0;
    for (size_t a = 0; a + 8 <= size && found < 40; a += 8) {
        uintptr_t v = *(const uintptr_t*)(stack + a);
        if (v < 0x10000 || !IsExecutable(v)) continue;
        char d[160];
        DescribeAddress(v, d, sizeof(d));
        fprintf(f, "  [rsp+%03X] %s\r\n", (unsigned)a, d);
        ++found;
    }
}

void ModuleRange(HMODULE mod, uintptr_t& base, uintptr_t& end) {
    MODULEINFO mi{};
    if (mod && GetModuleInformation(GetCurrentProcess(), mod, &mi, sizeof(mi)))
        base = (uintptr_t)mi.lpBaseOfDll, end = base + mi.SizeOfImage;
}

void WriteReport(EXCEPTION_POINTERS* ep, bool firstChance) {
    if (InterlockedIncrement(firstChance ? &g_firstChanceReports : &g_unhandledReports) > (firstChance ? 6 : 2)) return;
    FILE* f = _wfopen(g_crashPath.c_str(), L"ab");
    if (!f) return;
    auto* er = ep->ExceptionRecord;
    auto* ctx = ep->ContextRecord;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char where[160];
    DescribeAddress((uintptr_t)er->ExceptionAddress, where, sizeof(where));
    fprintf(f, "\r\n==== %s %s - %04d-%02d-%02d %02d:%02d:%02d - %s ====\r\n", COOP_NAME, COOP_VERSION_STR, st.wYear,
            st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, firstChance ? "first-chance" : "UNHANDLED");
    fprintf(f, "Exception %08X at %s\r\n", (unsigned)er->ExceptionCode, where);
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        fprintf(f, "  %s address %016llX\r\n", er->ExceptionInformation[0] ? "write to" : "read from",
                (unsigned long long)er->ExceptionInformation[1]);
    fprintf(f, "RAX=%016llX RBX=%016llX RCX=%016llX RDX=%016llX\r\nRSI=%016llX RDI=%016llX RBP=%016llX RSP=%016llX\r\n",
            (unsigned long long)ctx->Rax, (unsigned long long)ctx->Rbx, (unsigned long long)ctx->Rcx,
            (unsigned long long)ctx->Rdx, (unsigned long long)ctx->Rsi, (unsigned long long)ctx->Rdi,
            (unsigned long long)ctx->Rbp, (unsigned long long)ctx->Rsp);
    fprintf(f, "R8=%016llX R9=%016llX R10=%016llX R11=%016llX\r\nR12=%016llX R13=%016llX R14=%016llX R15=%016llX\r\n",
            (unsigned long long)ctx->R8, (unsigned long long)ctx->R9, (unsigned long long)ctx->R10,
            (unsigned long long)ctx->R11, (unsigned long long)ctx->R12, (unsigned long long)ctx->R13,
            (unsigned long long)ctx->R14, (unsigned long long)ctx->R15);
    fprintf(f, "RIP=%016llX EFL=%08X\r\n", (unsigned long long)ctx->Rip, (unsigned)ctx->EFlags);
    fprintf(f, "Probable call stack (return addresses on the stack):\r\n");
    // the handler runs on the faulting thread: its stack ends at NT_TIB::StackBase
    uintptr_t stackBase = (uintptr_t)((NT_TIB*)NtCurrentTeb())->StackBase;
    uintptr_t to = std::min<uintptr_t>(stackBase, (uintptr_t)ctx->Rsp + 4096);
    WriteStack(f, (const uint8_t*)ctx->Rsp, to - ctx->Rsp);
    fclose(f);
    LOGE("Exception %08X at %s (%s) - see crash.log", (unsigned)er->ExceptionCode, where,
         firstChance ? "first-chance" : "unhandled");
}

LONG WINAPI VectoredHandler(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    // the game's and ours only: drivers and plugins take and handle their own (IsBadReadPtr), the reports ran out on them
    uintptr_t at = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    bool ours = (at >= g_exeBase && at < g_exeEnd) || (at >= g_selfBase && at < g_selfEnd);
    if (ours && (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                 code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_PRIV_INSTRUCTION || code == STATUS_HEAP_CORRUPTION)) {
        WriteReport(ep, true);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* ep) {
    // a plugin's filter put over ours may call ours as its previous one (ReclaimCrashFilter): no loop
    if (InterlockedExchange(&g_inFilter, 1)) return EXCEPTION_CONTINUE_SEARCH;
    WriteReport(ep, false);
    WriteDump(ep);
    LONG r = g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
    // nobody took it: Windows Error Reporting comes next, and its window may never show for a fullscreen game. The game
    // was gone while its process stayed, with the server it started still on the port (the next game connected to that
    // old server: "wrong password"). The report is written: the process ends here.
    if (r == EXCEPTION_CONTINUE_SEARCH) TerminateProcess(GetCurrentProcess(), ep->ExceptionRecord->ExceptionCode);
    return r;
}

// UE's pure-virtual handler (VCRUNTIME140 _purecall -> the UCRT handler) shows its fatal error box and exits: no exception,
// so neither filter saw it, and the box closed within the hang detector's 15 s left no dump. Ours writes the report and the
// dump on the calling thread, then UE's runs as before.
_purecall_handler g_prevPurecall = nullptr;
void __cdecl PureCallHandler() {
    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    EXCEPTION_RECORD er{};
    er.ExceptionCode = 0xE0505643;  // ours: "pure virtual call"
    er.ExceptionAddress = (void*)ctx.Rip;
    EXCEPTION_POINTERS ep{&er, &ctx};
    WriteReport(&ep, false);
    WriteDump(&ep);
    if (g_prevPurecall) g_prevPurecall();
}

void DumpThread(DWORD tid, const char* why) {
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!th) return;
    // Only the registers and a copy of the stack while it stands: it may hold the heap's, the CRT's or the loader's lock
    // (a long load is where this trips), and the file and module calls below waited for it forever.
    static uint8_t stack[8192];
    size_t size = 0;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    SuspendThread(th);
    bool got = GetThreadContext(th, &ctx) != 0;
    MEMORY_BASIC_INFORMATION mbi{};
    if (got && VirtualQuery((void*)ctx.Rsp, &mbi, sizeof(mbi))) {
        size = std::min<uintptr_t>((uintptr_t)mbi.BaseAddress + mbi.RegionSize - ctx.Rsp, sizeof(stack));
        memcpy(stack, (void*)ctx.Rsp, size);
    }
    ResumeThread(th);
    CloseHandle(th);
    if (!got) return;
    char where[160];
    DescribeAddress(ctx.Rip, where, sizeof(where));
    if (FILE* f = _wfopen(g_crashPath.c_str(), L"ab")) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(f, "\r\n==== %s - %02d:%02d:%02d - main thread %s ====\r\nRIP %s RSP=%016llX RBP=%016llX\r\n", COOP_NAME,
                st.wHour, st.wMinute, st.wSecond, why, where, (unsigned long long)ctx.Rsp, (unsigned long long)ctx.Rbp);
        WriteStack(f, stack, size);
        fclose(f);
    }
    LOGE("Main thread %s at %s - stack written to crash.log", why, where);
}

DWORD WINAPI HangThread(void*) {
    LONG last = g_heartbeat;
    unsigned still = 0;
    bool reported = false;
    for (;;) {
        Sleep(1000);
        LONG now = g_heartbeat;
        if (now != last) {
            last = now;
            still = 0;
            reported = false;
            continue;
        }
        if (++still >= g_hangSeconds && !reported) {
            reported = true;
            HWND window = (HWND)game::GameWindow();
            DumpThread(g_mainThreadId, window && IsIconic(window) ? "not responding (its window minimized)" : "not responding");
            WriteDump(nullptr);  // all threads: the game's fatal error box (a pure virtual call) waits here
        }
    }
}
}  // namespace

void Heartbeat() { InterlockedIncrement(&g_heartbeat); }

void StartHangDetector(unsigned seconds) {
    g_hangSeconds = seconds;
    g_mainThreadId = GetCurrentThreadId();
    CreateThread(nullptr, 0, HangThread, nullptr, 0, nullptr);
}

void InstallCrashHandler(const std::wstring& coopDir) {
    g_crashPath = coopDir + L"crash.log";
    g_dumpPath = coopDir + L"crash.dmp";
    if (HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll")) g_miniDump = (MiniDumpFn)GetProcAddress(dbghelp, "MiniDumpWriteDump");
    ModuleRange(GetModuleHandleW(nullptr), g_exeBase, g_exeEnd);
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)&InstallCrashHandler, &self);
    ModuleRange(self, g_selfBase, g_selfEnd);
    AddVectoredExceptionHandler(0, VectoredHandler);
    g_prevFilter = SetUnhandledExceptionFilter(UnhandledFilter);
}

void ReclaimCrashFilter() {
    // after UE's init set its own (the first frame): one UCRT, shared with the game
    if (_purecall_handler p = _set_purecall_handler(PureCallHandler); p != PureCallHandler) g_prevPurecall = p;
    LPTOP_LEVEL_EXCEPTION_FILTER prev = SetUnhandledExceptionFilter(UnhandledFilter);
    if (prev == UnhandledFilter) return;
    g_prevFilter = prev;  // theirs runs after ours
    LOGI("A plugin loaded later had taken the crash filter: coop's runs first again");
}

}  // namespace coop
