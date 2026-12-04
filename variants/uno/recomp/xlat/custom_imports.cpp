// Runtime functions whose arguments differ between the Android build and
// the native Windows libil2cpp, bound by hand (UnityRecomp). Games name
// them in manual_names.json as "custom:<Function>".
#include <string>
#include <cstdlib>

#include <cmath>
#include <cstring>
#include <new>

#include "il2cpp-config.h"
#include "codegen/il2cpp-codegen.h"
#include "il2cpp-pinvoke-support.h"
#include "os/Atomic.h"
#include "vm/InternalCalls.h"
#include "vm/PlatformInvoke.h"
#include "icalls/mscorlib/System.IO/MonoIO.h"
#include "utils/StringUtils.h"
#if DUR_HAVE_JNI
#include "jni_icalls.h"
namespace dur::jni
{
    bool ConfigureForGame();
    void* ApplicationIcallFor(const char* name);
    void* FirebaseAnalyticsPInvoke(const char* module, size_t moduleLength, const char* name, size_t nameLength);
}
#endif
#if DUR_METADATA_VERSION >= 27
#include "metadata/GenericMethod.h"
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "recomp_bridge.h"
#include "recomp_ctx.h"
#include "recomp_log.h"
#include "native_adapter.h"
#include "host_path.h"
#include "pc_input.h"

namespace recomp::custom
{
    namespace
    {
        // Android libc++ returns this 24-byte string through AArch64 register x8.
        // Windows std::string has a different layout and stays in native code.
        void StoreAndroidString(void* result, const std::string& utf8)
        {
            constexpr size_t storageSize = 3 * sizeof(uint64_t);
            auto* bytes = static_cast<unsigned char*>(result);
            if (utf8.size() < storageSize - 1)
            {
                std::memset(bytes, 0, storageSize);
                bytes[0] = static_cast<unsigned char>(utf8.size() << 1);
                std::memcpy(bytes + 1, utf8.c_str(), utf8.size() + 1);
                return;
            }

            const uint64_t capacity = (utf8.size() + 16) & ~uint64_t{15};
            auto* data = ::operator new(capacity);
            std::memcpy(data, utf8.c_str(), utf8.size() + 1);
            const uint64_t fields[] = {capacity | 1, utf8.size(), reinterpret_cast<uint64_t>(data)};
            std::memcpy(bytes, fields, sizeof(fields));
        }
    }

    void Utf16ToUtf8Bounded(Ctx& c)
    {
        const auto* input = reinterpret_cast<const Il2CppChar*>(c.x[0]);
        const int maximumSize = static_cast<int32_t>(c.x[1]);
        StoreAndroidString(reinterpret_cast<void*>(c.x[8]), il2cpp::utils::StringUtils::Utf16ToUtf8(input, maximumSize));
    }

    void Utf16ToUtf8(Ctx& c)
    {
        c.x[1] = static_cast<uint32_t>(-1);
        Utf16ToUtf8Bounded(c);
    }

    void CompareExchangeInt32(Ctx& c)
    {
        const auto previous = il2cpp::os::Atomic::CompareExchange(
            reinterpret_cast<int32_t*>(c.x[0]), static_cast<int32_t>(c.x[1]), static_cast<int32_t>(c.x[2]));
        c.x[0] = static_cast<uint32_t>(previous);
    }

    void CompareExchangeInt32WithSuccess(Ctx& c)
    {
        const auto comparand = static_cast<uint32_t>(c.x[2]);
        bool* succeeded = reinterpret_cast<bool*>(c.x[3]);
        CompareExchangeInt32(c);
        *succeeded = c.x[0] == comparand;
    }

    // PInvokeArguments as the ARM64 Android code lays it out: the module
    // name is a StringView<char> there (Il2CppNativeChar = char) and a
    // StringView<wchar_t> on Windows; everything else has the same layout.
    struct GuestPInvokeArguments
    {
        const char* module;
        size_t moduleLength;
        const char* entryPoint;
        size_t entryPointLength;
        int32_t callingConvention;
        int32_t charSet;
        int32_t parameterSize;
        bool isNoMangle;
    };

