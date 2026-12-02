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
#include "mono/MonoPosixHelper.h"

#include "elf_image.h"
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
    void* Memcpy(void* d, const void* s, size_t n) { return memcpy(d, s, n); }
    void* Memmove(void* d, const void* s, size_t n) { return memmove(d, s, n); }
    void* Memset(void* d, int v, size_t n) { return memset(d, v, n); }
    size_t Strlen(const char* s) { return strlen(s); }
    char* Strcpy(char* d, const char* s) { return strcpy(d, s); }
    const char* Strchr(const char* s, int c) { return strchr(s, c); }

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

    struct Entry
    {
        const char* name;
        recomp::Function handler;
    };

    const Entry kTable[] = {
        { "memcpy", N<&Memcpy> }, { "memmove", N<&Memmove> }, { "memset", N<&Memset> },
        { "strlen", N<&Strlen> }, { "strcpy", N<&Strcpy> }, { "strchr", N<&Strchr> }, { "malloc", N<&Malloc> }, { "free", N<&Free> },
        { "_Znwm", N<&OperatorNew> }, { "_Znam", N<&OperatorNew> }, { "_ZdlPv", N<&OperatorDelete> },
        { "_ZdaPv", N<&OperatorDelete> }, { "__errno", N<&GuestErrno> },
        { "__cxa_guard_acquire", N<&GuardAcquire> }, { "__cxa_guard_release", N<&GuardRelease> },
        { "__cxa_guard_abort", N<&GuardAbort> },
        { "sin", N<&Sin> }, { "cos", N<&Cos> }, { "tan", N<&Tan> }, { "acos", N<&Acos> }, { "atan", N<&Atan> },
        { "atan2", N<&Atan2> }, { "exp", N<&Exp> }, { "log", N<&Log_> }, { "log10", N<&Log10> }, { "pow", N<&Pow> },
        { "fmod", N<&Fmod> }, { "sqrt", N<&Sqrt> }, { "modf", N<&Modf> },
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
