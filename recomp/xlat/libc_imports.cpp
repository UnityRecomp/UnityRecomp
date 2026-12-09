// libc / C++ runtime / exported-API functions that translated code calls
// through the game image's PLT, bound by name to the host's equivalents.
// PLT entries with no binding here get a stub that reports the name and
// aborts (POSIX sockets, for instance, are not mapped).
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>
#include <new>
#include <string>
#include <unordered_set>

#include "il2cpp-config.h"
#include "il2cpp-api.h"
#if __has_include("mono/MonoPosixHelper.h")
#include "mono/MonoPosixHelper.h"
#else  // Unity 2018
#include "externals/MonoPosixHelper.h"
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>

#include "elf_image.h"
#include "host_path.h"
#include "native_adapter.h"
#include "recomp_log.h"

namespace
{
    using recomp::Ctx;
    using namespace recomp::native;

    thread_local int t_errno;
    int* GuestErrno() { return &t_errno; }

    void* OperatorNew(size_t n) { return ::operator new(n); }
    void OperatorDelete(void* p) { ::operator delete(p); }

    double Sin(double x) { return std::sin(x); }
    double Cos(double x) { return std::cos(x); }
    double Tan(double x) { return std::tan(x); }
    double Acos(double x) { return std::acos(x); }
    double Atan(double x) { return std::atan(x); }
    double Atan2(double y, double x) { return std::atan2(y, x); }
    double Exp(double x) { return std::exp(x); }
    double Log_(double x) { return std::log(x); }
    double Log10(double x) { return std::log10(x); }
    double Pow(double x, double y) { return std::pow(x, y); }
    double Fmod(double x, double y) { return std::fmod(x, y); }
    double Sqrt(double x) { return std::sqrt(x); }
    double Modf(double x, double* i) { return std::modf(x, i); }
    float Sinf(float x) { return std::sin(x); }
    float Cosf(float x) { return std::cos(x); }
    float Tanf(float x) { return std::tan(x); }
    float Atanf(float x) { return std::atan(x); }
    float Atan2f(float y, float x) { return std::atan2(y, x); }
    float Expf(float x) { return std::exp(x); }
    float Exp2f(float x) { return std::exp2(x); }
    float Log10f(float x) { return std::log10(x); }
    float Powf(float x, float y) { return std::pow(x, y); }
    float Fmodf(float x, float y) { return std::fmod(x, y); }
    float Sqrtf(float x) { return std::sqrt(x); }
    // more pure libm (bionic signatures; int is 32-bit on both sides)
    double Asin(double x) { return std::asin(x); }
    double Sinh(double x) { return std::sinh(x); }
    double Cosh(double x) { return std::cosh(x); }
    double Tanh(double x) { return std::tanh(x); }
    double Log2(double x) { return std::log2(x); }
    double Logb(double x) { return std::logb(x); }
    double Hypot(double x, double y) { return std::hypot(x, y); }
    double Scalbn(double x, int32_t e) { return std::scalbn(x, e); }
    void Sincos(double x, double* s, double* c) { *s = std::sin(x); *c = std::cos(x); }
    float Acosf(float x) { return std::acos(x); }
    float Asinf(float x) { return std::asin(x); }
    float Logf(float x) { return std::log(x); }
    float Ldexpf(float x, int32_t e) { return std::ldexp(x, e); }
    void Sincosf(float x, float* s, float* c) { *s = std::sin(x); *c = std::cos(x); }
    void* Memcpy(void* d, const void* s, size_t n) { return memcpy(d, s, n); }
    void* Memmove(void* d, const void* s, size_t n) { return memmove(d, s, n); }
    void* MemmoveChecked(void* d, const void* s, size_t n, size_t destinationSize)
    {
        if (n > destinationSize)
        {
            recomp::Log("FATAL: Android __memmove_chk would write %zu bytes into %zu bytes", n, destinationSize);
            std::abort();
        }
        return memmove(d, s, n);
    }
    void* Memset(void* d, int v, size_t n) { return memset(d, v, n); }
    size_t Strlen(const char* s) { return strlen(s); }
    char* Strcpy(char* d, const char* s) { return strcpy(d, s); }
    const char* Strchr(const char* s, int c) { return strchr(s, c); }
    const char* Strrchr(const char* s, int c) { return strrchr(s, c); }
    const char* Strstr(const char* s, const char* needle) { return strstr(s, needle); }
    int32_t Strcmp(const char* a, const char* b) { return strcmp(a, b); }
    int32_t Strncmp(const char* a, const char* b, size_t n) { return strncmp(a, b, n); }
    int32_t Memcmp(const void* a, const void* b, size_t n) { return memcmp(a, b, n); }
    const void* Memchr(const void* s, int32_t c, size_t n) { return memchr(s, c, n); }
    // the "C" locale classification of bionic (ASCII letters only)
    int32_t Isalpha(int32_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
    // long is 64-bit on Android
    int64_t Strtol(const char* s, char** end, int32_t base) { return strtoll(s, end, base); }
    double Strtod(const char* s, char** end) { return strtod(s, end); }
    size_t Strlcpy(char* d, const char* s, size_t n)
    {
        const size_t length = strlen(s);
        if (n)
        {
            const size_t copied = length < n ? length : n - 1;
            memcpy(d, s, copied);
            d[copied] = '\0';
        }
        return length;
    }
    const uint32_t* Wmemchr(const uint32_t* s, uint32_t c, size_t n)
    {
        // Android ARM64 wchar_t is 32-bit.
        for (size_t i = 0; i < n; ++i)
            if (s[i] == c)
                return s + i;
        return nullptr;
    }

    // Itanium C++ ABI guards of function-local statics in translated code
    // (64-bit guard, first byte != 0 once initialised), like libc++abi: one
    // global recursive lock held while an initialiser runs.
    std::recursive_mutex& GuardLock()
    {
        static std::recursive_mutex m;
        return m;
    }
    int32_t GuardAcquire(uint64_t* guard)
    {
        auto* done = reinterpret_cast<volatile uint8_t*>(guard);
        if (*done)
            return 0;
        GuardLock().lock();
        if (*done)
        {
            GuardLock().unlock();
            return 0;
        }
        return 1;  // caller runs the initialiser, then release (or abort)
    }
    void GuardRelease(uint64_t* guard)
    {
        std::atomic_thread_fence(std::memory_order_release);
        *reinterpret_cast<volatile uint8_t*>(guard) = 1;
        GuardLock().unlock();
    }
    void GuardAbort(uint64_t*) { GuardLock().unlock(); }
    void* Malloc(size_t n) { return malloc(n); }
    void Free(void* p) { free(p); }

    // ---- stdio (FILE*) of native code compiled into the game -------------------------
    // Streams are the host CRT's; the game only sees them as opaque pointers. A FILE*
    // the host did not open (bionic's stdin/stdout/stderr, a stale pointer) is refused
    // with EBADF and logged instead of reaching the CRT. Paths follow host_path.h.
    // Linux /proc files have no Windows counterpart, except /proc/self/status, whose
    // memory lines are the process's real figures (GetProcessMemoryInfo): VmRSS is the
    // working set, VmHWM its peak. Fields Windows has no equivalent for are left out.
    std::mutex g_filesLock;
    std::unordered_set<FILE*> g_files;

    bool KnownFile(FILE* f)
    {
        std::lock_guard<std::mutex> g(g_filesLock);
        if (g_files.count(f))
            return true;
        static int reports = 0;
        if (reports++ < 10)
            recomp::Log("stdio: FILE* %p was not opened by the host (bionic stdio or a stale stream): EBADF", f);
        t_errno = EBADF;
        return false;
    }

    FILE* ProcSelfStatus()
    {
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof pmc;
        if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc))
            return nullptr;
        FILE* f = nullptr;
        if (tmpfile_s(&f) != 0 || !f)
            return nullptr;
        fprintf(f, "Pid:\t%lu\nVmHWM:\t%llu kB\nVmRSS:\t%llu kB\n", GetCurrentProcessId(),
                static_cast<unsigned long long>(pmc.PeakWorkingSetSize / 1024),
                static_cast<unsigned long long>(pmc.WorkingSetSize / 1024));
        rewind(f);
        return f;
    }

    FILE* Fopen(const char* path, const char* mode)
    {
        if (!path || !mode)
        {
            t_errno = EINVAL;
            return nullptr;
        }
        FILE* f = nullptr;
        if (strcmp(path, "/proc/self/status") == 0)
            f = ProcSelfStatus();
        else if (strncmp(path, "/proc/", 6) == 0 || strncmp(path, "/sys/", 5) == 0)
        {
            static int reports = 0;
            if (reports++ < 20)
                recomp::Log("stdio: fopen(\"%s\"): Linux kernel file, not present on the Windows host (ENOENT)", path);
            t_errno = ENOENT;
            return nullptr;
        }
        else
        {
            std::string m(mode);
            if (m.find('b') == std::string::npos)
                m += 'b';  // POSIX has no text mode: no newline translation
            if (fopen_s(&f, recomp::HostPath(path), m.c_str()) != 0)
                f = nullptr;
        }
        if (!f)
        {
            t_errno = errno ? errno : ENOENT;
            return nullptr;
        }
        std::lock_guard<std::mutex> g(g_filesLock);
        g_files.insert(f);
        return f;
    }
    int32_t Fclose(FILE* f)
    {
        if (!KnownFile(f))
            return EOF;
        {
            std::lock_guard<std::mutex> g(g_filesLock);
            g_files.erase(f);
        }
        return fclose(f);
    }
    char* Fgets(char* s, int32_t n, FILE* f) { return KnownFile(f) ? fgets(s, n, f) : nullptr; }
    int32_t Feof(FILE* f) { return KnownFile(f) ? feof(f) : 0; }
    size_t Fread(void* p, size_t size, size_t n, FILE* f) { return KnownFile(f) ? fread(p, size, n, f) : 0; }
    size_t Fwrite(const void* p, size_t size, size_t n, FILE* f) { return KnownFile(f) ? fwrite(p, size, n, f) : 0; }
    int32_t Fseek(FILE* f, int64_t off, int32_t whence) { return KnownFile(f) ? _fseeki64(f, off, whence) : -1; }  // long is 64-bit on Android
    int64_t Ftell(FILE* f) { return KnownFile(f) ? _ftelli64(f) : -1; }
    int32_t Fputc(int32_t c, FILE* f) { return KnownFile(f) ? fputc(c, f) : EOF; }
    int32_t Fflush(FILE* f) { return f == nullptr ? fflush(nullptr) : KnownFile(f) ? fflush(f) : EOF; }
    int32_t Ferror(FILE* f) { return KnownFile(f) ? ferror(f) : 1; }

    // bsearch(key, base, nmemb, size, compar): bionic's algorithm; compar is a
    // guest function pointer (e.g. CultureInfo's culture_name_locator), called
    // through the translated code like any indirect call of the image
    void Bsearch(Ctx& c)
    {
        const uint64_t key = c.x[0], compar = c.x[4], size = c.x[3], lr = c.x[30];
        uint64_t base = c.x[1];
        uint64_t found = 0;
        for (uint64_t lim = c.x[2]; lim != 0; lim >>= 1)
        {
            const uint64_t p = base + (lim >> 1) * size;
            c.x[0] = key;
            c.x[1] = p;
            c.x[30] = lr;
            recomp::CallIndirect(c, compar);
            const int32_t cmp = static_cast<int32_t>(c.x[0]);
            if (cmp == 0)
            {
                found = p;
                break;
            }
            if (cmp > 0)
            {
                base = p + size;
                lim--;
            }
        }
        c.x[30] = lr;
        c.x[0] = found;
    }

    struct Entry
    {
        const char* name;
        recomp::Function handler;
    };

    const Entry kTable[] = {
        { "memcpy", N<&Memcpy> }, { "memmove", N<&Memmove> }, { "memset", N<&Memset> },
        { "strlen", N<&Strlen> }, { "strcpy", N<&Strcpy> }, { "strchr", N<&Strchr> }, { "malloc", N<&Malloc> }, { "free", N<&Free> },
        { "strrchr", N<&Strrchr> }, { "strstr", N<&Strstr> }, { "strlcpy", N<&Strlcpy> }, { "wmemchr", N<&Wmemchr> },
        { "__memmove_chk", N<&MemmoveChecked> }, { "bsearch", &Bsearch },
        { "strcmp", N<&Strcmp> }, { "strncmp", N<&Strncmp> }, { "memcmp", N<&Memcmp> }, { "memchr", N<&Memchr> },
        { "isalpha", N<&Isalpha> }, { "strtol", N<&Strtol> }, { "strtod", N<&Strtod> },
        { "_Znwm", N<&OperatorNew> }, { "_Znam", N<&OperatorNew> }, { "_ZdlPv", N<&OperatorDelete> },
        { "_ZdaPv", N<&OperatorDelete> }, { "__errno", N<&GuestErrno> },
        { "__cxa_guard_acquire", N<&GuardAcquire> }, { "__cxa_guard_release", N<&GuardRelease> },
        { "__cxa_guard_abort", N<&GuardAbort> },
        { "fopen", N<&Fopen> }, { "fclose", N<&Fclose> }, { "fgets", N<&Fgets> }, { "feof", N<&Feof> },
        { "fread", N<&Fread> }, { "fwrite", N<&Fwrite> }, { "fseek", N<&Fseek> }, { "ftell", N<&Ftell> },
        { "ftello", N<&Ftell> }, { "fputc", N<&Fputc> },
        { "fflush", N<&Fflush> }, { "ferror", N<&Ferror> },
        { "sin", N<&Sin> }, { "cos", N<&Cos> }, { "tan", N<&Tan> }, { "acos", N<&Acos> }, { "atan", N<&Atan> },
        { "atan2", N<&Atan2> }, { "exp", N<&Exp> }, { "log", N<&Log_> }, { "log10", N<&Log10> }, { "pow", N<&Pow> },
        { "fmod", N<&Fmod> }, { "sqrt", N<&Sqrt> }, { "modf", N<&Modf> },
        { "asin", N<&Asin> }, { "sinh", N<&Sinh> }, { "cosh", N<&Cosh> }, { "tanh", N<&Tanh> },
        { "log2", N<&Log2> }, { "logb", N<&Logb> }, { "hypot", N<&Hypot> }, { "scalbn", N<&Scalbn> },
        { "sincos", N<&Sincos> }, { "acosf", N<&Acosf> }, { "asinf", N<&Asinf> }, { "logf", N<&Logf> }, { "ldexpf", N<&Ldexpf> },
        { "sincosf", N<&Sincosf> },
        { "sinf", N<&Sinf> }, { "cosf", N<&Cosf> }, { "tanf", N<&Tanf> }, { "atanf", N<&Atanf> },
        { "atan2f", N<&Atan2f> }, { "expf", N<&Expf> }, { "exp2f", N<&Exp2f> }, { "log10f", N<&Log10f> },
        { "powf", N<&Powf> }, { "fmodf", N<&Fmodf> }, { "sqrtf", N<&Sqrtf> },
        // exported IL2CPP API reached through the PLT: the native libil2cpp's
        { "il2cpp_class_from_il2cpp_type", N<&il2cpp_class_from_il2cpp_type> },
        { "il2cpp_method_get_object", N<&il2cpp_method_get_object> },
        { "il2cpp_object_new", N<&il2cpp_object_new> },
        { "il2cpp_string_new", N<&il2cpp_string_new> },
        { "il2cpp_class_from_type", N<&il2cpp_class_from_type> },
        { "il2cpp_raise_exception", N<&il2cpp_raise_exception> },
        // MonoPosixHelper (System.IO.Compression), exported by libil2cpp
        { "CreateZStream", N<&CreateZStream> }, { "CloseZStream", N<&CloseZStream> },
        { "ReadZStream", N<&ReadZStream> }, { "WriteZStream", N<&WriteZStream> }, { "Flush", N<&Flush> },
    };

    std::unordered_set<uint64_t> g_bound;

    void Unsupported(Ctx& c);
}