    void ResolvePInvoke(Ctx& c)
    {
        const auto* g = reinterpret_cast<const GuestPInvokeArguments*>(c.x[0]);
#if DUR_HAVE_JNI
        if (auto p = dur::jni::FirebaseAnalyticsPInvoke(g->module, g->moduleLength, g->entryPoint, g->entryPointLength))
        {
            Log("P/Invoke: %.*s routed to the Firebase Android SDK", int(g->entryPointLength), g->entryPoint);
            c.x[0] = reinterpret_cast<uint64_t>(p);
            return;
        }
#endif
        std::wstring module;
        if (g->moduleLength)
        {
            int n = MultiByteToWideChar(CP_UTF8, 0, g->module, int(g->moduleLength), nullptr, 0);
            module.resize(n);
            MultiByteToWideChar(CP_UTF8, 0, g->module, int(g->moduleLength), &module[0], n);
        }
        PInvokeArguments args = {
            il2cpp::utils::StringView<Il2CppNativeChar>(module.c_str(), module.size()),
            il2cpp::utils::StringView<char>(g->entryPoint, g->entryPointLength),
            static_cast<Il2CppCallConvention>(g->callingConvention),
            static_cast<Il2CppCharSet>(g->charSet),
            g->parameterSize,
            g->isNoMangle,
        };
        static int reports = 0;
        if (reports++ < 50)
            Log("P/Invoke: %.*s!%.*s", int(g->moduleLength), g->module, int(g->entryPointLength), g->entryPoint);
        SetGuestStackPointer(c.sp);
        c.x[0] = reinterpret_cast<uint64_t>(il2cpp::vm::PlatformInvoke::Resolve(args));
    }

#if DUR_METADATA_VERSION >= 27
    // il2cpp::metadata::GenericMethod::GetMethod(const Il2CppGenericMethod*, bool)
    // is private in Unity 2021+; its two public entry points are exactly its
    // two modes (false: GetMethod(gmethod); true: the overload taking the
    // definition and both instantiations, which builds the same gmethod).
    void GenericMethodGetMethod(Ctx& c)
    {
        const auto* gm = reinterpret_cast<const Il2CppGenericMethod*>(c.x[0]);
        bool copyMethodPtr = (c.x[1] & 1) != 0;
        SetGuestStackPointer(c.sp);
        const MethodInfo* m = copyMethodPtr
            ? il2cpp::metadata::GenericMethod::GetMethod(gm->methodDefinition, gm->context.class_inst, gm->context.method_inst)
            : il2cpp::metadata::GenericMethod::GetMethod(gm);
        c.x[0] = reinterpret_cast<uint64_t>(m);
    }
#endif

    // ---- mouse as a touchscreen ------------------------------------------------
    //
    // Android builds of many games read only touches (Input.touchCount /
    // Input.GetTouch); on a PC without a touchscreen those are always empty.
    // When the engine reports no real touch, the left mouse button acts as one
    // finger: Began on the frame it goes down, Moved/Stationary while held,
    // Ended on the frame it is released, positions from Unity's own mouse
    // state. Real touches, when present, pass through untouched.
    namespace touch
    {
        bool IsInPlaceEditingAllowed()
        {
            // Windows delivers desktop keyboard and IME events to the Unity
            // input field directly.
            return true;
        }

        struct Vector2 { float x, y; };
        struct Vector3 { float x, y, z; };
        struct Touch  // UnityEngine.Touch (2019.4)
        {
            int32_t fingerId;
            Vector2 position, rawPosition, positionDelta;
            float timeDelta;
            int32_t tapCount, phase, type;
            float pressure, maximumPossiblePressure, radius, radiusVariance, altitudeAngle, azimuthAngle;
        };
        static_assert(sizeof(Touch) == 68, "UnityEngine.Touch layout");

        enum { Began = 0, Moved = 1, Stationary = 2, Ended = 3 };

        int32_t (*g_count)();
        void (*g_get)(int32_t, Touch*);
        bool (*g_mouseButton)(int32_t);
        void (*g_mousePosition)(Vector3*);
        int32_t (*g_frameCount)();
        float (*g_deltaTime)();

        int32_t g_frame = -1;
        bool g_wasDown, g_active;
        int32_t g_phase;
        Vector2 g_pos, g_delta;

