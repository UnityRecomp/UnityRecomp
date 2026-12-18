// Natives of the AOSP framework classes (Robolectric's android-all jar) that an
// Android device implements in its system libraries, implemented on Windows
// (layer 3 of the Android compatibility layer, UnityRecomp). Following
// the Android Translation Layer's design: the framework's Java code runs as is,
// its native entry points are answered by the host.
//
//   SystemClock      uptime / elapsed / thread time of this Windows machine
//   MessageQueue     a Win32 event per queue: Looper/Handler work, threads sleep
//                    and wake like on Android
//   Process          memory of this machine, thread priorities (no-op), cpu time
//   SystemProperties the property file the compatibility layer declares
//                    (java/android.properties: the framework version actually
//                    running and the host's identity), settable in-process
//   Log              the recompiler's log
//   Binder / Trace   no IPC and no tracing on the host: own process identity,
//                    tracing disabled
//   Linux statvfs    StatFs / Os.statvfs: the real volume (GetDiskFreeSpaceExW,
//                    64-bit) of the host folder an Android path maps to
// Methods are registered one by one, so a framework version lacking one of
// them only loses that method.
#include "jvm_host.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <exception>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <io.h>
#include <tlhelp32.h>

#pragma comment(lib, "mincore.lib")

namespace dur::jni::android
{
    namespace
    {
        jintArray JNICALL CurrentWindowGeometry(JNIEnv* env, jclass)
        {
            HWND window = nullptr;
            EnumWindows([](HWND candidate, LPARAM result) -> BOOL {
                DWORD pid = 0;
                GetWindowThreadProcessId(candidate, &pid);
                wchar_t name[32];
                if (pid != GetCurrentProcessId() || !GetClassNameW(candidate, name, int(std::size(name))) ||
                    wcscmp(name, L"UnityWndClass") != 0)
                    return TRUE;
                *reinterpret_cast<HWND*>(result) = candidate;
                return FALSE;
            }, reinterpret_cast<LPARAM>(&window));
            RECT client{};
            if (!window || !GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
                return nullptr;
            const jint values[] = { jint(client.right), jint(client.bottom), jint(GetDpiForWindow(window)) };
            jintArray result = env->NewIntArray(3);
            if (result)
                env->SetIntArrayRegion(result, 0, 3, values);
            return result;
        }

        std::mutex g_propsLock;
        std::unordered_map<std::string, std::string> g_props;
        std::vector<std::string> g_keys;  // native_find handles index this (stable)

        std::string Str(JNIEnv* e, jstring s)
        {
            if (!s)
                return std::string();
            const char* c = e->GetStringUTFChars(s, nullptr);
            std::string r(c ? c : "");
            if (c)
                e->ReleaseStringUTFChars(s, c);
            return r;
        }

        bool Lookup(const std::string& k, std::string& v)
        {
            std::lock_guard<std::mutex> g(g_propsLock);
            auto it = g_props.find(k);
            if (it == g_props.end())
                return false;
            v = it->second;
            return true;
        }

        // ---- SystemProperties ---------------------------------------------------
        jstring JNICALL PropGet(JNIEnv* e, jclass, jstring key, jstring def)
        {
            std::string v;
            if (Lookup(Str(e, key), v))
                return e->NewStringUTF(v.c_str());
            return def;
        }
        jstring JNICALL PropGet1(JNIEnv* e, jclass c, jstring key) { return PropGet(e, c, key, e->NewStringUTF("")); }
        jint JNICALL PropGetInt(JNIEnv* e, jclass, jstring key, jint def)
        {
            std::string v;
            return Lookup(Str(e, key), v) && !v.empty() ? jint(strtol(v.c_str(), nullptr, 0)) : def;
        }
        jlong JNICALL PropGetLong(JNIEnv* e, jclass, jstring key, jlong def)
        {
            std::string v;
            return Lookup(Str(e, key), v) && !v.empty() ? jlong(_strtoi64(v.c_str(), nullptr, 0)) : def;
        }
        jboolean ParseBool(const std::string& v, jboolean def)
        {
            if (v == "1" || v == "y" || v == "yes" || v == "on" || v == "true")
                return JNI_TRUE;
            if (v == "0" || v == "n" || v == "no" || v == "off" || v == "false")
                return JNI_FALSE;
            return def;
        }
        jboolean JNICALL PropGetBool(JNIEnv* e, jclass, jstring key, jboolean def)
        {
            std::string v;
            return Lookup(Str(e, key), v) ? ParseBool(v, def) : def;
        }
        jlong JNICALL PropFind(JNIEnv* e, jclass, jstring key)
        {
            std::string k = Str(e, key);
            std::lock_guard<std::mutex> g(g_propsLock);
            if (!g_props.count(k))
                return 0;
            for (size_t i = 0; i < g_keys.size(); i++)
                if (g_keys[i] == k)
                    return jlong(i + 1);
            g_keys.push_back(k);
            return jlong(g_keys.size());
        }
        std::string ByHandle(jlong h)
        {
            std::lock_guard<std::mutex> g(g_propsLock);
            if (h <= 0 || size_t(h) > g_keys.size())
                return std::string();
            auto it = g_props.find(g_keys[size_t(h - 1)]);
            return it == g_props.end() ? std::string() : it->second;
        }
        jstring JNICALL PropGetH(JNIEnv* e, jclass, jlong h) { return e->NewStringUTF(ByHandle(h).c_str()); }
        jint JNICALL PropGetIntH(JNIEnv*, jclass, jlong h, jint def) { std::string v = ByHandle(h); return v.empty() ? def : jint(strtol(v.c_str(), nullptr, 0)); }
        jlong JNICALL PropGetLongH(JNIEnv*, jclass, jlong h, jlong def) { std::string v = ByHandle(h); return v.empty() ? def : jlong(_strtoi64(v.c_str(), nullptr, 0)); }
        jboolean JNICALL PropGetBoolH(JNIEnv*, jclass, jlong h, jboolean def) { return ParseBool(ByHandle(h), def); }
        void JNICALL PropSet(JNIEnv* e, jclass, jstring key, jstring val)
        {
            std::string k = Str(e, key), v = Str(e, val);
            std::lock_guard<std::mutex> g(g_propsLock);
            g_props[k] = v;
        }
        void JNICALL Nop(JNIEnv*, jclass) {}

        // ---- Log ------------------------------------------------------------------
        jint JNICALL LogPrint(JNIEnv* e, jclass, jint, jint prio, jstring tag, jstring msg)
        {
            static const char kPrio[] = "??VDIWEA";
            std::string t = Str(e, tag), m = Str(e, msg);
            std::string value;
            if (Lookup("dur.log.host_only", value) && value == "1" &&
                t != "dur-host" && t != "AndroidFramework" && t != "ServiceManager" && t != "Typeface")
                return jint(m.size());
            Log("android %c/%s: %s", prio >= 0 && prio < 8 ? kPrio[prio] : '?', t.c_str(), m.c_str());
            // Diagnostics: dur.log.stack_tags=TagA,TagB adds the Java stack of the
            // logging call for those tags (which code, on which thread, logged it).
            std::string stackTags;
            if (Lookup("dur.log.stack_tags", stackTags) && ("," + stackTags + ",").find("," + t + ",") != std::string::npos)
            {
                jclass throwable = e->FindClass("java/lang/Throwable");
                jobject here = e->NewObject(throwable, e->GetMethodID(throwable, "<init>", "()V"));
                auto frames = static_cast<jobjectArray>(
                    e->CallObjectMethod(here, e->GetMethodID(throwable, "getStackTrace", "()[Ljava/lang/StackTraceElement;")));
                jclass element = e->FindClass("java/lang/StackTraceElement");
                jmethodID toString = e->GetMethodID(element, "toString", "()Ljava/lang/String;");
                jsize n = frames ? e->GetArrayLength(frames) : 0;
                for (jsize i = 0; i < n && i < 40; i++)
                {
                    jobject frame = e->GetObjectArrayElement(frames, i);
                    auto text = static_cast<jstring>(e->CallObjectMethod(frame, toString));
                    Log("android stack %s:   at %s", t.c_str(), Str(e, text).c_str());
                    e->DeleteLocalRef(text);
                    e->DeleteLocalRef(frame);
                }
                if (e->ExceptionCheck())
                    e->ExceptionClear();
                e->DeleteLocalRef(frames);
                e->DeleteLocalRef(here);
                e->DeleteLocalRef(element);
                e->DeleteLocalRef(throwable);
            }
            return jint(m.size());
        }
        jboolean JNICALL LogIsLoggable(JNIEnv* e, jclass, jstring tag, jint level)
        {
            // Android: log.tag.<TAG> property, INFO and above by default
            std::string v;
            if (Lookup("log.tag." + Str(e, tag), v) && !v.empty())
            {
                const char* order = "VDIWEA";
                const char* p = strchr(order, toupper(v[0]));
                if (p)
                    return level >= jint(2 + (p - order)) ? JNI_TRUE : JNI_FALSE;
            }
            return level >= 4 ? JNI_TRUE : JNI_FALSE;
        }
        jint JNICALL LogMaxPayload(JNIEnv*, jclass) { return 4068; }

        // ---- EventLog: the binary "events" buffer (framework tags such as
        // wm_on_activity_result_called). The host has no logd; an event is accepted and its
        // size returned as liblog does (type byte + payload). With the system property
        // dur.log.events=1 each event is written to the host log.
        bool EventsLogged()
        {
            std::string v;
            return Lookup("dur.log.events", v) && v == "1";
        }
        jint JNICALL EventInt(JNIEnv*, jclass, jint tag, jint value)
        {
            if (EventsLogged()) Log("android event %d: %d", tag, value);
            return 1 + 4;
        }
        jint JNICALL EventLong(JNIEnv*, jclass, jint tag, jlong value)
        {
            if (EventsLogged()) Log("android event %d: %lld", tag, static_cast<long long>(value));
            return 1 + 8;
        }
        jint JNICALL EventFloat(JNIEnv*, jclass, jint tag, jfloat value)
        {
            if (EventsLogged()) Log("android event %d: %g", tag, double(value));
            return 1 + 4;
        }
        jint JNICALL EventString(JNIEnv* e, jclass, jint tag, jstring value)
        {
            std::string s = value ? Str(e, value) : std::string("NULL");
            if (EventsLogged()) Log("android event %d: %s", tag, s.c_str());
            return jint(1 + 4 + s.size());
        }
        jint JNICALL EventList(JNIEnv* e, jclass, jint tag, jobjectArray values)
        {
            // list: type, count, then each element (Integer, Long, Float, String; others as their toString)
            jint size = 2;
            std::string text;
            jsize count = values ? e->GetArrayLength(values) : 0;
            jclass integer = e->FindClass("java/lang/Integer"), longer = e->FindClass("java/lang/Long"),
                   floating = e->FindClass("java/lang/Float");
            for (jsize i = 0; i < count; i++)
            {
                jobject item = e->GetObjectArrayElement(values, i);
                if (item && e->IsInstanceOf(item, integer)) size += 1 + 4;
                else if (item && e->IsInstanceOf(item, longer)) size += 1 + 8;
                else if (item && e->IsInstanceOf(item, floating)) size += 1 + 4;
                else
                {
                    jclass objectClass = e->FindClass("java/lang/Object");
                    jmethodID toString = e->GetMethodID(objectClass, "toString", "()Ljava/lang/String;");
                    auto str = item ? static_cast<jstring>(e->CallObjectMethod(item, toString)) : nullptr;
                    std::string s = str ? Str(e, str) : std::string("NULL");
                    size += jint(1 + 4 + s.size());
                    if (str) e->DeleteLocalRef(str);
                    e->DeleteLocalRef(objectClass);
                }
                if (EventsLogged())
                {
                    jclass objectClass = e->FindClass("java/lang/Object");
                    jmethodID toString = e->GetMethodID(objectClass, "toString", "()Ljava/lang/String;");
                    auto str = item ? static_cast<jstring>(e->CallObjectMethod(item, toString)) : nullptr;
                    text += (i ? "," : "") + (str ? Str(e, str) : std::string("NULL"));
                    if (str) e->DeleteLocalRef(str);
                    e->DeleteLocalRef(objectClass);
                }
                if (item) e->DeleteLocalRef(item);
                if (e->ExceptionCheck()) break;
            }
            e->DeleteLocalRef(integer); e->DeleteLocalRef(longer); e->DeleteLocalRef(floating);
            if (EventsLogged()) Log("android event %d: [%s]", tag, text.c_str());
            return size;
        }

        // ---- SystemClock ------------------------------------------------------------
        // These clocks share the interrupt-time origin. Uptime excludes sleep and elapsed includes it.
        jlong Unbiased100ns()
        {
            ULONGLONG t = 0;
            QueryUnbiasedInterruptTimePrecise(&t);
            return jlong(t);
        }
        jlong Elapsed100ns()
        {
            ULONGLONG t = 0;
            QueryInterruptTimePrecise(&t);
            return jlong(t);
        }
        jlong JNICALL UptimeMillis(JNIEnv*, jclass) { return Unbiased100ns() / 10000; }
        jlong JNICALL UptimeNanos(JNIEnv*, jclass) { return Unbiased100ns() * 100; }
        jlong JNICALL ElapsedNanos(JNIEnv*, jclass) { return Elapsed100ns() * 100; }
        jlong JNICALL ElapsedMillis(JNIEnv*, jclass) { return Elapsed100ns() / 10000; }
        jlong ThreadMicros()
        {
            FILETIME a, b, k, u;
            GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u);
            ULARGE_INTEGER kk{ { k.dwLowDateTime, k.dwHighDateTime } }, uu{ { u.dwLowDateTime, u.dwHighDateTime } };
            return jlong((kk.QuadPart + uu.QuadPart) / 10);
        }
        jlong JNICALL ThreadMillis(JNIEnv*, jclass) { return ThreadMicros() / 1000; }
        jlong JNICALL ThreadMicro(JNIEnv*, jclass) { return ThreadMicros(); }
        jlong JNICALL TimeMicro(JNIEnv*, jclass)
        {
            FILETIME ft;
            GetSystemTimePreciseAsFileTime(&ft);
            ULARGE_INTEGER t{ { ft.dwLowDateTime, ft.dwHighDateTime } };
            return jlong((t.QuadPart - 116444736000000000ULL) / 10);
        }