namespace recomp
{
    extern ElfImage* g_gameImage;
}

namespace
{
    void Unsupported(Ctx& c)
    {
        // which PLT entry: decode the `bl` before the return address
        uint64_t lr = c.x[30] - recomp::g_imageBase;
        const char* name = "?";
        uint32_t insn = 0;
        if (lr >= 4 && lr < recomp::g_imageSize)
        {
            memcpy(&insn, reinterpret_cast<void*>(recomp::g_imageBase + lr - 4), 4);
            if ((insn & 0xFC000000u) == 0x94000000u)  // BL imm26
            {
                int64_t off = int64_t(int32_t(insn << 6) >> 6) * 4;
                auto it = recomp::g_gameImage->PltNames().find(lr - 4 + off);
                if (it != recomp::g_gameImage->PltNames().end())
                    name = it->second.c_str();
            }
        }
        recomp::Log("FATAL: translated code called the unmapped import %s (guest lr 0x%llx)", name,
                    static_cast<unsigned long long>(lr));
        abort();
    }
}

namespace recomp
{
    extern ElfImage* g_gameImage;

    void RegisterLibcImports()
    {
        size_t bound = 0;
        for (const Entry& e : kTable)
        {
            if (uint64_t a = g_gameImage->PltEntry(e.name))
            {
                RegisterImport(a, e.handler);
                g_bound.insert(a);
                bound++;
            }
        }
        std::string missing;
        size_t local = 0;
        for (const auto& [addr, name] : g_gameImage->PltNames())
        {
            if (g_bound.count(addr) || name.rfind("__cxa_", 0) == 0 || name == "_Unwind_Resume" || name == "_ZSt9terminatev")
                continue;
            // already bound by the generated glue (tools/gen_runtime_imports.py)
            if (RegisteredImport(addr))
                continue;
            // R_AARCH64_RELATIVE in .rela.plt (Unity 2018): the entry calls the
            // image's own function at the addend -- its translation, or the
            // binding that function already has
            if (name.rfind("$relative:0x", 0) == 0)
            {
                uint64_t target = strtoull(name.c_str() + 12, nullptr, 16);
                Function f = FindFunction(target);
                if (!f)
                    f = RegisteredImport(target);
                if (f)
                {
                    RegisterImport(addr, f);
                    g_bound.insert(addr);
                    local++;
                    continue;
                }
            }
            // a symbol the image defines itself (statically linked libc++ with
            // default visibility): the Android linker resolves the PLT entry to
            // that definition, so it runs the definition's translation
            if (uint64_t def = g_gameImage->Symbol(name))
                if (Function f = FindFunction(def))
                {
                    RegisterImport(addr, f);
                    g_bound.insert(addr);
                    local++;
                    continue;
                }
            RegisterImport(addr, Unsupported);
            missing += " " + name;
        }
        Log("PLT imports bound: %zu natively, %zu to the image's own (translated) definitions; unmapped (abort if called):%s",
            bound, local, missing.c_str());
    }
}
