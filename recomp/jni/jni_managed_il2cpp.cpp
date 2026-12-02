// jni_managed.h on the native libil2cpp, and the glue that plugs the JNI
// bridge into the game: configuration from the game folder, logging.
#include "jni_managed.h"
#include "jvm_host.h"

#include <cstdarg>
#include <cstdio>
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
