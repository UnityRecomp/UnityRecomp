// Host side of the hybrid architecture test (UnityRecomp, phase 4): loads the
// module DLL built from tests/hybrid/teste_android.cpp and runs one test.
//
//   hibrido_android.exe DIR_DA_DLL TESTE --tmp DIR [--classes DIR] [--jvm JVM.DLL]
//
// TESTE: relocs tls threads callbacks files jni gles audio input
// Prints one line "RESULT <name> <hex> <ms>" and exits 0 when the guest returned 0x600D.
// The platform pieces the guest meets are the project's own: libc layer,
// Android API layer (EGL/GLES/AAudio/log), a real JVM (JDK, JNI natives
// registered through JVMTI SetJNIFunctionTable) and a real window for input.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <jni.h>
#include <jvmti.h>

#include "android_input_map.h"

typedef int64_t i64;
static HMODULE g_mod;
template <typename T>
T Get(const char* n)
{
    auto p = reinterpret_cast<T>(GetProcAddress(g_mod, n));
    if (!p)
    {
        fprintf(stderr, "export ausente: %s\n", n);
        exit(3);
    }
    return p;
}

static i64 HostCallback(i64 a, i64 b) { return a * 1000 + b; }

// ---- JNI: RegisterNatives through JVMTI's JNI function table interception ----
static const JNINativeInterface_* g_origJni;
static uint64_t (*g_hostCallable)(uint64_t);
static int g_nativesWrapped;

static jint JNICALL RegisterNativesShim(JNIEnv* env, jclass cls, const JNINativeMethod* m, jint n)
{
    // guest function pointers -> entry points the JVM can call (translated thunk or hybrid thunk)
    JNINativeMethod copy[64];
    if (n > 64)
        return -1;
    for (jint i = 0; i < n; i++)
    {
        copy[i] = m[i];
        copy[i].fnPtr = reinterpret_cast<void*>(g_hostCallable(reinterpret_cast<uint64_t>(m[i].fnPtr)));
        g_nativesWrapped++;
    }
    return g_origJni->RegisterNatives(env, cls, copy, n);
}

static int RunJni(const char* classes, const char* jvmPath, i64& r)
{
    HMODULE jvm = LoadLibraryA(jvmPath);
    if (!jvm)
    {
        fprintf(stderr, "jvm.dll não carregou: %s\n", jvmPath);
        return 4;
    }
    auto create = reinterpret_cast<jint(JNICALL*)(JavaVM**, void**, void*)>(GetProcAddress(jvm, "JNI_CreateJavaVM"));
    std::string cp = std::string("-Djava.class.path=") + classes;
    JavaVMOption opt[2] = { { const_cast<char*>(cp.c_str()), nullptr }, { const_cast<char*>("-Xrs"), nullptr } };
    JavaVMInitArgs args{ JNI_VERSION_1_8, 2, opt, JNI_FALSE };
    JavaVM* vm = nullptr;
    JNIEnv* env = nullptr;
    if (create(&vm, reinterpret_cast<void**>(&env), &args) != JNI_OK)
        return 5;
    jvmtiEnv* ti = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&ti), JVMTI_VERSION_1_2) != JNI_OK)
        return 6;
    jniNativeInterface* table = nullptr;
    ti->GetJNIFunctionTable(&table);
    g_origJni = new JNINativeInterface_(*table);
    table->RegisterNatives = RegisterNativesShim;
    ti->SetJNIFunctionTable(table);
    g_hostCallable = Get<uint64_t (*)(uint64_t)>("UnityRecomp_HostCallable");
    auto onload = Get<jint (*)(JavaVM*, void*)>("JNI_OnLoad");
    jint v = onload(vm, nullptr);
    if (v != JNI_VERSION_1_6)
    {
        r = 0x100 | (v & 0xFF);
        return 0;
    }
    r = Get<i64 (*)()>("ht_jni_call")();
    // and from Java's side directly: the JVM calls the guest's native
    jclass t = env->FindClass("dur/hibrido/Teste");
    jmethodID m = env->GetStaticMethodID(t, "somar", "(II)I");
    if (r == 0x600D && env->CallStaticIntMethod(t, m, 1000, 234) != 1234)
        r = 0x800;
    printf("jni: %d métodos nativos registrados pelo guest\n", g_nativesWrapped);
    return 0;
}

// ---- input through a real window --------------------------------------------
static i64 (*g_inputEvent)(i64, i64, i64, i64);
static bool g_button;