        // ---- MessageQueue -------------------------------------------------------------
        struct Queue
        {
            HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            volatile LONG polling = 0;
        };
        jlong JNICALL MqInit(JNIEnv*, jclass) { return reinterpret_cast<jlong>(new Queue()); }
        void JNICALL MqDestroy(JNIEnv*, jclass, jlong p)
        {
            auto* q = reinterpret_cast<Queue*>(p);
            if (q)
            {
                CloseHandle(q->event);
                delete q;
            }
        }
        void JNICALL MqPollOnce(JNIEnv*, jobject, jlong p, jint timeout)
        {
            auto* q = reinterpret_cast<Queue*>(p);
            if (!q || timeout == 0)
                return;
            InterlockedExchange(&q->polling, 1);
            WaitForSingleObject(q->event, timeout < 0 ? INFINITE : DWORD(timeout));
            InterlockedExchange(&q->polling, 0);
        }
        void JNICALL MqWake(JNIEnv*, jclass, jlong p)
        {
            if (auto* q = reinterpret_cast<Queue*>(p))
                SetEvent(q->event);
        }
        jboolean JNICALL MqIsPolling(JNIEnv*, jclass, jlong p)
        {
            auto* q = reinterpret_cast<Queue*>(p);
            return q && q->polling ? JNI_TRUE : JNI_FALSE;
        }
        void JNICALL MqFdEvents(JNIEnv*, jclass, jlong, jint, jint) {}