        void Update()
        {
            int32_t f = g_frameCount ? g_frameCount() : 0;
            if (f == g_frame)
                return;
            g_frame = f;
            bool down = g_mouseButton && g_mouseButton(0);
            Vector3 p{};
            if (g_mousePosition)
                g_mousePosition(&p);
            Vector2 now{ p.x, p.y };
            g_delta = { now.x - g_pos.x, now.y - g_pos.y };
            if (down && !g_wasDown)
            {
                g_phase = Began;
                g_delta = {};
                g_active = true;
            }
            else if (down)
                g_phase = (g_delta.x != 0 || g_delta.y != 0) ? Moved : Stationary;
            else if (g_wasDown)
                g_phase = Ended;  // reported for this one frame
            else
                g_active = false;
            g_pos = now;
            g_wasDown = down;
        }

        int32_t Count()
        {
            int32_t n = g_count ? g_count() : 0;
            if (n > 0)
                return n;
            Update();
            pc::Tick();
            pc::Swipe swipe{};
            return g_active || (pc::Enabled() && pc::GetSwipe(swipe)) ? 1 : 0;
        }

        void Get(int32_t index, Touch* t)
        {
            if (g_count && g_count() > 0)
            {
                g_get(index, t);
                return;
            }
            Update();
            pc::Tick();
            memset(t, 0, sizeof *t);
            t->fingerId = 0;
            t->position = t->rawPosition = g_pos;
            t->positionDelta = g_delta;
            t->timeDelta = g_deltaTime ? g_deltaTime() : 0.0f;
            t->tapCount = 1;
            t->phase = g_phase;
            t->type = 0;  // Direct
            t->pressure = t->maximumPossiblePressure = 1.0f;
            pc::Swipe swipe{};
            if (!g_active && pc::Enabled() && pc::GetSwipe(swipe))
            {
                t->fingerId = 1;
                t->position = t->rawPosition = { swipe.x, swipe.y };
                t->positionDelta = { swipe.dx, swipe.dy };
                t->phase = swipe.phase;
            }
        }
    }

    // il2cpp_codegen_resolve_icall, with the touch adapter above.
    // DUR_TRACE_JNI=1: what the game asks of Java, by name. Wraps the player's
    // AndroidJNI icalls that take class/member names; results are passed through
    // unchanged (on Windows the player's JNI has no Java VM behind it).
    namespace jni_trace
    {
        using Str1 = intptr_t (*)(Il2CppString*);
        using Str3 = intptr_t (*)(intptr_t, Il2CppString*, Il2CppString*);
        Str1 g_findClass;
        Str3 g_member[4];
        const char* const kMember[4] = { "GetMethodID", "GetStaticMethodID", "GetFieldID", "GetStaticFieldID" };

        std::string U8(Il2CppString* s)
        {
            if (!s)
                return "(null)";
            return il2cpp::utils::StringUtils::Utf16ToUtf8(il2cpp::utils::StringUtils::GetChars(s),
                                                           il2cpp::utils::StringUtils::GetLength(s));
        }

        intptr_t FindClass(Il2CppString* name)
        {
            intptr_t r = g_findClass(name);
            Log("JNI FindClass(\"%s\") -> %s", U8(name).c_str(), r ? "class" : "NULL");
            return r;
        }

        template <int K>
        intptr_t Member(intptr_t clazz, Il2CppString* name, Il2CppString* sig)
        {
            intptr_t r = g_member[K](clazz, name, sig);
            Log("JNI %s(class %s, \"%s\", \"%s\") -> %s", kMember[K], clazz ? "ok" : "NULL", U8(name).c_str(),
                U8(sig).c_str(), r ? "id" : "NULL");
            return r;
        }

        Il2CppMethodPointer Wrap(const char* name, Il2CppMethodPointer p)
        {
            if (!p)
                return p;
            if (strcmp(name, "UnityEngine.AndroidJNI::FindClass(System.String)") == 0)
            {
                g_findClass = reinterpret_cast<Str1>(p);
                return reinterpret_cast<Il2CppMethodPointer>(&FindClass);
            }
            static const char* const sigs[4] = {
                "UnityEngine.AndroidJNI::GetMethodID(System.IntPtr,System.String,System.String)",
                "UnityEngine.AndroidJNI::GetStaticMethodID(System.IntPtr,System.String,System.String)",
                "UnityEngine.AndroidJNI::GetFieldID(System.IntPtr,System.String,System.String)",
                "UnityEngine.AndroidJNI::GetStaticFieldID(System.IntPtr,System.String,System.String)" };
            static const Il2CppMethodPointer wrappers[4] = {
                reinterpret_cast<Il2CppMethodPointer>(&Member<0>), reinterpret_cast<Il2CppMethodPointer>(&Member<1>),
                reinterpret_cast<Il2CppMethodPointer>(&Member<2>), reinterpret_cast<Il2CppMethodPointer>(&Member<3>) };
            for (int k = 0; k < 4; k++)
                if (strcmp(name, sigs[k]) == 0)
                {
                    g_member[k] = reinterpret_cast<Str3>(p);
                    return wrappers[k];
                }
            return p;
        }
    }

