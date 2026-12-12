// Runtime functions whose arguments differ between the Android build and
// the native Windows libil2cpp, bound by hand (UnityRecomp). Games name
// them in manual_names.json as "custom:<Function>".
#include <string>
#include <cstdlib>

#include <atomic>
#include <intrin.h>
#include <cmath>
#include <cstring>
#include <new>

#include "il2cpp-config.h"
#include "codegen/il2cpp-codegen.h"
#if __has_include("il2cpp-pinvoke-support.h")  // Unity 2019+; 2018 keeps these in il2cpp-class-internals.h
#include "il2cpp-pinvoke-support.h"
#endif
#include "os/Atomic.h"
#include "vm/InternalCalls.h"
#include "vm/Exception.h"
#include "vm/Field.h"
#include "vm/Object.h"
#include "vm/Array.h"
#include "os/Locale.h"
#include "vm/PlatformInvoke.h"
#include "vm/Runtime.h"
#include "vm/String.h"
#include "icalls/mscorlib/System.Runtime.InteropServices/Marshal.h"
#include "icalls/mscorlib/System.IO/MonoIO.h"
#include "utils/Exception.h"
#include "utils/MarshalingUtils.h"
#include "utils/StringUtils.h"
namespace dur::bundle { Il2CppMethodPointer Wrap(const char* name, Il2CppMethodPointer p); }
namespace recomp::icall_abi { void Register(const char* name, const void* target); }
#if DUR_HAVE_JNI
#include "jni_icalls.h"
namespace dur::jni
{
    bool ConfigureForGame();
    void* ApplicationIcallFor(const char* name);
    void* FirebaseAnalyticsPInvoke(const char* module, size_t moduleLength, const char* name, size_t nameLength);
}
namespace dur::ggp
{
    void* ResolvePInvoke(const char* entry, size_t len);
}
#endif
#include "metadata/GenericMethod.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "recomp_bridge.h"
#include "recomp_ctx.h"
#include "recomp_log.h"
#include "native_adapter.h"
#include "host_path.h"
#include "unity_web_trace.h"
#include "pc_input.h"

namespace recomp
{
    // the image's C++ library (glue, gen_runtime_imports.py): gnustl copy-on-write
    // strings (NDK <= r17, Unity 2018 builds) or libc++
    extern const bool g_gnuStlStrings;
}

namespace recomp::custom
{
    // gnustl std::string: one pointer to the characters, preceded by its _Rep
    // { size_t length; size_t capacity; _Atomic_word refcount; } (0x18 bytes on
    // AArch64). refcount 0 = one owner. The image frees a _Rep with operator
    // delete -> free, so it is allocated with malloc.
    static void WriteGnuStlString(uint64_t address, const std::string& value)
    {
        auto* rep = static_cast<unsigned char*>(std::malloc(0x18 + value.size() + 1));
        if (!rep)
            throw std::bad_alloc();
        const uint64_t header[3] = { value.size(), value.size(), 0 };
        std::memcpy(rep, header, sizeof(header));
        std::memcpy(rep + 0x18, value.c_str(), value.size() + 1);
        const uint64_t data = reinterpret_cast<uint64_t>(rep + 0x18);
        std::memcpy(reinterpret_cast<void*>(address), &data, sizeof(data));
    }

    // std::basic_string<char>::~basic_string() of gnustl compiled into the image
    // (_ZNSsD1Ev/_ZNSsD2Ev): the static empty _Rep (_S_empty_rep_storage, inside
    // the image) is never released; otherwise the refcount is decremented
    // atomically and the _Rep freed when it was <= 0 before, as _Rep::_M_dispose.
    void GnuStlStringDtor(Ctx& c)
    {
        uint64_t data;
        std::memcpy(&data, reinterpret_cast<const void*>(c.x[0]), sizeof(data));
        const uint64_t rep = data - 0x18;
        if (rep - g_imageBase < g_imageSize)
            return;
        auto* refcount = reinterpret_cast<volatile long*>(data - 8);
        if (_InterlockedExchangeAdd(refcount, -1) <= 0)
            std::free(reinterpret_cast<void*>(rep));
    }

