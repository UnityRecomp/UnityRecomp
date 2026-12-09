// Glue between the translated game code and the native libil2cpp
// (UnityRecomp, after GoSRecomp's runtime_imports.cpp).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "il2cpp-config.h"
#include "il2cpp-class-internals.h"
#include "il2cpp-object-internals.h"
#include "gc/GarbageCollector.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "elf_image.h"
#include "game_config.h"
#include "recomp_bridge.h"
#include "recomp_ctx.h"
#include "recomp_log.h"

namespace recomp
{
    // recomp_eh.h declares its own Il2CppExceptionWrapper for code built
    // without the libil2cpp headers, so it is not included here.
    void RegisterExceptionImports();
    extern ElfImage* g_gameImage;
    void RegisterRuntimeImportsGenerated();
    void RegisterLibcImports();
    size_t RegisterPalImports();

    uint64_t ImportAddress(const char* symbol)
    {
        return g_gameImage ? g_gameImage->PltEntry(symbol) : 0;
    }

    uint64_t WrapperTypeInfoAddress()
    {
        return g_game.wrapperTypeInfo;
    }

    void RegisterGuestStackRoot(void* base, size_t size)
    {
        il2cpp::gc::GarbageCollector::RegisterRoot(static_cast<char*>(base), size);
        if (const char* v = getenv("DUR_NO_GC"); v && *v)  // diagnostics: rules the collector out
            il2cpp::gc::GarbageCollector::Disable();
    }

