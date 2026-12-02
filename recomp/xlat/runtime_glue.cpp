// Glue between the translated game code and the native libil2cpp
// (UnityRecomp, after GoSRecomp's runtime_imports.cpp).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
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

    void RegisterRuntimeImports()
    {
        if (g_traceInvoke)
            Log("tracing managed invocations (DUR_TRACE_INVOKE)");
        RegisterRuntimeImportsGenerated();
        RegisterLibcImports();
        RegisterPalImports();  // SystemNative_* (Unity 2021+ Android class libraries)
        RegisterExceptionImports();
    }
}
