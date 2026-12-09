#include "jvm_host.h"
#include <cstdarg>
#include <cstdio>

namespace dur::jni {
    namespace android {
        void LoadProperties(const std::wstring&);
        int RegisterFrameworkNatives(JNIEnv*);
        std::string LoadNativeRuntime(JNIEnv*, const std::wstring&);
        int RegisterDialogWindow(JNIEnv*);
        int RegisterWebView(JNIEnv*);
    }

    void Log(const char* format, ...) {
        va_list args;
        va_start(args, format);
        vfprintf(stderr, format, args);
        va_end(args);
        fputc('\n', stderr);
        fflush(stderr);
    }
}

int wmain(int argc, wchar_t** argv) {
    using namespace dur::jni;
    if (argc != 3 || !ConfigureFromDirectory(argv[1]))
        return 1;
    Config configuration = CurrentConfig();
    // This source is compiled into a fixture JAR in the probe's working directory.
    for (auto& option : configuration.options)
        if (option.rfind("-Djava.class.path=", 0) == 0)
            option += ";android-runtime-probe.jar";
    Configure(configuration);
    OnStart([](JNIEnv* env) {
        const auto& config = CurrentConfig();
        android::LoadProperties(config.properties);
        Log("Framework natives: %d", android::RegisterFrameworkNatives(env));
        Log("%s", android::LoadNativeRuntime(env, config.nativeRuntime).c_str());
        Log("Software-window natives: %d", android::RegisterDialogWindow(env));
        Log("WebView natives: %d", android::RegisterWebView(env));
    });
    JNIEnv* env = Env();
    if (!env)
        return 2;
    jclass probe = env->FindClass("AndroidRuntimeProbe");
    jmethodID run = probe ? env->GetStaticMethodID(probe, "run", "(Ljava/lang/String;)V") : nullptr;
    if (run)
        env->CallStaticVoidMethod(probe, run, env->NewString(reinterpret_cast<const jchar*>(argv[2]), jsize(wcslen(argv[2]))));
    if (!run || env->ExceptionCheck()) {
        env->ExceptionDescribe();
        return 3;
    }
    return 0;
}
