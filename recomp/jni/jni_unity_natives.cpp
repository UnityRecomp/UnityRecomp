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

#include <cctype>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <regex>
#include <string>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// il2cpp-api.cpp is compiled with this renamed (build_gameassembly.py); the exported
// il2cpp_runtime_invoke (engine_compat.cpp) is the engine's entry and pumps these queues
extern "C" Il2CppObject* dur_orig_il2cpp_runtime_invoke(const MethodInfo* method, void* obj, void** params, Il2CppException** exc);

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

        // ---- UnityPlayer.UnitySendMessage (Java -> C#) ---------------------------------
        // On a device libunity.so registers nativeUnitySendMessage and queues each message
        // for the player loop, which calls GameObject.SendMessage(method, text) on the main
        // thread. UnitySendMessage itself drops the message unless the Java side believes the
        // native libraries were loaded (NativeLoader.load returned true, which the
        // UnityPlayer constructor asks for): see NativeLoaderLoad and
        // HostRuntime.markUnityNativeLoaded.
        struct UnityMessage { std::string object, method, text; };
        std::mutex g_messageLock;
        std::deque<UnityMessage> g_messages;

        std::string Utf(JNIEnv* env, jstring s)
        {
            if (!s)
                return {};
            const char* c = env->GetStringUTFChars(s, nullptr);
            std::string out = c ? c : "";
            if (c)
                env->ReleaseStringUTFChars(s, c);
            return out;
        }

        void JNICALL NativeUnitySendMessage(JNIEnv* env, jclass, jstring object, jstring method, jbyteArray message)
        {
            UnityMessage m{ Utf(env, object), Utf(env, method), {} };
            if (message)
            {
                const jsize n = env->GetArrayLength(message);
                m.text.resize(size_t(n));
                if (n)
                    env->GetByteArrayRegion(message, 0, n, reinterpret_cast<jbyte*>(&m.text[0]));
            }
            if (Trace())
                Log("UnitySendMessage: queued %s.%s (%zu bytes)", m.object.c_str(), m.method.c_str(), m.text.size());
            std::lock_guard<std::mutex> guard(g_messageLock);
            g_messages.push_back(std::move(m));
        }

        // The Unity player is already loaded in this process (UnityPlayer.dll + GameAssembly):
        // the answer libmain.so gives on a device once it has loaded libunity.so.
        jboolean JNICALL NativeLoaderLoad(JNIEnv* env, jclass, jstring dir)
        {
            Log("JNI: NativeLoader.load(%s): the Unity player is already loaded in this process", Utf(env, dir).c_str());
            return JNI_TRUE;
        }

        // The in-process player cannot be unloaded: the Java side keeps it marked as loaded.
        jboolean JNICALL NativeLoaderUnload(JNIEnv*, jclass)
        {
            Log("JNI: NativeLoader.unload: the in-process Unity player stays loaded");
            return JNI_FALSE;
        }

        DWORD MainThread()
        {
            static DWORD id = 0;
            if (id)
                return id;
            EnumWindows([](HWND w, LPARAM out) -> BOOL
            {
                DWORD pid = 0;
                DWORD tid = GetWindowThreadProcessId(w, &pid);
                wchar_t name[32];
                if (pid != GetCurrentProcessId() || !GetClassNameW(w, name, 32) || wcscmp(name, L"UnityWndClass") != 0)
                    return TRUE;
                *reinterpret_cast<DWORD*>(out) = tid;
                return FALSE;
            }, reinterpret_cast<LPARAM>(&id));
            return id;
        }

        // DUR_TRACE_UNITYMSG=1: the text of each message, with the value of every key that
        // names a credential (token, openid, key, secret, session, password) replaced by its length
        std::string Redacted(const std::string& text)
        {
            static const std::regex pair(R"re("([^"]*)"\s*:\s*("(?:[^"\\]|\\.)*"|[^,}\]]+))re");
            std::string out;
            auto begin = text.cbegin();
            std::smatch m;
            while (std::regex_search(begin, text.cend(), m, pair))
            {
                out.append(begin, m[0].first);
                std::string key = m[1].str(), lower;
                for (char c : key)
                    lower += char(std::tolower(static_cast<unsigned char>(c)));
                const bool secret = lower.find("token") != std::string::npos || lower.find("openid") != std::string::npos ||
                    lower.find("key") != std::string::npos || lower.find("secret") != std::string::npos ||
                    lower.find("session") != std::string::npos || lower.find("password") != std::string::npos;
                out += "\"" + key + "\":" + (secret ? "<" + std::to_string(m[2].length()) + " chars>" : m[2].str());
                begin = m[0].second;
            }
            out.append(begin, text.cend());
            return out.size() > 1500 ? out.substr(0, 1500) + "..." : out;
        }

        void Deliver(const UnityMessage& m)
        {
            static const bool traceText = [] { const char* v = std::getenv("DUR_TRACE_UNITYMSG"); return v && *v == '1'; }();
            if (traceText)
                Log("UnitySendMessage text %s.%s: %s", m.object.c_str(), m.method.c_str(), Redacted(m.text).c_str());
            static Il2CppClass* gameObject = []() -> Il2CppClass* {
                const Il2CppAssembly* a = il2cpp_domain_assembly_open(il2cpp_domain_get(), "UnityEngine.CoreModule");
                if (!a)
                    a = il2cpp_domain_assembly_open(il2cpp_domain_get(), "UnityEngine");
                return a ? il2cpp_class_from_name(il2cpp_assembly_get_image(a), "UnityEngine", "GameObject") : nullptr;
            }();
            static const MethodInfo* find = gameObject ? il2cpp_class_get_method_from_name(gameObject, "Find", 1) : nullptr;
            static const MethodInfo* send = gameObject ? il2cpp_class_get_method_from_name(gameObject, "SendMessage", 3) : nullptr;
            if (!find || !send)
            {
                Log("UnitySendMessage: UnityEngine.GameObject.Find/SendMessage not found; message %s.%s not delivered",
                    m.object.c_str(), m.method.c_str());
                return;
            }
            Il2CppException* exc = nullptr;
            void* findArgs[1] = { il2cpp_string_new(m.object.c_str()) };
            Il2CppObject* target = dur_orig_il2cpp_runtime_invoke(find, nullptr, findArgs, &exc);
            if (exc || !target)
            {
                // Unity's own message for this case
                Log("UnitySendMessage: object %s not found!", m.object.c_str());
                return;
            }
            int32_t options = 1;  // SendMessageOptions.DontRequireReceiver
            void* sendArgs[3] = { il2cpp_string_new(m.method.c_str()), il2cpp_string_new_len(m.text.data(), uint32_t(m.text.size())), &options };
            dur_orig_il2cpp_runtime_invoke(send, target, sendArgs, &exc);
            if (exc)
                Log("UnitySendMessage: %s.%s raised a managed exception", m.object.c_str(), m.method.c_str());
            else
                Log("UnitySendMessage: delivered %s.%s (%zu bytes)", m.object.c_str(), m.method.c_str(), m.text.size());
        }

        void RegisterUnityNatives(JNIEnv* env)
        {
            if (jclass player = env->FindClass("com/unity3d/player/UnityPlayer"))
            {
                JNINativeMethod sm[] = {
                    { const_cast<char*>("nativeUnitySendMessage"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;[B)V"), reinterpret_cast<void*>(&NativeUnitySendMessage) },
                };
                const jint r = env->RegisterNatives(player, sm, 1);
                if (r != JNI_OK)
                    env->ExceptionClear();
                Log("JNI: UnityPlayer.nativeUnitySendMessage %s", r == JNI_OK ? "registered (Java -> C# messages)" : "NOT registered");
                env->DeleteLocalRef(player);
                // after UnityPlayer's static initializer loaded libmain (main.dll), whose
                // JNI_OnLoad registers its own NativeLoader natives (dlopen of libunity.so)
                if (jclass loader = env->FindClass("com/unity3d/player/NativeLoader"))
                {
                    JNINativeMethod nl[] = {
                        { const_cast<char*>("load"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&NativeLoaderLoad) },
                        { const_cast<char*>("unload"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&NativeLoaderUnload) },
                    };
                    if (env->RegisterNatives(loader, nl, 2) != JNI_OK)
                        env->ExceptionClear();
                    env->DeleteLocalRef(loader);
                }
                else
                    env->ExceptionClear();
                // the UnityPlayer constructor's library check, which the host does not run
                if (jclass rt = env->FindClass("dur/android/HostRuntime"))
                {
                    jmethodID mark = env->GetStaticMethodID(rt, "markUnityNativeLoaded", "()Ljava/lang/String;");
                    if (mark)
                    {
                        auto text = static_cast<jstring>(env->CallStaticObjectMethod(rt, mark));
                        if (env->ExceptionCheck())
                        {
                            env->ExceptionDescribe();
                            env->ExceptionClear();
                        }
                        else
                            Log("JNI: %s", Utf(env, text).c_str());
                    }
                    else
                        env->ExceptionClear();
                    env->DeleteLocalRef(rt);
                }
                else
                    env->ExceptionClear();
            }
            else
                env->ExceptionClear();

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

    void DeliverUnityMessages()
    {
        static bool running = false;  // main thread only: a receiver that calls Java does not re-deliver
        if (running || GetCurrentThreadId() != MainThread())
            return;
        std::deque<UnityMessage> batch;
        {
            std::lock_guard<std::mutex> guard(g_messageLock);
            if (g_messages.empty())
                return;
            batch.swap(g_messages);
        }
        running = true;
        for (const UnityMessage& m : batch)
            Deliver(m);
        running = false;
    }
}
