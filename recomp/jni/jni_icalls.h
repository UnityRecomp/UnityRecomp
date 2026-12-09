// UnityEngine.AndroidJNI icalls on the in-process Java VM (jni_icalls.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

namespace recomp { struct Ctx; }

namespace dur::jni
{
    // Implementation for an icall name such as "UnityEngine.AndroidJNI::FindClass(System.String)",
    // or nullptr (not an AndroidJNI icall, no VM configured, or the VM failed to start).
    void* IcallFor(const char* name);
    size_t IcallCount();
#if DUR_TYPED_ANDROID_JNI
    bool TryCallIcall(recomp::Ctx& context, uint64_t target);
    intptr_t CreateLegacyProxy(void* proxy);
#endif
}
