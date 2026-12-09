// Sampling profiler for a running Windows process (any recompiled game).
//
//   sample_profiler.exe PID SECONDS [INTERVAL_MS] [TOP]
//
// Every INTERVAL_MS each thread of the process is suspended, its stack is walked
// (StackWalk64 with the x64 unwind data of the modules) and resumed. For each thread
// that was busy (leaf not a kernel wait) it prints the functions found most often at
// the leaf (exclusive) and anywhere in the stack (inclusive), with symbols from the
// modules' PDBs (GameAssembly.pdb next to the DLL). Read-only towards the target:
// nothing is written into it.
// Build: cl /nologo /O2 /EHsc /std:c++17 sample_profiler.cpp dbghelp.lib
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <dbghelp.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

struct ThreadStats {
    int samples = 0, busy = 0;
    std::unordered_map<DWORD64, int> leaf, incl;
};

static HANDLE g_proc;

static std::string Name(DWORD64 a) {
    static std::unordered_map<DWORD64, std::string> cache;
    auto it = cache.find(a);
    if (it != cache.end()) return it->second;
    char buf[sizeof(SYMBOL_INFO) + 512] = {};
    auto* s = reinterpret_cast<SYMBOL_INFO*>(buf);
    s->SizeOfStruct = sizeof(SYMBOL_INFO);
    s->MaxNameLen = 511;
    DWORD64 disp = 0;
    IMAGEHLP_MODULE64 m = {sizeof(m)};
    std::string mod = SymGetModuleInfo64(g_proc, a, &m) ? m.ModuleName : "?";
    std::string r;
    if (SymFromAddr(g_proc, a, &disp, s)) r = mod + "!" + s->Name;
    else {
        char t[64];
        snprintf(t, sizeof t, "+0x%llx", (unsigned long long)(a - m.BaseOfImage));
        r = mod + t;
    }
    return cache[a] = r;
}

// function start for grouping (symbol address), or the address itself
static DWORD64 FuncKey(DWORD64 a) {
    static std::unordered_map<DWORD64, DWORD64> cache;
    auto it = cache.find(a);
    if (it != cache.end()) return it->second;
    char buf[sizeof(SYMBOL_INFO) + 256] = {};
    auto* s = reinterpret_cast<SYMBOL_INFO*>(buf);
    s->SizeOfStruct = sizeof(SYMBOL_INFO);
    s->MaxNameLen = 255;
    DWORD64 disp = 0;
    DWORD64 k = SymFromAddr(g_proc, a, &disp, s) ? s->Address : a;
    return cache[a] = k;
}

static bool IsWait(const std::string& n) {
    // matched without the Nt/Zw prefix (the same system call shows under either name)
    static const char* waits[] = {"WaitFor", "DelayExecution", "RemoveIoCompletion", "UserMsgWaitFor",
                                  "UserGetMessage", "SignalAndWait", "ReplyWaitReceivePort",
                                  "AlpcSendWaitReceivePort", "GdiDdDDIWaitForSynchronizationObject",
                                  "FsControlFile", "DeviceIoControlFile"};
    for (auto* w : waits)
        if (n.find(w) != std::string::npos) return true;
    return false;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: sample_profiler PID SECONDS [INTERVAL_MS] [TOP]\n");
        return 2;
    }
    DWORD pid = strtoul(argv[1], nullptr, 10);
    int seconds = atoi(argv[2]);
    int interval = argc > 3 ? atoi(argv[3]) : 5;
    int top = argc > 4 ? atoi(argv[4]) : 25;
    g_proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!g_proc) {
        fprintf(stderr, "OpenProcess failed: %lu\n", GetLastError());
        return 1;
    }
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES * 0);
    if (!SymInitialize(g_proc, nullptr, TRUE)) {
        fprintf(stderr, "SymInitialize failed: %lu\n", GetLastError());
        return 1;
    }
    std::map<DWORD, ThreadStats> stats;
    DWORD64 end = GetTickCount64() + seconds * 1000ull;
    int rounds = 0;
    while (GetTickCount64() < end) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te = {sizeof(te)};
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
            if (te.th32OwnerProcessID != pid) continue;
            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!th) continue;
            if (SuspendThread(th) == (DWORD)-1) {
                CloseHandle(th);
                continue;
            }
            CONTEXT ctx = {};
            ctx.ContextFlags = CONTEXT_FULL;
            std::vector<DWORD64> frames;
            if (GetThreadContext(th, &ctx)) {
                STACKFRAME64 f = {};
                f.AddrPC.Offset = ctx.Rip;
                f.AddrPC.Mode = AddrModeFlat;
                f.AddrStack.Offset = ctx.Rsp;
                f.AddrStack.Mode = AddrModeFlat;
                f.AddrFrame.Offset = ctx.Rbp;
                f.AddrFrame.Mode = AddrModeFlat;
                for (int i = 0; i < 64; i++) {
                    if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, g_proc, th, &f, &ctx, nullptr, SymFunctionTableAccess64,
                                     SymGetModuleBase64, nullptr) || !f.AddrPC.Offset)
                        break;
                    frames.push_back(f.AddrPC.Offset);
                }
            }
            ResumeThread(th);
            CloseHandle(th);
            auto& st = stats[te.th32ThreadID];
            st.samples++;
            if (frames.empty()) continue;
            if (IsWait(Name(frames[0]))) continue;
            st.busy++;
            st.leaf[FuncKey(frames[0])]++;
            std::set<DWORD64> seen;
            for (auto a : frames) {
                DWORD64 k = FuncKey(a);
                if (seen.insert(k).second) st.incl[k]++;
            }
        }
        CloseHandle(snap);
        rounds++;
        Sleep(interval);
    }
    printf("%d rounds, %zu threads\n", rounds, stats.size());
    std::vector<std::pair<DWORD, ThreadStats*>> order;
    for (auto& [id, st] : stats)
        if (st.busy * 100 >= rounds) order.push_back({id, &st});  // busy >= 1% of the time
    std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.second->busy > b.second->busy; });
    for (auto& [id, st] : order) {
        printf("\n=== thread %lu: busy %d of %d samples (%.0f%%)\n", id, st->busy, st->samples, 100.0 * st->busy / st->samples);
        for (auto* tbl : {&st->leaf, &st->incl}) {
            printf("  -- %s\n", tbl == &st->leaf ? "exclusive (leaf)" : "inclusive (anywhere in stack)");
            std::vector<std::pair<int, DWORD64>> v;
            for (auto& [k, n] : *tbl) v.push_back({n, k});
            std::sort(v.rbegin(), v.rend());
            for (int i = 0; i < (int)v.size() && i < top; i++)
                printf("  %5.1f%%  %s\n", 100.0 * v[i].first / st->busy, Name(v[i].second).c_str());
        }
    }
    return 0;
}
