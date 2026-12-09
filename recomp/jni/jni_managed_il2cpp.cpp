// jni_managed.h on the native libil2cpp, and the glue that plugs the JNI
// bridge into the game: configuration from the game folder, logging.
#include "jni_managed.h"
#include "jvm_host.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "il2cpp-config.h"
#include "il2cpp-class-internals.h"
#include "il2cpp-object-internals.h"
#include "vm/Array.h"
#include "vm/String.h"
#include "utils/StringUtils.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "recomp_log.h"

namespace dur::jni
{
    void Log(const char* fmt, ...)
    {
        char buf[2048];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        recomp::Log("%s", buf);
    }

    namespace managed
    {
        void* NewString(const uint16_t* chars, int32_t length)
        {
            return il2cpp::vm::String::NewUtf16(reinterpret_cast<const Il2CppChar*>(chars), length);
        }

        bool StringChars(void* str, const uint16_t** chars, int32_t* length)
        {
            if (!str)
                return false;
            auto* s = static_cast<Il2CppString*>(str);
            *chars = reinterpret_cast<const uint16_t*>(il2cpp::utils::StringUtils::GetChars(s));
            *length = il2cpp::utils::StringUtils::GetLength(s);
            return true;
        }

        void* NewArray(Elem e, int32_t length)
        {
            Il2CppClass* k = nullptr;
            switch (e)
            {
            case Elem::Bool: k = il2cpp_defaults.boolean_class; break;
            case Elem::SByte: k = il2cpp_defaults.sbyte_class; break;
            case Elem::Byte: k = il2cpp_defaults.byte_class; break;
            case Elem::Char: k = il2cpp_defaults.char_class; break;
            case Elem::Short: k = il2cpp_defaults.int16_class; break;
            case Elem::Int: k = il2cpp_defaults.int32_class; break;
            case Elem::Long: k = il2cpp_defaults.int64_class; break;
            case Elem::Float: k = il2cpp_defaults.single_class; break;
            case Elem::Double: k = il2cpp_defaults.double_class; break;
            case Elem::IntPtr: k = il2cpp_defaults.int_class; break;
            }
            return il2cpp::vm::Array::New(k, length < 0 ? 0 : length);
        }

        void* ArrayData(void* array) { return il2cpp::vm::Array::GetFirstElementAddress(static_cast<Il2CppArray*>(array)); }
        int32_t ArrayLength(void* array) { return int32_t(il2cpp::vm::Array::GetLength(static_cast<Il2CppArray*>(array))); }
    }

    void InstallUnityNatives();  // jni_unity_natives.cpp
    bool ConfigureForGame();

    namespace
    {
        std::wstring g_gameDir;

        // A string field of the game's java/app.json (tools/java_runtime.py writes
        // it from the APK's AndroidManifest.xml); empty when absent.
        std::string AppJsonString(const char* key)
        {
            FILE* f = _wfopen((g_gameDir + L"\\java\\app.json").c_str(), L"rb");
            if (!f)
                return {};
            std::string text;
            char buf[4096];
            for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;)
                text.append(buf, n);
            fclose(f);
            std::string needle = std::string("\"") + key + "\"";
            size_t p = text.find(needle);
            if (p == std::string::npos)
                return {};
            p = text.find(':', p + needle.size());
            if (p == std::string::npos)
                return {};
            p = text.find_first_not_of(" \t\r\n", p + 1);
            if (p == std::string::npos || text[p] != '"')
                return {};
            size_t e = text.find('"', p + 1);
            return e == std::string::npos ? std::string() : text.substr(p + 1, e - p - 1);
        }

        // On Android the player answers these from the app's package
        // (Context.getPackageName(), PackageInfo.versionName); the Windows player
        // answers from its own PlayerSettings, which an Android build leaves
        // without the package.
        Il2CppString* ApplicationIdentifier()
        {
            static const std::string v = AppJsonString("package");
            return il2cpp::vm::String::NewWrapper(v.c_str());
        }
        Il2CppString* ApplicationVersion()
        {
            static const std::string v = AppJsonString("versionName");
            return il2cpp::vm::String::NewWrapper(v.c_str());
        }
        // The game's code was compiled for Android (UNITY_ANDROID) and runs on the
        // Android layer; SDKs that pick their implementation at run time
        // (Facebook's Constants.CurrentPlatform, ...) must pick the Android one, the
        // only one the build contains. RuntimePlatform.Android = 11.
        int32_t ApplicationPlatform() { return 11; }

        Il2CppString* ApplicationDataPath()
        {
            // The Android BCL treats the APK as an absolute Unix path.
            // HostPath strips the leading slash at the Windows filesystem boundary.
            const std::string path = "/" + CurrentConfig().applicationDataPath;
            return il2cpp::vm::String::NewWrapper(path.c_str());
        }
    }

    // UnityEngine.Application icalls the Android player answers from the app's
    // package; only for games with the Android layer (unityrecomp_java.cfg).
    void* ApplicationIcallFor(const char* name)
    {
        if (!name || strncmp(name, "UnityEngine.Application::", 25) != 0 || !ConfigureForGame())
            return nullptr;
        void* p = nullptr;
        if (strcmp(name, "UnityEngine.Application::get_identifier()") == 0 && !AppJsonString("package").empty())
            p = reinterpret_cast<void*>(&ApplicationIdentifier);
        else if (strcmp(name, "UnityEngine.Application::get_version()") == 0 && !AppJsonString("versionName").empty())
            p = reinterpret_cast<void*>(&ApplicationVersion);
        else if (strcmp(name, "UnityEngine.Application::get_platform()") == 0)
            p = reinterpret_cast<void*>(&ApplicationPlatform);
        else if (strcmp(name, "UnityEngine.Application::get_dataPath()") == 0 &&
                 !CurrentConfig().applicationDataPath.empty())
            p = reinterpret_cast<void*>(&ApplicationDataPath);
        if (p)
            Log("android: %s answers as the Android player (APK manifest java/app.json, build target)", name);
        return p;
    }

    // The game folder's unityrecomp_java.cfg (written by tools/java_runtime.py) enables the VM.
    bool ConfigureForGame()
    {
        static int state = -1;
        if (state >= 0)
            return state == 1;
        wchar_t exe[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe, n);
        dir = dir.substr(0, dir.find_last_of(L"\\/"));
        g_gameDir = dir;
        state = ConfigureFromDirectory(dir) ? 1 : 0;
        if (state)
        {
            InstallAndroidHost();
            InstallUnityNatives();
            Log("JNI: unityrecomp_java.cfg found: UnityEngine.AndroidJNI runs on an in-process Java VM");
        }
        return state == 1;
    }
}