        // ---- Process ---------------------------------------------------------------------
        jlong JNICALL ProcCpuTime(JNIEnv*, jclass)
        {
            FILETIME a, b, k, u;
            GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
            ULARGE_INTEGER kk{ { k.dwLowDateTime, k.dwHighDateTime } }, uu{ { u.dwLowDateTime, u.dwHighDateTime } };
            return jlong((kk.QuadPart + uu.QuadPart) / 10000);
        }
        jlong JNICALL ProcFreeMemory(JNIEnv*, jclass)
        {
            MEMORYSTATUSEX m{ sizeof m };
            GlobalMemoryStatusEx(&m);
            return jlong(m.ullAvailPhys);
        }
        jlong JNICALL ProcTotalMemory(JNIEnv*, jclass)
        {
            MEMORYSTATUSEX m{ sizeof m };
            GlobalMemoryStatusEx(&m);
            return jlong(m.ullTotalPhys);
        }
        void JNICALL ProcSetPrio2(JNIEnv*, jclass, jint, jint) {}
        void JNICALL ProcSetPrio1(JNIEnv*, jclass, jint) {}
        jint JNICALL ProcGetPrio(JNIEnv*, jclass, jint) { return 0; }

        // ---- Binder / Trace -------------------------------------------------------------------
        jint JNICALL BinderPid(JNIEnv*, jclass) { return jint(GetCurrentProcessId()); }
        jint JNICALL BinderUid(JNIEnv* e, jclass c)
        {
            std::string v;
            return Lookup("dur.app.uid", v) ? jint(atoi(v.c_str())) : 10000;
        }
        jlong JNICALL BinderClear(JNIEnv*, jclass) { return 0; }
        void JNICALL BinderRestore(JNIEnv*, jclass, jlong) {}
        // A Binder object's native side: no IPC on the host, just the allocation
        // its NativeAllocationRegistry frees when the Java object is collected.
        void FreeHolder(void* p) { free(p); }
        jlong JNICALL BinderNewHolder(JNIEnv*, jclass) { return reinterpret_cast<jlong>(calloc(1, 16)); }
        jlong JNICALL BinderFinalizer(JNIEnv*, jclass) { return reinterpret_cast<jlong>(&FreeHolder); }
        void JNICALL ApplyFreeFunction(JNIEnv* env, jclass, jlong fn, jlong ptr)
        {
            if (fn == reinterpret_cast<jlong>(&FreeHolder))
                FreeHolder(reinterpret_cast<void*>(ptr));
            else
                env->ThrowNew(env->FindClass("java/lang/UnsupportedOperationException"),
                              "NativeAllocationRegistry has no host cleanup for this allocation");
        }
        void JNICALL BinderSetPolicy(JNIEnv*, jclass, jint) {}
        jint JNICALL BinderGetPolicy(JNIEnv*, jclass) { return 0; }
        jboolean JNICALL BinderFalse(JNIEnv*, jclass) { return JNI_FALSE; }
        jlong JNICALL BinderSetWorkSource(JNIEnv*, jclass, jint) { return 0; }
        jint JNICALL BinderGetWorkSource(JNIEnv*, jclass) { return -1; }
        jlong JNICALL TraceTags(JNIEnv*, jclass) { return 0; }
        void JNICALL TraceSetBool(JNIEnv*, jclass, jboolean) {}
        void JNICALL TraceBegin(JNIEnv*, jclass, jlong, jstring) {}
        void JNICALL TraceEnd(JNIEnv*, jclass, jlong) {}
        void JNICALL TraceCounter(JNIEnv*, jclass, jlong, jstring, jlong) {}
        void JNICALL TraceAsync(JNIEnv*, jclass, jlong, jstring, jint) {}
        void JNICALL TraceTrack(JNIEnv*, jclass, jlong, jstring, jstring, jint) {}
        void JNICALL TraceInstantTrack(JNIEnv*, jclass, jlong, jstring, jstring) {}

        // ---- dalvik.system.VMRuntime (ART) on HotSpot ------------------------------------
        jobject NewArray(JNIEnv* e, jclass comp, jint n)
        {
            jclass arr = e->FindClass("java/lang/reflect/Array");
            jmethodID mk = e->GetStaticMethodID(arr, "newInstance", "(Ljava/lang/Class;I)Ljava/lang/Object;");
            jobject r = e->CallStaticObjectMethod(arr, mk, comp, n);
            e->DeleteLocalRef(arr);
            return r;
        }
        // HotSpot arrays are never padded and the GC may move them: both kinds are plain arrays
        jobject JNICALL VmNewArray(JNIEnv* e, jobject, jclass comp, jint n) { return NewArray(e, comp, n); }
        jlong JNICALL VmAddressOf(JNIEnv* e, jobject, jobject)
        {
            jclass c = e->FindClass("java/lang/UnsupportedOperationException");
            e->ThrowNew(c, "VMRuntime.addressOf: objects have no fixed address on this VM");
            return 0;
        }
        jboolean JNICALL VmTrue(JNIEnv*, jobject) { return JNI_TRUE; }
        jboolean JNICALL VmFalse(JNIEnv*, jobject) { return JNI_FALSE; }
        jstring JNICALL VmIsa(JNIEnv* e, jobject) { return e->NewStringUTF("arm64"); }
        jstring JNICALL VmIsaStatic(JNIEnv* e, jclass) { return e->NewStringUTF("arm64"); }
        jstring JNICALL VmVersion(JNIEnv* e, jobject) { return e->NewStringUTF("2.1.0"); }
        jstring JNICALL VmLibrary(JNIEnv* e, jobject) { return e->NewStringUTF("libart.so"); }
        jstring JNICALL VmClassPath(JNIEnv* e, jobject)
        {
            jclass sys = e->FindClass("java/lang/System");
            jmethodID gp = e->GetStaticMethodID(sys, "getProperty", "(Ljava/lang/String;)Ljava/lang/String;");
            jstring k = e->NewStringUTF("java.class.path");
            jobject r = e->CallStaticObjectMethod(sys, gp, k);
            e->DeleteLocalRef(k);
            e->DeleteLocalRef(sys);
            return static_cast<jstring>(r);
        }
        jobjectArray JNICALL VmProperties(JNIEnv* e, jobject)
        {
            jclass s = e->FindClass("java/lang/String");
            jobjectArray r = e->NewObjectArray(0, s, nullptr);
            e->DeleteLocalRef(s);
            return r;
        }
        // ---- libcore.io.Linux (POSIX of the Android runtime): process identity --------
        jint AppUid()
        {
            std::string v;
            return Lookup("dur.app.uid", v) ? jint(atoi(v.c_str())) : 10000;
        }
        jint JNICALL OsUid(JNIEnv*, jobject) { return AppUid(); }
        jint JNICALL OsPid(JNIEnv*, jobject) { return jint(GetCurrentProcessId()); }
        jint JNICALL OsTid(JNIEnv*, jobject) { return jint(GetCurrentThreadId()); }
        jint JNICALL OsPpid(JNIEnv*, jobject)
        {
            // the process that started this one, from the system's process table
            DWORD self = GetCurrentProcessId(), parent = 0;
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            PROCESSENTRY32W pe{ sizeof pe };
            for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
                if (pe.th32ProcessID == self)
                {
                    parent = pe.th32ParentProcessID;
                    break;
                }
            CloseHandle(snap);
            return jint(parent);
        }
        jstring JNICALL OsGetenv(JNIEnv* e, jobject, jstring name)
        {
            std::string n = Str(e, name);
            char* v = nullptr;
            size_t len = 0;
            if (_dupenv_s(&v, &len, n.c_str()) || !v)
                return nullptr;
            jstring r = e->NewStringUTF(v);
            free(v);
            return r;
        }
        jstring JNICALL OsStrerror(JNIEnv* e, jobject, jint err)
        {
            char buf[128];
            strerror_s(buf, sizeof buf, err);
            return e->NewStringUTF(buf);
        }
        jlong JNICALL OsSysconf(JNIEnv*, jobject, jint name)
        {
            SYSTEM_INFO si;
            GetSystemInfo(&si);
            switch (name)  // bionic's _SC_* values
            {
            case 0x0006: return 100;                                  // _SC_CLK_TCK
            case 0x0027: case 0x0028: return jlong(si.dwPageSize);    // _SC_PAGESIZE / _SC_PAGE_SIZE
            case 0x0060: case 0x0061: return jlong(si.dwNumberOfProcessors);  // _SC_NPROCESSORS_CONF / _ONLN
            default: return -1;
            }
        }
        jboolean JNICALL OsIsatty(JNIEnv*, jobject, jobject) { return JNI_FALSE; }

