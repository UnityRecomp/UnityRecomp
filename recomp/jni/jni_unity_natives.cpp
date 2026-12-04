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
#include "jni_icalls.h"

#include "il2cpp-api.h"
#include "il2cpp-class-internals.h"
#include "il2cpp-object-internals.h"

namespace dur::jni
{
    namespace
    {
        const MethodInfo* ProxyHelper(const char* method, int parameters)
        {
            const char* modules[] = { "UnityEngine.AndroidJNIModule", "UnityEngine.CoreModule" };
            for (const char* module : modules)
            {
                const Il2CppAssembly* assembly = il2cpp_domain_assembly_open(il2cpp_domain_get(), module);
                if (!assembly)
                    continue;
                Il2CppClass* helper = il2cpp_class_from_name(il2cpp_assembly_get_image(assembly),
                                                            "UnityEngine", "_AndroidJNIHelper");
                if (helper)
                    if (const auto* found = il2cpp_class_get_method_from_name(helper, method, parameters))
                        return found;
            }
            return nullptr;
        }

        void AttachToIl2Cpp()
        {
            if (!il2cpp_thread_current())
                il2cpp_thread_attach(il2cpp_domain_get());
        }

        jobject JNICALL ProxyInvoke(JNIEnv* env, jclass, jlong handle, jstring method, jobjectArray args)
        {
            AttachToIl2Cpp();
            static const MethodInfo* m = ProxyHelper("InvokeJavaProxyMethod", 3);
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

        jobject JNICALL ProxyInvokeInt(JNIEnv* env, jclass type, jint handle, jstring method, jobjectArray args)
        {
            return ProxyInvoke(env, type, static_cast<uint32_t>(handle), method, args);
        }

        void JNICALL ProxyFreeInt(JNIEnv* env, jclass type, jint handle)
        {
            ProxyFree(env, type, static_cast<uint32_t>(handle));
        }

        void JNICALL ProxyLogExceptionLegacy(JNIEnv* env, jclass type)
        {
            ProxyLogException(env, type, 0);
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
            const bool legacy = env->GetStaticMethodID(rh, "nativeProxyInvoke",
                "(ILjava/lang/String;[Ljava/lang/Object;)Ljava/lang/Object;") != nullptr;
            if (env->ExceptionCheck())
                env->ExceptionClear();

            JNINativeMethod current[] = {
                { const_cast<char*>("nativeProxyInvoke"), const_cast<char*>("(JLjava/lang/String;[Ljava/lang/Object;)Ljava/lang/Object;"), reinterpret_cast<void*>(&ProxyInvoke) },
                { const_cast<char*>("nativeProxyFinalize"), const_cast<char*>("(J)V"), reinterpret_cast<void*>(&ProxyFree) },
                { const_cast<char*>("nativeProxyJNIFreeGCHandle"), const_cast<char*>("(J)V"), reinterpret_cast<void*>(&ProxyFree) },
                { const_cast<char*>("nativeProxyLogJNIInvokeException"), const_cast<char*>("(J)V"), reinterpret_cast<void*>(&ProxyLogException) },
            };
            JNINativeMethod unity2018[] = {
                { const_cast<char*>("nativeProxyInvoke"), const_cast<char*>("(ILjava/lang/String;[Ljava/lang/Object;)Ljava/lang/Object;"), reinterpret_cast<void*>(&ProxyInvokeInt) },
                { const_cast<char*>("nativeProxyFinalize"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&ProxyFreeInt) },
                { const_cast<char*>("nativeProxyLogJNIInvokeException"), const_cast<char*>("()V"), reinterpret_cast<void*>(&ProxyLogExceptionLegacy) },
            };
            const jint r = legacy ? env->RegisterNatives(rh, unity2018, 3) : env->RegisterNatives(rh, current, 4);
            if (r != JNI_OK)
                env->ExceptionClear();
            Log("JNI: Unity's ReflectionHelper natives %s (AndroidJavaProxy)", r == JNI_OK ? "registered" : "NOT registered");
            env->DeleteLocalRef(rh);
        }
    }

#if DUR_TYPED_ANDROID_JNI
    intptr_t CreateLegacyProxy(void* value)
    {
        static const MethodInfo* create = ProxyHelper("CreateJavaProxy", 2);
        auto* proxy = static_cast<Il2CppObject*>(value);
        if (!create || !proxy)
            il2cpp_raise_exception(il2cpp_exception_from_name_msg(il2cpp_get_corlib(), "System",
                "InvalidOperationException", "Unity 2018 managed Java proxy helper is unavailable"));
        uint32_t handle = il2cpp_gchandle_new(proxy, false);
        void* parameters[] = { &handle, proxy };
        Il2CppException* exception = nullptr;
        Il2CppObject* boxed = il2cpp_runtime_invoke(create, nullptr, parameters, &exception);
        intptr_t result = boxed ? *static_cast<intptr_t*>(il2cpp_object_unbox(boxed)) : 0;
        if (!result || exception)
            il2cpp_gchandle_free(handle);
        if (exception)
            il2cpp_raise_exception(exception);
        return result;
    }
#endif

    void InstallUnityNatives() { OnStart(&RegisterUnityNatives); }
}
