// Faithful execution of the game's packed ARM64 integrity library (libGGP.so)
// inside a narrow user-space ARM64 CPU emulator (Unicorn). The library is not
// unpacked, stubbed, or altered: it is mapped as Android's bionic linker would,
// its INIT_ARRAY runs (where it decrypts itself), and its exported functions are
// called with the real bytes. The game stays native x64; only the GGP.* P/Invoke
// calls route here. If the library cannot be loaded or run, the call fails
// honestly (a DllNotFoundException as before) -- it is never faked.
#pragma once

#include <cstddef>
#include <cstdint>

namespace dur::ggp
{
    // Resolve a P/Invoke of module "GGP". Returns a host function pointer whose
    // typed ABI is registered with RegisterTypedTarget, or nullptr when the
    // emulator is unavailable (then the caller falls back to the normal resolve,
    // which throws DllNotFoundException). entry/len name the exported function.
    void* ResolvePInvoke(const char* entry, size_t len);
}
