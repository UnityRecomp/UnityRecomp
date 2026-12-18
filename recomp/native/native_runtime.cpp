// Runtime of a native module (see recomp_native_module.h): dispatch of the
// translated code, the guest stack, entry thunks, the guest's C++ exceptions,
// floating point status, and loading the image.
#include "recomp_native_module.h"

#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <xmmintrin.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "elf_image.h"
#include "recomp_bridge.h"

namespace recomp
{
    uint64_t g_imageBase = 0;
    uint64_t g_imageSize = 0;
    bool (*g_typedNativeCall)(Ctx& c, uint64_t target) = nullptr;
    // a native module is translated as one set: no supplemental table
    extern const FunctionEntry kExtraFunctionTable[] = { { 0, nullptr } };
    extern const size_t kExtraFunctionCount = 0;

    namespace
    {
        ElfImage* g_image = nullptr;
        const NativeModule* g_module = nullptr;
        std::unordered_map<uint64_t, std::string> g_symbolNames;  // image offset -> name (diagnostics)

        std::wstring ModuleDirectory()
        {
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&ModuleDirectory), &self);
            wchar_t path[MAX_PATH * 4];
            DWORD len = GetModuleFileNameW(self, path, DWORD(MAX_PATH * 4));
            std::wstring p(path, len);
            return p.substr(0, p.find_last_of(L"\\/") + 1);
        }

        std::wstring ModuleName()
        {
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&ModuleName), &self);
            wchar_t path[MAX_PATH * 4];
            DWORD len = GetModuleFileNameW(self, path, DWORD(MAX_PATH * 4));
            std::wstring p(path, len);
            p = p.substr(p.find_last_of(L"\\/") + 1);
            return p.substr(0, p.find_last_of(L'.'));
        }

        FILE* LogFile()
        {
            static FILE* f = [] {
                std::wstring path = ModuleDirectory() + L"unityrecomp_native_" + ModuleName() + L".log";
                return _wfopen(path.c_str(), L"w");
            }();
            return f;
        }

        std::mutex& LogLock()
        {
            static std::mutex m;
            return m;
        }

        void VLog(const char* prefix, const char* format, va_list ap)
        {
            char buf[4096];
            vsnprintf(buf, sizeof buf, format, ap);
            std::lock_guard<std::mutex> g(LogLock());
            fprintf(stderr, "UnityRecomp native: %s%s\n", prefix, buf);
            fflush(stderr);
            if (FILE* f = LogFile())
            {
                fprintf(f, "%s%s\n", prefix, buf);
                fflush(f);
            }
        }

        const char* NameAt(uint64_t offset)
        {
            auto it = g_symbolNames.find(offset);
            return it != g_symbolNames.end() ? it->second.c_str() : "?";
        }
    }

    void NativeLog(const char* format, ...)
    {
        va_list ap;
        va_start(ap, format);
        VLog("", format, ap);
        va_end(ap);
    }

    void NativeFatal(const char* format, ...)
    {
        va_list ap;
        va_start(ap, format);
        VLog("FATAL: ", format, ap);
        va_end(ap);
        abort();
    }

    namespace
    {
        bool Readable(uint64_t p, size_t n)
        {
            MEMORY_BASIC_INFORMATION mbi{};
            if (p < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
                (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
                return false;
            return p + n <= reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
        }

        // UNITYRECOMP_NATIVE_TRACE: unset = only the first call of each export;
        // 1 = arguments as numbers; 2 = also the text of string arguments.
        // Text is never logged by default: exported functions may decrypt
        // data in place (keys, addresses) and the log is a plain file.
        int TraceLevel()
        {
            static int level = [] {
                const char* v = getenv("UNITYRECOMP_NATIVE_TRACE");
                return v ? atoi(v) : 0;
            }();
            return level;
        }

        std::string Describe(uint64_t v)
        {
            char buf[64];
            snprintf(buf, sizeof buf, "0x%" PRIx64, v);
            std::string s = buf;
            if (TraceLevel() < 2 || !Readable(v, 1))
                return s;
            const char* p = reinterpret_cast<const char*>(v);
            size_t n = 0;
            while (n < 240 && Readable(v + n, 1) && p[n] && (static_cast<unsigned char>(p[n]) >= 0x20 || p[n] == '\t'))
                n++;
            if (n >= 2 && Readable(v + n, 1) && p[n] == 0)
                s += " \"" + std::string(p, n) + "\"";
            return s;
        }
    }

    void NativeTraceCall(const char* name, int count, const uint64_t* args, uint64_t result, bool hasResult)
    {
        static std::mutex lock;
        static std::unordered_map<std::string, int> calls;
        {
            std::lock_guard<std::mutex> g(lock);
            int n = ++calls[name];
            if (TraceLevel() == 0)
            {
                if (n == 1)
                    NativeLog("first call: %s", name);
                return;
            }
            if (n > 40)
                return;
        }
        std::string line = std::string(name) + "(";
        for (int i = 0; i < count; i++)
            line += (i ? ", " : "") + Describe(args[i]);
        line += ")";
        if (hasResult)
            line += " -> " + Describe(result);
        NativeLog("%s", line.c_str());
    }

    // ---- dispatch -----------------------------------------------------------

    namespace
    {
        std::unordered_map<uint64_t, Function>& ImportHandlers()
        {
            static std::unordered_map<uint64_t, Function> handlers;
            return handlers;
        }

        std::unordered_map<uint64_t, Function>& ThunkToFunction()
        {
            static std::unordered_map<uint64_t, Function> map;
            return map;
        }

        std::unordered_map<uint64_t, uint64_t>& GuestToThunk()
        {
            static std::unordered_map<uint64_t, uint64_t> map;
            return map;
        }

        std::unordered_map<uint64_t, uint64_t>& DefinitionToHost()
        {
            static std::unordered_map<uint64_t, uint64_t> map;
            return map;
        }
    }

    void RegisterImport(uint64_t guestAddress, Function handler)
    {
        ImportHandlers()[guestAddress] = handler;
    }

    Function FindFunction(uint64_t guestAddress)
    {
        auto end = kFunctionTable + kFunctionCount;
        auto it = std::lower_bound(kFunctionTable, end, guestAddress,
            [](const FunctionEntry& e, uint64_t a) { return e.address < a; });
        return (it != end && it->address == guestAddress) ? it->function : nullptr;
    }

    void CallImport(Ctx& c, uint64_t guestAddress)
    {
        auto it = ImportHandlers().find(guestAddress);
        if (it != ImportHandlers().end())
        {
            it->second(c);
            return;
        }
        if (Function f = FindFunction(guestAddress))
        {
            f(c);
            return;
        }
        if (HybridCanRun(g_imageBase + guestAddress))
        {
            HybridCall(c, g_imageBase + guestAddress);
            return;
        }
        // PLT entry of a symbol the library defines itself, left untranslated:
        // the dynamic tier runs the definition the GOT points at
        if (g_image)
            if (uint64_t t = g_image->PltTarget(guestAddress); t && HybridCanRun(t))
            {
                HybridCall(c, t);
                return;
            }
        const char* name = "?";
        if (g_image)
        {
            auto p = g_image->PltNames().find(guestAddress);
            if (p != g_image->PltNames().end())
                name = p->second.c_str();
            else
                name = NameAt(guestAddress);
        }
        NativeFatal("translated code called 0x%" PRIx64 " (%s), which is neither translated nor bound (guest lr 0x%" PRIx64 ")",
                    guestAddress, name, c.x[30] - g_imageBase);
    }

    namespace
    {
        // A host function reached through a pointer the guest holds (a value
        // the host gave it): integer and pointer arguments in x0-x7.
        void CallHostPointer(Ctx& c, uint64_t target)
        {
            static std::mutex lock;
            static std::unordered_map<uint64_t, bool> seen;
            {
                std::lock_guard<std::mutex> g(lock);
                if (!seen[target])
                {
                    seen[target] = true;
                    NativeLog("translated code calls host function %p through a pointer (integer arguments)",
                              reinterpret_cast<void*>(target));
                }
            }
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(reinterpret_cast<void*>(target), &mbi, sizeof(mbi)) ||
                !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
                NativeFatal("indirect call to non-executable address %p (guest lr 0x%" PRIx64 ")",
                            reinterpret_cast<void*>(target), c.x[30] - g_imageBase);
            SetGuestStackPointer(c.sp);
            using Fn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
            c.x[0] = reinterpret_cast<Fn>(target)(c.x[0], c.x[1], c.x[2], c.x[3], c.x[4], c.x[5], c.x[6], c.x[7]);
        }
    }

    void CallIndirect(Ctx& c, uint64_t hostAddress)
    {
        auto t = ThunkToFunction().find(hostAddress);
        if (t != ThunkToFunction().end())
        {
            t->second(c);
            return;
        }
        uint64_t guest = hostAddress - g_imageBase;
        if (guest < g_imageSize)
        {
            if (Function f = FindFunction(guest))
            {
                f(c);
                return;
            }
            CallImport(c, guest);
            return;
        }
        if (hostAddress == 0)
            NativeFatal("call through a null function pointer (guest lr 0x%" PRIx64 ")", c.x[30] - g_imageBase);
        CallHostPointer(c, hostAddress);
    }

    void Trap(Ctx& c, uint64_t guestAddress, uint32_t code)
    {
        NativeFatal("trap %u at 0x%" PRIx64 " in %s (brk/udf of the original code)", code, guestAddress,
                    NameAt(guestAddress));
    }

    void Unimplemented(Ctx&, uint64_t guestAddress, const char* instruction)
    {
        NativeFatal("instruction not translated at 0x%" PRIx64 ": %s", guestAddress, instruction);
    }

    // ---- guest stack (one per thread) -------------------------------------

    namespace
    {
        constexpr size_t kGuestStackSize = 16u << 20;

        struct GuestStack
        {
            uint8_t* base = nullptr;
            uint64_t sp = 0;
        };

        thread_local GuestStack t_stack;

        GuestStack& Stack()
        {
            if (!t_stack.base)
            {
                t_stack.base = static_cast<uint8_t*>(VirtualAlloc(nullptr, kGuestStackSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
                if (!t_stack.base)
                    NativeFatal("cannot allocate a guest stack");
                t_stack.sp = (reinterpret_cast<uint64_t>(t_stack.base) + kGuestStackSize - 256) & ~uint64_t(15);
            }
            return t_stack;
        }
    }

    GuestStackScope::GuestStackScope() { saved = Stack().sp; }
    GuestStackScope::~GuestStackScope() { t_stack.sp = saved; }
    uint64_t GuestStackScope::Top() const { return (saved - 64) & ~uint64_t(15); }
    void SetGuestStackPointer(uint64_t sp) { Stack().sp = sp & ~uint64_t(15); }
    void InstallBridges() {}

    Function FunctionForThunk(uint64_t hostAddress)
    {
        auto t = ThunkToFunction().find(hostAddress);
        return t != ThunkToFunction().end() ? t->second : nullptr;
    }

    void EnterGuest(Function f, Ctx& c)
    {
        GuestStackScope scope;
        c.sp = scope.Top();
        c.x[30] = 0;
        if (HybridEnter(f, c))
            return;
        // translated frames below may leave the guest stack pointer lower
        // (native calls they made): the scope restores it
        f(c);
    }

    uint64_t HostCallable(uint64_t value)
    {
        uint64_t guest = value - g_imageBase;
        if (value == 0 || guest >= g_imageSize)
            return value;
        auto t = GuestToThunk().find(guest);
        if (t != GuestToThunk().end())
            return t->second;
        auto d = DefinitionToHost().find(guest);
        if (d != DefinitionToHost().end())
            return d->second;
        if (!FindFunction(guest) && HybridCanRun(value))
            return HybridThunk(value);
        NativeFatal("the library passes function 0x%" PRIx64 " (%s) to native code, but it has no entry thunk", guest,
                    NameAt(guest));
    }

    // ---- floating point control and status ----------------------------------

    uint64_t GuestFpcr()
    {
        unsigned csr = _mm_getcsr();
        static const uint64_t kRMode[4] = { 0, 2, 1, 3 };  // x86 RC: nearest, down, up, zero -> RN, RM, RP, RZ
        uint64_t v = kRMode[(csr >> 13) & 3] << 22;
        if (csr & 0x8000)
            v |= 1u << 24;  // flush to zero
        return v;
    }

    uint64_t GuestFpsr()
    {
        unsigned csr = _mm_getcsr();
        uint64_t v = 0;
        if (csr & 0x01) v |= 1 << 0;   // invalid
        if (csr & 0x04) v |= 1 << 1;   // divide by zero
        if (csr & 0x08) v |= 1 << 2;   // overflow
        if (csr & 0x10) v |= 1 << 3;   // underflow
        if (csr & 0x20) v |= 1 << 4;   // inexact
        if (csr & 0x02) v |= 1 << 7;   // denormal input
        return v;
    }

    void SetGuestFpcr(uint64_t v)
    {
        static const unsigned kRc[4] = { 0, 2, 1, 3 };  // RN, RP, RM, RZ -> nearest, up, down, zero
        unsigned csr = _mm_getcsr() & ~0xE000u;
        csr |= kRc[(v >> 22) & 3] << 13;
        if (v & (1u << 24))
            csr |= 0x8000;
        _mm_setcsr(csr);
    }

    void SetGuestFpsr(uint64_t v)
    {
        unsigned csr = _mm_getcsr() & ~0x3Fu;
        if (v & (1 << 0)) csr |= 0x01;
        if (v & (1 << 1)) csr |= 0x04;
        if (v & (1 << 2)) csr |= 0x08;
        if (v & (1 << 3)) csr |= 0x10;
        if (v & (1 << 4)) csr |= 0x20;
        if (v & (1 << 7)) csr |= 0x02;
        _mm_setcsr(csr);
    }

    // ---- C++ exceptions of the guest ----------------------------------------

    struct GuestExceptionRecord
    {
        uint64_t object;    // the thrown object (host memory)
        uint64_t type;      // its typeinfo (host address in the image)
        uint64_t dtor;      // its destructor (guest function address) or 0
        uint64_t adjusted;  // the object as the selected clause's type
        int handlers = 0;
        bool rethrown = false;
    };

    namespace
    {
        thread_local std::vector<GuestExceptionRecord*> t_caught;

        struct CxaGlobals
        {
            uint64_t caught;
            uint32_t uncaught;
        };
        thread_local CxaGlobals t_globals;

        const char* TypeName(uint64_t ti)
        {
            if (!ti)
                return "?";
            const char* n = reinterpret_cast<const char*>(Load<uint64_t>(ti + 8));
            return n ? (*n == '*' ? n + 1 : n) : "?";
        }

        bool SameType(uint64_t a, uint64_t b)
        {
            if (a == b)
                return true;
            const char* na = reinterpret_cast<const char*>(Load<uint64_t>(a + 8));
            const char* nb = reinterpret_cast<const char*>(Load<uint64_t>(b + 8));
            // '*' marks a name that is unique to its module: only the address counts
            if (!na || !nb || *na == '*' || *nb == '*')
                return false;
            return strcmp(na, nb) == 0;
        }

        uint64_t Vtable(int kind)
        {
            uint64_t off = g_module ? g_module->typeInfoVtables[kind] : 0;
            return off ? g_imageBase + off + 16 : ~uint64_t(0);
        }

        // Can an object of type `thrown` at `object` be caught as `wanted`?
        // Public bases of single and multiple inheritance (Itanium ABI type_info).
        bool Derives(uint64_t wanted, uint64_t thrown, uint64_t object, uint64_t& adjusted, int depth = 0)
        {
            if (depth > 32)
                return false;
            if (SameType(wanted, thrown))
            {
                adjusted = object;
                return true;
            }
            uint64_t vptr = Load<uint64_t>(thrown);
            if (vptr == Vtable(1))  // __si_class_type_info
                return Derives(wanted, Load<uint64_t>(thrown + 16), object, adjusted, depth + 1);
            if (vptr == Vtable(2))  // __vmi_class_type_info
            {
                uint32_t count = Load<uint32_t>(thrown + 20);
                for (uint32_t i = 0; i < count; i++)
                {
                    uint64_t base = Load<uint64_t>(thrown + 24 + 16 * i);
                    int64_t flags = Load<int64_t>(thrown + 32 + 16 * i);
                    if (!(flags & 2))
                        continue;  // not public
                    int64_t offset = flags >> 8;
                    uint64_t sub = object;
                    if (object)
                    {
                        if (flags & 1)  // virtual base: offset into the vtable
                            sub = object + Load<int64_t>(Load<uint64_t>(object) + offset);
                        else
                            sub = object + offset;
                    }
                    if (Derives(wanted, base, sub, adjusted, depth + 1))
                        return true;
                }
            }
            return false;
        }

        bool Matches(uint64_t wanted, GuestExceptionRecord& r)
        {
            uint64_t adjusted = 0;
            uint64_t pointer = Vtable(3);
            if (Load<uint64_t>(wanted) == pointer && Load<uint64_t>(r.type) == pointer)
            {
                // catch (T*) of a thrown pointer: the pointees (offset 24 of __pbase_type_info)
                uint64_t value = Load<uint64_t>(r.object);
                if (!Derives(Load<uint64_t>(wanted + 24), Load<uint64_t>(r.type + 24), value, adjusted))
                    return false;
                r.adjusted = adjusted;
                return true;
            }
            if (!Derives(wanted, r.type, r.object, adjusted))
                return false;
            r.adjusted = adjusted;
            return true;
        }

        void Destroy(GuestExceptionRecord* r)
        {
            if (r->dtor)
            {
                Ctx c{};
                c.x[0] = r->object;
                uint64_t guest = r->dtor - g_imageBase;
                if (!RunGuestAt(guest, c))
                    NativeFatal("destructor 0x%" PRIx64 " of exception %s is not translated", guest, TypeName(r->type));
            }
            free(reinterpret_cast<void*>(r->object));
            delete r;
        }
    }

    int GuestSelect(const GuestException& e, const GuestCatch* clauses, size_t count, bool cleanup)
    {
        GuestExceptionRecord& r = *e.record;
        for (size_t i = 0; i < count; i++)
        {
            if (clauses[i].type == 0)
            {
                r.adjusted = r.object;
                return clauses[i].selector;
            }
            if (Matches(g_imageBase + clauses[i].type, r))
                return clauses[i].selector;
        }
        return cleanup ? 0 : -1;
    }

    std::string GuestExceptionDescription(const GuestException& e)
    {
        const GuestExceptionRecord& r = *e.record;
        std::string out = TypeName(r.type);
        // std:: types (St..., NSt...) of the guest's C++ library derive from
        // std::exception, and so do the libraries' own *_error / *exception
        // classes (ghc::filesystem::filesystem_error): what() is the third
        // vtable slot (Itanium ABI)
        bool standard = out.rfind("St", 0) == 0 || out.rfind("NSt", 0) == 0 ||
                        out.find("error") != std::string::npos || out.find("exception") != std::string::npos;
        if (r.object && standard)
        {
            uint64_t what = Load<uint64_t>(Load<uint64_t>(r.object) + 16);
            uint64_t guest = what - g_imageBase;
            if (Function f = guest < g_imageSize ? FindFunction(guest) : nullptr)
            {
                Ctx c{};
                c.x[0] = r.object;
                try
                {
                    EnterGuest(f, c);
                    if (const char* text = reinterpret_cast<const char*>(c.x[0]))
                        out += std::string(": ") + text;
                }
                catch (const GuestException&)
                {
                }
            }
        }
        return out;
    }

    void LandingGuest(Ctx& c, const GuestException& e, int selector)
    {
        c.x[0] = reinterpret_cast<uint64_t>(e.record);
        c.x[1] = uint64_t(int64_t(selector));
    }

    // C++ ABI entry points (arm64_recomp --override, see tools/native_analyze.py HOST_ABI)
    void abi_cxa_allocate_exception(Ctx& c)
    {
        void* p = calloc(1, c.x[0] ? c.x[0] : 1);
        if (!p)
            NativeFatal("__cxa_allocate_exception(%" PRIu64 "): out of memory", c.x[0]);
        c.x[0] = reinterpret_cast<uint64_t>(p);
    }

    void abi_cxa_free_exception(Ctx& c) { free(reinterpret_cast<void*>(c.x[0])); }

    void abi_cxa_throw(Ctx& c)
    {
        auto* r = new GuestExceptionRecord{ c.x[0], c.x[1], c.x[2], c.x[0] };
        t_globals.uncaught++;
        throw GuestException{ r };
    }

    void abi_cxa_begin_catch(Ctx& c)
    {
        auto* r = reinterpret_cast<GuestExceptionRecord*>(c.x[0]);
        if (!r)
            NativeFatal("__cxa_begin_catch without an exception");
        if (r->handlers++ == 0)
        {
            t_caught.push_back(r);
            if (t_globals.uncaught)
                t_globals.uncaught--;
        }
        r->rethrown = false;
        c.x[0] = r->adjusted ? r->adjusted : r->object;
    }

    void abi_cxa_end_catch(Ctx&)
    {
        if (t_caught.empty())
            return;
        GuestExceptionRecord* r = t_caught.back();
        if (--r->handlers > 0)
            return;
        t_caught.pop_back();
        if (!r->rethrown)
            Destroy(r);
    }

    void abi_cxa_rethrow(Ctx&)
    {
        if (t_caught.empty())
            NativeFatal("throw; without a caught exception (std::terminate)");
        GuestExceptionRecord* r = t_caught.back();
        r->rethrown = true;
        t_globals.uncaught++;
        throw GuestException{ r };
    }

    void abi_cxa_get_exception_ptr(Ctx& c)
    {
        auto* r = reinterpret_cast<GuestExceptionRecord*>(c.x[0]);
        c.x[0] = r ? (r->adjusted ? r->adjusted : r->object) : 0;
    }

    void abi_cxa_current_exception_type(Ctx& c)
    {
        c.x[0] = t_caught.empty() ? 0 : t_caught.back()->type;
    }

    void abi_cxa_get_globals(Ctx& c)
    {
        t_globals.caught = t_caught.empty() ? 0 : reinterpret_cast<uint64_t>(t_caught.back());
        c.x[0] = reinterpret_cast<uint64_t>(&t_globals);
    }

    void abi_unwind_resume(Ctx& c)
    {
        auto* r = reinterpret_cast<GuestExceptionRecord*>(c.x[0]);
        if (!r)
            NativeFatal("_Unwind_Resume without an exception");
        throw GuestException{ r };
    }

    void abi_unwind_delete_exception(Ctx& c)
    {
        if (auto* r = reinterpret_cast<GuestExceptionRecord*>(c.x[0]))
            Destroy(r);
    }

    void abi_unwind_unsupported(Ctx& c)
    {
        NativeFatal("the library calls the arm64 unwinder directly (guest lr 0x%" PRIx64 ")", c.x[30] - g_imageBase);
    }

    void abi_terminate(Ctx& c)
    {
        const char* what = t_caught.empty() ? "no exception" : TypeName(t_caught.back()->type);
        NativeFatal("std::terminate (current exception: %s; guest lr 0x%" PRIx64 ")", what, c.x[30] - g_imageBase);
    }

    // Itanium guards of function-local statics: 64-bit guard, first byte set
    // once initialised; one recursive lock held while an initialiser runs.
    namespace
    {
        std::recursive_mutex& GuardLock()
        {
            static std::recursive_mutex m;
            return m;
        }
    }

    void abi_cxa_guard_acquire(Ctx& c)
    {
        auto* done = reinterpret_cast<volatile uint8_t*>(c.x[0]);
        if (*done)
        {
            c.x[0] = 0;
            return;
        }
        GuardLock().lock();
        if (*done)
        {
            GuardLock().unlock();
            c.x[0] = 0;
            return;
        }
        c.x[0] = 1;
    }

    void abi_cxa_guard_release(Ctx& c)
    {
        std::atomic_thread_fence(std::memory_order_release);
        *reinterpret_cast<volatile uint8_t*>(c.x[0]) = 1;
        GuardLock().unlock();
    }

    void abi_cxa_guard_abort(Ctx&) { GuardLock().unlock(); }

    // ---- loading -------------------------------------------------------------

    std::wstring NativeImagePath()
    {
        return g_module ? ModuleDirectory() + L"native\\" + g_module->library : std::wstring();
    }

    namespace
    {
        void Load(const NativeModule& m)
        {
            g_module = &m;
            std::wstring dir = ModuleDirectory();
            std::wstring so = dir + L"native\\" + m.library;
            auto* image = new ElfImage;
            if (!image->Load(so))
                NativeFatal("cannot load %ls: %s", so.c_str(), image->GetError().c_str());
            std::string dataMissing;
            auto unresolved = image->ApplyRelocations([&](const std::string& name, bool function) -> uint64_t {
                if (function)
                    return 0;  // PLT entry: bound below by address
                return LibcData(name.c_str());
            });
            for (const auto& u : unresolved)
                if (!u.function && dataMissing.find(" " + u.symbol + " ") == std::string::npos)
                    dataMissing += " " + u.symbol + " ";
            g_image = image;
            g_imageBase = image->Base();
            g_imageSize = image->Size();
            for (size_t i = 0; i < m.thunkCount; i++)
                g_symbolNames[m.thunks[i].address] = m.thunks[i].name;

            HMODULE host = nullptr;
            if (m.hostDll)
            {
                host = LoadLibraryW((dir + m.hostDll).c_str());
                if (!host)
                    NativeFatal("cannot load the host library %ls (error %lu)", m.hostDll, GetLastError());
            }
            std::unordered_map<std::string, const NativeBinding*> bindings;
            for (size_t i = 0; i < m.bindingCount; i++)
            {
                const NativeBinding& b = m.bindings[i];
                void* p = host ? reinterpret_cast<void*>(GetProcAddress(host, b.name)) : nullptr;
                if (!p)
                    NativeFatal("the host library %ls does not export %s", m.hostDll ? m.hostDll : L"(none)", b.name);
                *b.hostPointer = p;
                bindings[b.name] = &b;
                if (b.definition)
                {
                    RegisterImport(b.definition, b.adapter);
                    DefinitionToHost()[b.definition] = reinterpret_cast<uint64_t>(p);
                    g_symbolNames[b.definition] = b.name;
                }
            }

            size_t native = 0, local = 0, libc = 0, android = 0, unbound = 0;
            for (const auto& [addr, name] : image->PltNames())
            {
                auto b = bindings.find(name);
                if (b != bindings.end())
                {
                    RegisterImport(addr, b->second->adapter);
                    native++;
                    continue;
                }
                // a symbol the library defines itself (default visibility): the
                // Android linker resolves its PLT entry to that definition
                if (uint64_t def = image->Symbol(name))
                    if (Function f = FindFunction(def))
                    {
                        RegisterImport(addr, f);
                        local++;
                        continue;
                    }
                if (Function f = LibcImport(name.c_str()))
                {
                    RegisterImport(addr, f);
                    libc++;
                    continue;
                }
                if (Function f = AndroidApiImport(name.c_str()))
                {
                    RegisterImport(addr, f);
                    android++;
                    continue;
                }
                unbound++;  // CallImport reports the name if it is ever called
            }
            for (size_t i = 0; i < m.thunkCount; i++)
            {
                const NativeThunk& t = m.thunks[i];
                ThunkToFunction()[reinterpret_cast<uint64_t>(t.thunk)] = t.function;
                GuestToThunk()[t.address] = reinterpret_cast<uint64_t>(t.thunk);
            }
            NativeLog("%ls: image %.1f MB at %p (%zu relative relocations); PLT: %zu host library, %zu translated, "
                      "%zu libc/ABI, %zu Android API, %zu unbound (fatal if called); %zu entry thunks; %zu functions translated",
                      m.library, image->Size() / 1048576.0, reinterpret_cast<void*>(image->Base()), image->RelativeCount(),
                      native, local, libc, android, unbound, m.thunkCount, size_t(kFunctionCount));
            if (!dataMissing.empty())
                NativeLog("data imports without a host definition (zero-filled):%s", dataMissing.c_str());

            for (size_t i = 0; i < m.initCount; i++)
            {
                Ctx c{};
                if (!RunGuestAt(m.initArray[i], c))
                    NativeFatal("static constructor 0x%" PRIx64 " is not translated", m.initArray[i]);
            }
            NativeLog("%zu static constructors run", m.initCount);
        }
    }

    // ---- hybrid tier support -------------------------------------------------

    const ElfImage* NativeImageObject() { return g_image; }

    void ForEachImportAddress(void (*cb)(uint64_t offset, void* user), void* user)
    {
        for (const auto& [addr, f] : ImportHandlers())
            cb(addr, user);
    }

    bool GuestRunnable(uint64_t guest)
    {
        return (guest < g_imageSize && FindFunction(guest)) || HybridCanRun(g_imageBase + guest);
    }

    bool RunGuestAt(uint64_t guest, Ctx& c)
    {
        if (Function f = guest < g_imageSize ? FindFunction(guest) : nullptr)
        {
            EnterGuest(f, c);
            return true;
        }
        if (!HybridCanRun(g_imageBase + guest))
            return false;
        GuestStackScope scope;
        c.sp = scope.Top();
        c.x[30] = 0;
        HybridCall(c, g_imageBase + guest);
        return true;
    }

    void NativeModuleEnsure(const NativeModule& module)
    {
        static std::once_flag once;
        std::call_once(once, [&] { Load(module); });
    }
}

// Native-callable pointer for a guest function pointer (see HostCallable): lets the
// host side of a test or a platform shim (JNI RegisterNatives) call guest code.
extern "C" __declspec(dllexport) uint64_t UnityRecomp_HostCallable(uint64_t value)
{
    return recomp::HostCallable(value);
}
