// Translator differential test (UnityRecomp): runs every case of casos.cpp
// through the translated DLL (ARM64 -> C++ -> x64, exports dt_*) and through
// the same source compiled natively for x64 (ref_*), with the same inputs,
// and compares the results bit for bit.
//
//   tradutor_teste.exe DIR_DA_DLL [--json OUT.json]
//
// DIR_DA_DLL holds durtradutor.dll and native\libdurtradutor.so. A case that
// faults (unimplemented instruction, access violation...) is caught with SEH,
// reported, and the remaining cases keep running. Exit code: number of
// failing cases (0 = all equal).
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef uint64_t u64;
typedef u64 (*FnU)(u64, u64, u64);
typedef double (*FnD)(double, double);
typedef float (*FnF)(float, float);
typedef u64 (*FnDU)(double, double);
typedef u64 (*FnM)(u64, double, u64, float);

#define DECL_U(n) extern "C" u64 ref_##n(u64, u64, u64);
#define DECL_D(n) extern "C" double ref_##n(double, double);
#define DECL_F(n) extern "C" float ref_##n(float, float);
#define DECL_DU(n) extern "C" u64 ref_##n(double, double);
#define DECL_M(n) extern "C" u64 ref_##n(u64, double, u64, float);

#define CASES_U(X) X(add_sub) X(mul_hi) X(div_mod) X(shifts) X(bits) X(bitfields) X(compare_select) X(overflow) \
    X(narrow_widen) X(structs) X(stack_args) X(jump_table) X(recursion) X(indirect) X(virtual_calls) X(memory) \
    X(strings) X(atomics) X(exceptions) X(vector_loops) \
    X(int128) X(hashing) X(sorting) X(varargs) X(state_machine) X(matrix_f32) X(unaligned) X(std_containers)
#define CASES_D(X) X(fp_arith) X(fp_fma) X(fp_round)
#define CASES_F(X) X(fp_float)
#define CASES_DU(X) X(fp_convert) X(fp_compare)
#define CASES_M(X) X(mixed_args)

CASES_U(DECL_U)
CASES_D(DECL_D)
CASES_F(DECL_F)
CASES_DU(DECL_DU)
CASES_M(DECL_M)

enum Kind { U, D, F, DU, M };
struct Case { const char* name; Kind kind; void* ref; void* dut; int runs = 0, diffs = 0, faults = 0, nan_payload = 0; std::string first; };

