// Exercise the real typed dispatcher with the slot shape of CommandBuffer.GetTemporaryRT.
#include "../../recomp/xlat/pinvoke_typed.cpp"
#include <cassert>

namespace recomp
{
    extern const PInvokeAbi kPInvokeAbi[] = {{0, 0, "", "", ""}};
    extern const size_t kPInvokeAbiCount = 0;
    uint64_t g_imageBase = 0;
    bool (*g_typedNativeCall)(Ctx&, uint64_t) = nullptr;
    void SetGuestStackPointer(uint64_t) {}
    void Log(const char*, ...) {}
}

namespace
{
    bool called = false;
    void Target(void* buffer, int id, int width, int height, int depth, int filter, int format,
                int readWrite, int aa, bool randomWrite, int memoryless, bool dynamicScale)
    {
        called = buffer == reinterpret_cast<void*>(0x1000) && id == 23 && width == -1 && height == 720 &&
                 depth == 0 && filter == 1 && format == 7 && readWrite == 2 &&
                 aa == 1 && randomWrite && memoryless == 4 && !dynamicScale;
    }
}

int main()
{
    using namespace recomp;
    const uint64_t address = reinterpret_cast<uint64_t>(&Target);
    RegisterTypedTarget(address, "P,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,bool,intptr_t,bool",
        "void", "CommandBuffer.GetTemporaryRT test");
    alignas(16) uint64_t args[] = {1, 1, 4, 0};
    Ctx c{};
    c.sp = reinterpret_cast<uint64_t>(args);
    c.x[0] = 0x1000;
    c.x[1] = 23;
    c.x[2] = UINT32_MAX;
    c.x[3] = 720;
    c.x[5] = 1;
    c.x[6] = 7;
    c.x[7] = 2;
    assert(g_typedNativeCall && g_typedNativeCall(c, address));
    assert(called);
    puts("PASS typed dispatch preserves all 12 GetTemporaryRT slots, including the four stacked on ARM64");
}