static LRESULT CALLBACK InputProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    using namespace recomp::android_input;
    if (msg == WM_KEYDOWN || msg == WM_KEYUP)
    {
        g_inputEvent(0, KeyCode(uint32_t(wp)), msg == WM_KEYDOWN ? 0 : 1, 0);
        return 0;
    }
    int32_t a = MotionAction(msg, g_button);
    if (a >= 0)
    {
        int x = short(LOWORD(lp)), y = short(HIWORD(lp));
        if (msg == WM_LBUTTONDOWN) g_button = true;
        if (msg == WM_LBUTTONUP) g_button = false;
        g_inputEvent(1, a, x, y);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static i64 RunInput()
{
    g_inputEvent = Get<i64 (*)(i64, i64, i64, i64)>("ht_input_event");
    Get<i64 (*)()>("ht_input_reset")();
    WNDCLASSW wc{};
    wc.lpfnWndProc = InputProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"UnityRecompHibridoInput";
    RegisterClassW(&wc);
    // never shown: messages go only to this window, not to the user's desktop
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"input", WS_OVERLAPPEDWINDOW, 0, 0, 200, 200, nullptr, nullptr,
                             wc.hInstance, nullptr);
    PostMessageW(w, WM_KEYDOWN, 'A', 0);
    PostMessageW(w, WM_KEYUP, 'A', 0xC0000001);
    PostMessageW(w, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 20));
    PostMessageW(w, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(30, 40));
    PostMessageW(w, WM_LBUTTONUP, 0, MAKELPARAM(30, 40));
    MSG m;
    auto end = GetTickCount64() + 500;
    while (GetTickCount64() < end)
        while (PeekMessageW(&m, w, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    DestroyWindow(w);
    return Get<i64 (*)(i64, i64, i64)>("ht_input_result")(29, 30, 40);  // AKEYCODE_A
}

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "uso: hibrido_android DIR_DA_DLL TESTE --tmp DIR [--classes DIR] [--jvm JVM.DLL]\n");
        return 2;
    }
    std::string tmp = ".", classes = ".", jvm = "jvm.dll";
    for (int i = 3; i + 1 < argc; i += 2)
    {
        if (!strcmp(argv[i], "--tmp")) tmp = argv[i + 1];
        else if (!strcmp(argv[i], "--classes")) classes = argv[i + 1];
        else if (!strcmp(argv[i], "--jvm")) jvm = argv[i + 1];
    }
    // the app's private storage (/data/data/<pkg>) of the libc layer
    std::string data = tmp + "\\android_data";
    CreateDirectoryA(data.c_str(), nullptr);
    CreateDirectoryA((data + "\\data").c_str(), nullptr);
    CreateDirectoryA((data + "\\data\\files").c_str(), nullptr);
    SetEnvironmentVariableA("ANDROID_DATA", data.c_str());
    std::string dll = std::string(argv[1]) + "\\hibrido_teste.dll";
    g_mod = LoadLibraryA(dll.c_str());
    if (!g_mod)
    {
        fprintf(stderr, "não carregou %s (%lu)\n", dll.c_str(), GetLastError());
        return 2;
    }
    std::string t = argv[2];
    i64 r = -1;
    auto t0 = std::chrono::steady_clock::now();
    if (t == "relocs") r = Get<i64 (*)(i64)>("ht_relocs")(11);
    else if (t == "tls") r = Get<i64 (*)(i64)>("ht_tls")(6);
    else if (t == "threads") r = Get<i64 (*)(i64)>("ht_threads")(20000);
    else if (t == "callbacks") r = Get<i64 (*)(i64 (*)(i64, i64))>("ht_callbacks")(HostCallback);
    else if (t == "files") r = Get<i64 (*)(const char*)>("ht_files")(tmp.c_str());
    else if (t == "jni")
    {
        int e = RunJni(classes.c_str(), jvm.c_str(), r);
        if (e)
            return e;
    }
    else if (t == "gles") r = Get<i64 (*)(i64, i64)>("ht_gles")(64, 48);
    else if (t == "audio") r = Get<i64 (*)(i64)>("ht_audio")(300);
    else if (t == "input") r = RunInput();
    else
    {
        fprintf(stderr, "teste desconhecido: %s\n", t.c_str());
        return 2;
    }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    printf("RESULT %s 0x%llx %.2f\n", t.c_str(), static_cast<unsigned long long>(r), ms);
    fflush(stdout);
    return r == 0x600D ? 0 : 1;
}