        // ---- libcore.io.Linux.statvfs / fstatvfs: the real volume of this machine -------
        // android.os.StatFs, Os.statvfs and everything built on them (free space checks
        // before downloads and extractions) ask the filesystem that holds a path. Paths
        // the app gets from the host's Context are real Windows folders; paths written
        // the Android way (/data, /data/data/PKG, /sdcard, /storage/emulated/0, /system)
        // are resolved to the host folders that play those roles: the isolated data
        // folder (unityrecomp_java.cfg android_data), its external/ storage, and the game
        // folder for the read-only system partitions. The numbers are the volume's own,
        // 64-bit, from GetDiskFreeSpaceExW (free space honours the user's disk quota).
        std::wstring WideOf(const std::string& s)
        {
            int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
            std::wstring w(n > 0 ? n - 1 : 0, L'\0');
            if (n > 1)
                MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
            return w;
        }
        std::string NarrowOf(const std::wstring& w)
        {
            int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
            std::string s(n > 0 ? n - 1 : 0, '\0');
            if (n > 1)
                WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
            return s;
        }
        std::wstring GameDirectory()
        {
            wchar_t buf[MAX_PATH * 4];
            DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(sizeof buf / sizeof buf[0]));
            std::wstring p(buf, n);
            size_t s = p.find_last_of(L"\\/");
            return s == std::wstring::npos ? p : p.substr(0, s);
        }
        // "/a/b" starts with root "/a" as a whole component; rest receives "/b" (or "")
        bool UnderRoot(const std::string& p, const std::string& root, std::string& rest)
        {
            if (p.compare(0, root.size(), root) != 0 || (p.size() > root.size() && p[root.size()] != '/'))
                return false;
            rest = p.substr(root.size());
            return true;
        }
        // /data/user/N/PKG, /data/user_de/N/PKG, /storage/emulated/N, /mnt/user/N/...: N digits
        bool UnderUserRoot(const std::string& p, const std::string& head, const std::string& tail, std::string& rest)
        {
            if (p.compare(0, head.size(), head) != 0)
                return false;
            size_t i = head.size(), j = i;
            while (j < p.size() && p[j] >= '0' && p[j] <= '9')
                j++;
            if (j == i)
                return false;
            return UnderRoot(p.substr(j), tail, rest);
        }
        std::wstring HostPathOf(const std::string& path)
        {
            bool windows = (path.size() > 1 && path[1] == ':') || path.rfind("\\\\", 0) == 0 || path.empty() || path[0] != '/';
            if (windows)
                return WideOf(path);
            const Config& c = CurrentConfig();
            std::string data = c.androidData, pkg = "/" + c.packageName, rest;
            if (!data.empty())
            {
                if (UnderRoot(path, "/data/data" + pkg, rest) || UnderUserRoot(path, "/data/user/", pkg, rest) ||
                    UnderUserRoot(path, "/data/user_de/", pkg, rest))
                    return WideOf(data + "\\data" + rest);
                if (UnderUserRoot(path, "/storage/emulated/", "", rest) || UnderRoot(path, "/storage/self/primary", rest) ||
                    UnderRoot(path, "/sdcard", rest) || UnderRoot(path, "/mnt/sdcard", rest))
                    return WideOf(data + "\\external" + rest);
                if (UnderRoot(path, "/data", rest))  // the data partition: the isolated data folder
                    return WideOf(data + rest);
            }
            // "/", /system, /vendor, /product, /apex...: read-only partitions, the game folder
            return GameDirectory();
        }
        jint ErrnoOf(DWORD e)
        {
            switch (e)
            {
            case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME:
            case ERROR_INVALID_DRIVE: case ERROR_NOT_READY: return 2;  // ENOENT
            case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: return 13;  // EACCES
            case ERROR_FILENAME_EXCED_RANGE: return 36;  // ENAMETOOLONG
            case ERROR_INVALID_HANDLE: return 9;  // EBADF
            default: return 5;  // EIO
            }
        }
        void ThrowErrno(JNIEnv* e, const char* fn, jint err)
        {
            jclass c = e->FindClass("android/system/ErrnoException");
            if (!c)
                return;  // NoClassDefFoundError pending
            jmethodID ctor = e->GetMethodID(c, "<init>", "(Ljava/lang/String;I)V");
            jstring f = e->NewStringUTF(fn);
            if (ctor)
                e->Throw(static_cast<jthrowable>(e->NewObject(c, ctor, f, err)));
            e->DeleteLocalRef(f);
            e->DeleteLocalRef(c);
        }
        std::wstring FinalPath(HANDLE file)
        {
            wchar_t value[32768];
            DWORD length = GetFinalPathNameByHandleW(file, value, DWORD(std::size(value)), FILE_NAME_NORMALIZED);
            return length && length < std::size(value) ? std::wstring(value, length) : std::wstring();
        }

