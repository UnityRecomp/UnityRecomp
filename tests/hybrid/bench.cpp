// Hybrid tier benchmark (UnityRecomp, phase 4): times the translator's test cases
// (tests/translator/casos.cpp) through the module DLL of the current mode
// (UNITYRECOMP_HYBRID unset = static translation, dyn = Unicorn, fallback = mixed
// build) and through the same source compiled natively for x64 (ref_*).
//
//   hibrido_bench.exe DIR_DA_DLL [--ms N] [--json OUT]
//
// Each case: a fixed set of inputs, calls repeated until N ms elapse, result
// checksum compared with the native reference (a mismatch is reported).
#include <chrono>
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

#define CASES(X) X(add_sub) X(bits) X(jump_table) X(recursion) X(indirect) X(virtual_calls) X(memory) X(strings) \
    X(atomics) X(vector_loops) X(int128) X(hashing) X(sorting) X(state_machine) X(matrix_f32) X(std_containers)
#define DECL(n) extern "C" u64 ref_##n(u64, u64, u64);
CASES(DECL)

struct Case { const char* name; FnU ref; FnU dut = nullptr; };

static double Measure(FnU f, const u64 (*in)[3], int nin, int ms, u64& sum, u64& calls)
{
    sum = 0;
    calls = 0;
    auto t0 = std::chrono::steady_clock::now();
    auto end = t0 + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end)
    {
        for (int i = 0; i < nin; i++)
            sum = sum * 31 + f(in[i][0], in[i][1], in[i][2]);
        calls += u64(nin);
    }
    double ns = double(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    return ns / double(calls);
}

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        fprintf(stderr, "uso: hibrido_bench DIR_DA_DLL [--ms N] [--json OUT]\n");
        return 2;
    }
    int ms = 300;
    const char* json = nullptr;
    for (int i = 2; i < argc; i++)
    {
        if (!strcmp(argv[i], "--ms") && i + 1 < argc)
            ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--json") && i + 1 < argc)
            json = argv[++i];
    }
    std::string dll = std::string(argv[1]) + "\\durtradutor.dll";
    HMODULE h = LoadLibraryA(dll.c_str());
    if (!h)
    {
        fprintf(stderr, "não carregou %s (%lu)\n", dll.c_str(), GetLastError());
        return 2;
    }
    std::vector<Case> cases;
#define ADD(n) cases.push_back({ #n, &ref_##n, reinterpret_cast<FnU>(GetProcAddress(h, "dt_" #n)) });
    CASES(ADD)
    static const u64 in[8][3] = { { 1, 2, 3 }, { 7, 100, 5 }, { 0xFFFF, 3, 9 }, { 123456789, 987654321, 17 },
                                  { 42, 0, 1 }, { 0x7FFFFFFF, 65, 2 }, { 9, 9, 9 }, { 300, 12, 77 } };
    FILE* out = json ? fopen(json, "w") : nullptr;
    if (out)
        fprintf(out, "{\"modo\": \"%s\", \"casos\": [\n", getenv("UNITYRECOMP_HYBRID") ? getenv("UNITYRECOMP_HYBRID") : "estatico");
    int bad = 0;
    for (size_t k = 0; k < cases.size(); k++)
    {
        Case& c = cases[k];
        if (!c.dut)
        {
            printf("%-16s (sem export)\n", c.name);
            continue;
        }
        u64 sr, sd, nr, nd;
        double tr = Measure(c.ref, in, 8, ms, sr, nr);
        double td = Measure(c.dut, in, 8, ms, sd, nd);
        // checksums over different call counts: compare one round of 8 calls
        u64 a = 0, b = 0;
        for (int i = 0; i < 8; i++)
        {
            a = a * 31 + c.ref(in[i][0], in[i][1], in[i][2]);
            b = b * 31 + c.dut(in[i][0], in[i][1], in[i][2]);
        }
        bool ok = a == b;
        bad += !ok;
        printf("%-16s x64 %10.1f ns   modulo %12.1f ns   %7.1fx   %s\n", c.name, tr, td, td / tr, ok ? "igual" : "DIFERENTE");
        if (out)
            fprintf(out, "  {\"caso\": \"%s\", \"ns_x64\": %.2f, \"ns_modulo\": %.2f, \"razao\": %.2f, \"igual\": %s}%s\n", c.name, tr,
                    td, td / tr, ok ? "true" : "false", k + 1 < cases.size() ? "," : "");
    }
    if (out)
    {
        fprintf(out, "], \"diferentes\": %d}\n", bad);
        fclose(out);
    }
    return bad;
}
