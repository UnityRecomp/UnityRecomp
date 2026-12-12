// Automated test of layer 3 (Android framework host) without any game:
// starts the VM with android-all + dur.android host + the probe, boots the
// host exactly as the game does (framework natives, HostRuntime) and runs
// dur.test.AndroidHostProbe.
//   android_host_test.exe <jvm.dll> <classpath> <android.properties> <data dir> <sdk> <release>
#include "jvm_host.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

using namespace dur::jni;
bool RegisterLocalParcelTestNatives(JNIEnv*);

int main(int argc, char** argv)
{
    if (argc < 7)
    {
        printf("usage: android_host_test <jvm.dll> <classpath> <properties> <data dir> <sdk> <release>\n");
        return 2;
    }
    HINSTANCE instance = GetModuleHandleW(nullptr);
    const wchar_t className[] = L"UnityWndClass";
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = className;
    if (!RegisterClassW(&windowClass) ||
        !CreateWindowExW(0, className, L"", WS_POPUP, 0, 0, 320, 480,
                         nullptr, nullptr, instance, nullptr))
    {
        printf("FAIL: could not create the test window\n");
        return 1;
    }
    Config c;
    c.jvmDll = std::wstring(argv[1], argv[1] + strlen(argv[1]));
    c.options = { std::string("-Djava.class.path=") + argv[2], "-Xrs", "-Ddur.java.unityLooper=true" };
    c.properties = std::wstring(argv[3], argv[3] + strlen(argv[3]));
    c.androidData = argv[4];
    c.packageName = "dur.test.app";
    Configure(c);
    InstallAndroidHost();
    JNIEnv* e = Env();
    if (!e)
    {
        printf("FAIL: the VM did not start\n");
        return 1;
    }
    jclass probe = e->FindClass("dur/test/AndroidHostProbe");
    if (!probe)
    {
        e->ExceptionDescribe();
        return 1;
    }
    jmethodID run = e->GetStaticMethodID(probe, "run", "(ILjava/lang/String;)Ljava/lang/String;");
    jstring rel = e->NewStringUTF(argv[6]);
    auto r = static_cast<jstring>(e->CallStaticObjectMethod(probe, run, jint(atoi(argv[5])), rel));
    if (e->ExceptionCheck())
    {
        e->ExceptionDescribe();
        printf("FAIL: the probe threw\n");
        return 1;
    }
    const char* s = e->GetStringUTFChars(r, nullptr);
    printf("%s", s);
    bool pass = strncmp(s, "PASS", 4) == 0;
    e->ReleaseStringUTFChars(r, s);

    jmethodID callbackPassed = e->GetStaticMethodID(probe, "unityCallbackPassed", "()Z");
    const auto end = GetTickCount64() + 2000;
    while (GetTickCount64() < end && !e->CallStaticBooleanMethod(probe, callbackPassed))
    {
        MSG message;
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        else
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_TIMER);
    }
    const bool delivered = e->CallStaticBooleanMethod(probe, callbackPassed) == JNI_TRUE;
    printf("  %s Handler callback from Android UI ran on the Unity thread\n", delivered ? "ok  " : "FAIL");
    if (!pass || !delivered)
        return 1;
    if (argc < 8) return 0;
    if (!RegisterLocalParcelTestNatives(e))
    {
        e->ExceptionDescribe();
        return 1;
    }
    jclass local = e->FindClass("dur/android/LocalFrameworkProbe");
    jmethodID runLocal = local ? e->GetStaticMethodID(local, "run", "()V") : nullptr;
    if (runLocal) e->CallStaticVoidMethod(local, runLocal);
    if (e->ExceptionCheck()) { e->ExceptionDescribe(); return 1; }
    return runLocal ? 0 : 1;
}