    // il2cpp_codegen_resolve_icall, with the touch adapter above.
    void ResolveIcall(Ctx& c)
    {
        const char* name = reinterpret_cast<const char*>(c.x[0]);
        if (auto replacement = pc::Icall(name))
        {
            c.x[0] = reinterpret_cast<uint64_t>(replacement);
            return;
        }
#ifdef _WIN32
        if (name && std::strcmp(name, "UnityEngine.TouchScreenKeyboard::IsInPlaceEditingAllowed()") == 0 &&
            !il2cpp::vm::InternalCalls::Resolve(name))
        {
            c.x[0] = reinterpret_cast<uint64_t>(&touch::IsInPlaceEditingAllowed);
            return;
        }
#endif
        // Opt-in diagnostics only. Log before the resolver as it may throw.
        static const bool traceJava = [] {
            const char* value = std::getenv("DUR_TRACE_JNI");
            return value && std::strcmp(value, "1") == 0;
        }();
        bool java = traceJava && name &&
            (std::strstr(name, "AndroidJNI") || std::strstr(name, "AndroidJava") ||
             std::strstr(name, "AndroidReflection") || std::strstr(name, "AndroidApplication"));
        const uint64_t lr = c.x[30];
        const uint64_t offset = lr >= g_imageBase && lr - g_imageBase < g_imageSize
            ? lr - g_imageBase : lr;
        if (java)
            Log("JNI resolve begin: %s | guest lr=0x%llx", name,
                static_cast<unsigned long long>(offset));
        SetGuestStackPointer(c.sp);
        Il2CppMethodPointer p = il2cpp_codegen_resolve_icall(name);
#if DUR_HAVE_JNI
        // Android compatibility layer: AndroidJNI on the in-process JVM (recomp/jni)
        if (name && dur::jni::ConfigureForGame())
            if (void* jni = dur::jni::IcallFor(name))
            {
                p = reinterpret_cast<Il2CppMethodPointer>(jni);
                java = false;  // the bridge traces by itself (DUR_TRACE_JNI)
            }
        // UnityEngine.Application facts the Android player takes from the app's package
        if (name)
            if (void* app = dur::jni::ApplicationIcallFor(name))
                p = reinterpret_cast<Il2CppMethodPointer>(app);
#endif
        if (java)
        {
            Log("JNI resolve end: %s | native pointer %s", name, p ? "non-null" : "null");
            p = jni_trace::Wrap(name, p);
        }
        if (strcmp(name, "UnityEngine.Input::get_touchCount()") == 0 ||
            strcmp(name, "UnityEngine.Input::GetTouch_Injected(System.Int32,UnityEngine.Touch&)") == 0)
        {
            using namespace touch;
            if (!g_mouseButton)
            {
                using il2cpp::vm::InternalCalls;
                g_mouseButton = reinterpret_cast<bool (*)(int32_t)>(InternalCalls::Resolve("UnityEngine.Input::GetMouseButton(System.Int32)"));
                g_mousePosition = reinterpret_cast<void (*)(Vector3*)>(InternalCalls::Resolve("UnityEngine.Input::get_mousePosition_Injected(UnityEngine.Vector3&)"));
                g_frameCount = reinterpret_cast<int32_t (*)()>(InternalCalls::Resolve("UnityEngine.Time::get_frameCount()"));
                g_deltaTime = reinterpret_cast<float (*)()>(InternalCalls::Resolve("UnityEngine.Time::get_deltaTime()"));
                Log("input: the game reads touches; the left mouse button acts as one finger when there is no touchscreen input");
            }
            if (strcmp(name, "UnityEngine.Input::get_touchCount()") == 0)
            {
                g_count = reinterpret_cast<int32_t (*)()>(p);
                p = reinterpret_cast<Il2CppMethodPointer>(&Count);
            }
            else
            {
                g_get = reinterpret_cast<void (*)(int32_t, Touch*)>(p);
                p = reinterpret_cast<Il2CppMethodPointer>(&Get);
            }
        }
        c.x[0] = reinterpret_cast<uint64_t>(p);
    }
}

