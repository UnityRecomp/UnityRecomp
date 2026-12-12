// Exercises the production Windows bridge in a real STA and WebView2 profile.
#include "../../recomp/jni/android_webview.cpp"
#include "../../recomp/jni/android_dialog_window.cpp"
#include <cstdarg>

namespace
{
    int httpStatus = -1;
    int webError = -1;
    bool leaked = false;

    void Check(bool success, const char* message)
    {
        printf("%s %s\n", success ? "PASS" : "FAIL", message);
        if (!success) exit(1);
    }

    void Pump()
    {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        MsgWaitForMultipleObjectsEx(0, nullptr, 25, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
}

void dur::jni::Log(const char* format, ...)
{
    char line[1024]{};
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    puts(line);
    std::string_view entry(line);
    const auto index = entry.find(" http=");
    if (index != entry.npos)
        sscanf_s(line + index, " http=%d web_error=%d", &httpStatus, &webError);
    if (entry.find("probe-secret") != entry.npos)
        leaked = true;
}

int main(int argc, char** argv)
{
    using namespace dur::jni::android;
    if (argc != 6)
    {
        fputs("usage: webview_loopback_test JVM classpath profile HTTP-503-url untrusted-HTTPS-url\n", stderr);
        return 2;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetEnvironmentVariableA("ANDROID_DATA", argv[3]);
    auto jvm = LoadLibraryA(argv[1]);
    using StartJvm = jint (JNICALL*)(JavaVM**, void**, void*);
    auto createJvm = jvm ? reinterpret_cast<StartJvm>(GetProcAddress(jvm, "JNI_CreateJavaVM")) : nullptr;
    Check(createJvm != nullptr, "found JVM entry point");
    auto classpath = std::string("-Djava.class.path=") + argv[2];
    JavaVMOption opt{classpath.data(), nullptr};
    JavaVMInitArgs config{JNI_VERSION_1_8, 1, &opt, JNI_FALSE};
    JNIEnv* env = nullptr;
    JavaVM* vm = nullptr;
    Check(createJvm(&vm, reinterpret_cast<void**>(&env), &config) == JNI_OK, "started isolated JVM");
    auto type = env->FindClass("WebViewLoopbackProbe");
    Check(type != nullptr, "loaded JNI probe class");
    auto obj = env->NewObject(type, env->GetMethodID(type, "<init>", "()V"));
    auto complete = env->GetFieldID(type, "completed", "I");
    const auto orphan = Create(env, obj, 400, 300, nullptr);
    Check(orphan != 0, "created an owner for the destruction race");
    const auto opening = Open(env, obj, orphan, JNI_FALSE, nullptr);
    Check(opening != 0, "started controller creation before destroying its owner");
    Destroy(env, obj, orphan);
    for (auto until = GetTickCount64() + 18000; GetTickCount64() < until && !env->GetIntField(obj, complete);)
        Pump();
    auto lastStatus = env->GetFieldID(type, "lastStatus", "I");
    printf("Owner-destruction callback count=%d status=0x%08x\n",
        env->GetIntField(obj, complete), static_cast<unsigned>(env->GetIntField(obj, lastStatus)));
    const auto ownerStatus = env->GetIntField(obj, lastStatus);
    // WebView2 can report E_ABORT during DestroyWindow, before IsWindow
    // starts returning false, or the bridge can observe the dead HWND later.
    Check(env->GetIntField(obj, complete) == 1 &&
        (ownerStatus == E_ABORT || ownerStatus == HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE)),
        "owner destruction cleanly rejects asynchronous controller creation");
    Close(env, obj, opening);
    env->SetIntField(obj, complete, 0);

    const auto dialog = Create(env, obj, 400, 300, nullptr);
    const auto window = DialogWindowHandle(dialog);
    Check(window != nullptr, "created a native Android dialog owner");
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(11, 22));
    SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(15, 28));
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(15, 28));
    SendMessageW(window, WM_KEYDOWN, 'Q', 0);
    SendMessageW(window, WM_CHAR, 'q', 0);
    SendMessageW(window, WM_KEYUP, 'Q', 0);
    const auto input = env->GetIntField(obj, env->GetFieldID(type, "inputMask", "I"));
    Check((input & 7) == 7, "native dialog forwards mouse press, motion and release");
    Check((input & 56) == 56, "native dialog forwards key press, character and release");

    auto discarded = Open(env, obj, dialog, JNI_FALSE, nullptr);
    Check(discarded != 0, "accepted an asynchronous controller open");
    Close(env, obj, discarded);

    auto browser = Open(env, obj, dialog, JNI_FALSE, nullptr);
    Check(browser != 0, "opened a second controller");
    Layout(env, obj, browser, 0, 0, 400, 300, JNI_FALSE);
    auto load = [&](const char* url, int expectedCallbacks)
    {
        auto text = env->NewStringUTF(url);
        Navigate(env, obj, browser, text);
        env->DeleteLocalRef(text);
        for (auto until = GetTickCount64() + 18000;
            GetTickCount64() < until && env->GetIntField(obj, complete) < expectedCallbacks;)
            Pump();
        Check(env->GetIntField(obj, complete) == expectedCallbacks && !env->ExceptionCheck(),
            "received exactly one completion for the live controller");
    };
    load(argv[4], 1);
    Check(httpStatus == 503, "WebView2 reports the HTTP 503 from loopback");
    load(argv[5], 2);
    Check(httpStatus == 0 && webError == COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_IS_INVALID,
        "WebView2 rejects an untrusted HTTPS certificate before HTTP");
    Close(env, obj, browser);
    Destroy(env, obj, dialog);
    for (auto until = GetTickCount64() + 300; GetTickCount64() < until;)
        Pump();
    Check(env->GetIntField(obj, complete) == 2, "closed the controller without another navigation callback");
    Check(!leaked, "probe URL marker absent from bridge logging");
    env->DeleteLocalRef(obj);
    env->DeleteLocalRef(type);
    return vm->DestroyJavaVM() == JNI_OK ? 0 : 1;
}