        void JNICALL OsChmod(JNIEnv* e, jobject, jstring path, jint mode)
        {
            // Android's app-private group maps to its Windows account on this single-app host.
            // Reject modes requiring a different group, execute bits or public access.
            constexpr int allowed = 0660;
            if (!path || (mode & ~allowed) || ((mode >> 3) & 6 & ~(mode >> 6)))
            {
                ThrowErrno(e, "chmod", path ? 95 : 22);
                return;
            }
            std::wstring sandbox = WideOf(CurrentConfig().androidData);
            if (sandbox.empty())
            {
                ThrowErrno(e, "chmod", 13);
                return;
            }
            constexpr DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
            HANDLE root = CreateFileW(sandbox.c_str(), FILE_READ_ATTRIBUTES, sharing,
                                      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (root == INVALID_HANDLE_VALUE)
            {
                ThrowErrno(e, "chmod", ErrnoOf(GetLastError()));
                return;
            }
            std::wstring base = FinalPath(root);
            CloseHandle(root);
            std::wstring target = HostPathOf(Str(e, path));
            HANDLE file = CreateFileW(target.c_str(), READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES,
                                      sharing, nullptr, OPEN_EXISTING, 0, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                ThrowErrno(e, "chmod", ErrnoOf(GetLastError()));
                return;
            }
            std::wstring actual = FinalPath(file);
            DWORD error = ERROR_ACCESS_DENIED;
            if (!base.empty() && actual.size() > base.size() && actual[base.size()] == L'\\' &&
                CompareStringOrdinal(base.data(), int(base.size()), actual.data(), int(base.size()), TRUE) == CSTR_EQUAL)
            {
                PSECURITY_DESCRIPTOR descriptor = nullptr;
                PSID owner = nullptr;
                error = GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                                        &owner, nullptr, nullptr, nullptr, &descriptor);
                if (error == ERROR_SUCCESS)
                {
                    EXPLICIT_ACCESSW access{};
                    access.grfAccessPermissions = (mode & 0400 ? FILE_GENERIC_READ : 0) |
                                                  (mode & 0200 ? FILE_GENERIC_WRITE : 0);
                    access.grfAccessMode = SET_ACCESS;
                    BuildTrusteeWithSidW(&access.Trustee, owner);
                    PACL acl = nullptr;
                    error = SetEntriesInAclW(1, &access, nullptr, &acl);
                    if (error == ERROR_SUCCESS)
                        error = SetSecurityInfo(file, SE_FILE_OBJECT,
                            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                            nullptr, nullptr, acl, nullptr);
                    if (acl) LocalFree(acl);
                }
                if (descriptor) LocalFree(descriptor);
            }
            CloseHandle(file);
            if (error != ERROR_SUCCESS)
                ThrowErrno(e, "chmod", ErrnoOf(error));
        }

        std::mutex g_statLock;
        std::vector<std::wstring> g_statLogged;
        // statvfs of a host path; nullptr (ErrnoException pending) when the path does not exist
        jobject StatVfs(JNIEnv* e, const char* fn, const std::string& asked, std::wstring path)
        {
            DWORD attr = GetFileAttributesW(path.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES)
            {
                ThrowErrno(e, fn, ErrnoOf(GetLastError()));
                return nullptr;
            }
            // GetDiskFreeSpaceExW takes a directory: a file's own folder
            std::wstring dir = path;
            if (!(attr & FILE_ATTRIBUTE_DIRECTORY))
            {
                size_t s = dir.find_last_of(L"\\/");
                dir = s == std::wstring::npos ? L"." : dir.substr(0, s + 1);
            }
            if (dir.empty() || (dir.back() != L'\\' && dir.back() != L'/'))
                dir += L'\\';
            ULARGE_INTEGER avail{}, total{}, freeAll{};
            if (!GetDiskFreeSpaceExW(dir.c_str(), &avail, &total, &freeAll))
            {
                ThrowErrno(e, fn, ErrnoOf(GetLastError()));
                return nullptr;
            }
            wchar_t vol[MAX_PATH + 1] = L"";
            DWORD spc = 0, bps = 0, nfree = 0, nclusters = 0, serial = 0, maxComp = 255, fsFlags = 0;
            uint64_t unit = 0;
            if (GetVolumePathNameW(dir.c_str(), vol, MAX_PATH))
            {
                if (GetDiskFreeSpaceW(vol, &spc, &bps, &nfree, &nclusters))
                    unit = uint64_t(spc) * bps;  // the allocation unit (cluster)
                if (!GetVolumeInformationW(vol, nullptr, 0, &serial, &maxComp, &fsFlags, nullptr, 0))
                    serial = 0, maxComp = 255, fsFlags = 0;
            }
            if (!unit)
                unit = 4096;  // volume without cluster geometry (network share): ext4's block size
            // StatFs.getBlockSize()/getAvailableBlocks() are int (f_frsize, f_bavail cast to int):
            // a large volume is described in a larger unit so the block counts stay positive ints,
            // as the bytes they multiply back to are the same.
            while (total.QuadPart / unit > 0x7fffffffULL)
                unit *= 2;
            const jlong ST_RDONLY = 1, ST_NOSUID = 2, ST_NODEV = 4;
            jlong flags = ST_NOSUID | ST_NODEV | ((fsFlags & FILE_READ_ONLY_VOLUME) ? ST_RDONLY : 0);
            jclass c = e->FindClass("android/system/StructStatVfs");
            if (!c)
                return nullptr;
            jmethodID ctor = e->GetMethodID(c, "<init>", "(JJJJJJJJJJJ)V");
            // NTFS has no fixed inode table: f_files/f_ffree/f_favail 0, as Linux reports for such filesystems
            jobject r = ctor ? e->NewObject(c, ctor, jlong(unit), jlong(unit), jlong(total.QuadPart / unit),
                                            jlong(freeAll.QuadPart / unit), jlong(avail.QuadPart / unit), jlong(0), jlong(0),
                                            jlong(0), jlong(serial), flags, jlong(maxComp))
                             : nullptr;
            e->DeleteLocalRef(c);
            {
                std::lock_guard<std::mutex> g(g_statLock);
                bool seen = false;
                for (const std::wstring& s : g_statLogged)
                    seen |= s == dir;
                if (!seen)
                {
                    g_statLogged.push_back(dir);
                    Log("Android host: %s(%s) -> %s: %.2f GiB free of %.2f GiB (%.2f GiB for the app), block %llu",
                        fn, asked.c_str(), NarrowOf(dir).c_str(), freeAll.QuadPart / 1073741824.0,
                        total.QuadPart / 1073741824.0, avail.QuadPart / 1073741824.0, (unsigned long long)unit);
                }
            }
            return r;
        }
        jobject JNICALL OsStatvfs(JNIEnv* e, jobject, jstring path)
        {
            if (!path)
            {
                e->ThrowNew(e->FindClass("java/lang/NullPointerException"), "path == null");
                return nullptr;
            }
            std::string p = Str(e, path);
            return StatVfs(e, "statvfs", p, HostPathOf(p));
        }
        // fstatvfs: the file a java.io.FileDescriptor refers to (HotSpot on Windows keeps its HANDLE)
        jobject JNICALL OsFstatvfs(JNIEnv* e, jobject, jobject fd)
        {
            HANDLE h = INVALID_HANDLE_VALUE;
            if (fd)
            {
                jclass c = e->GetObjectClass(fd);
                jfieldID hf = e->GetFieldID(c, "handle", "J");
                if (hf)
                    h = reinterpret_cast<HANDLE>(e->GetLongField(fd, hf));
                else
                    e->ExceptionClear();
                if (h == INVALID_HANDLE_VALUE)
                {
                    jfieldID ff = e->GetFieldID(c, "fd", "I");
                    if (!ff)
                        e->ExceptionClear();
                    else if (int n = e->GetIntField(fd, ff); n >= 0)
                        h = reinterpret_cast<HANDLE>(_get_osfhandle(n));
                }
                e->DeleteLocalRef(c);
            }
            wchar_t buf[MAX_PATH * 4];
            DWORD n = h == INVALID_HANDLE_VALUE ? 0 : GetFinalPathNameByHandleW(h, buf, DWORD(sizeof buf / sizeof buf[0]), FILE_NAME_NORMALIZED);
            if (!n || n >= sizeof buf / sizeof buf[0])
            {
                ThrowErrno(e, "fstatvfs", 9);  // EBADF
                return nullptr;
            }
            std::wstring p(buf, n);
            if (p.rfind(L"\\\\?\\", 0) == 0 && p.size() > 5 && p[5] == L':')
                p = p.substr(4);
            return StatVfs(e, "fstatvfs", NarrowOf(p), p);
        }

