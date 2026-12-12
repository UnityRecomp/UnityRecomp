// Defaults used when GameAssembly.dll is linked without translated code
// (diagnostic stub mode). A build with the translation links bridges and
// runtime imports that override these through /ALTERNATENAME.
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace recomp
{
    struct Ctx;

    uint64_t g_imageBase = 0;
    uint64_t g_imageSize = 0;

    bool HaveTranslationStub() { return false; }
    void InstallBridgesStub() {}
    void RegisterRuntimeImportsStub() {}

    // The ELF loaders (recomp/runtime/elf_dynamic_loader.cpp, elf_planned_link.cpp) call
    // guest callbacks through CallIndirect, defined by the translation runtime. Without
    // translated code there is no guest function to call (dur.bat parcial: runtime-only
    // build), so reaching it is a fatal error, reported as such.
    void CallIndirectStub(Ctx&, uint64_t target)
    {
        fprintf(stderr, "UnityRecomp: FATAL: CallIndirect(%#llx) in a build without translated code (stub mode)\n",
                static_cast<unsigned long long>(target));
        fflush(stderr);
        abort();
    }
}

// Resolved to the real functions when the translation's objects define them.
#pragma comment(linker, "/ALTERNATENAME:?HaveTranslation@recomp@@YA_NXZ=?HaveTranslationStub@recomp@@YA_NXZ")
#pragma comment(linker, "/ALTERNATENAME:?InstallBridges@recomp@@YAXXZ=?InstallBridgesStub@recomp@@YAXXZ")
#pragma comment(linker, "/ALTERNATENAME:?RegisterRuntimeImports@recomp@@YAXXZ=?RegisterRuntimeImportsStub@recomp@@YAXXZ")
#pragma comment(linker, "/ALTERNATENAME:?CallIndirect@recomp@@YAXAEAUCtx@1@_K@Z=?CallIndirectStub@recomp@@YAXAEAUCtx@1@_K@Z")
