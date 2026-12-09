// In-process Java VM for the Android JNI of Unity games on Windows
// (UnityRecomp, layer 1 of the Android compatibility layer).
//
// The Windows Unity player ships the UnityEngine.AndroidJNI icalls as stubs
// (FindClass returns NULL). With a JDK installed, these icalls run on a real
// HotSpot VM started inside the game process through the JNI Invocation API:
// java.* behaves as Java does, classes the game's APK provides come from the
// converted dex files on the class path (layer 2), android.* from an Android
// framework jar (layer 3). Nothing answers on Java's behalf: what the VM
// cannot do surfaces as a real Java exception, as on a device.
#pragma once

#include <jni.h>
#include <string>
#include <vector>

namespace dur::jni
{
    struct Config
    {
        std::wstring jvmDll;               // ...\bin\server\jvm.dll
        std::vector<std::string> options;  // JavaVMOption strings (class path, system properties...)
        bool trace = false;                // log class/member resolution
        // layer 3 (Android framework host), empty when not configured
        std::wstring properties;           // android.properties (SystemProperties)
        std::string androidData;           // the app's data root (isolated)
        std::string packageName;
        std::string applicationDataPath;   // original Android APK for Application.dataPath
        std::string androidRoot;           // the host's Android system partition (fonts, etc/), or empty
        std::wstring nativeRuntime;        // folder of the Android native runtime (graphics, SQLite), or empty
    };
    const Config& CurrentConfig();
    // Android framework host (android_natives.cpp): natives + dur.android.HostRuntime at VM start.
    void InstallAndroidHost();

    // Reads <dir>\unityrecomp_java.cfg (written by tools/java_runtime.py). Lines:
    //   jvm=<path to jvm.dll>      classpath=<entries ; separated, relative to dir>
    //   option=<JavaVMOption>      home=<private directory for user.home / tmp>
    // Returns false when the file is missing or DUR_JNI=off.
    bool ConfigureFromDirectory(const std::wstring& dir);
    void Configure(const Config& config);
    bool Configured();

    // The VM is created on first use. nullptr when unavailable (the reason is logged once).
    JavaVM* Vm();
    // JNIEnv of the calling thread, attaching it (as a daemon) when needed.
    JNIEnv* Env();
    bool Trace();
    // The calling thread was detached from the VM (AndroidJNI.DetachCurrentThread).
    void ForgetThread();

    // Hooks run once right after the VM starts (e.g. registering natives).
    using StartHook = void (*)(JNIEnv*);
    void OnStart(StartHook hook);

    // Hooks run when a thread gets its JNIEnv: the thread that starts the VM (after the
    // start hooks) and each thread attached later.
    using AttachHook = void (*)(JNIEnv*);
    void OnAttach(AttachHook hook);

    // Runs the Android messages due on Unity's main thread (its Looper, prepared by the
    // Android host when that thread attaches, only with -Ddur.java.gameLooper=true). Called by
    // the engine glue on every managed invocation; returns at once on other threads, when
    // nothing is due, when re-entered, or when the option is off.
    void PumpGameThread();

    // Delivers the messages Java sent with UnityPlayer.UnitySendMessage (queued by the
    // nativeUnitySendMessage native) as GameObject.SendMessage calls, on Unity's main thread
    // (the thread owning the player window), as libunity.so does on a device. Called by the
    // engine glue on every managed invocation; returns at once on other threads or when empty.
    void DeliverUnityMessages();

    // Logging, provided by the host program (recomp::Log in the game, stdout in tests).
    void Log(const char* fmt, ...);
}