// MonoIO icalls that take paths: the Android class library hands them
// Unix-combined Windows paths ("C:\Game/C:/Game/Game_Data/..."); the native
// icall receives the path Windows rules would have produced (host_path.h).
namespace recomp::custom
{
    namespace
    {
        template <typename T>
        T FixPath(T v) { return v; }
        inline Il2CppChar* FixPath(Il2CppChar* p) { return recomp::HostPath(p); }

        template <auto F>
        struct WithHostPaths;

        template <typename R, typename... A, R (*F)(A...)>
        struct WithHostPaths<F>
        {
            static R Call(A... a) { return F(FixPath(a)...); }
        };
    }

    using il2cpp::icalls::mscorlib::System::IO::MonoIO;
#undef GetFileAttributes
#undef SetFileAttributes
#undef CreateDirectory
#undef RemoveDirectory
#undef DeleteFile
#undef CopyFile
#undef MoveFile
#undef ReplaceFile
#undef FindFirstFile
#undef SetCurrentDirectory
#define DUR_MONOIO_PATH(fn) \
    void MonoIO_##fn(Ctx& c) { recomp::native::N<&WithHostPaths<&MonoIO::fn>::Call>(c); }
    DUR_MONOIO_PATH(Open)
    DUR_MONOIO_PATH(GetFileAttributes)
    DUR_MONOIO_PATH(SetFileAttributes)
    DUR_MONOIO_PATH(GetFileStat)
    DUR_MONOIO_PATH(CreateDirectory)
    DUR_MONOIO_PATH(RemoveDirectory)
    DUR_MONOIO_PATH(DeleteFile)
    DUR_MONOIO_PATH(CopyFile)
    DUR_MONOIO_PATH(MoveFile)
    DUR_MONOIO_PATH(ReplaceFile)
    DUR_MONOIO_PATH(FindFirstFile)
    DUR_MONOIO_PATH(SetCurrentDirectory)
#undef DUR_MONOIO_PATH
}

// il2cpp::vm::ScopedThreadAttacher (every reverse P/Invoke wrapper: native
// threads calling managed callbacks get attached for the call). Constructors
// and destructors have no address in C++: built and destroyed in place, on
// the guest object (one pointer, same layout on both sides).
#include "vm/ScopedThreadAttacher.h"

namespace recomp::custom
{
    void ScopedThreadAttacherCtor(Ctx& c)
    {
        SetGuestStackPointer(c.sp);
        new (reinterpret_cast<void*>(c.x[0])) il2cpp::vm::ScopedThreadAttacher();
    }

    void ScopedThreadAttacherDtor(Ctx& c)
    {
        SetGuestStackPointer(c.sp);
        reinterpret_cast<il2cpp::vm::ScopedThreadAttacher*>(c.x[0])->~ScopedThreadAttacher();
    }
}

// System.CurrentSystemTimeZone::GetTimeZoneData (icall). The Windows libil2cpp
// answers false ("On Windows, we should always load timezones in managed"):
// the Windows class library reads the registry itself. The Android class
// library translated here builds TimeZoneInfo.Local from this icall only
// (TimeZoneInfo.CreateLocalUnity), so it gets the same data the POSIX
// implementation produces (os/Posix/TimeZone.cpp), taken from Windows:
//   data[0], data[1]  local times of the year's two transitions (ticks since 0001)
//   data[2]           standard UTC offset (ticks)     data[3]  daylight delta (ticks)
//   names             standard, daylight name;   daylight_inverted: the year
//                     starts in daylight time (southern hemisphere)
#include "vm/Array.h"
#include "vm/String.h"
#include "gc/WriteBarrier.h"