    void DescribeBadCall(Ctx& c, uint64_t target)
    {
        Log("FATAL: call to non-code address %p from guest lr 0x%llx", reinterpret_cast<void*>(target),
            static_cast<unsigned long long>(c.x[30] - g_imageBase));
        auto* obj = reinterpret_cast<Il2CppObject*>(c.x[0]);
        MEMORY_BASIC_INFORMATION mbi{};
        if (obj && VirtualQuery(obj, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT && obj->klass)
            Log("  x0 is a %s.%s", obj->klass->namespaze, obj->klass->name);
    }

    bool HaveTranslation() { return true; }

    // Diagnostics: DUR_TRACE_INVOKE=1 logs every distinct managed method the
    // engine or the native runtime invokes (through the invoker bridges).
    bool g_traceInvoke = getenv("DUR_TRACE_INVOKE") != nullptr;

    void TraceInvoke(const void* m)
    {
        static std::mutex lock;
        static std::unordered_set<const void*> seen;
        auto* method = static_cast<const MethodInfo*>(m);
        std::lock_guard<std::mutex> guard(lock);
        if (method && seen.insert(method).second)
            Log("invoke: %s.%s::%s", method->klass ? method->klass->namespaze : "?",
                method->klass ? method->klass->name : "?", method->name);
    }

    // Diagnostics: DUR_TRACE_RAISE=1 logs where translated code raises
    // managed exceptions: the guest return address plus callers found on the guest stack
    // (map them to methods with tools/who.py or methods.json), the exception
    // class when one is passed; each distinct origin only a couple of times.
    bool g_traceRaise = getenv("DUR_TRACE_RAISE") != nullptr;

    void TraceRaise(Ctx& c)
    {
        static std::mutex lock;
        static std::unordered_map<uint64_t, int> seen;
        static int lines = 0;
        auto guest = [](uint64_t a) { return a >= g_imageBase && a < g_imageBase + g_imageSize; };
        auto readable = [](uint64_t a) {
            MEMORY_BASIC_INFORMATION mbi{};
            return a && VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
                   !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
        };
        uint64_t lr = c.x[30];
        std::lock_guard<std::mutex> guard(lock);
        if (++seen[lr] > 2 || lines > 400)
            return;
        char chain[512];
        int n = snprintf(chain, sizeof chain, "0x%llx", (unsigned long long)(guest(lr) ? lr - g_imageBase : lr));
        // Android builds omit frame pointers: scan the guest stack for return
        // addresses instead (image values right after a BL instruction).
        // Heuristic -- stale slots can show up -- but enough to find callers.
        uint64_t sp = c.sp;
        for (int i = 0, frames = 0; i < 4096 && frames < 12 && n < 480 && readable(sp + 8 * i); ++i)
        {
            uint64_t v = reinterpret_cast<uint64_t*>(sp)[i];
            if (!guest(v) || (v & 3) || v - 4 < g_imageBase)
                continue;
            uint32_t insn = *reinterpret_cast<const uint32_t*>(v - 4);
            if ((insn & 0xFC000000u) != 0x94000000u && (insn & 0xFFFFFC1Fu) != 0xD63F0000u)  // BL / BLR
                continue;
            n += snprintf(chain + n, sizeof chain - n, " < 0x%llx", (unsigned long long)(v - g_imageBase));
            frames++;
        }
        const char* what = "";
        auto* obj = reinterpret_cast<Il2CppObject*>(c.x[0]);
        if (!(c.x[0] & 7) && readable(c.x[0]) && readable(reinterpret_cast<uint64_t>(obj->klass)) &&
            readable(reinterpret_cast<uint64_t>(obj->klass->name)))
            what = obj->klass->name;
        Log("raise %s at %s", what, chain);
        ++lines;
    }

    // DUR_TRACE_RAISE also covers managed exceptions raised by host code (Unity
    // icalls, the native libil2cpp) that never pass through a guest raise import:
    // every C++ throw of an Il2CppExceptionWrapper is logged with the exception
    // class and the GameAssembly RVAs on the host stack. Translated functions are
    // named f_<guest address> in GameAssembly.map, so tools/raise_stacks.py maps
    // the RVAs to the game's methods. Each distinct stack is logged twice at most.
    LONG CALLBACK TraceHostThrow(EXCEPTION_POINTERS* info)
    {
        const EXCEPTION_RECORD* r = info->ExceptionRecord;
        if (r->ExceptionCode != 0xE06D7363u || r->NumberParameters < 3 || r->ExceptionInformation[0] != 0x19930520u)
            return EXCEPTION_CONTINUE_SEARCH;
        auto readable = [](const void* a, size_t n) {
            MEMORY_BASIC_INFORMATION mbi{};
            return a && VirtualQuery(a, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
                   !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
                   reinterpret_cast<uintptr_t>(a) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        };
        // Il2CppExceptionWrapper { Il2CppException* ex; }
        auto** wrapper = reinterpret_cast<Il2CppException**>(r->ExceptionInformation[1]);
        if (!readable(wrapper, sizeof(void*)) || !readable(*wrapper, sizeof(Il2CppObject)))
            return EXCEPTION_CONTINUE_SEARCH;
        Il2CppClass* k = reinterpret_cast<Il2CppObject*>(*wrapper)->klass;
        if (!readable(k, sizeof(Il2CppClass)) || !readable(k->name, 1) || !readable(k->namespaze, 1))
            return EXCEPTION_CONTINUE_SEARCH;

        static HMODULE self = [] {
            HMODULE m = nullptr;
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(&TraceHostThrow), &m);
            return m;
        }();
        void* frames[48];
        USHORT n = RtlCaptureStackBackTrace(1, 48, frames, nullptr);
        char chain[640];
        int len = 0, shown = 0;
        uint64_t hash = std::hash<std::string_view>{}(k->name);
        for (USHORT i = 0; i < n && shown < 14 && len < 600; ++i)
        {
            HMODULE m = nullptr;
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCSTR>(frames[i]), &m);
            if (m != self)
                continue;
            uint64_t rva = reinterpret_cast<uint64_t>(frames[i]) - reinterpret_cast<uint64_t>(self);
            hash = hash * 1099511628211ull ^ rva;
            len += snprintf(chain + len, sizeof chain - len, "%s0x%llx", shown ? " < " : "", (unsigned long long)rva);
            shown++;
        }
        static std::mutex lock;
        static std::unordered_map<uint64_t, int> seen;
        static int lines = 0;
        std::lock_guard<std::mutex> guard(lock);
        if (++seen[hash] > 2 || lines > 600)
            return EXCEPTION_CONTINUE_SEARCH;
        ++lines;
        Log("throw %s.%s host-rva %s", k->namespaze, k->name, chain);
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // glue (gen_runtime_imports.py): the image's GOT slot of &il2cpp_defaults
    extern const uint64_t g_guestDefaultsSlot;

    // Runtime code of the image that is translated (icalls the native build has no
    // binding for, their static helpers) reads il2cpp_defaults through the GOT. The
    // image's own copy is never filled (its Runtime::Init does not run: the native
    // libil2cpp's does), so the slot is pointed at the native il2cpp_defaults:
    // same source and profile defines, so the same layout (checked below at the
    // offsets the image itself uses).
    static void RedirectGuestDefaults()
    {
#if DUR_METADATA_VERSION <= 24  // the offsets Unity 2018 images use (create_names_array_idx etc.)
        static_assert(offsetof(Il2CppDefaults, corlib) == 0x00, "Il2CppDefaults layout");
        static_assert(offsetof(Il2CppDefaults, byte_class) == 0x10, "Il2CppDefaults layout");
        static_assert(offsetof(Il2CppDefaults, int32_class) == 0x40, "Il2CppDefaults layout");
        static_assert(offsetof(Il2CppDefaults, string_class) == 0x88, "Il2CppDefaults layout");
#endif
        if (!g_guestDefaultsSlot || g_guestDefaultsSlot + 8 > g_imageSize)
        {
            Log("il2cpp_defaults of the image: GOT slot not found, not redirected");
            return;
        }
        auto* slot = reinterpret_cast<uint64_t*>(g_imageBase + g_guestDefaultsSlot);
        const uint64_t before = *slot;
        DWORD old = 0;
        if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old))
        {
            Log("il2cpp_defaults of the image: GOT slot 0x%llx not writable (%lu), not redirected",
                static_cast<unsigned long long>(g_guestDefaultsSlot), GetLastError());
            return;
        }
        *slot = reinterpret_cast<uint64_t>(&il2cpp_defaults);
        VirtualProtect(slot, 8, old, &old);
        Log("il2cpp_defaults of the image: GOT slot 0x%llx -> native il2cpp_defaults (was image+0x%llx)",
            static_cast<unsigned long long>(g_guestDefaultsSlot),
            static_cast<unsigned long long>(before - g_imageBase));
    }

    void RegisterRuntimeImports()
    {
        RedirectGuestDefaults();
        if (g_traceRaise)
        {
            AddVectoredExceptionHandler(1, TraceHostThrow);
            Log("tracing managed exception throws (DUR_TRACE_RAISE; map with tools/raise_stacks.py)");
        }
        if (g_traceInvoke)
            Log("tracing managed invocations (DUR_TRACE_INVOKE)");
        RegisterRuntimeImportsGenerated();
        RegisterLibcImports();
        RegisterPalImports();  // SystemNative_* (Unity 2021+ Android class libraries)
        RegisterExceptionImports();
    }
}
