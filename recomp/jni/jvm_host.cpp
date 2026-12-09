// In-process Java VM (see jvm_host.h).
#include "jvm_host.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace dur::jni
{
    namespace
    {
        Config g_config;
        bool g_configured = false;
        JavaVM* g_vm = nullptr;
        bool g_failed = false;
        std::mutex g_lock;
        std::vector<StartHook> g_hooks;
        std::vector<AttachHook> g_attachHooks;
        thread_local JNIEnv* t_env = nullptr;

        std::string Narrow(const std::wstring& w)
        {
            int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
            std::string s(n > 0 ? n - 1 : 0, '\0');
            if (n > 1)
                WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
            return s;
        }

        std::wstring Wide(const std::string& s)
        {
            int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
            std::wstring w(n > 0 ? n - 1 : 0, L'\0');
            if (n > 1)
                MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
            return w;
        }

        bool Start()
        {
            if (!g_configured)
            {
                g_failed = true;
                return false;
            }
            HMODULE m = LoadLibraryW(g_config.jvmDll.c_str());
            if (!m)
            {
                Log("JVM: cannot load %s (error %lu); AndroidJNI stays the player's stub", Narrow(g_config.jvmDll).c_str(),
                    GetLastError());
                return false;
            }
            using CreateVm = jint(JNICALL*)(JavaVM**, void**, void*);
            auto create = reinterpret_cast<CreateVm>(GetProcAddress(m, "JNI_CreateJavaVM"));
            if (!create)
            {
                Log("JVM: JNI_CreateJavaVM not exported by %s", Narrow(g_config.jvmDll).c_str());
                return false;
            }
            // android.os.Environment reads its roots from the process environment once
            // (getDirectory: System.getenv, else "/data"...). Point the data partition and
            // the legacy shared storage at the app's real folders, so getDataDirectory()
            // and getLegacyExternalStorageDirectory() are directories of this machine
            // (java.io.File space queries and StatFs work on them). A value already set
            // in the environment is kept.
            if (!g_config.androidData.empty())
            {
                std::wstring data = Wide(g_config.androidData), ext = data + L"\\external";
                for (size_t i = 3; i <= ext.size(); i++)  // every level, as mkdirs
                    if (i == ext.size() || ext[i] == L'\\' || ext[i] == L'/')
                        CreateDirectoryW(ext.substr(0, i).c_str(), nullptr);
                // ANDROID_ROOT: the system partition (fonts, etc/fonts.xml) when the layer provides one
                std::wstring root = g_config.androidRoot.empty() ? std::wstring() : Wide(g_config.androidRoot);
                const std::pair<const wchar_t*, std::wstring> env[] = { { L"ANDROID_DATA", data }, { L"EXTERNAL_STORAGE", ext },
                                                                        { L"ANDROID_ROOT", root } };
                for (const auto& kv : env)
                {
                    if (kv.second.empty())
                        continue;
                    wchar_t cur[2];
                    if (GetEnvironmentVariableW(kv.first, cur, 2) == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
                    {
                        _wputenv_s(kv.first, kv.second.c_str());  // CRT and Win32 environment (JDK reads the latter)
                        Log("JVM: %s=%s for android.os.Environment", Narrow(kv.first).c_str(), Narrow(kv.second).c_str());
                    }
                }
            }
            std::vector<JavaVMOption> opts;
            for (const std::string& o : g_config.options)
                opts.push_back({ const_cast<char*>(o.c_str()), nullptr });
            JavaVMInitArgs args{};
            args.version = JNI_VERSION_10;
            args.nOptions = jint(opts.size());
            args.options = opts.data();
            args.ignoreUnrecognized = JNI_FALSE;
            JNIEnv* env = nullptr;
            jint r = create(&g_vm, reinterpret_cast<void**>(&env), &args);
            if (r != JNI_OK)
            {
                Log("JVM: JNI_CreateJavaVM failed (%d)", int(r));
                g_vm = nullptr;
                return false;
            }
            t_env = env;
            jclass system = env->FindClass("java/lang/System");
            jmethodID prop = env->GetStaticMethodID(system, "getProperty", "(Ljava/lang/String;)Ljava/lang/String;");
            jstring key = env->NewStringUTF("java.vm.version");
            auto ver = static_cast<jstring>(env->CallStaticObjectMethod(system, prop, key));
            if (env->ExceptionCheck())
            {
                env->ExceptionClear();
                ver = nullptr;
            }
            const char* v = ver ? env->GetStringUTFChars(ver, nullptr) : "?";
            Log("JVM: started in-process (HotSpot %s), %zu options", v, g_config.options.size());
            if (ver)
                env->ReleaseStringUTFChars(ver, v);
            env->DeleteLocalRef(key);
            env->DeleteLocalRef(ver);
            env->DeleteLocalRef(system);
            for (StartHook h : g_hooks)
                h(env);
            for (AttachHook h : g_attachHooks)
                h(env);
            return true;
        }
    }

    void Log(const char* fmt, ...);

    void Configure(const Config& config)
    {
        std::lock_guard<std::mutex> guard(g_lock);
        g_config = config;
        g_configured = true;
    }

    bool Configured() { return g_configured; }
    const Config& CurrentConfig() { return g_config; }
    bool Trace() { return g_config.trace; }

    bool ConfigureFromDirectory(const std::wstring& dir)
    {
        if (const char* v = getenv("DUR_JNI"); v && strcmp(v, "off") == 0)
            return false;
        std::ifstream f(dir + L"\\unityrecomp_java.cfg");
        if (!f)
            return false;
        Config c;
        std::string line, classpath, home;
        while (std::getline(f, line))
        {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#')
                continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "jvm")  // absolute, or relative to the game folder (its own runtime, tools/jdk.py)
                c.jvmDll = (v.size() > 1 && v[1] == ':') ? Wide(v) : dir + L"\\" + Wide(v);
            else if (k == "option")
                c.options.push_back(v);
            else if (k == "home")
                home = v;
            else if (k == "properties")
                c.properties = (v.size() > 1 && v[1] == ':') ? Wide(v) : dir + L"\\" + Wide(v);
            else if (k == "android_data")
                c.androidData = (v.size() > 1 && v[1] == ':') ? v : Narrow(dir) + "\\" + v;
            else if (k == "package")
                c.packageName = v;
            else if (k == "application_data_path")
                c.applicationDataPath = v;
            else if (k == "android_root")
                c.androidRoot = (v.size() > 1 && v[1] == ':') ? v : Narrow(dir) + "\\" + v;
            else if (k == "android_nativeruntime")
                c.nativeRuntime = (v.size() > 1 && v[1] == ':') ? Wide(v) : dir + L"\\" + Wide(v);
            else if (k == "classpath")
            {
                // entries relative to the game directory
                size_t p = 0;
                while (p <= v.size())
                {
                    size_t q = v.find(';', p);
                    std::string e = v.substr(p, q == std::string::npos ? std::string::npos : q - p);
                    if (!e.empty())
                    {
                        if (!classpath.empty())
                            classpath += ';';
                        classpath += (e.size() > 1 && e[1] == ':') ? e : Narrow(dir) + "\\" + e;
                    }
                    if (q == std::string::npos)
                        break;
                    p = q + 1;
                }
            }
        }
        if (c.jvmDll.empty())
            return false;
        if (!classpath.empty())
            c.options.push_back("-Djava.class.path=" + classpath);
        // the game folder, where the host's Java side finds java/app.json
        c.options.push_back("-Ddur.game.dir=" + Narrow(dir));
        if (!home.empty())
        {
            std::string h = (home.size() > 1 && home[1] == ':') ? home : Narrow(dir) + "\\" + home;
            CreateDirectoryW(Wide(h).c_str(), nullptr);
            CreateDirectoryW(Wide(h + "\\tmp").c_str(), nullptr);
            c.options.push_back("-Duser.home=" + h);
            c.options.push_back("-Djava.io.tmpdir=" + h + "\\tmp");
        }
        if (const char* v = getenv("DUR_TRACE_JNI"); v && strcmp(v, "1") == 0)
            c.trace = true;
        Configure(c);
        return true;
    }

    void OnStart(StartHook hook) { g_hooks.push_back(hook); }
    void OnAttach(AttachHook hook) { g_attachHooks.push_back(hook); }
    void ForgetThread() { t_env = nullptr; }

    JavaVM* Vm()
    {
        if (g_vm || g_failed)
            return g_vm;
        std::lock_guard<std::mutex> guard(g_lock);
        if (!g_vm && !g_failed && !Start())
            g_failed = true;
        return g_vm;
    }

    JNIEnv* Env()
    {
        if (t_env)
            return t_env;
        JavaVM* vm = Vm();
        if (!vm)
            return nullptr;
        if (t_env)
            return t_env;  // set by Start() on this thread
        JNIEnv* env = nullptr;
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_10) == JNI_EDETACHED &&
            vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&env), nullptr) != JNI_OK)
            return nullptr;
        t_env = env;
        for (AttachHook h : g_attachHooks)
            h(env);
        return env;
    }
}