    // static Il2CppArray* GetSerializedCulture(uint8_t*& data, uint32_t& length),
    // icalls/mscorlib/System.Threading/Thread.cpp (Unity 2018, .NET 3.5 profile):
    // the culture bytes cached in the Il2CppThread, copied into a new byte[]
    void GetSerializedCulture(Ctx& c)
    {
        uint8_t* data;
        uint32_t length;
        std::memcpy(&data, reinterpret_cast<const void*>(c.x[0]), sizeof(data));
        std::memcpy(&length, reinterpret_cast<const void*>(c.x[1]), sizeof(length));
        if (!data)
        {
            c.x[0] = 0;
            return;
        }
        Il2CppArray* result = il2cpp::vm::Array::New(il2cpp_defaults.byte_class, length);
        std::memcpy(il2cpp_array_addr(result, uint8_t, 0), data, length);
        c.x[0] = reinterpret_cast<uint64_t>(result);
    }

    static void WriteNdkString(uint64_t address, const std::string& value)
    {
        if (g_gnuStlStrings)
        {
            WriteGnuStlString(address, value);
            return;
        }
        // AArch64 supplies the destination of a non-trivial return value in x8.
        // Android libc++ stores short strings inline and tags the long capacity in bit 0.
        struct LongString
        {
            uint64_t taggedAllocation;
            uint64_t length;
            char* data;
        };
        static_assert(sizeof(LongString) == 24);
        auto* result = reinterpret_cast<unsigned char*>(address);
        if (value.size() <= sizeof(LongString) - 2)
        {
            std::memset(result, 0, sizeof(LongString));
            result[0] = static_cast<unsigned char>(value.size() << 1);
            std::memcpy(result + 1, value.c_str(), value.size() + 1);
            return;
        }

        const size_t allocation = (value.size() + 2) & ~size_t{1};
        auto* data = static_cast<char*>(::operator new(allocation));
        std::memcpy(data, value.c_str(), value.size() + 1);
        const LongString longString{allocation | 1, value.size(), data};
        std::memcpy(result, &longString, sizeof(longString));
    }

    void Utf16ToNdkStringBounded(Ctx& c)
    {
        const auto* input = reinterpret_cast<const Il2CppChar*>(c.x[0]);
        WriteNdkString(c.x[8], il2cpp::utils::StringUtils::Utf16ToUtf8(input, static_cast<int32_t>(c.x[1])));
    }

    void Utf16ToNdkString(Ctx& c)
    {
        c.x[1] = uint32_t(-1);
        Utf16ToNdkStringBounded(c);
    }

    // static std::string get_current_locale_name(), CultureInfo.cpp (Unity 2018, .NET
    // 3.5 profile): the OS locale ("pt_BR.UTF-8@euro" form) without the encoding and the
    // modifier, '_' -> '-', lower case; written in the image's std::string layout.
    void GetCurrentLocaleName(Ctx& c)
    {
        std::string locale = il2cpp::os::Locale::GetLocale();
        std::string result;
        if (!locale.empty())
        {
            size_t end = locale.find('.');
            const size_t at = locale.rfind('@');
            if (end == std::string::npos)
                end = at;
            else
            {
                const size_t atInCorrected = locale.substr(0, end).find('@');
                if (atInCorrected != std::string::npos)
                    end = atInCorrected;
            }
            result = end == std::string::npos ? locale : locale.substr(0, end);
            const size_t underscore = result.find('_');
            if (underscore != std::string::npos)
                result[underscore] = '-';
            for (char& ch : result)
                ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
        }
        WriteNdkString(c.x[8], result);
    }

