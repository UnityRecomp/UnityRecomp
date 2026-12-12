// Connects the game's IL2CPP registration tables (in its ARM64 libil2cpp.so,
// loaded as data) to the native libil2cpp built from the same Unity version.
//
// In a normal build the generated code registers s_Il2CppCodegenRegistration
// with RegisterRuntimeInitializeAndCleanup; here this file does it, and the
// tables come from the game's image, rebased.
//
// Code pointers in the tables are either entry thunks of the translated code
// (recomp::InstallBridges, when the translation is linked in) or, in the
// diagnostic stub mode used to bring up the engine before the translation
// exists, stubs that report every call. The stub mode never runs game logic.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_set>

#include "il2cpp-config.h"
#include "il2cpp-class-internals.h"
#include "il2cpp-object-internals.h"
#if __has_include("il2cpp-pinvoke-support.h")  // Unity 2019+; 2018 keeps these in il2cpp-class-internals.h
#include "il2cpp-pinvoke-support.h"
#endif
#include "il2cpp-api.h"
#ifndef DUR_METADATA_VERSION
#define DUR_METADATA_VERSION 24
#endif
#if DUR_METADATA_VERSION < 27
#include "utils/RegisterRuntimeInitializeAndCleanup.h"
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "elf_image.h"
#include "game_config.h"
#include "recomp_log.h"

// libil2cpp/codegen/il2cpp-codegen-il2cpp.cpp. Declared here because the
// codegen headers need the generated code's types. Must match exactly (MSVC
// mangles top-level const on pointer parameters).
#if __has_include("codegen/il2cpp-codegen-il2cpp.cpp")
void il2cpp_codegen_register(const Il2CppCodeRegistration* const codeRegistration,
                             const Il2CppMetadataRegistration* const metadataRegistration,
                             const Il2CppCodeGenOptions* const codeGenOptions);
#else
// Unity 2018: il2cpp_codegen_register is an inline in codegen/il2cpp-codegen-il2cpp.h
// that forwards to MetadataCache::Register; call the same function.
#include "vm/MetadataCache.h"
static inline void il2cpp_codegen_register(const Il2CppCodeRegistration* const codeRegistration,
                                           const Il2CppMetadataRegistration* const metadataRegistration,
                                           const Il2CppCodeGenOptions* const codeGenOptions)
{
    il2cpp::vm::MetadataCache::Register(codeRegistration, metadataRegistration, codeGenOptions);
}
#endif

namespace recomp
{
    ElfImage* g_gameImage = nullptr;
    // Provided by the translation (bridges_table.cpp) when it is linked in;
    // the weak default in stub_mode.cpp says it is not.
    bool HaveTranslation();
    void InstallBridges();
    void RegisterRuntimeImports();
    extern uint64_t g_imageBase;
    extern uint64_t g_imageSize;
}

namespace
{
    std::wstring DllDir()
    {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&DllDir), &self);
        wchar_t path[MAX_PATH * 4];
        DWORD len = GetModuleFileNameW(self, path, DWORD(std::size(path)));
        std::wstring dir(path, len);
        return dir.substr(0, dir.find_last_of(L"\\/") + 1);
    }

    // The game's libil2cpp.so sits next to GameAssembly.dll as
    // GameAssembly_arm64.so, unless DUR_GAME_IMAGE names another file.
    std::wstring ImagePath()
    {
        wchar_t env[MAX_PATH * 4];
        DWORD n = GetEnvironmentVariableW(L"DUR_GAME_IMAGE", env, DWORD(std::size(env)));
        if (n > 0 && n < std::size(env))
            return env;
        return DllDir() + L"GameAssembly_arm64.so";
    }

    // ---- diagnostic stub mode ------------------------------------------------

    std::mutex g_stubLock;
    std::unordered_set<const void*> g_reported;

    void* StubInvoker(Il2CppMethodPointer, const MethodInfo* method, void*, void**)
    {
        {
            std::lock_guard<std::mutex> guard(g_stubLock);
            if (g_reported.insert(method).second)
                recomp::Log("[stub] untranslated managed method invoked: %s.%s::%s",
                            method && method->klass ? method->klass->namespaze : "?",
                            method && method->klass ? method->klass->name : "?",
                            method ? method->name : "?");
        }
        return nullptr;
    }

    uint64_t StubMethod()
    {
        static bool once = false;
        if (!once)
        {
            once = true;
            recomp::Log("[stub] untranslated method pointer called directly (first occurrence only)");
        }
        return 0;
    }

    void StubInvoker5(Il2CppMethodPointer p, const MethodInfo* method, void* obj, void** args, void*)
    {
        StubInvoker(p, method, obj, args);
    }

