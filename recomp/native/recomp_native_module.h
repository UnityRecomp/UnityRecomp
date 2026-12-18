#pragma once

// Runtime of a native module built by `dur.bat native GAME LIB` (tools/native_build.py):
// a generic ARM64 Android shared object of the game (not libil2cpp) translated by
// tools/recomp/arm64_recomp.py --guest-eh into a Windows x64 DLL of its own.
//
// The module DLL holds:
//   - the translated functions (recomp_NNN.cpp, kFunctionTable),
//   - this runtime (native_runtime.cpp, native_libc.cpp): the guest image
//     (the .so loaded as data and relocated, see elf_image.h), imports bound
//     by name (libc, pthread, the C++ ABI), the guest stack, C++ exceptions,
//   - the generated glue (tools/native_glue.py): the exported functions, the
//     thunks that let native code call translated functions through a
//     pointer, and the adapters for the functions the library calls in the
//     Windows build of the same library (the "host" DLL, whose exports the
//     module DLL forwards).

#include <cstddef>
#include <cstdint>
#include <string>

#include "recomp_ctx.h"
#include "recomp_eh.h"  // CalleeSaved

namespace recomp
{
    // ---- C++ exceptions thrown by translated code --------------------------
    // __cxa_throw raises a host C++ exception carrying the guest object; each
    // protected call of a function with landing pads catches it and selects
    // the clause with GuestSelect, following the original LSDA.
    struct GuestExceptionRecord;

    struct GuestException
    {
        GuestExceptionRecord* record;
    };

    struct GuestCatch
    {
        int selector;
        uint64_t type;  // typeinfo, image offset; 0 = catch (...)
    };

    // Selector of the first clause matching the exception, 0 for a cleanup,
    // -1 when the landing pad does not handle it.
    int GuestSelect(const GuestException& e, const GuestCatch* clauses, size_t count, bool cleanup);
    // Enters a landing pad: x0 = exception handle, x1 = selector.
    void LandingGuest(Ctx& c, const GuestException& e, int selector);
    // The thrown type (mangled name) and, for a std::exception of the guest's
    // C++ library, its what(): for diagnostics of an exception nothing caught.
    std::string GuestExceptionDescription(const GuestException& e);

    // ---- floating point control and status (mrs/msr fpcr, fpsr) -------------
    uint64_t GuestFpcr();
    uint64_t GuestFpsr();
    void SetGuestFpcr(uint64_t v);
    void SetGuestFpsr(uint64_t v);

    // ---- module description (generated glue) -------------------------------
    struct NativeBinding
    {
        const char* name;
        uint64_t definition;  // the library's own definition (image offset), or 0
        Function adapter;     // calls the host DLL's function
        void** hostPointer;   // filled with GetProcAddress(host, name)
    };

    struct NativeThunk
    {
        uint64_t address;  // image offset of the translated function
        void* thunk;       // native-callable entry point
        Function function;
        const char* name;
    };

    struct NativeModule
    {
        const wchar_t* library;  // the ARM64 .so, in the "native" folder next to the DLL
        const wchar_t* hostDll;  // Windows build of the same library, or nullptr
        const NativeBinding* bindings;
        size_t bindingCount;
        const NativeThunk* thunks;
        size_t thunkCount;
        const uint64_t* initArray;  // static constructors, image offsets in order
        size_t initCount;
        // vtables of the guest's own type_info classes (image offsets, 0 if
        // absent): __class_type_info, __si_class_type_info,
        // __vmi_class_type_info, __pointer_type_info
        uint64_t typeInfoVtables[4];
    };

    // Loads, relocates and binds the image and runs its static constructors
    // the first time it is called; every export calls it first.
    void NativeModuleEnsure(const NativeModule& module);

    // Native-callable pointer for a guest function pointer (a thunk), or the
    // value itself when it already is a host address. Aborts with the
    // function's name when a translated function has no thunk.
    uint64_t HostCallable(uint64_t value);

    // Runs a translated function for native code on this thread's guest stack
    // with integer registers x0..x7 and float registers v0..v7 set; returns the
    // context after the call (x0 / v0 hold the result).
    void EnterGuest(Function f, Ctx& c);

    // ---- hybrid tier (hybrid_tier.cpp; off unless UNITYRECOMP_HYBRID is set) ----
    // the dynamic tier is on (Unicorn loaded, image mapped)
    bool HybridActive();
    // `hostAddress` is guest code of the image the dynamic tier can run
    // (not an import stub); false when the tier is off
    bool HybridCanRun(uint64_t hostAddress);
    // runs the guest code at `hostAddress` dynamically until it returns
    void HybridCall(Ctx& c, uint64_t hostAddress);
    // mode "dyn": runs translated function f dynamically instead; false otherwise
    bool HybridEnter(Function f, Ctx& c);
    // x64 entry point (up to 8 integer arguments) for a guest function without translation
    uint64_t HybridThunk(uint64_t hostAddress);
    // Runs the guest function at image offset `guest` on this thread's guest
    // stack: translated, or dynamic with the hybrid tier. False when neither.
    bool RunGuestAt(uint64_t guest, Ctx& c);
    // the function can be run by RunGuestAt
    bool GuestRunnable(uint64_t guest);

    // Records the first calls of an exported function with its integer
    // arguments (and the text of those that point at a readable C string).
    void NativeTraceCall(const char* name, int count, const uint64_t* args, uint64_t result, bool hasResult);

    // Log (unityrecomp_native_<dll>.log next to the DLL, and stderr).
    void NativeLog(const char* format, ...);
    [[noreturn]] void NativeFatal(const char* format, ...);

    // Binds imports by name (native_libc.cpp): handler for a libc / pthread /
    // C++ ABI symbol, or nullptr. Data imports: host storage or 0.
    Function LibcImport(const char* name);
    // Android system APIs (native_android_api.cpp): EGL, GLES, AAudio, liblog; or nullptr
    Function AndroidApiImport(const char* name);
    // svc #0 in translated code (tools/recomp/arm64_recomp.py, --guest-eh)
    void GuestSyscall(Ctx& c, uint64_t pc);
    // the module's ARM64 .so on the host
    std::wstring NativeImagePath();
    uint64_t LibcData(const char* name);
    // translates guest varargs: x0..x(named-1) are the named integer arguments
    struct GuestArgs
    {
        const Ctx* c;
        int gr, vr;
        uint64_t stack;
        // AAPCS64 va_list when reading from one
        bool list = false;
        uint64_t vaStack = 0, grTop = 0, vrTop = 0;
        int32_t grOffs = 0, vrOffs = 0;

        static GuestArgs FromRegisters(const Ctx& c, int namedInt, int namedFp);
        static GuestArgs FromVaList(uint64_t vaList);
        uint64_t Int();
        double Double();
    };
    // printf with the guest's conventions (bionic): long is 64 bits.
    int FormatGuest(char* out, size_t size, const char* format, GuestArgs& args, size_t* needed);
    // Windows x64 va_list for a format of the Lua family (lua_pushvfstring):
    // %d %i %c (int), %u %x %X %o (unsigned), %a %e %f %g (lua_Number), %s %p.
    size_t LuaFormatArgs(const char* format, GuestArgs& args, uint64_t* out, size_t max);
}