    void FormatInvalidCastToNdkString(Ctx& c)
    {
        const auto* from = reinterpret_cast<const Il2CppClass*>(c.x[0]);
        const auto* to = reinterpret_cast<const Il2CppClass*>(c.x[1]);
        WriteNdkString(c.x[8], il2cpp::utils::Exception::FormatInvalidCastException(from, to));
    }

    void UnixDirectorySeparator(Ctx& c) { c.x[0] = '/'; }
    void UnixPathListSeparator(Ctx& c) { c.x[0] = ':'; }

    static std::atomic<uint64_t> unityTlsErrorStateCreate;

    bool TryUnityTlsNativeCall(Ctx& c, uint64_t target)
    {
        if (target != unityTlsErrorStateCreate.load() || target == 0)
            return false;
        // The same 16-byte result uses a hidden pointer on Win64 and x0:x1 on AArch64.
        struct ErrorState { uint64_t words[2]; };
        SetGuestStackPointer(c.sp);
        const auto state = reinterpret_cast<ErrorState (*)()>(target)();
        c.x[0] = state.words[0];
        c.x[1] = state.words[1];
        return true;
    }

    void PtrToStructure(Ctx& c)
    {
        using il2cpp::icalls::mscorlib::System::Runtime::InteropServices::Marshal;
        const auto source = static_cast<intptr_t>(c.x[0]);
        auto* reflectionType = reinterpret_cast<Il2CppReflectionType*>(c.x[1]);
        SetGuestStackPointer(c.sp);
        // The native icall calls a class constructor directly. Methods in the
        // game registration use guest addresses, so invoke through IL2CPP's bridge.
        if (source && reflectionType && reflectionType->type->type == IL2CPP_TYPE_CLASS)
        {
            auto* type = il2cpp::vm::Class::FromIl2CppType(reflectionType->type);
            if (type->interopData && type->interopData->pinvokeMarshalFromNativeFunction &&
                il2cpp::vm::Class::HasDefaultConstructor(type))
            {
                auto* result = il2cpp::vm::Object::New(type);
                const auto* constructor = il2cpp::vm::Class::GetMethodFromName(type, ".ctor", 0);
                il2cpp::vm::Runtime::InvokeWithThrow(constructor, result, nullptr);
                il2cpp::utils::MarshalingUtils::MarshalStructFromNative(
                    reinterpret_cast<void*>(source), result, type->interopData);
                if (std::strcmp(type->name, "unitytls_interface_struct") == 0)
                {
                    auto* field = il2cpp::vm::Class::GetFieldFromName(type, "unitytls_errorstate_create");
                    Il2CppDelegate* delegate = nullptr;
                    if (field)
                        il2cpp::vm::Field::GetValue(result, field, &delegate);
                    if (delegate)
                        // IL2CPP stores the original native pointer in the trampoline.
                        // invoke_impl points to the managed delegate wrapper.
                        unityTlsErrorStateCreate.store(reinterpret_cast<uint64_t>(delegate->delegate_trampoline));
                }
                c.x[0] = reinterpret_cast<uint64_t>(result);
                return;
            }
        }
        c.x[0] = reinterpret_cast<uint64_t>(Marshal::PtrToStructure(source, reflectionType));
    }

