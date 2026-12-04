// The Java natives Unity's own player library (libunity.so) registers on
// Android, implemented for the in-process JVM (layer 2 of the Android
// compatibility layer, UnityRecomp).
//
// com.unity3d.player.ReflectionHelper (Unity's Java code, from the game's APK)
// backs every AndroidJavaProxy: Java calls on the proxy reach
//   nativeProxyInvoke(long gcHandle, String methodName, Object[] args)
// which runs the managed UnityEngine._AndroidJNIHelper.InvokeJavaProxyMethod
// (C# of the game build) on the calling Java thread, attached to IL2CPP.
#include "jvm_host.h"

#include "il2cpp-api.h"
#include "il2cpp-class-internals.h"
#include "il2cpp-object-internals.h"

namespace dur::jni
{
    namespace
    {
        const MethodInfo* g_invoke;  // _AndroidJNIHelper.InvokeJavaProxyMethod(AndroidJavaProxy, IntPtr, IntPtr)

        const MethodInfo* InvokeMethod()
        {
            if (g_invoke)
                return g_invoke;
            const Il2CppAssembly* asmb = il2cpp_domain_assembly_open(il2cpp_domain_get(), "UnityEngine.AndroidJNIModule");
            if (!asmb)
                return nullptr;
            Il2CppClass* k = il2cpp_class_from_name(il2cpp_assembly_get_image(asmb), "UnityEngine", "_AndroidJNIHelper");
            g_invoke = k ? il2cpp_class_get_method_from_name(k, "InvokeJavaProxyMethod", 3) : nullptr;
            return g_invoke;
        }

        void AttachToIl2Cpp()
        {
            if (!il2cpp_thread_current())
                il2cpp_thread_attach(il2cpp_domain_get());
        }

        jobject JNICALL ProxyInvoke(JNIEnv* env, jclass, jlong handle, jstring method, jobjectArray args)
        {
            AttachToIl2Cpp();
            const MethodInfo* m = InvokeMethod();
            Il2CppObject* proxy = il2cpp_gchandle_get_target(uint32_t(handle));
            if (!m || !proxy)
            {
                Log("JNI proxy: %s", m ? "the AndroidJavaProxy was collected" : "_AndroidJNIHelper.InvokeJavaProxyMethod not found");
                return nullptr;
            }
            intptr_t jname = reinterpret_cast<intptr_t>(method), jargs = reinterpret_cast<intptr_t>(args);
            void* params[3] = { proxy, &jname, &jargs };
            Il2CppException* exc = nullptr;
            Il2CppObject* boxed = il2cpp_runtime_invoke(m, nullptr, params, &exc);
            if (exc || !boxed)
            {
                // InvokeJavaProxyMethod turns managed exceptions into invocation errors itself
                if (exc)
                    Log("JNI proxy: managed exception escaped InvokeJavaProxyMethod");
                return nullptr;
            }
            return *static_cast<jobject*>(il2cpp_object_unbox(boxed));
        }

        void JNICALL ProxyFree(JNIEnv*, jclass, jlong handle)
        {
            if (handle)
                il2cpp_gchandle_free(uint32_t(handle));
        }

        void JNICALL ProxyLogException(JNIEnv*, jclass, jlong)
        {
            Log("JNI proxy: the managed side of an AndroidJavaProxy call raised an exception");
        }

        void RegisterUnityNatives(JNIEnv* env)
        {
            jclass rh = env->FindClass("com/unity3d/player/ReflectionHelper");
            if (!rh)
            {
                env->ExceptionClear();
                Log("JNI: com.unity3d.player.ReflectionHelper not on the class path (dur.bat jvm GAME): AndroidJavaProxy unavailable");
                return;
            }
            JNINativeMethod natives[] = {
                { const_cast<char*>("nativeProxyInvoke"), const_cast<char*>("(JLjava/lang/String;[Ljava/lang/Object;)Ljava/lang/Object;"), reinterpret_cast<void*>(&ProxyInvoke) },
                { const_cast<char*>("nativeProxyFinalize"), const_cast<char*>("(J)V"), reinterpret_cast<void*>(&ProxyFree) },
                { const_cast<char*>("nativeProxyJNIFreeGCHandle"), const_cast<char*>("(J)V"), reinterpret_cast<void*>(&ProxyFree) },
                { const_cast<char*>("nativeProxyLogJNIInvokeException"), const_cast<char*>("(J)V"), reinterpret_cast<void*>(&ProxyLogException) },
            };
            jint r = env->RegisterNatives(rh, natives, 4);
            if (r != JNI_OK)
                env->ExceptionClear();
            Log("JNI: Unity's ReflectionHelper natives %s (AndroidJavaProxy)", r == JNI_OK ? "registered" : "NOT registered");
            env->DeleteLocalRef(rh);
        }
    }

    void InstallUnityNatives() { OnStart(&RegisterUnityNatives); }
}
