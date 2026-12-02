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

using namespace dur::jni;

int main(int argc, char** argv)
{
    if (argc < 7)
    {
        printf("usage: android_host_test <jvm.dll> <classpath> <properties> <data dir> <sdk> <release>\n");
        return 2;
    }
    Config c;
    c.jvmDll = std::wstring(argv[1], argv[1] + strlen(argv[1]));
    c.options = { std::string("-Djava.class.path=") + argv[2], "-Xrs" };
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
    return pass ? 0 : 1;
}
