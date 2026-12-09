// Managed engine callbacks that an Android build does not contain
// (UnityRecomp).
//
// Unity strips managed code the game does not use. The Windows player of the
// same version looks up some engine callbacks at startup and keeps calling
// them even when the lookup failed: for instance every FixedUpdate runs
// NativeInputSystem.ShouldRunUpdate(type, ref bool result), and a game
// without the new Input System has no NativeInputSystem class at all (the
// Android player tolerates that). UnityPlayer then calls
// il2cpp_method_get_param_count and il2cpp_runtime_invoke with a NULL method.
//
// Here a NULL method has no parameters and invoking it does nothing and
// returns NULL: the engine sees the outcome of a callback with nothing
// listening (ShouldRunUpdate leaves `result` at the false its caller set).
// Each distinct caller is logged once. Valid methods are untouched.
#include <cstdint>
#include <mutex>
#include <unordered_set>

#include "il2cpp-config.h"
#include "il2cpp-api.h"
#include "il2cpp-class-internals.h"

#include <intrin.h>

#include "recomp_log.h"
#include "pc_input.h"
#if DUR_HAVE_JNI
#include "jvm_host.h"
#endif

// il2cpp-api.cpp is compiled with these renamed (build_gameassembly.py)
extern "C" uint32_t dur_orig_il2cpp_method_get_param_count(const MethodInfo* method);
extern "C" Il2CppObject* dur_orig_il2cpp_runtime_invoke(const MethodInfo* method, void* obj, void** params, Il2CppException** exc);
extern "C" Il2CppObject* dur_orig_il2cpp_runtime_invoke_convert_args(const MethodInfo* method, void* obj, Il2CppObject** params, int paramCount, Il2CppException** exc);

namespace
{
    void ReportMissing(void* caller)
    {
        static std::mutex lock;
        static std::unordered_set<void*> seen;
        std::lock_guard<std::mutex> guard(lock);
        if (seen.insert(caller).second)
            recomp::Log("engine compat: the engine invoked a managed callback the game build does not contain "
                        "(UnityPlayer caller %p); treated as a callback with nothing listening", caller);
    }
}

extern "C" __declspec(dllexport) uint32_t il2cpp_method_get_param_count(const MethodInfo* method)
{
    return method ? dur_orig_il2cpp_method_get_param_count(method) : 0;
}

extern "C" __declspec(dllexport) Il2CppObject* il2cpp_runtime_invoke(const MethodInfo* method, void* obj, void** params, Il2CppException** exc)
{
    if (!method)
    {
        ReportMissing(_ReturnAddress());
        if (exc)
            *exc = nullptr;
        return nullptr;
    }
    recomp::pc::OnUpdate(method, obj);
#if DUR_HAVE_JNI
    // the player loop runs managed code: deliver the Android messages due on this thread
    dur::jni::PumpGameThread();
    // and the UnitySendMessage calls Java queued for the main thread
    dur::jni::DeliverUnityMessages();
#endif
    return dur_orig_il2cpp_runtime_invoke(method, obj, params, exc);
}

extern "C" __declspec(dllexport) Il2CppObject* il2cpp_runtime_invoke_convert_args(const MethodInfo* method, void* obj, Il2CppObject** params, int paramCount, Il2CppException** exc)
{
    if (!method)
    {
        ReportMissing(_ReturnAddress());
        if (exc)
            *exc = nullptr;
        return nullptr;
    }
    return dur_orig_il2cpp_runtime_invoke_convert_args(method, obj, params, paramCount, exc);
}
