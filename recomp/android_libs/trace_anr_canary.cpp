// trace-anr-canary.dll: the Windows build of the app's libtrace-anr-canary.so
// (Mattel nosdk "AnrCanary", a signal ANR tracer).
//
// The Android library registers two natives on
// com.mattel.nosdk.anrcanary.tracer.AnrSignalTracer:
//   nativeInitSignalAnrDetective(String traceFile)   start detecting
//   nativeFreeSignalAnrDetective()                   stop
// On Android the "application not responding" notice is the SIGQUIT that
// system_server sends when the app's window stops dispatching input; the
// library catches it, calls AnrSignalTracer.onANRDumped() (the Java side then
// checks that the main thread is really blocked), writes the runtime's thread
// dump to traceFile and calls AnrSignalTracer.onANRDumpTrace() (which reports it).
//
// Windows has the same notice for the game's window: the shell marks a
// top-level window "not responding" when its thread stops taking input for 5 s
// (IsHungAppWindow, the same 5 s as Android's input dispatch timeout). Here a
// watcher thread looks at the process's visible top-level windows; when one
// becomes hung it does what the signal handler does: onANRDumped(), the dump
// of every Java thread (Thread.getAllStackTraces, in the "----- pid ... -----"
// layout of ART's SIGQUIT dump) into traceFile, onANRDumpTrace(). One report
// per hang; detection is armed again when the window responds.
#include <jni.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <ctime>
#include <string>
#include <thread>

namespace
{
    JavaVM* g_vm;
    jclass g_tracer;           // AnrSignalTracer (global ref)
    jmethodID g_onDumped, g_onDumpTrace;
    std::atomic<bool> g_running{false};
    std::thread g_watcher;
    std::string g_traceFile;   // UTF-8

    struct Search { DWORD pid; bool hung; };