    // Names used by UNO (build/UNO-isolated, manual_names.json): same contracts as the
    // libc++ string-return adapters above.
    void Utf16ToUtf8Bounded(Ctx& c) { Utf16ToNdkStringBounded(c); }
    void Utf16ToUtf8(Ctx& c) { Utf16ToNdkString(c); }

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
        // The game's packed integrity library (module "GGP"): run the real ARM64
        // bytes in the narrow emulator (recomp/jni/ggp_emu.cpp), never unpacked or
        // stubbed. nullptr falls through to the normal resolve (DllNotFoundException).
        if (g->moduleLength == 3 && memcmp(g->module, "GGP", 3) == 0)
        {
            if (auto p = dur::ggp::ResolvePInvoke(g->entryPoint, g->entryPointLength))
            {
                c.x[0] = reinterpret_cast<uint64_t>(p);
                return;
            }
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
#else
    // Unity 2018/2019 (metadata v24): the (gmethod, copyMethodPtr) form is public
    void GenericMethodGetMethod(Ctx& c)
    {
        const auto* gm = reinterpret_cast<const Il2CppGenericMethod*>(c.x[0]);
        SetGuestStackPointer(c.sp);
        c.x[0] = reinterpret_cast<uint64_t>(il2cpp::metadata::GenericMethod::GetMethod(gm, (c.x[1] & 1) != 0));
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
            static const bool trace = [] { const char* v = std::getenv("DUR_TRACE_INPUT"); return v && *v == '1'; }();
            if (trace && down != g_wasDown)
                Log("input: mouse %s at (%.0f, %.0f) frame %d -> touch phase %d", down ? "down" : "up", now.x, now.y, f, g_phase);
            g_wasDown = down;
        }

        int32_t Count()
        {
            static bool first = true;
            if (first)
            {
                first = false;
                Log("input: the game polls Input.touchCount (first call)");
            }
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
            static bool first = true;
            if (first)
            {
                first = false;
                Log("input: the game reads Input.GetTouch (first call)");
            }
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

    // DUR_TRACE_WEB=1: allowlisted diagnostics from the original Unity 2018.4 getters.
    namespace web_trace
    {
        void Result(uint64_t id, const char* key, int64_t value)
        {
            SYSTEMTIME utc{};
            GetSystemTime(&utc);
            Log("UnityWebRequest %04u-%02u-%02uT%02u:%02u:%02u.%03uZ id=%llu %s=%lld",
                unsigned(utc.wYear), unsigned(utc.wMonth), unsigned(utc.wDay), unsigned(utc.wHour),
                unsigned(utc.wMinute), unsigned(utc.wSecond), unsigned(utc.wMilliseconds),
                static_cast<unsigned long long>(id), key, static_cast<long long>(value));
        }

        web::Snapshot Inspect(void* request)
        {
            using il2cpp::vm::InternalCalls;
            using Flag = bool (*)(void*);
            static const auto done = reinterpret_cast<Flag>(InternalCalls::Resolve(
                "UnityEngine.Networking.UnityWebRequest::get_isDone()"));
            static const auto status = reinterpret_cast<int64_t (*)(void*)>(InternalCalls::Resolve(
                "UnityEngine.Networking.UnityWebRequest::get_responseCode()"));
            static const auto error = reinterpret_cast<int32_t (*)(void*)>(InternalCalls::Resolve(
                "UnityEngine.Networking.UnityWebRequest::GetError()"));
            static const auto httpError = reinterpret_cast<Flag>(InternalCalls::Resolve(
                "UnityEngine.Networking.UnityWebRequest::get_isHttpError()"));
            static const auto networkError = reinterpret_cast<Flag>(InternalCalls::Resolve(
                "UnityEngine.Networking.UnityWebRequest::get_isNetworkError()"));
            static const auto header = reinterpret_cast<Il2CppString* (*)(void*, Il2CppString*)>(
                InternalCalls::Resolve("UnityEngine.Networking.UnityWebRequest::GetResponseHeader(System.String)"));
            web::Snapshot result;
            try
            {
                if (done) result.done = done(request);
                if (status) result.http = status(request);
                if (result.done != 1)
                    return result;
                if (error) result.error = error(request);
                if (httpError) result.httpError = httpError(request);
                if (networkError) result.networkError = networkError(request);
                if (header && result.http >= 100 && result.http <= 599)
                {
                    auto* key = il2cpp::vm::String::New("Retry-After");
                    if (key) result.retryAfter = header(request, key) != nullptr;
                }
            }
            catch (...) {} // A diagnostic getter must never replace an original return.
            return result;
        }

        void Complete(uint64_t id, int64_t ms, const web::Snapshot& snapshot)
        {
            SYSTEMTIME utc{};
            GetSystemTime(&utc);
            Log("UnityWebRequest %04u-%02u-%02uT%02u:%02u:%02u.%03uZ id=%llu summary elapsed_ms=%lld done=%d http=%lld error_enum=%d http_error=%d network_error=%d retry_after=%d",
                unsigned(utc.wYear), unsigned(utc.wMonth), unsigned(utc.wDay), unsigned(utc.wHour),
                unsigned(utc.wMinute), unsigned(utc.wSecond), unsigned(utc.wMilliseconds),
                static_cast<unsigned long long>(id), static_cast<long long>(ms), snapshot.done,
                static_cast<long long>(snapshot.http), snapshot.error, snapshot.httpError,
                snapshot.networkError, snapshot.retryAfter);
        }

        Il2CppMethodPointer Wrap(const char* name, Il2CppMethodPointer p)
        {
            static const bool on = [] {
                const char* option = std::getenv("DUR_TRACE_WEB");
                return option && std::strcmp(option, "1") == 0;
            }();
            return on ? web::Results<Result, Inspect, Complete>::Wrap(name, p) : p;
        }
    }

    // Cursor.lockState / Cursor.visible with the semantics of the Android player.
    // On a phone (and on Android emulators) these setters change nothing on screen;
    // the Windows player instead hides the mouse and pins it to the window centre.
    // Free Fire sets visible=false + Locked on every touch Began (measured with the
    // former DUR_TRACE_CURSOR log), which trapped the mouse and moved every release
    // to the centre. Here the state is kept for the getters and the system cursor is
    // left alone, as on the Android target. DUR_CURSOR_NATIVE=1 keeps the Windows
    // behaviour; DUR_TRACE_CURSOR=1 logs every call.
    namespace cursor_android
    {
        void (*g_setLock)(int32_t);
        void (*g_setVisible)(bool);
        std::atomic<int32_t> g_lock{0};
        std::atomic<bool> g_visible{true};

        bool Trace() { static const bool on = std::getenv("DUR_TRACE_CURSOR") != nullptr; return on; }
        void Once()
        {
            static std::atomic<bool> said{false};
            if (!said.exchange(true))
                Log("cursor: the game sets Cursor.lockState/visible; applied with Android semantics "
                    "(state kept, system mouse not hidden or locked; DUR_CURSOR_NATIVE=1 for the Windows behaviour)");
        }
        void SetLock(int32_t mode)
        {
            Once();
            if (Trace()) Log("cursor: Cursor.lockState = %d (0 None, 1 Locked, 2 Confined)", mode);
            g_lock = mode;
        }
        int32_t GetLock() { return g_lock; }
        void SetVisible(bool v)
        {
            Once();
            if (Trace()) Log("cursor: Cursor.visible = %d", int(v));
            g_visible = v;
        }
        bool GetVisible() { return g_visible; }

        Il2CppMethodPointer Wrap(const char* name, Il2CppMethodPointer p)
        {
            static const bool native = [] { const char* v = std::getenv("DUR_CURSOR_NATIVE"); return v && *v == '1'; }();
            if (native || !p || !name || std::strncmp(name, "UnityEngine.Cursor::", 20) != 0)
                return p;
            if (std::strcmp(name, "UnityEngine.Cursor::set_lockState(UnityEngine.CursorLockMode)") == 0)
                return g_setLock = reinterpret_cast<decltype(g_setLock)>(p), reinterpret_cast<Il2CppMethodPointer>(&SetLock);
            if (std::strcmp(name, "UnityEngine.Cursor::get_lockState()") == 0)
                return reinterpret_cast<Il2CppMethodPointer>(&GetLock);
            if (std::strcmp(name, "UnityEngine.Cursor::set_visible(System.Boolean)") == 0)
                return g_setVisible = reinterpret_cast<decltype(g_setVisible)>(p), reinterpret_cast<Il2CppMethodPointer>(&SetVisible);
            if (std::strcmp(name, "UnityEngine.Cursor::get_visible()") == 0)
                return reinterpret_cast<Il2CppMethodPointer>(&GetVisible);
            return p;
        }
    }

    // Screen.SetResolution with the window semantics of the Android player. On a phone the
    // game can change the size it renders at, but not the display mode: the app is always on
    // the full screen. The Windows player instead switches the window to exclusive/borderless
    // fullscreen or back. Free Fire asks for fullscreen when it leaves the splash screen,
    // which turned the user's window into fullscreen and moved where clicks land. Here the
    // width and height still apply; the mode stays the one the window has (the launch
    // choice: windowed or fullscreen, Alt+Enter). DUR_SCREEN_NATIVE=1 keeps the Windows
    // behaviour.
    namespace screen_android
    {
        // the player's own icall table (il2cpp-api.h is not included in this file)
        extern "C" Il2CppMethodPointer il2cpp_resolve_icall(const char* name);

        void (*g_setResolution)(int32_t, int32_t, int32_t, int32_t);

        void SetResolution(int32_t width, int32_t height, int32_t mode, int32_t refresh)
        {
            static auto getMode = reinterpret_cast<int32_t (*)()>(il2cpp_resolve_icall("UnityEngine.Screen::get_fullScreenMode()"));
            const int32_t current = getMode ? getMode() : mode;
            static std::atomic<bool> said{false};
            if (current != mode && !said.exchange(true))
                Log("screen: the game asks for FullScreenMode %d (%dx%d); the window keeps mode %d, as the display mode "
                    "of an Android app does (DUR_SCREEN_NATIVE=1 for the Windows behaviour)", mode, width, height, current);
            g_setResolution(width, height, current, refresh);
        }

        Il2CppMethodPointer Wrap(const char* name, Il2CppMethodPointer p)
        {
            static const bool native = [] { const char* v = std::getenv("DUR_SCREEN_NATIVE"); return v && *v == '1'; }();
            if (native || !p || !name ||
                std::strcmp(name, "UnityEngine.Screen::SetResolution(System.Int32,System.Int32,UnityEngine.FullScreenMode,System.Int32)") != 0)
                return p;
            g_setResolution = reinterpret_cast<decltype(g_setResolution)>(p);
            return reinterpret_cast<Il2CppMethodPointer>(&SetResolution);
        }
    }

    // DUR_TRACE_RT=1: the RenderTextureDescriptor (11 ints) the game passes to the player
    namespace rt_trace
    {
        void* (*g_temp)(const int32_t*);
        void (*g_set)(void*, const int32_t*);
        void LogDesc(const char* what, const int32_t* d)
        {
            Log("rt: %s w %d h %d msaa %d vol %d colorFormat %d depthIdx %d dim %d shadow %d vr %d flags 0x%x memoryless %d",
                what, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9], d[10]);
        }
        void* Temp(const int32_t* d) { LogDesc("GetTemporary", d); return g_temp(d); }
        void Set(void* self, const int32_t* d) { LogDesc("SetDescriptor", d); g_set(self, d); }
        Il2CppMethodPointer Wrap(const char* name, Il2CppMethodPointer p)
        {
            static const bool on = std::getenv("DUR_TRACE_RT") != nullptr;
            if (!on || !p || !name)
                return p;
            if (std::strcmp(name, "UnityEngine.RenderTexture::GetTemporary_Internal_Injected(UnityEngine.RenderTextureDescriptor&)") == 0)
            {
                g_temp = reinterpret_cast<decltype(g_temp)>(p);
                return reinterpret_cast<Il2CppMethodPointer>(&Temp);
            }
            if (std::strcmp(name, "UnityEngine.RenderTexture::SetRenderTextureDescriptor_Injected(UnityEngine.RenderTextureDescriptor&)") == 0)
            {
                g_set = reinterpret_cast<decltype(g_set)>(p);
                return reinterpret_cast<Il2CppMethodPointer>(&Set);
            }
            return p;
        }
    }

    // DUR_FPS=1: frames per second as the engine counts them (Time.frameCount), logged
    // every 2 s from a thread of its own. Diagnostics only; reads one integer.
    static void StartFpsMonitor()
    {
        static std::atomic<bool> started{ false };
        const char* value = std::getenv("DUR_FPS");
        if (!value || std::strcmp(value, "1") != 0 || started.exchange(true))
            return;
        auto frameCount = reinterpret_cast<int32_t (*)()>(
            il2cpp::vm::InternalCalls::Resolve("UnityEngine.Time::get_frameCount()"));
        if (!frameCount)
        {
            Log("fps: UnityEngine.Time::get_frameCount() not found; no measurement");
            return;
        }
        // the frame limits the game itself sets (read-only getters, plain static values):
        // tells a capped frame rate from a slow one
        static int32_t (*targetFrameRate)() = reinterpret_cast<int32_t (*)()>(
            il2cpp::vm::InternalCalls::Resolve("UnityEngine.Application::get_targetFrameRate()"));
        static int32_t (*vSyncCount)() = reinterpret_cast<int32_t (*)()>(
            il2cpp::vm::InternalCalls::Resolve("UnityEngine.QualitySettings::get_vSyncCount()"));
        CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
            auto count = reinterpret_cast<int32_t (*)()>(p);
            LARGE_INTEGER freq, t0, t1;
            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&t0);
            int32_t f0 = count();
            for (;;)
            {
                Sleep(2000);
                QueryPerformanceCounter(&t1);
                int32_t f1 = count();
                double seconds = double(t1.QuadPart - t0.QuadPart) / double(freq.QuadPart);
                double fps = (f1 - f0) / seconds;
                Log("fps: %.1f (frame %d, %.1f ms/frame; targetFrameRate %d, vSyncCount %d)", fps, f1,
                    fps > 0 ? 1000.0 / fps : 0.0, targetFrameRate ? targetFrameRate() : -999,
                    vSyncCount ? vSyncCount() : -999);
                t0 = t1;
                f0 = f1;
            }
        }, reinterpret_cast<LPVOID>(frameCount), 0, nullptr);
    }

    // il2cpp_codegen_resolve_icall, with the touch adapter above.
    // raise: il2cpp_codegen_resolve_icall semantics (MissingMethodException when
    // nothing provides the icall); without it, il2cpp_resolve_icall (returns null;
    // the 2018 codegen inlines the raise after calling the public API)
    static void ResolveIcallImpl(Ctx& c, bool raise)
    {
        const char* name = reinterpret_cast<const char*>(c.x[0]);
        StartFpsMonitor();
        if (auto replacement = pc::Icall(name))
        {
            icall_abi::Register(name, reinterpret_cast<const void*>(replacement));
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
        // resolve without raising: the Android layer below may provide the icall
        // (the Windows player of 2018 has no AndroidJNI icalls at all)
        Il2CppMethodPointer p = il2cpp::vm::InternalCalls::Resolve(name);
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
        // AssetBundles built for the Android player: converted at load (bundle_target.cpp)
        p = dur::bundle::Wrap(name, p);
        // Garena's engine fork (Free Fire 2018.4): GameObject.Internal_AddComponentUncheckedWithType.
        // In its libunity.so (icall at 0x35383c) it differs from Internal_AddComponentWithType
        // (0x3537d0) only in the checks: it does not refuse the bare MonoBehaviour class and tries
        // one more lookup for types that are not engine types (which ends in the same "not a
        // Unity engine type" error). For every Component type both add the same component, so
        // the stock icall serves it; in the cases where they differ the player logs its error.
        if (!p && name && std::strcmp(name, "UnityEngine.GameObject::Internal_AddComponentUncheckedWithType(System.Type)") == 0)
        {
            p = il2cpp::vm::InternalCalls::Resolve("UnityEngine.GameObject::Internal_AddComponentWithType(System.Type)");
            Log("engine fork: %s -> stock Internal_AddComponentWithType (%s)", name, p ? "bound" : "missing too");
        }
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
        p = web_trace::Wrap(name, p);
        p = rt_trace::Wrap(name, p);
        p = cursor_android::Wrap(name, p);
        p = screen_android::Wrap(name, p);
        if (!p && raise)
            il2cpp::vm::Exception::Raise(il2cpp::vm::Exception::GetMissingMethodException(name));
        // float/double/struct arguments: placed for Win64 by pinvoke_typed.cpp (icall_abi.cpp)
        if (p)
            icall_abi::Register(name, reinterpret_cast<const void*>(p));
        c.x[0] = reinterpret_cast<uint64_t>(p);
    }

    void ResolveIcall(Ctx& c) { ResolveIcallImpl(c, true); }
    void ResolveIcallApi(Ctx& c) { ResolveIcallImpl(c, false); }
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
#if NET_4_0
    DUR_MONOIO_PATH(FindFirstFile)
#else  // legacy .NET 3.5 profile: directories are listed in one call
    DUR_MONOIO_PATH(GetFileSystemEntries)
#endif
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

// os::FastMutex members (non-inline in the Android build). The mutexes that reach
// translated code are runtime-owned (e.g. Il2CppInternalThread::synch_cs, made with
// `new FastMutex` by the native vm::Thread), so the native implementation is the
// real one; `this` arrives in x0.
#include "os/Mutex.h"
#include "os/Thread.h"
namespace recomp::custom
{
    void FastMutexLock(Ctx& c)
    {
        SetGuestStackPointer(c.sp);
        reinterpret_cast<il2cpp::os::FastMutex*>(c.x[0])->Lock();
    }

    void FastMutexUnlock(Ctx& c)
    {
        SetGuestStackPointer(c.sp);
        reinterpret_cast<il2cpp::os::FastMutex*>(c.x[0])->Unlock();
    }

    void FastMutexDtor(Ctx& c)
    {
        SetGuestStackPointer(c.sp);
        reinterpret_cast<il2cpp::os::FastMutex*>(c.x[0])->~FastMutex();
    }

    // il2cpp::os::Thread::~Thread on the handle of a managed Thread (Thread_free_internal,
    // translated): the handle was made by the native Thread_internal, so it is a host
    // os::Thread; the translated caller frees the memory itself (operator delete) afterwards
    void OsThreadDtor(Ctx& c)
    {
        SetGuestStackPointer(c.sp);
        reinterpret_cast<il2cpp::os::Thread*>(c.x[0])->~Thread();
    }

    // operator new / new[] defined inside the game image (not PLT imports):
    // the same CRT heap as the image's bound malloc/free; failure throws bad_alloc
    void OperatorNewInImage(Ctx& c)
    {
        c.x[0] = reinterpret_cast<uint64_t>(::operator new(static_cast<size_t>(c.x[0])));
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
#include "os/Locale.h"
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
    // .NET 3.5 profile (Unity <= 2018 without NET_4_0): GetTimeZoneData(year, data, names),
    // the same icall without daylight_inverted (CurrentSystemTimeZone.cpp #else branch)
    namespace
    {
        bool WindowsTimeZoneData35(int32_t year, Il2CppArray** data, Il2CppArray** names)
        {
            bool inverted = false;
            return WindowsTimeZoneData(year, data, names, &inverted);
        }
    }
    void GetTimeZoneData35(Ctx& c) { recomp::native::N<&WindowsTimeZoneData35>(c); }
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
