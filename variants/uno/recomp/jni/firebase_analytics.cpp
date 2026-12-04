#include "jvm_host.h"
#include "il2cpp-api.h"
#include "vm/PlatformInvoke.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace dur::jni
{
    bool ConfigureForGame();

    namespace
    {
        [[noreturn]] void Fail(JNIEnv* env, const char* reason)
        {
            if (env && env->ExceptionCheck())
                env->ExceptionDescribe();
            il2cpp_raise_exception(il2cpp_exception_from_name_msg(
                il2cpp_get_corlib(), "System", "InvalidOperationException", reason));
        }

        struct AnalyticsCall
        {
            JNIEnv* env;
            jclass type;
            jobject instance;

            explicit AnalyticsCall(JNIEnv* e) : env(e)
            {
                jclass host = env->FindClass("dur/android/HostRuntime");
                if (!host)
                    Fail(env, "Firebase Analytics: the Android context is unavailable");
                jfieldID field = env->GetStaticFieldID(host, "context", "Ldur/android/HostContext;");
                jobject context = field ? env->GetStaticObjectField(host, field) : nullptr;
                if (!context)
                    Fail(env, "Firebase Analytics: the Android context is unavailable");
                type = env->FindClass("com/google/firebase/analytics/FirebaseAnalytics");
                if (!type)
                    Fail(env, "Firebase Analytics: the Android SDK is absent");
                jmethodID get = env->GetStaticMethodID(type, "getInstance",
                    "(Landroid/content/Context;)Lcom/google/firebase/analytics/FirebaseAnalytics;");
                instance = get ? env->CallStaticObjectMethod(type, get, context) : nullptr;
                if (!instance || env->ExceptionCheck())
                    Fail(env, "Firebase Analytics: the Android SDK failed to initialize");
            }

            jstring String(const char* value) const
            {
                if (!value)
                    return nullptr;
                int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, nullptr, 0);
                if (!count)
                    Fail(env, "Firebase Analytics: invalid UTF-8 argument");
                std::wstring utf16(count, L'\0');
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, &utf16[0], count);
                jstring result = env->NewString(reinterpret_cast<const jchar*>(utf16.data()), count - 1);
                if (!result)
                    Fail(env, "Firebase Analytics: failed to allocate a Java string");
                return result;
            }

            void Invoke(const char* method, const char* signature, const jvalue* args) const
            {
                jmethodID id = env->GetMethodID(type, method, signature);
                if (id)
                    env->CallVoidMethodA(instance, id, args);
                if (!id || env->ExceptionCheck())
                    Fail(env, "Firebase Analytics: the Android SDK call failed");
            }
        };

        struct LocalFrame
        {
            JNIEnv* env = Env();
            LocalFrame()
            {
                if (!env || env->PushLocalFrame(16) != JNI_OK)
                    Fail(env, "Firebase Analytics: unable to attach to the Android runtime");
            }
            ~LocalFrame() { env->PopLocalFrame(nullptr); }
        };

        // The list and Variant handles were created by the same Windows
        // Firebase DLL. Read them through its SWIG exports.
        template <class T>
        T DesktopExport(const char* name)
        {
            HMODULE module = GetModuleHandleW(L"FirebaseCppApp-13_2_0.dll");
            FARPROC symbol = module ? GetProcAddress(module, name) : nullptr;
            if (!symbol)
                Fail(nullptr, "Firebase Analytics: a Firebase container export is missing");
            return reinterpret_cast<T>(symbol);
        }

        // Only the analytics ID future comes from Java. Remote Config and
        // other Windows Firebase futures keep using the DLL's original ABI.
        enum FutureStatus { Complete, Pending, Invalid };
        struct AnalyticsIdFuture
        {
            jobject task = nullptr;
            std::mutex mutex;
            FutureStatus status = Pending;
            int error = 0;
            bool hasValue = false;
            std::string value;
            std::string errorMessage;

            ~AnalyticsIdFuture()
            {
                if (task)
                    if (auto* env = Env())
                        env->DeleteGlobalRef(task);
            }
        };

        using Completion = void (*)(int32_t);
        std::mutex g_asyncLock;
        std::unordered_map<void*, std::shared_ptr<AnalyticsIdFuture>> g_idTasks;
        std::unordered_map<void*, std::shared_ptr<char>> g_idCallbacks;

        std::shared_ptr<AnalyticsIdFuture> IdTask(void* handle)
        {
            std::lock_guard<std::mutex> lock(g_asyncLock);
            auto item = g_idTasks.find(handle);
            return item == g_idTasks.end() ? nullptr : item->second;
        }

        void* GetAnalyticsInstanceId()
        {
            LocalFrame frame;
            AnalyticsCall call(frame.env);
            jmethodID get = frame.env->GetMethodID(call.type, "getAppInstanceId", "()Lcom/google/android/gms/tasks/Task;");
            jobject task = get ? frame.env->CallObjectMethod(call.instance, get) : nullptr;
            if (!task || frame.env->ExceptionCheck())
                Fail(frame.env, "Firebase Analytics: failed to request the app instance ID");
            auto future = std::make_shared<AnalyticsIdFuture>();
            future->task = frame.env->NewGlobalRef(task);
            if (!future->task)
                Fail(frame.env, "Firebase Analytics: failed to keep the app instance ID task");
            void* handle = future.get();
            std::lock_guard<std::mutex> lock(g_asyncLock);
            g_idTasks.emplace(handle, std::move(future));
            return handle;
        }

        std::string JavaString(JNIEnv* env, jstring value)
        {
            if (!value)
                return {};
            const char* raw = env->GetStringUTFChars(value, nullptr);
            if (!raw)
                return {};
            std::string text(raw);
            env->ReleaseStringUTFChars(value, raw);
            return text;
        }

        void AwaitAnalyticsId(const std::shared_ptr<AnalyticsIdFuture>& future)
        {
            JNIEnv* env = Env();
            std::string value;
            std::string error = "Firebase Analytics: failed to await the Android app instance ID";
            bool success = false;
            bool hasValue = false;
            if (env && env->PushLocalFrame(16) == JNI_OK)
            {
                jclass tasks = env->FindClass("com/google/android/gms/tasks/Tasks");
                jclass unit = tasks ? env->FindClass("java/util/concurrent/TimeUnit") : nullptr;
                jfieldID seconds = unit ? env->GetStaticFieldID(unit, "SECONDS", "Ljava/util/concurrent/TimeUnit;") : nullptr;
                jmethodID await = seconds ? env->GetStaticMethodID(tasks, "await",
                    "(Lcom/google/android/gms/tasks/Task;JLjava/util/concurrent/TimeUnit;)Ljava/lang/Object;") : nullptr;
                if (await)
                {
                    jobject timeoutUnit = env->GetStaticObjectField(unit, seconds);
                    if (timeoutUnit)
                    {
                        auto result = static_cast<jstring>(env->CallStaticObjectMethod(tasks, await, future->task, jlong(30), timeoutUnit));
                        success = !env->ExceptionCheck();
                        if (success)
                        {
                            hasValue = result != nullptr;
                            value = JavaString(env, result);
                        }
                    }
                }
                if (jthrowable exception = env->ExceptionOccurred())
                {
                    success = false;
                    env->ExceptionClear();
                    jclass exceptionType = env->GetObjectClass(exception);
                    jmethodID toString = env->GetMethodID(exceptionType, "toString", "()Ljava/lang/String;");
                    if (toString)
                    {
                        auto message = static_cast<jstring>(env->CallObjectMethod(exception, toString));
                        if (!env->ExceptionCheck() && message)
                            error = JavaString(env, message);
                    }
                    if (env->ExceptionCheck())
                        env->ExceptionClear();
                }
                env->PopLocalFrame(nullptr);
            }
            std::lock_guard<std::mutex> lock(future->mutex);
            future->value = std::move(value);
            future->hasValue = success && hasValue;
            if (!success)
            {
                future->error = -1;
                future->errorMessage = std::move(error);
            }
            future->status = Complete;
        }

        void* IdUpcast(void* handle)
        {
            if (IdTask(handle))
                return handle;
            static auto original = DesktopExport<void* (*)(void*)>("Firebase_App_CSharp_FutureString_SWIGUpcast");
            return original(handle);
        }

        void* IdOnCompletion(void* handle, Completion callback, int32_t key)
        {
            auto future = IdTask(handle);
            if (!future)
            {
                static auto original = DesktopExport<void* (*)(void*, Completion, int32_t)>("Firebase_App_CSharp_FutureString_SWIG_OnCompletion");
                return original(handle, callback, key);
            }
            auto token = std::make_shared<char>(0);
            void* id = token.get();
            {
                std::lock_guard<std::mutex> lock(g_asyncLock);
                g_idCallbacks.emplace(id, token);
            }
            try
            {
                std::thread([future, callback, key, token] {
                    AwaitAnalyticsId(future);
                    {
                        std::lock_guard<std::mutex> lock(g_asyncLock);
                        if (!g_idCallbacks.count(token.get()))
                            return;
                    }
                    if (callback)
                        callback(key); // the generated reverse wrapper attaches to IL2CPP
                }).detach();
            }
            catch (...)
            {
                std::lock_guard<std::mutex> lock(g_asyncLock);
                g_idCallbacks.erase(id);
                Fail(nullptr, "Firebase Analytics: could not start an app instance ID waiter");
            }
            return id;
        }

        void IdFreeCompletion(void* data)
        {
            {
                std::lock_guard<std::mutex> lock(g_asyncLock);
                if (g_idCallbacks.erase(data))
                    return;
            }
            static auto original = DesktopExport<void (*)(void*)>("Firebase_App_CSharp_FutureString_SWIG_FreeCompletionData");
            original(data);
        }

        void IdDelete(void* handle)
        {
            if (auto future = IdTask(handle))
            {
                std::lock_guard<std::mutex> lock(g_asyncLock);
                g_idTasks.erase(handle);
                return;
            }
            static auto original = DesktopExport<void (*)(void*)>("Firebase_App_CSharp_delete_FutureString");
            original(handle);
        }

        int IdStatus(void* handle)
        {
            if (auto future = IdTask(handle))
            {
                std::lock_guard<std::mutex> lock(future->mutex);
                return future->status;
            }
            static auto original = DesktopExport<int (*)(void*)>("Firebase_App_CSharp_FutureBase_status");
            return original(handle);
        }

        int IdError(void* handle)
        {
            if (auto future = IdTask(handle))
            {
                std::lock_guard<std::mutex> lock(future->mutex);
                return future->error;
            }
            static auto original = DesktopExport<int (*)(void*)>("Firebase_App_CSharp_FutureBase_error");
            return original(handle);
        }

        template <std::string AnalyticsIdFuture::*Field>
        char* IdString(void* handle, const char* exportName)
        {
            if (auto future = IdTask(handle))
            {
                std::lock_guard<std::mutex> lock(future->mutex);
                if (Field == &AnalyticsIdFuture::value && !future->hasValue)
                    return nullptr;
                const std::string& text = future.get()->*Field;
                char* result = il2cpp::vm::PlatformInvoke::MarshalAllocateStringBuffer<char>(text.size() + 1);
                std::memcpy(result, text.c_str(), text.size() + 1);
                return result;
            }
            static auto original = DesktopExport<char* (*)(void*)>(exportName);
            return original(handle);
        }

        char* IdResult(void* handle)
        {
            return IdString<&AnalyticsIdFuture::value>(handle, "Firebase_App_CSharp_FutureString_GetResult");
        }

        char* IdErrorMessage(void* handle)
        {
            return IdString<&AnalyticsIdFuture::errorMessage>(handle, "Firebase_App_CSharp_FutureBase_error_message");
        }

        void SetUserId(const char* value)
        {
            LocalFrame frame;
            AnalyticsCall call(frame.env);
            jvalue arg{};
            arg.l = call.String(value);
            call.Invoke("setUserId", "(Ljava/lang/String;)V", &arg);
        }

        void SetUserProperty(const char* name, const char* value)
        {
            LocalFrame frame;
            AnalyticsCall call(frame.env);
            jvalue args[2]{};
            args[0].l = call.String(name);
            args[1].l = call.String(value);
            call.Invoke("setUserProperty", "(Ljava/lang/String;Ljava/lang/String;)V", args);
        }

        void SetCollectionEnabled(bool enabled)
        {
            LocalFrame frame;
            AnalyticsCall call(frame.env);
            jvalue arg{};
            arg.z = enabled ? JNI_TRUE : JNI_FALSE;
            call.Invoke("setAnalyticsCollectionEnabled", "(Z)V", &arg);
        }

        void LogEvent(const char* name)
        {
            LocalFrame frame;
            AnalyticsCall call(frame.env);
            jvalue args[2]{};
            args[0].l = call.String(name);
            call.Invoke("logEvent", "(Ljava/lang/String;Landroid/os/Bundle;)V", args);
        }

        void LogEventWithValue(const AnalyticsCall& call, const char* name, const char* key, jvalue value,
                               const char* put, const char* signature)
        {
            auto* env = call.env;
            jclass type = env->FindClass("android/os/Bundle");
            if (!type)
                Fail(env, "Firebase Analytics: Android Bundle is unavailable");
            jmethodID constructor = env->GetMethodID(type, "<init>", "()V");
            jobject bundle = constructor ? env->NewObject(type, constructor) : nullptr;
            if (!bundle)
                Fail(env, "Firebase Analytics: failed to create an event parameter bundle");
            jmethodID setter = env->GetMethodID(type, put, signature);
            if (!setter)
                Fail(env, "Firebase Analytics: unsupported event parameter type");
            jvalue pair[2]{};
            pair[0].l = call.String(key);
            pair[1] = value;
            env->CallVoidMethodA(bundle, setter, pair);
            if (env->ExceptionCheck())
                Fail(env, "Firebase Analytics: failed to set an event parameter");
            jvalue args[2]{};
            args[0].l = call.String(name);
            args[1].l = bundle;
            call.Invoke("logEvent", "(Ljava/lang/String;Landroid/os/Bundle;)V", args);
        }

        void LogStringEvent(const char* name, const char* key, const char* value)
        {
            LocalFrame frame;
            AnalyticsCall call(frame.env);
            jvalue arg{};
            arg.l = call.String(value);
            LogEventWithValue(call, name, key, arg, "putString", "(Ljava/lang/String;Ljava/lang/String;)V");
        }

        void LogDoubleEvent(const char* name, const char* key, double value)
        {
            LocalFrame frame;
            AnalyticsCall call(frame.env);
            jvalue arg{};
            arg.d = value;
            LogEventWithValue(call, name, key, arg, "putDouble", "(Ljava/lang/String;D)V");
        }

        void LogLongEvent(const char* name, const char* key, int64_t value)
        {
            LocalFrame frame;
            AnalyticsCall call(frame.env);
            jvalue arg{};
            arg.j = value;
            LogEventWithValue(call, name, key, arg, "putLong", "(Ljava/lang/String;J)V");
        }

        void LogIntEvent(const char* name, const char* key, int32_t value)
        {
            LogLongEvent(name, key, value);
        }

        void LogParameterListEvent(const char* name, void* keys, void* values)
        {
            using GetSize = uint32_t (*)(void*);
            static auto keyCount = DesktopExport<GetSize>("Firebase_App_CSharp_StringList_size");
            static auto valueCount = DesktopExport<GetSize>("Firebase_App_CSharp_VariantList_size");
            static auto getKey = DesktopExport<char* (*)(void*, int32_t)>("Firebase_App_CSharp_StringList_getitem");
            static auto getValue = DesktopExport<void* (*)(void*, int32_t)>("Firebase_App_CSharp_VariantList_getitem");
            static auto variantType = DesktopExport<int (*)(void*)>("Firebase_App_CSharp_Variant_type");
            static auto isString = DesktopExport<bool (*)(void*)>("Firebase_App_CSharp_Variant_is_string");
            static auto stringValue = DesktopExport<char* (*)(void*)>("Firebase_App_CSharp_Variant_string_value");
            static auto intValue = DesktopExport<int64_t (*)(void*)>("Firebase_App_CSharp_Variant_int64_value");
            static auto doubleValue = DesktopExport<double (*)(void*)>("Firebase_App_CSharp_Variant_double_value");
            static auto boolValue = DesktopExport<bool (*)(void*)>("Firebase_App_CSharp_Variant_bool_value");
            if (!keys || !values || keyCount(keys) != valueCount(values))
                Fail(nullptr, "Firebase Analytics: event parameter lists do not match");

            LocalFrame frame;
            AnalyticsCall call(frame.env);
            JNIEnv* env = frame.env;
            jclass type = env->FindClass("android/os/Bundle");
            jmethodID ctor = type ? env->GetMethodID(type, "<init>", "()V") : nullptr;
            jobject bundle = ctor ? env->NewObject(type, ctor) : nullptr;
            if (!bundle)
                Fail(env, "Firebase Analytics: failed to create an event parameter bundle");
            const auto release = &il2cpp::vm::PlatformInvoke::MarshalFree;
            using MarshaledString = std::unique_ptr<char, decltype(release)>;
            uint32_t count = keyCount(keys);
            for (uint32_t i = 0; i < count; ++i)
            {
                MarshaledString key(getKey(keys, i), release);
                void* value = getValue(values, i);
                jvalue pair[2]{};
                pair[0].l = call.String(key.get());
                jmethodID setter;
                if (isString(value))
                {
                    MarshaledString string(stringValue(value), release);
                    pair[1].l = call.String(string.get());
                    setter = env->GetMethodID(type, "putString", "(Ljava/lang/String;Ljava/lang/String;)V");
                }
                else
                {
                    enum VariantType { Null, Int64, Double, Bool };
                    switch (variantType(value))
                    {
                    case Null:
                        setter = env->GetMethodID(type, "putString", "(Ljava/lang/String;Ljava/lang/String;)V");
                        break;
                    case Int64:
                        pair[1].j = intValue(value);
                        setter = env->GetMethodID(type, "putLong", "(Ljava/lang/String;J)V");
                        break;
                    case Double:
                        pair[1].d = doubleValue(value);
                        setter = env->GetMethodID(type, "putDouble", "(Ljava/lang/String;D)V");
                        break;
                    case Bool:
                        pair[1].j = boolValue(value) ? 1 : 0;
                        setter = env->GetMethodID(type, "putLong", "(Ljava/lang/String;J)V");
                        break;
                    default:
                        Fail(env, "Firebase Analytics: unsupported Variant in event parameters");
                    }
                }
                if (!setter)
                    Fail(env, "Firebase Analytics: failed to resolve a Bundle parameter setter");
                env->CallVoidMethodA(bundle, setter, pair);
                if (env->ExceptionCheck())
                    Fail(env, "Firebase Analytics: failed to set an event parameter");
                env->DeleteLocalRef(pair[0].l);
                if (isString(value))
                    env->DeleteLocalRef(pair[1].l);
            }
            jvalue args[2]{};
            args[0].l = call.String(name);
            args[1].l = bundle;
            call.Invoke("logEvent", "(Ljava/lang/String;Landroid/os/Bundle;)V", args);
        }
    }

    void* FirebaseAnalyticsPInvoke(const char* module, size_t moduleLength, const char* name, size_t nameLength)
    {
        constexpr char supported[] = "FirebaseCppApp-13_2_0";
        if (moduleLength != sizeof(supported) - 1 || std::memcmp(module, supported, sizeof(supported) - 1) != 0)
            return nullptr;
        const std::string entry(name, nameLength);
        if (!ConfigureForGame())
            return nullptr;
        if (entry == "Firebase_Analytics_CSharp_GetAnalyticsInstanceId")
            return reinterpret_cast<void*>(&GetAnalyticsInstanceId);
        if (entry == "Firebase_App_CSharp_FutureString_SWIGUpcast")
            return reinterpret_cast<void*>(&IdUpcast);
        if (entry == "Firebase_App_CSharp_FutureString_SWIG_OnCompletion")
            return reinterpret_cast<void*>(&IdOnCompletion);
        if (entry == "Firebase_App_CSharp_FutureString_SWIG_FreeCompletionData")
            return reinterpret_cast<void*>(&IdFreeCompletion);
        if (entry == "Firebase_App_CSharp_delete_FutureString")
            return reinterpret_cast<void*>(&IdDelete);
        if (entry == "Firebase_App_CSharp_FutureBase_status")
            return reinterpret_cast<void*>(&IdStatus);
        if (entry == "Firebase_App_CSharp_FutureBase_error")
            return reinterpret_cast<void*>(&IdError);
        if (entry == "Firebase_App_CSharp_FutureBase_error_message")
            return reinterpret_cast<void*>(&IdErrorMessage);
        if (entry == "Firebase_App_CSharp_FutureString_GetResult")
            return reinterpret_cast<void*>(&IdResult);
        if (entry == "Firebase_Analytics_CSharp_SetUserId")
            return reinterpret_cast<void*>(&SetUserId);
        if (entry == "Firebase_Analytics_CSharp_SetUserProperty")
            return reinterpret_cast<void*>(&SetUserProperty);
        if (entry == "Firebase_Analytics_CSharp_SetAnalyticsCollectionEnabled")
            return reinterpret_cast<void*>(&SetCollectionEnabled);
        if (entry == "Firebase_Analytics_CSharp_LogEvent__SWIG_0")
            return reinterpret_cast<void*>(&LogStringEvent);
        if (entry == "Firebase_Analytics_CSharp_LogEvent__SWIG_1")
            return reinterpret_cast<void*>(&LogDoubleEvent);
        if (entry == "Firebase_Analytics_CSharp_LogEvent__SWIG_2")
            return reinterpret_cast<void*>(&LogLongEvent);
        if (entry == "Firebase_Analytics_CSharp_LogEvent__SWIG_3")
            return reinterpret_cast<void*>(&LogIntEvent);
        if (entry == "Firebase_Analytics_CSharp_LogEvent__SWIG_4")
            return reinterpret_cast<void*>(&LogEvent);
        if (entry == "Firebase_Analytics_CSharp_LogEvent__SWIG_5")
            return reinterpret_cast<void*>(&LogParameterListEvent);
        return nullptr;
    }
}