    BOOL CALLBACK CheckWindow(HWND w, LPARAM p)
    {
        auto* s = reinterpret_cast<Search*>(p);
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == s->pid && IsWindowVisible(w) && GetWindow(w, GW_OWNER) == nullptr && IsHungAppWindow(w))
        {
            s->hung = true;
            return FALSE;
        }
        return TRUE;
    }

    bool ProcessWindowHung()
    {
        Search s{GetCurrentProcessId(), false};
        EnumWindows(CheckWindow, reinterpret_cast<LPARAM>(&s));
        return s.hung;
    }

    std::string Utf8(JNIEnv* env, jstring s)
    {
        if (!s)
            return {};
        const char* c = env->GetStringUTFChars(s, nullptr);
        std::string out = c ? c : "";
        if (c)
            env->ReleaseStringUTFChars(s, c);
        return out;
    }

    std::string ToString(JNIEnv* env, jobject o)
    {
        jclass objectClass = env->FindClass("java/lang/Object");
        jmethodID toString = env->GetMethodID(objectClass, "toString", "()Ljava/lang/String;");
        auto s = static_cast<jstring>(env->CallObjectMethod(o, toString));
        std::string out = Utf8(env, s);
        env->DeleteLocalRef(s);
        env->DeleteLocalRef(objectClass);
        return out;
    }

    // Thread.getAllStackTraces() in the layout of an ART SIGQUIT dump
    void WriteTraces(JNIEnv* env)
    {
        if (g_traceFile.empty())
            return;
        std::wstring path(MultiByteToWideChar(CP_UTF8, 0, g_traceFile.c_str(), -1, nullptr, 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, g_traceFile.c_str(), -1, path.data(), int(path.size()));
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f)
            return;
        char when[32];
        time_t now = time(nullptr);
        tm local{};
        localtime_s(&local, &now);
        strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &local);
        fprintf(f, "\n----- pid %lu at %s -----\n", GetCurrentProcessId(), when);

        jclass threadClass = env->FindClass("java/lang/Thread");
        jmethodID all = env->GetStaticMethodID(threadClass, "getAllStackTraces", "()Ljava/util/Map;");
        jmethodID getName = env->GetMethodID(threadClass, "getName", "()Ljava/lang/String;");
        jmethodID getState = env->GetMethodID(threadClass, "getState", "()Ljava/lang/Thread$State;");
        jmethodID threadId = env->GetMethodID(threadClass, "threadId", "()J");
        jmethodID isDaemon = env->GetMethodID(threadClass, "isDaemon", "()Z");
        jmethodID getPriority = env->GetMethodID(threadClass, "getPriority", "()I");
        jobject map = env->CallStaticObjectMethod(threadClass, all);
        jclass mapClass = env->FindClass("java/util/Map");
        jclass setClass = env->FindClass("java/util/Set");
        jclass iterClass = env->FindClass("java/util/Iterator");
        jclass entryClass = env->FindClass("java/util/Map$Entry");
        jobject entries = env->CallObjectMethod(map, env->GetMethodID(mapClass, "entrySet", "()Ljava/util/Set;"));
        jobject it = env->CallObjectMethod(entries, env->GetMethodID(setClass, "iterator", "()Ljava/util/Iterator;"));
        jmethodID hasNext = env->GetMethodID(iterClass, "hasNext", "()Z");
        jmethodID next = env->GetMethodID(iterClass, "next", "()Ljava/lang/Object;");
        jmethodID getKey = env->GetMethodID(entryClass, "getKey", "()Ljava/lang/Object;");
        jmethodID getValue = env->GetMethodID(entryClass, "getValue", "()Ljava/lang/Object;");
        while (!env->ExceptionCheck() && env->CallBooleanMethod(it, hasNext))
        {
            jobject entry = env->CallObjectMethod(it, next);
            jobject thread = env->CallObjectMethod(entry, getKey);
            auto frames = static_cast<jobjectArray>(env->CallObjectMethod(entry, getValue));
            auto name = static_cast<jstring>(env->CallObjectMethod(thread, getName));
            jobject state = env->CallObjectMethod(thread, getState);
            fprintf(f, "\"%s\"%s prio=%d tid=%lld %s\n", Utf8(env, name).c_str(),
                    env->CallBooleanMethod(thread, isDaemon) ? " daemon" : "",
                    env->CallIntMethod(thread, getPriority), static_cast<long long>(env->CallLongMethod(thread, threadId)),
                    ToString(env, state).c_str());
            jsize n = frames ? env->GetArrayLength(frames) : 0;
            for (jsize i = 0; i < n; i++)
            {
                jobject frame = env->GetObjectArrayElement(frames, i);
                fprintf(f, "  at %s\n", ToString(env, frame).c_str());
                env->DeleteLocalRef(frame);
            }
            fputc('\n', f);
            env->DeleteLocalRef(state);
            env->DeleteLocalRef(name);
            env->DeleteLocalRef(frames);
            env->DeleteLocalRef(thread);
            env->DeleteLocalRef(entry);
        }
        fprintf(f, "----- end %lu -----\n", GetCurrentProcessId());
        fclose(f);
        if (env->ExceptionCheck())
            env->ExceptionClear();
        env->DeleteLocalRef(it);
        env->DeleteLocalRef(entries);
        env->DeleteLocalRef(map);
        env->DeleteLocalRef(entryClass);
        env->DeleteLocalRef(iterClass);
        env->DeleteLocalRef(setClass);
        env->DeleteLocalRef(mapClass);
        env->DeleteLocalRef(threadClass);
    }

    void CallTracer(JNIEnv* env, jmethodID m)
    {
        env->CallStaticVoidMethod(g_tracer, m);
        if (env->ExceptionCheck())
        {
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
    }

    void Watch()
    {
        JNIEnv* env = nullptr;
        JavaVMAttachArgs args{JNI_VERSION_1_6, const_cast<char*>("AnrCanary-Watcher"), nullptr};
        if (g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env), &args) != JNI_OK)
            return;
        bool reported = false;
        while (g_running.load())
        {
            bool hung = ProcessWindowHung();
            if (hung && !reported)
            {
                reported = true;
                CallTracer(env, g_onDumped);
                WriteTraces(env);
                CallTracer(env, g_onDumpTrace);
            }
            else if (!hung)
                reported = false;
            for (int i = 0; i < 10 && g_running.load(); i++)
                Sleep(100);
        }
        g_vm->DetachCurrentThread();
    }

    void JNICALL Init(JNIEnv* env, jclass, jstring traceFile)
    {
        if (g_running.exchange(true))
            return;
        g_traceFile = Utf8(env, traceFile);
        g_watcher = std::thread(Watch);
    }

    void JNICALL Free(JNIEnv*, jclass)
    {
        if (!g_running.exchange(false))
            return;
        if (g_watcher.joinable())
            g_watcher.join();
    }
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*)
{
    g_vm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK)
        return JNI_ERR;
    jclass tracer = env->FindClass("com/mattel/nosdk/anrcanary/tracer/AnrSignalTracer");
    if (!tracer)
        return JNI_ERR;
    g_tracer = static_cast<jclass>(env->NewGlobalRef(tracer));
    g_onDumped = env->GetStaticMethodID(tracer, "onANRDumped", "()V");
    g_onDumpTrace = env->GetStaticMethodID(tracer, "onANRDumpTrace", "()V");
    if (!g_onDumped || !g_onDumpTrace)
        return JNI_ERR;
    const JNINativeMethod methods[] = {
        {const_cast<char*>("nativeInitSignalAnrDetective"), const_cast<char*>("(Ljava/lang/String;)V"),
         reinterpret_cast<void*>(&Init)},
        {const_cast<char*>("nativeFreeSignalAnrDetective"), const_cast<char*>("()V"), reinterpret_cast<void*>(&Free)},
    };
    if (env->RegisterNatives(tracer, methods, 2) != JNI_OK)
        return JNI_ERR;
    env->DeleteLocalRef(tracer);
    return JNI_VERSION_1_6;
}
