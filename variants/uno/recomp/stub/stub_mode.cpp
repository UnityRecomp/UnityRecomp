// Defaults used when GameAssembly.dll is linked without translated code
// (diagnostic stub mode). A build with the translation links bridges and
// runtime imports that override these through /ALTERNATENAME.
#include <cstdint>

namespace recomp
{
    uint64_t g_imageBase = 0;
    uint64_t g_imageSize = 0;

    bool HaveTranslationStub() { return false; }
    void InstallBridgesStub() {}
    void RegisterRuntimeImportsStub() {}
}

// Resolved to the real functions when the translation's objects define them.
#pragma comment(linker, "/ALTERNATENAME:?HaveTranslation@recomp@@YA_NXZ=?HaveTranslationStub@recomp@@YA_NXZ")
#pragma comment(linker, "/ALTERNATENAME:?InstallBridges@recomp@@YAXXZ=?InstallBridgesStub@recomp@@YAXXZ")
#pragma comment(linker, "/ALTERNATENAME:?RegisterRuntimeImports@recomp@@YAXXZ=?RegisterRuntimeImportsStub@recomp@@YAXXZ")