        jfloat JNICALL VmHeapUtil(JNIEnv*, jobject) { return 0.75f; }
        jlong JNICALL VmFinalizerTimeout(JNIEnv*, jobject) { return 10000; }
        jint JNICALL VmSdk(JNIEnv*, jclass, jint def)
        {
            std::string v;
            return Lookup("ro.build.version.sdk", v) ? jint(atoi(v.c_str())) : def;
        }
        jint JNICALL VmNotifyInterval(JNIEnv*, jclass) { return 384; }
        void JNICALL VmNopI(JNIEnv*, jobject, jint) {}
        void JNICALL VmNopJ(JNIEnv*, jobject, jlong) {}
        void JNICALL VmNopF(JNIEnv*, jobject, jfloat) {}
        void JNICALL VmNopObj(JNIEnv*, jobject, jobject) {}
        void JNICALL VmNop(JNIEnv*, jobject) {}
        void JNICALL VmNopStatic(JNIEnv*, jclass) {}
        void JNICALL VmNopStaticZ(JNIEnv*, jclass, jboolean) {}
        void JNICALL VmNopStaticS(JNIEnv*, jclass, jstring) {}
        void JNICALL VmRegisterAppInfo(JNIEnv*, jclass, jstring, jstring, jstring, jobjectArray, jint) {}
        jboolean JNICALL VmFalseStaticS(JNIEnv*, jclass, jstring) { return JNI_FALSE; }
        jboolean JNICALL VmTrueStaticS(JNIEnv*, jclass, jstring) { return JNI_TRUE; }

        // com.android.internal.os.BinderInternal.getContextObject(): the process's
        // handle to servicemanager. On the host it is dur.android.HostServiceManager,
        // a local Binder that hands out the services the host implements.
        jobject JNICALL BinderContextObject(JNIEnv* e, jclass)
        {
            jclass sm = e->FindClass("dur/android/HostServiceManager");
            if (!sm)
                return nullptr;  // NoClassDefFoundError pending: reported to the caller
            jmethodID get = e->GetStaticMethodID(sm, "contextObject", "()Landroid/os/IBinder;");
            jobject r = get ? e->CallStaticObjectMethod(sm, get) : nullptr;
            e->DeleteLocalRef(sm);
            return r;
        }

        struct Native
        {
            const char* name;
            const char* sig;
            void* fn;
        };