#if DUR_METADATA_VERSION < 27
    void StubAttributeGenerator(CustomAttributesCache* cache)
    {
        static int reports = 0;
        if (reports++ < 20)
            recomp::Log("[stub] custom attribute generator not translated (cache with %d attributes left empty)",
                        cache ? cache->count : -1);
    }
#endif

    template <typename T>
    void Patch(const T* const* tableSlot, uint32_t count, T value, size_t& patched)
    {
        if (!*tableSlot)
            return;
        T* table = const_cast<T*>(*tableSlot);
        for (uint32_t i = 0; i < count; i++)
            if (table[i])
            {
                table[i] = value;
                patched++;
            }
    }

    template<class T> auto UnresolvedCallCount(const T* c, int) -> decltype(c->unresolvedIndirectCallCount) { return c->unresolvedIndirectCallCount; }
    template<class T> auto UnresolvedCallCount(const T* c, long) -> decltype(c->unresolvedVirtualCallCount) { return c->unresolvedVirtualCallCount; }

    // Unity 2019+ keeps method pointers per code-gen module; Unity 2018 has one
    // methodPointers array in the code registration itself.
    template<class T> auto ModuleCount(const T* c, int) -> decltype(c->codeGenModulesCount) { return c->codeGenModulesCount; }
    template<class T> uint32_t ModuleCount(const T*, long) { return 0; }
    template<class T> auto PatchMethodPointers(T* c, size_t& patched, int) -> decltype(c->codeGenModulesCount, void())
    {
        for (uint32_t m = 0; m < c->codeGenModulesCount; m++)
        {
            const Il2CppCodeGenModule* mod = c->codeGenModules[m];
            Patch(&mod->methodPointers, mod->methodPointerCount,
                  reinterpret_cast<Il2CppMethodPointer>(&StubMethod), patched);
        }
    }
    template<class T> void PatchMethodPointers(T* c, size_t& patched, long)
    {
        Patch(&c->methodPointers, uint32_t(c->methodPointersCount),
              reinterpret_cast<Il2CppMethodPointer>(&StubMethod), patched);
    }

    void InstallStubs(Il2CppCodeRegistration* code)
    {
        size_t patched = 0;
        Patch(&code->reversePInvokeWrappers, code->reversePInvokeWrapperCount,
              reinterpret_cast<Il2CppMethodPointer>(&StubMethod), patched);
        Patch(&code->genericMethodPointers, code->genericMethodPointersCount,
              reinterpret_cast<Il2CppMethodPointer>(&StubMethod), patched);
#if DUR_METADATA_VERSION >= 27
        Patch(&code->invokerPointers, code->invokerPointersCount,
              reinterpret_cast<InvokerMethod>(&StubInvoker5), patched);
        Patch(&code->unresolvedVirtualCallPointers, UnresolvedCallCount(code, 0),
              reinterpret_cast<Il2CppMethodPointer>(&StubMethod), patched);
#else
        Patch(&code->invokerPointers, code->invokerPointersCount,
              reinterpret_cast<InvokerMethod>(&StubInvoker), patched);
        Patch(&code->customAttributeGenerators, uint32_t(code->customAttributeCount),
              reinterpret_cast<CustomAttributesCacheGenerator>(&StubAttributeGenerator), patched);
        Patch(&code->unresolvedVirtualCallPointers, code->unresolvedVirtualCallCount,
              reinterpret_cast<Il2CppMethodPointer>(&StubMethod), patched);
#endif
        PatchMethodPointers(code, patched, 0);
        for (uint32_t i = 0; i < code->interopDataCount; i++)
        {
            Il2CppInteropData& d = code->interopData[i];
            void* stub = reinterpret_cast<void*>(&StubMethod);
            if (d.delegatePInvokeWrapperFunction) { d.delegatePInvokeWrapperFunction = reinterpret_cast<Il2CppMethodPointer>(stub); patched++; }
            if (d.pinvokeMarshalToNativeFunction) { d.pinvokeMarshalToNativeFunction = reinterpret_cast<PInvokeMarshalToNativeFunc>(stub); patched++; }
            if (d.pinvokeMarshalFromNativeFunction) { d.pinvokeMarshalFromNativeFunction = reinterpret_cast<PInvokeMarshalFromNativeFunc>(stub); patched++; }
            if (d.pinvokeMarshalCleanupFunction) { d.pinvokeMarshalCleanupFunction = reinterpret_cast<PInvokeMarshalCleanupFunc>(stub); patched++; }
            if (d.createCCWFunction) { d.createCCWFunction = reinterpret_cast<CreateCCWFunc>(stub); patched++; }
        }
        recomp::Log("STUB MODE: %zu code pointers point to diagnostic stubs; no game code runs", patched);
    }

    void RegisterGameCodegen()
    {
        using namespace recomp;
        g_gameImage = new ElfImage;
        std::wstring path = ImagePath();
        if (!g_gameImage->Load(path))
        {
            Log("cannot load the game image: %s", g_gameImage->GetError().c_str());
            abort();
        }
        g_imageBase = g_gameImage->Base();
        g_imageSize = g_gameImage->Size();
        auto unresolved = g_gameImage->ApplyRelocations(nullptr);
        Log("%s: game image at %p (%.1f MB), %zu relative relocations, %zu external imports without a direct binding",
            g_game.name, reinterpret_cast<void*>(g_gameImage->Base()), g_gameImage->Size() / 1e6,
            g_gameImage->RelativeCount(), unresolved.size());
        for (const auto& dependency : g_gameImage->Dependencies())
            Log("ELF DT_NEEDED: %s", dependency.c_str());
        for (const auto& import : unresolved)
            if (!import.function || !g_gameImage->PltEntry(import.symbol))
                Log("unresolved ELF %s %s '%s' at 0x%llx",
                    import.weak ? "weak" : "strong", import.function ? "function" : "data",
                    import.symbol.c_str(), static_cast<unsigned long long>(import.slot));

        uint64_t base = g_gameImage->Base();
        if (g_game.codeRegistration == 0 || g_game.metadataRegistration == 0)
        {
            // runtime-only builds (dur.bat parcial / experimental): the registration structures are
            // located by the metadata-driven analysis; without readable metadata there is nothing
            // valid to register, and reading the ELF header as one would only crash further on
            Log("%s: Il2CppCodeRegistration / Il2CppMetadataRegistration unknown (game config is zero: the "
                "game's global-metadata.dat could not be analyzed). IL2CPP initialization stops here: "
                "il2cpp_init -> Runtime::Init -> game code registration.", g_game.name);
            abort();
        }
        auto* code = reinterpret_cast<Il2CppCodeRegistration*>(base + g_game.codeRegistration);
        auto* meta = reinterpret_cast<const Il2CppMetadataRegistration*>(base + g_game.metadataRegistration);
        auto* options = reinterpret_cast<const Il2CppCodeGenOptions*>(base + g_game.codeGenOptions);
        Log("code registration: %u generic method pointers, %u invokers, %u modules (metadata v%d)",
            code->genericMethodPointersCount, code->invokerPointersCount, ModuleCount(code, 0),
            DUR_METADATA_VERSION);
        Log("metadata registration: %d types, %d generic classes, %d method specs, %zu metadata usages",
            meta->typesCount, meta->genericClassesCount, meta->methodSpecsCount, meta->metadataUsagesCount);

        if (HaveTranslation())
        {
            InstallBridges();
            RegisterRuntimeImports();
        }
        else
        {
            InstallStubs(code);
        }
        il2cpp_codegen_register(code, meta, options);
        Log("registered with libil2cpp");
    }

#if DUR_METADATA_VERSION < 27
    il2cpp::utils::RegisterRuntimeInitializeAndCleanup s_registration(&RegisterGameCodegen, nullptr);
#endif
}

#if DUR_METADATA_VERSION >= 27
// Unity 2020.2+: libil2cpp calls this pointer during startup (vm/Runtime.cpp).
void (*g_CodegenRegistration)() = RegisterGameCodegen;
#endif