namespace recomp::custom
{
    namespace
    {
        int64_t LocalTicks(SYSTEMTIME rule, int32_t year)
        {
            // rule in "day-in-month" form (wYear == 0): weekday wDayOfWeek, occurrence wDay (5 = last)
            if (rule.wYear == 0)
            {
                static const int days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
                bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
                SYSTEMTIME first = { WORD(year), rule.wMonth, 0, 1, 0, 0, 0, 0 };
                FILETIME ft;
                SystemTimeToFileTime(&first, &ft);
                FileTimeToSystemTime(&ft, &first);  // fills wDayOfWeek of the 1st
                int day = 1 + (rule.wDayOfWeek - first.wDayOfWeek + 7) % 7 + (rule.wDay - 1) * 7;
                int last = days[rule.wMonth - 1] + (rule.wMonth == 2 && leap);
                while (day > last)
                    day -= 7;
                rule.wDay = WORD(day);
            }
            rule.wYear = WORD(year);
            FILETIME ft;
            if (!SystemTimeToFileTime(&rule, &ft))
                return 0;
            const int64_t kFileTimeToDateTime = 504911232000000000LL;  // 1601-01-01 in DateTime ticks
            return ((int64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) + kFileTimeToDateTime;
        }

        bool WindowsTimeZoneData(int32_t year, Il2CppArray** data, Il2CppArray** names, bool* daylightInverted)
        {
            using namespace il2cpp;
            if (!data || !names || !daylightInverted)
                return false;
            gc::WriteBarrier::GenericStore(data, vm::Array::New(il2cpp_defaults.int64_class, 4));
            gc::WriteBarrier::GenericStore(names, vm::Array::New(il2cpp_defaults.string_class, 2));
            TIME_ZONE_INFORMATION tz{};
            if (!GetTimeZoneInformationForYear(USHORT(year), nullptr, &tz) && GetTimeZoneInformation(&tz) == TIME_ZONE_ID_INVALID)
                return false;
            const int64_t kMinute = 60LL * 10000000LL;
            int64_t values[4] = { 0, 0, -int64_t(tz.Bias + tz.StandardBias) * kMinute, 0 };
            bool dst = tz.DaylightDate.wMonth != 0 && tz.StandardDate.wMonth != 0 && tz.DaylightBias != tz.StandardBias;
            *daylightInverted = false;
            if (dst)
            {
                int64_t start = LocalTicks(tz.DaylightDate, year), end = LocalTicks(tz.StandardDate, year);
                values[3] = -int64_t(tz.DaylightBias - tz.StandardBias) * kMinute;
                *daylightInverted = tz.DaylightDate.wMonth > tz.StandardDate.wMonth;
                values[0] = *daylightInverted ? end : start;  // first transition of the year
                values[1] = *daylightInverted ? start : end;
            }
            for (int i = 0; i < 4; i++)
                il2cpp_array_set(*data, int64_t, i, values[i]);
            const WCHAR* n[2] = { tz.StandardName, dst ? tz.DaylightName : tz.StandardName };
            for (int i = 0; i < 2; i++)
                il2cpp_array_setref(*names, i, vm::String::NewUtf16(reinterpret_cast<const Il2CppChar*>(n[i]), int(wcslen(n[i]))));
            return true;
        }
    }

    void GetTimeZoneData(Ctx& c) { recomp::native::N<&WindowsTimeZoneData>(c); }
}

// il2cpp::vm::RaiseExceptionForNotFoundInterface (vm/ClassInlines.cpp): file
// static, so the native libil2cpp has no address for it. Reached from the
// translated interface lookup (ClassInlines::GetInterfaceInvokeDataFromVTable)
// when a class does not implement the interface: the same message and the
// same MethodAccessException as the source, through the public API.
#include "vm/Type.h"
#include "vm/Method.h"
#include "vm/Exception.h"

namespace recomp::custom
{
    void RaiseExceptionForNotFoundInterface(Ctx& c)
    {
        const auto* klass = reinterpret_cast<const Il2CppClass*>(c.x[0]);
        const auto* itf = reinterpret_cast<const Il2CppClass*>(c.x[1]);
        const auto slot = static_cast<Il2CppMethodSlot>(c.x[2] & 0xFFFF);
        SetGuestStackPointer(c.sp);
        std::string message = "Attempt to access method '" +
            il2cpp::vm::Type::GetName(&itf->byval_arg, IL2CPP_TYPE_NAME_FORMAT_IL) + "." +
            il2cpp::vm::Method::GetName(itf->methods[slot]) + "' on type '" +
            il2cpp::vm::Type::GetName(&klass->byval_arg, IL2CPP_TYPE_NAME_FORMAT_IL) + "' failed.";
        il2cpp::vm::Exception::Raise(il2cpp::vm::Exception::GetMethodAccessException(message.c_str()));
    }
}