static u64 g_rng = 0x9E3779B97F4A7C15ull;
static u64 Next() { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return g_rng; }
static u64 Bits(double d) { u64 b; memcpy(&b, &d, 8); return b; }
static uint32_t BitsF(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

static const u64 kIntEdges[] = { 0, 1, 2, 3, 7, 0xFF, 0x100, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x100000000ull,
                                 0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFEull,
                                 0x0123456789ABCDEFull, 0xDEADBEEFCAFEBABEull };
static const double kFpEdges[] = { 0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.5, -2.5, 3.0000000000000004, 1e-310, -1e-310,
                                   1e300, -1e300, 123456.789, -987654.321, 4503599627370496.5, INFINITY, -INFINITY, NAN,
                                   0.1, 1.0 / 3.0, 2147483647.5, -2147483648.5 };

// SEH wrappers: a fault inside a translated case must not end the run
static int CallU(FnU f, u64 a, u64 b, u64 c, u64* r) { __try { *r = f(a, b, c); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return (int)GetExceptionCode(); } }
static int CallD(FnD f, double a, double b, double* r) { __try { *r = f(a, b); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return (int)GetExceptionCode(); } }
static int CallF(FnF f, float a, float b, float* r) { __try { *r = f(a, b); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return (int)GetExceptionCode(); } }
static int CallDU(FnDU f, double a, double b, u64* r) { __try { *r = f(a, b); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return (int)GetExceptionCode(); } }
static int CallM(FnM f, u64 a, double b, u64 c, float d, u64* r) { __try { *r = f(a, b, c, d); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return (int)GetExceptionCode(); } }

static void Note(Case& k, const char* fmt, ...)
{
    if (!k.first.empty()) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    k.first = buf;
}

static bool SameFp(u64 x, u64 y, bool dbl, Case& k)
{
    if (x == y) return true;
    bool nx = dbl ? std::isnan(*(double*)&x) : std::isnan(*(float*)&x);
    bool ny = dbl ? std::isnan(*(double*)&y) : std::isnan(*(float*)&y);
    if (nx && ny) { k.nan_payload++; return true; }   // both NaN: payload/sign may differ (ARM default NaN)
    return false;
}

static void RunCase(Case& k, int randoms)
{
    const int nEdgeI = sizeof kIntEdges / sizeof *kIntEdges, nEdgeF = sizeof kFpEdges / sizeof *kFpEdges;
    std::vector<u64> ia;
    std::vector<double> fa;
    for (int i = 0; i < nEdgeI; ++i) ia.push_back(kIntEdges[i]);
    for (int i = 0; i < randoms; ++i) ia.push_back(Next() >> (Next() % 64));
    for (int i = 0; i < nEdgeF; ++i) fa.push_back(kFpEdges[i]);
    for (int i = 0; i < randoms; ++i) { u64 r = Next(); fa.push_back((double)(int64_t)(r >> 20) / (double)((r & 0xFFFF) + 1) * ((r & 1) ? 1e-3 : 1e3)); }

    for (size_t i = 0; i < ia.size(); ++i)
    {
        if (k.faults >= 3) return;                     // a faulting case is reported, not hammered
        u64 a = ia[i], b = ia[(i * 7 + 3) % ia.size()], c = ia[(i * 13 + 5) % ia.size()];
        double x = fa[i % fa.size()], y = fa[(i * 5 + 1) % fa.size()];
        u64 r1 = 0, r2 = 0;
        int e = 0;
        bool same = true, dbl = true, fp = false;
        switch (k.kind)
        {
        case U: r1 = ((FnU)k.ref)(a, b, c); e = CallU((FnU)k.dut, a, b, c, &r2); break;
        case DU: r1 = ((FnDU)k.ref)(x, y); e = CallDU((FnDU)k.dut, x, y, &r2); break;
        case M: r1 = ((FnM)k.ref)(a, x, c, (float)y); e = CallM((FnM)k.dut, a, x, c, (float)y, &r2); break;
        case D: { double d1 = ((FnD)k.ref)(x, y), d2 = 0; e = CallD((FnD)k.dut, x, y, &d2); r1 = Bits(d1); r2 = Bits(d2); fp = true; break; }
        case F: { float f1 = ((FnF)k.ref)((float)x, (float)y), f2 = 0; e = CallF((FnF)k.dut, (float)x, (float)y, &f2); r1 = BitsF(f1); r2 = BitsF(f2); fp = true; dbl = false; break; }
        }
        k.runs++;
        if (e)
        {
            k.faults++;
            Note(k, "excecao 0x%08X com a=%#llx b=%#llx c=%#llx x=%g y=%g", (unsigned)e, a, b, c, x, y);
            continue;
        }
        same = fp ? SameFp(r1, r2, dbl, k) : r1 == r2;
        if (!same)
        {
            k.diffs++;
            Note(k, "esperado %#llx, traduzido %#llx (a=%#llx b=%#llx c=%#llx x=%.17g y=%.17g)", r1, r2, a, b, c, x, y);
        }
    }
}

int main(int argc, char** argv)
{
    if (argc < 2) { printf("uso: tradutor_teste DIR_DA_DLL [--json OUT.json] [--random N]\n"); return 100; }
    const char* json = nullptr;
    int randoms = 400;
    for (int i = 2; i + 1 < argc; ++i)
    {
        if (!strcmp(argv[i], "--json")) json = argv[i + 1];
        if (!strcmp(argv[i], "--random")) randoms = atoi(argv[i + 1]);
    }
    std::string dll = std::string(argv[1]) + "\\durtradutor.dll";
    HMODULE h = LoadLibraryA(dll.c_str());
    if (!h) { printf("FAIL: LoadLibrary %s (erro %lu)\n", dll.c_str(), GetLastError()); return 101; }

    std::vector<Case> cases;
#define ADD(n, kd) { Case c; c.name = #n; c.kind = kd; c.ref = (void*)&ref_##n; c.dut = (void*)GetProcAddress(h, "dt_" #n); cases.push_back(c); }
#define ADD_U(n) ADD(n, U)
#define ADD_D(n) ADD(n, D)
#define ADD_F(n) ADD(n, F)
#define ADD_DU(n) ADD(n, DU)
#define ADD_M(n) ADD(n, M)
    CASES_U(ADD_U) CASES_D(ADD_D) CASES_F(ADD_F) CASES_DU(ADD_DU) CASES_M(ADD_M)

    // --case NAME: child mode, runs one case and prints one machine-readable line
    const char* only = nullptr;
    for (int i = 2; i + 1 < argc; ++i)
        if (!strcmp(argv[i], "--case")) only = argv[i + 1];
    if (only)
    {
        for (auto& k : cases)
            if (!strcmp(k.name, only))
            {
                if (!k.dut) { k.faults = 1; k.first = "exportacao ausente na DLL traduzida"; }
                else RunCase(k, randoms);
                printf("@R %d %d %d %d %s\n", k.runs, k.diffs, k.faults, k.nan_payload, k.first.c_str());
                fflush(stdout);
                return 0;
            }
        return 102;
    }

    // parent: every case in its own process, so a fatal stop of the translated
    // runtime (an instruction without translation ends the process) is reported
    // for that case and the others still run
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, MAX_PATH);
    int failing = 0, total_runs = 0;
    for (auto& k : cases)
    {
        char cmd[2048];
        snprintf(cmd, sizeof cmd, "\"%s\" \"%s\" --case %s --random %d", self, argv[1], k.name, randoms);
        SECURITY_ATTRIBUTES sa = { sizeof sa, nullptr, TRUE };
        HANDLE rd, wr;
        CreatePipe(&rd, &wr, &sa, 0);
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOA si = { sizeof si };
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = wr;
        si.hStdError = wr;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        PROCESS_INFORMATION pi;
        std::string out;
        DWORD code = 999;
        if (CreateProcessA(nullptr, cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        {
            CloseHandle(wr);
            char buf[4096];
            DWORD n;
            while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n)
                out.append(buf, n);
            WaitForSingleObject(pi.hProcess, 60000);
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
        else
            CloseHandle(wr);
        CloseHandle(rd);
        size_t at = out.find("@R ");
        if (at != std::string::npos)
        {
            char first[1024] = "";
            sscanf(out.c_str() + at, "@R %d %d %d %d %1023[^\r\n]", &k.runs, &k.diffs, &k.faults, &k.nan_payload, first);
            k.first = first;
        }
        else
        {
            // the child stopped before reporting: keep the runtime's last line (FATAL ...)
            k.faults = 1;
            std::string last;
            size_t p = out.rfind("FATAL");
            last = p != std::string::npos ? out.substr(p, out.find_first_of("\r\n", p) - p) : out.substr(out.size() > 300 ? out.size() - 300 : 0);
            char b2[64];
            snprintf(b2, sizeof b2, "processo terminou (0x%08lX): ", code);
            k.first = b2 + last;
        }
        total_runs += k.runs;
        bool ok = !k.faults && !k.diffs;
        failing += !ok;
        printf("%-5s %-16s %5d execucoes", ok ? "PASS" : "FAIL", k.name, k.runs);
        if (k.diffs) printf(", %d diferencas", k.diffs);
        if (k.faults) printf(", %d falhas", k.faults);
        if (k.nan_payload) printf(" (NaN com payload/sinal diferente: %d)", k.nan_payload);
        if (!k.first.empty()) printf("\n      primeira: %s", k.first.c_str());
        printf("\n");
    }
    printf("\n%d casos, %d execucoes, %d PASS, %d FAIL\n", (int)cases.size(), total_runs, (int)cases.size() - failing, failing);

    if (json)
    {
        FILE* f = fopen(json, "w");
        if (f)
        {
            fprintf(f, "{\n \"casos\": %d, \"execucoes\": %d, \"pass\": %d, \"fail\": %d,\n \"resultados\": [\n",
                    (int)cases.size(), total_runs, (int)cases.size() - failing, failing);
            for (size_t i = 0; i < cases.size(); ++i)
            {
                auto& k = cases[i];
                std::string first;
                for (char ch : k.first) { if (ch == '"' || ch == '\\') first += '\\'; first += ch; }
                fprintf(f, "  {\"caso\": \"%s\", \"status\": \"%s\", \"execucoes\": %d, \"diferencas\": %d, \"falhas\": %d, \"nan_payload\": %d, \"primeira\": \"%s\"}%s\n",
                        k.name, (!k.faults && !k.diffs) ? "PASS" : "FAIL", k.runs, k.diffs, k.faults, k.nan_payload, first.c_str(),
                        i + 1 < cases.size() ? "," : "");
            }
            fprintf(f, " ]\n}\n");
            fclose(f);
        }
    }
    return failing;
}