        int Register(JNIEnv* e, const char* cls, const Native* list, int n)
        {
            jclass c = e->FindClass(cls);
            if (!c)
            {
                e->ExceptionClear();
                return 0;
            }
            int ok = 0;
            for (int i = 0; i < n; i++)
            {
                JNINativeMethod m{ const_cast<char*>(list[i].name), const_cast<char*>(list[i].sig), list[i].fn };
                if (e->RegisterNatives(c, &m, 1) == JNI_OK)
                    ok++;
                else
                    e->ExceptionClear();
            }
            e->DeleteLocalRef(c);
            return ok;
        }
#define N(name, sig, fn) { name, sig, reinterpret_cast<void*>(&fn) }
    }

    void LoadProperties(const std::wstring& file)
    {
        std::ifstream f(file);
        std::string line;
        std::lock_guard<std::mutex> g(g_propsLock);
        while (std::getline(f, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#')
                continue;
            size_t eq = line.find('=');
            if (eq != std::string::npos)
                g_props[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }

    // Registers every native above on the framework classes present; returns the count.
    int RegisterFrameworkNatives(JNIEnv* e)
    {
        static const Native props[] = {
            N("native_get", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", PropGet),
            N("native_get", "(Ljava/lang/String;)Ljava/lang/String;", PropGet1),
            N("native_get_int", "(Ljava/lang/String;I)I", PropGetInt),
            N("native_get_long", "(Ljava/lang/String;J)J", PropGetLong),
            N("native_get_boolean", "(Ljava/lang/String;Z)Z", PropGetBool),
            N("native_find", "(Ljava/lang/String;)J", PropFind),
            N("native_get", "(J)Ljava/lang/String;", PropGetH),
            N("native_get_int", "(JI)I", PropGetIntH),
            N("native_get_long", "(JJ)J", PropGetLongH),
            N("native_get_boolean", "(JZ)Z", PropGetBoolH),
            N("native_set", "(Ljava/lang/String;Ljava/lang/String;)V", PropSet),
            N("native_add_change_callback", "()V", Nop),
            N("native_report_sysprop_change", "()V", Nop),
        };
        static const Native log[] = {
            N("println_native", "(IILjava/lang/String;Ljava/lang/String;)I", LogPrint),
            N("isLoggable", "(Ljava/lang/String;I)Z", LogIsLoggable),
            N("logger_entry_max_payload_native", "()I", LogMaxPayload),
        };
        static const Native clock[] = {
            N("uptimeMillis", "()J", UptimeMillis), N("uptimeNanos", "()J", UptimeNanos),
            N("elapsedRealtime", "()J", ElapsedMillis), N("elapsedRealtimeNanos", "()J", ElapsedNanos),
            N("currentThreadTimeMillis", "()J", ThreadMillis), N("currentThreadTimeMicro", "()J", ThreadMicro),
            N("currentTimeMicro", "()J", TimeMicro),
        };
        static const Native mq[] = {
            N("nativeInit", "()J", MqInit), N("nativeDestroy", "(J)V", MqDestroy),
            N("nativePollOnce", "(JI)V", MqPollOnce), N("nativeWake", "(J)V", MqWake),
            N("nativeIsPolling", "(J)Z", MqIsPolling), N("nativeSetFileDescriptorEvents", "(JII)V", MqFdEvents),
        };
        static const Native proc[] = {
            N("getElapsedCpuTime", "()J", ProcCpuTime), N("getFreeMemory", "()J", ProcFreeMemory),
            N("getTotalMemory", "()J", ProcTotalMemory), N("setThreadPriority", "(II)V", ProcSetPrio2),
            N("setThreadPriority", "(I)V", ProcSetPrio1), N("getThreadPriority", "(I)I", ProcGetPrio),
        };
        static const Native binder[] = {
            N("getCallingPid", "()I", BinderPid), N("getCallingUid", "()I", BinderUid),
            N("clearCallingIdentity", "()J", BinderClear), N("restoreCallingIdentity", "(J)V", BinderRestore),
            N("setThreadStrictModePolicy", "(I)V", BinderSetPolicy), N("getThreadStrictModePolicy", "()I", BinderGetPolicy),
            N("isDirectlyHandlingTransaction", "()Z", BinderFalse), N("hasExplicitIdentity", "()Z", BinderFalse),
            N("setCallingWorkSourceUid", "(I)J", BinderSetWorkSource), N("getCallingWorkSourceUid", "()I", BinderGetWorkSource),
            N("clearCallingWorkSource", "()J", BinderClear), N("restoreCallingWorkSource", "(J)V", BinderRestore),
            N("flushPendingCommands", "()V", Nop),
            N("getNativeBBinderHolder", "()J", BinderNewHolder), N("getNativeFinalizer", "()J", BinderFinalizer),
        };
        static const Native nar[] = { N("applyNativeFreeFunction", "(JJ)V", ApplyFreeFunction),
                                      N("applyFreeFunction", "(JJ)V", ApplyFreeFunction) }; // older host jar
        static const Native trace[] = {
            N("nativeGetEnabledTags", "()J", TraceTags), N("nativeSetAppTracingAllowed", "(Z)V", TraceSetBool),
            N("nativeSetTracingEnabled", "(Z)V", TraceSetBool), N("nativeTraceBegin", "(JLjava/lang/String;)V", TraceBegin),
            N("nativeTraceEnd", "(J)V", TraceEnd), N("nativeTraceCounter", "(JLjava/lang/String;J)V", TraceCounter),
            N("nativeAsyncTraceBegin", "(JLjava/lang/String;I)V", TraceAsync), N("nativeAsyncTraceEnd", "(JLjava/lang/String;I)V", TraceAsync),
            N("nativeAsyncTraceForTrackBegin", "(JLjava/lang/String;Ljava/lang/String;I)V", TraceTrack),
            N("nativeAsyncTraceForTrackEnd", "(JLjava/lang/String;I)V", TraceAsync),
            N("nativeInstant", "(JLjava/lang/String;)V", TraceBegin),
            N("nativeInstantForTrack", "(JLjava/lang/String;Ljava/lang/String;)V", TraceInstantTrack),
        };
        static const Native vm[] = {
            N("newUnpaddedArray", "(Ljava/lang/Class;I)Ljava/lang/Object;", VmNewArray),
            N("newNonMovableArray", "(Ljava/lang/Class;I)Ljava/lang/Object;", VmNewArray),
            N("addressOf", "(Ljava/lang/Object;)J", VmAddressOf),
            N("properties", "()[Ljava/lang/String;", VmProperties), N("bootClassPath", "()Ljava/lang/String;", VmClassPath),
            N("classPath", "()Ljava/lang/String;", VmClassPath), N("vmVersion", "()Ljava/lang/String;", VmVersion),
            N("vmLibrary", "()Ljava/lang/String;", VmLibrary), N("vmInstructionSet", "()Ljava/lang/String;", VmIsa),
            N("is64Bit", "()Z", VmTrue), N("isCheckJniEnabled", "()Z", VmFalse),
            N("getTargetHeapUtilization", "()F", VmHeapUtil), N("getFinalizerTimeoutMs", "()J", VmFinalizerTimeout),
            N("getSdkVersionNative", "(I)I", VmSdk), N("setTargetSdkVersionNative", "(I)V", VmNopI),
            N("setDisabledCompatChangesNative", "([J)V", VmNopObj), N("nativeSetTargetHeapUtilization", "(F)V", VmNopF),
            N("setHiddenApiExemptions", "([Ljava/lang/String;)V", VmNopObj), N("setHiddenApiAccessLogSamplingRate", "(I)V", VmNopI),
            N("clearGrowthLimit", "()V", VmNop), N("clampGrowthLimit", "()V", VmNop),
            N("isNativeDebuggable", "()Z", VmFalse), N("isJavaDebuggable", "()Z", VmFalse),
            N("registerNativeAllocation", "(J)V", VmNopJ), N("registerNativeFree", "(J)V", VmNopJ),
            N("getNotifyNativeInterval", "()I", VmNotifyInterval), N("notifyNativeAllocationsInternal", "()V", VmNop),
            N("requestConcurrentGC", "()V", VmNop), N("requestHeapTrim", "()V", VmNop), N("trimHeap", "()V", VmNop),
            N("startHeapTaskProcessor", "()V", VmNop), N("stopHeapTaskProcessor", "()V", VmNop), N("runHeapTasks", "()V", VmNop),
            N("updateProcessState", "(I)V", VmNopI), N("notifyStartupCompleted", "()V", VmNop), N("preloadDexCaches", "()V", VmNop),
            N("registerAppInfo", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;I)V", VmRegisterAppInfo),
            N("isBootClassPathOnDisk", "(Ljava/lang/String;)Z", VmFalseStaticS), N("bootCompleted", "()V", VmNopStatic),
            N("resetJitCounters", "()V", VmNopStatic), N("getCurrentInstructionSet", "()Ljava/lang/String;", VmIsaStatic),
            N("registerSensitiveThread", "()V", VmNopStatic), N("setSystemDaemonThreadPriority", "()V", VmNopStatic),
            N("setDedupeHiddenApiWarnings", "(Z)V", VmNopStaticZ), N("setProcessPackageName", "(Ljava/lang/String;)V", VmNopStaticS),
            N("setProcessDataDirectory", "(Ljava/lang/String;)V", VmNopStaticS),
            N("isValidClassLoaderContext", "(Ljava/lang/String;)Z", VmTrueStaticS),
        };
        static const Native linux[] = {
            N("getuid", "()I", OsUid), N("geteuid", "()I", OsUid), N("getgid", "()I", OsUid), N("getegid", "()I", OsUid),
            N("getpid", "()I", OsPid), N("getppid", "()I", OsPpid), N("gettid", "()I", OsTid),
            N("getenv", "(Ljava/lang/String;)Ljava/lang/String;", OsGetenv), N("strerror", "(I)Ljava/lang/String;", OsStrerror),
            N("sysconf", "(I)J", OsSysconf), N("isatty", "(Ljava/io/FileDescriptor;)Z", OsIsatty),
            N("chmod", "(Ljava/lang/String;I)V", OsChmod),
            N("statvfs", "(Ljava/lang/String;)Landroid/system/StructStatVfs;", OsStatvfs),
            N("fstatvfs", "(Ljava/io/FileDescriptor;)Landroid/system/StructStatVfs;", OsFstatvfs),
        };
#define REG(cls, arr) Register(e, cls, arr, int(sizeof(arr) / sizeof(arr[0])))
        int n = REG("android/os/SystemProperties", props) + REG("android/util/Log", log) + REG("android/os/SystemClock", clock) +
                REG("android/os/MessageQueue", mq) + REG("android/os/Process", proc) + REG("android/os/Binder", binder) +
                REG("android/os/Trace", trace) + REG("dalvik/system/VMRuntime", vm) + REG("libcore/io/Linux", linux) +
                REG("libcore/util/NativeAllocationRegistry", nar);
        static const Native events[] = {
            N("writeEvent", "(II)I", EventInt), N("writeEvent", "(IJ)I", EventLong),
            N("writeEvent", "(IF)I", EventFloat), N("writeEvent", "(ILjava/lang/String;)I", EventString),
            N("writeEvent", "(I[Ljava/lang/Object;)I", EventList),
        };
        n += REG("android/util/EventLog", events);
        static const Native binderInternal[] = { N("getContextObject", "()Landroid/os/IBinder;", BinderContextObject) };
        n += REG("com/android/internal/os/BinderInternal", binderInternal);
        static const Native windowGeometry[] = { N("currentWindowGeometry", "()[I", CurrentWindowGeometry) };
        n += REG("dur/android/HostRuntime", windowGeometry);
        return n;
    }

    // android_graphics.cpp: the framework's graphics/text/SQLite natives (robolectric-nativeruntime.dll)
    std::string LoadNativeRuntime(JNIEnv* e, const std::wstring& dir);
    int RegisterDialogWindow(JNIEnv* e);
    int RegisterWebView(JNIEnv* e);

    // Starts dur.android.HostRuntime (main Looper, Activity, UnityPlayer.currentActivity).
    std::string StartHost(JNIEnv* e, const std::string& dataDir, const std::string& packageName)
    {
        jclass rt = e->FindClass("dur/android/HostRuntime");
        if (!rt)
        {
            e->ExceptionClear();
            return "dur.android.HostRuntime not on the class path (dur.bat jvm GAME)";
        }
        if (jmethodID display = e->GetStaticMethodID(rt, "setDisplayConfiguration", "(III)V"))
            e->CallStaticVoidMethod(rt, display, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), GetDpiForSystem());
        else
            e->ExceptionClear(); // older host jar
        jmethodID start = e->GetStaticMethodID(rt, "start", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
        jstring a = e->NewStringUTF(dataDir.c_str()), b = e->NewStringUTF(packageName.c_str());
        auto r = static_cast<jstring>(e->CallStaticObjectMethod(rt, start, a, b));
        std::string out;
        if (e->ExceptionCheck())
        {
            jthrowable t = e->ExceptionOccurred();
            e->ExceptionClear();
            jclass tc = e->FindClass("java/lang/Throwable");
            auto s = static_cast<jstring>(e->CallObjectMethod(t, e->GetMethodID(tc, "toString", "()Ljava/lang/String;")));
            out = "HostRuntime.start threw " + Str(e, s);
        }
        else
            out = Str(e, r);
        e->DeleteLocalRef(a);
        e->DeleteLocalRef(b);
        e->DeleteLocalRef(rt);
        return out;
    }
}

namespace dur::jni
{
    namespace
    {
        jclass g_unityLooperHost;
        jmethodID g_pumpUnityLooper;

        void CALLBACK PumpUnityLooper(HWND, UINT, UINT_PTR, DWORD)
        {
            JNIEnv* env = Env();
            if (!env || env->ExceptionCheck())
                return;
            env->CallStaticVoidMethod(g_unityLooperHost, g_pumpUnityLooper);
            if (env->ExceptionCheck())
            {
                Log("Android host: uncaught exception in the Unity thread Looper");
                env->ExceptionDescribe();
                std::terminate();
            }
        }

        void InstallUnityLooper(JNIEnv* env)
        {
            jclass host = env->FindClass("dur/android/HostRuntime");
            if (host)
            {
                jmethodID prepare = env->GetStaticMethodID(host, "prepareUnityLooper", "()Z");
                if (prepare && env->CallStaticBooleanMethod(host, prepare))
                {
                    g_pumpUnityLooper = env->GetStaticMethodID(host, "pumpUnityLooper", "()V");
                    if (g_pumpUnityLooper)
                        g_unityLooperHost = static_cast<jclass>(env->NewGlobalRef(host));
                }
                env->DeleteLocalRef(host);
            }
            if (g_unityLooperHost && SetTimer(nullptr, 0, USER_TIMER_MINIMUM, &PumpUnityLooper))
            {
                Log("Android host: Unity thread Looper attached to Windows message loop (thread %lu)",
                    GetCurrentThreadId());
                return;
            }
            Log("Android host: could not start the Unity thread Looper");
            if (env->ExceptionCheck())
                env->ExceptionDescribe();
            std::terminate();
        }

        void BootAndroidHost(JNIEnv* e)
        {
            const Config& c = CurrentConfig();
            if (c.packageName.empty())
                return;
            android::LoadProperties(c.properties);
            int n = android::RegisterFrameworkNatives(e);
            Log("Android host: %d framework natives registered", n);
            if (!c.nativeRuntime.empty())  // graphics, text and SQLite of the framework
            {
                Log("Android host: native runtime: %s", android::LoadNativeRuntime(e, c.nativeRuntime).c_str());
                Log("Android host: %d software-window natives registered", android::RegisterDialogWindow(e));
                Log("Android host: %d WebView natives registered", android::RegisterWebView(e));
            }
            Log("Android host: %s", android::StartHost(e, c.androidData, c.packageName).c_str());
            if (std::find(c.options.begin(), c.options.end(), "-Ddur.java.unityLooper=true") != c.options.end())
                InstallUnityLooper(e);
        }
    }

    namespace
    {
        // Unity's main thread: the Windows player loads GameAssembly.dll on the thread that
        // then runs the player loop, so the thread running this DLL's static initializers.
        const DWORD g_gameThread = GetCurrentThreadId();
        std::atomic<bool> g_gameLooper{ false };
        jclass g_runtime = nullptr;
        jmethodID g_pump = nullptr;

        std::string Describe(JNIEnv* e)
        {
            jthrowable t = e->ExceptionOccurred();
            e->ExceptionClear();
            jclass tc = e->FindClass("java/lang/Throwable");
            auto s = static_cast<jstring>(e->CallObjectMethod(t, e->GetMethodID(tc, "toString", "()Ljava/lang/String;")));
            std::string out = e->ExceptionCheck() ? "(exception)" : android::Str(e, s);
            e->ExceptionClear();
            e->DeleteLocalRef(tc);
            e->DeleteLocalRef(t);
            return out;
        }

        // When Unity's main thread attaches to the VM it becomes a Looper thread, as
        // UnityMain is on a device (dur.android.HostRuntime.prepareGameThread).
        void PrepareGameThread(JNIEnv* e)
        {
            if (GetCurrentThreadId() != g_gameThread || CurrentConfig().packageName.empty())
                return;
            // opt-in (pipeline.json java_game_looper, UNO); the Subway form is -Ddur.java.unityLooper
            const auto& o = CurrentConfig().options;
            if (std::find(o.begin(), o.end(), "-Ddur.java.gameLooper=true") == o.end() ||
                std::find(o.begin(), o.end(), "-Ddur.java.unityLooper=true") != o.end())
                return;
            jclass rt = e->FindClass("dur/android/HostRuntime");
            jmethodID prepare = rt ? e->GetStaticMethodID(rt, "prepareGameThread", "()Ljava/lang/String;") : nullptr;
            jmethodID pump = rt ? e->GetStaticMethodID(rt, "pumpGameThread", "()V") : nullptr;
            if (!prepare || !pump)
            {
                Log("Android host: game thread Looper unavailable: %s", e->ExceptionCheck() ? Describe(e).c_str()
                    : "dur.android.HostRuntime not on the class path");
                if (rt)
                    e->DeleteLocalRef(rt);
                return;
            }
            auto r = static_cast<jstring>(e->CallStaticObjectMethod(rt, prepare));
            if (e->ExceptionCheck())
                Log("Android host: HostRuntime.prepareGameThread threw %s", Describe(e).c_str());
            else
            {
                std::string text = android::Str(e, r);
                Log("Android host: %s (Windows thread %lu)", text.c_str(), g_gameThread);
                if (text.rfind("Looper prepared", 0) == 0)
                {
                    g_runtime = static_cast<jclass>(e->NewGlobalRef(rt));
                    g_pump = pump;
                    g_gameLooper.store(true, std::memory_order_release);
                }
            }
            e->DeleteLocalRef(rt);
        }
    }

    void PumpGameThread()
    {
        if (!g_gameLooper.load(std::memory_order_acquire) || GetCurrentThreadId() != g_gameThread)
            return;
        static bool running = false;  // game thread only: a message that calls back into C# does not pump again
        if (running)
            return;
        static LARGE_INTEGER freq{}, last{};
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (!freq.QuadPart)
            QueryPerformanceFrequency(&freq);
        if (now.QuadPart - last.QuadPart < freq.QuadPart / 1000)  // at most once per millisecond
            return;
        last = now;
        JNIEnv* e = Env();
        if (!e || e->ExceptionCheck())  // a Java exception the game has not looked at yet stays its own
            return;
        running = true;
        e->CallStaticVoidMethod(g_runtime, g_pump);
        if (e->ExceptionCheck())
            Log("Android host: pumping the game thread Looper threw %s", Describe(e).c_str());
        running = false;
    }

    void InstallAndroidHost()
    {
        OnStart(&BootAndroidHost);
        OnAttach(&PrepareGameThread);
    }
}
