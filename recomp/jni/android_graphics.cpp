// Android native runtime of the framework host (UnityRecomp, layer 3 of the
// Android compatibility layer): the graphics (Skia/hwui, minikin text, fonts) and
// SQLite JNI code of AOSP, as Robolectric builds it for Windows x64
// (robolectric-nativeruntime.dll, Maven Central org.robolectric:nativeruntime-dist-compat;
// tools/java_runtime.py lays it out in java\android\nativeruntime).
//
// The library's JNI_OnLoad registers each AOSP JNI table on a mirror class of
// Robolectric (org/robolectric/nativeruntime/BitmapNatives ...) whose static methods
// carry the framework's names and descriptors. Here the library is loaded with two
// JNI functions of the loading thread replaced for the duration of JNI_OnLoad:
//  - FindClass: a mirror class name yields a stand-in (the table is bound below); any
//    other class is loaded without running its static initializer, as the framework's
//    initializers call natives that are not registered yet;
//  - RegisterNatives: every function of a mirror table is bound to the framework
//    class's own native method with that name and descriptor (dur.android.NativeRuntime
//    names the candidate classes). A function no framework method matches stays
//    unbound and is listed in the log; calling such a method raises the JVM's
//    UnsatisfiedLinkError, as any missing native does.
// The framework classes themselves are not changed.
#include "jvm_host.h"

#include <cstring>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace dur::jni::android
{
    namespace
    {
        std::string Str(JNIEnv* e, jstring s)
        {
            if (!s)
                return std::string();
            const char* c = e->GetStringUTFChars(s, nullptr);
            std::string r(c ? c : "");
            if (c)
                e->ReleaseStringUTFChars(s, c);
            return r;
        }

        const JNINativeInterface_* g_real = nullptr;
        JNINativeInterface_ g_hooked;
        jclass g_runtime = nullptr;  // dur.android.NativeRuntime (also the mirror stand-in)
        jmethodID g_findClass = nullptr, g_classesFor = nullptr;
        std::string g_mirror;        // mirror class of the table being registered
        int g_bound = 0, g_unbound = 0, g_tables = 0;
        using BuildFontFamily = jlong(JNICALL*)(JNIEnv*, jclass, jlong, jstring, jint, jboolean);
        BuildFontFamily g_buildFontFamily = nullptr;
        jlong (JNICALL* g_createPaint)(JNIEnv*, jclass) = nullptr;
        jint (JNICALL* g_setPaintLocales)(JNIEnv*, jclass, jlong, jstring) = nullptr;
        jlong (JNICALL* g_getPaintFinalizer)(JNIEnv*, jclass) = nullptr;
        void (JNICALL* g_addStyleRun)(JNIEnv*, jclass, jlong, jlong, jint, jint, jboolean) = nullptr;
        jlong (JNICALL* g_buildMeasuredText)(JNIEnv*, jclass, jlong, jlong, jcharArray, jboolean, jboolean) = nullptr;

        jlong (JNICALL* g_createBitmapShader)(JNIEnv*, jclass, jlong, jlong, jint, jint, jboolean) = nullptr;

        jlong JNICALL CreateAndroid14BitmapShader(JNIEnv* e, jclass c, jlong matrix, jlong bitmap,
                                                  jint tileX, jint tileY, jboolean filter, jboolean)
        {
            return g_createBitmapShader(e, c, matrix, bitmap, tileX, tileY, filter);
        }

        void JNICALL AddStyleRun(JNIEnv* e, jclass c, jlong builder, jlong paint,
                                 jint, jint, jint begin, jint end, jboolean rtl)
        {
            g_addStyleRun(e, c, builder, paint, begin, end, rtl);
        }

        jlong JNICALL BuildMeasuredText(JNIEnv* e, jclass c, jlong builder, jlong hint,
                                        jcharArray text, jboolean hyphenation, jboolean layout, jboolean)
        {
            return g_buildMeasuredText(e, c, builder, hint, text, hyphenation, layout);
        }

        void JNICALL RegisterTypefaceLocales(JNIEnv* e, jclass typeface, jstring locales)
        {
            jlong paint = g_createPaint(e, typeface);
            if (!paint || e->ExceptionCheck())
                return;
            auto finalize = reinterpret_cast<void (*)(void*)>(g_getPaintFinalizer(e, typeface));
            g_setPaintLocales(e, typeface, paint, locales);
            if (finalize)
                finalize(reinterpret_cast<void*>(paint));
        }

        void JNICALL SetTypefaceField(JNIEnv* e, jclass typeface, jstring name, jobject value)
        {
            const std::string field = Str(e, name);
            if (!e->ExceptionCheck())
                if (auto id = e->GetStaticFieldID(typeface, field.c_str(), "Landroid/graphics/Typeface;"))
                    e->SetStaticObjectField(typeface, id, value);
        }

        void JNICALL WarmTypefaceFile(JNIEnv* e, jclass, jstring path)
        {
            auto* chars = e->GetStringChars(path, nullptr);
            if (!chars)
                return;
            std::wstring name(reinterpret_cast<const wchar_t*>(chars), e->GetStringLength(path));
            e->ReleaseStringChars(path, chars);
            HANDLE file = CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                return;
            char buffer[16 * 1024];
            DWORD bytes = 0;
            while (ReadFile(file, buffer, sizeof(buffer), &bytes, nullptr) && bytes) {}
            CloseHandle(file);
        }

        jlong JNICALL BuildAndroid14FontFamily(JNIEnv* e, jclass c, jlong builder, jstring languages,
                                                jint variant, jboolean customFallback, jboolean)
        {
            // The bundled Robolectric implementation predates the extra default-fallback flag.
            return g_buildFontFamily(e, c, builder, languages, variant, customFallback);
        }

        std::string ClassName(JNIEnv* e, jclass c)
        {
            jclass k = g_real->GetObjectClass(e, c);
            jmethodID getName = g_real->GetMethodID(e, k, "getName", "()Ljava/lang/String;");
            auto s = static_cast<jstring>(g_real->CallObjectMethod(e, c, getName));
            std::string n = s ? Str(e, s) : "?";
            g_real->DeleteLocalRef(e, k);
            if (s)
                g_real->DeleteLocalRef(e, s);
            return n;
        }

        jclass JNICALL HookFindClass(JNIEnv* e, const char* name)
        {
            static const char kMirror[] = "org/robolectric/nativeruntime/";
            size_t n = name ? strlen(name) : 0;
            if (n > sizeof(kMirror) + 7 && strncmp(name, kMirror, sizeof(kMirror) - 1) == 0 &&
                strcmp(name + n - 7, "Natives") == 0)
            {
                g_mirror = name;
                return static_cast<jclass>(g_real->NewLocalRef(e, g_runtime));
            }
            jstring s = g_real->NewStringUTF(e, name);
            auto c = static_cast<jclass>(g_real->CallStaticObjectMethod(e, g_runtime, g_findClass, s));
            g_real->DeleteLocalRef(e, s);
            if (g_real->ExceptionCheck(e))  // NativeRuntime.findClass reports absence as null; anything else is the JVM's
                return nullptr;
            return c ? c : g_real->FindClass(e, name);  // raises NoClassDefFoundError for the caller
        }

        // binds one function to the first of `targets` declaring a native method with its name and descriptor
        bool Bind(JNIEnv* e, const JNINativeMethod& m, const std::vector<jclass>& targets, std::string* where)
        {
            for (jclass t : targets)
            {
                if (g_real->RegisterNatives(e, t, &m, 1) == JNI_OK)
                {
                    if (where && where->empty())
                        *where = ClassName(e, t);
                    return true;
                }
                g_real->ExceptionClear(e);  // NoSuchMethodError: not this class; the next candidate is tried
            }
            return false;
        }

        jint JNICALL HookRegisterNatives(JNIEnv* e, jclass clazz, const JNINativeMethod* methods, jint count)
        {
            std::vector<jclass> targets;
            std::string table;
            if (g_real->IsSameObject(e, clazz, g_runtime))
            {
                table = g_mirror;
                jstring s = g_real->NewStringUTF(e, g_mirror.c_str());
                auto arr = static_cast<jobjectArray>(g_real->CallStaticObjectMethod(e, g_runtime, g_classesFor, s));
                g_real->DeleteLocalRef(e, s);
                if (g_real->ExceptionCheck(e))
                    return JNI_ERR;  // the exception is the caller's (the library reports and stops)
                for (jsize i = 0, n = arr ? g_real->GetArrayLength(e, arr) : 0; i < n; i++)
                    targets.push_back(static_cast<jclass>(g_real->GetObjectArrayElement(e, arr, i)));
            }
            else
            {
                table = ClassName(e, clazz);  // registered on a framework class by name: bound there
                targets.push_back(clazz);
            }
            std::string where, missing;
            int bound = 0;
            for (jint i = 0; i < count; i++)
            {
                // the framework's allocation registry keeps the host's (Java free functions too)
                if (table.find("NativeAllocationRegistry") != std::string::npos)
                {
                    missing += std::string(missing.empty() ? "" : ", ") + methods[i].name + " (host's kept)";
                    continue;
                }
                JNINativeMethod method = methods[i];
                if (table == "org/robolectric/nativeruntime/BitmapShaderNatives" &&
                    strcmp(method.name, "nativeCreate") == 0 && strcmp(method.signature, "(JJIIZ)J") == 0)
                {
                    g_createBitmapShader = reinterpret_cast<decltype(g_createBitmapShader)>(method.fnPtr);
                    JNINativeMethod android14{method.name, const_cast<char*>("(JJIIZZ)J"),
                                              reinterpret_cast<void*>(&CreateAndroid14BitmapShader)};
                    if (Bind(e, android14, targets, &where))
                    {
                        bound++;
                        continue;
                    }
                }
                if (table == "org/robolectric/nativeruntime/MeasuredTextBuilderNatives")
                {
                    JNINativeMethod adapted = method;
                    if (strcmp(method.name, "nAddStyleRun") == 0 && strcmp(method.signature, "(JJIIZ)V") == 0)
                    {
                        g_addStyleRun = reinterpret_cast<decltype(g_addStyleRun)>(method.fnPtr);
                        adapted = {method.name, const_cast<char*>("(JJIIIIZ)V"), reinterpret_cast<void*>(&AddStyleRun)};
                    }
                    else if (strcmp(method.name, "nBuildMeasuredText") == 0 && strcmp(method.signature, "(JJ[CZZ)J") == 0)
                    {
                        g_buildMeasuredText = reinterpret_cast<decltype(g_buildMeasuredText)>(method.fnPtr);
                        adapted = {method.name, const_cast<char*>("(JJ[CZZZ)J"), reinterpret_cast<void*>(&BuildMeasuredText)};
                    }
                    if (adapted.fnPtr != method.fnPtr && Bind(e, adapted, targets, &where))
                    {
                        bound++;
                        continue;
                    }
                }
                if (table == "org/robolectric/nativeruntime/PaintNatives")
                {
                    if (strcmp(method.name, "nInit") == 0 && strcmp(method.signature, "()J") == 0)
                        g_createPaint = reinterpret_cast<decltype(g_createPaint)>(method.fnPtr);
                    if (strcmp(method.name, "nGetNativeFinalizer") == 0 && strcmp(method.signature, "()J") == 0)
                        g_getPaintFinalizer = reinterpret_cast<decltype(g_getPaintFinalizer)>(method.fnPtr);
                    if (strcmp(method.name, "nSetTextLocales") == 0 && strcmp(method.signature, "(JLjava/lang/String;)I") == 0)
                        g_setPaintLocales = reinterpret_cast<decltype(g_setPaintLocales)>(method.fnPtr);
                }
                if (table == "org/robolectric/nativeruntime/FontFamilyBuilderNatives" &&
                    strcmp(method.name, "nBuild") == 0 && strcmp(method.signature, "(JLjava/lang/String;IZ)J") == 0)
                {
                    g_buildFontFamily = reinterpret_cast<BuildFontFamily>(method.fnPtr);
                    JNINativeMethod android14{method.name, const_cast<char*>("(JLjava/lang/String;IZZ)J"),
                                              reinterpret_cast<void*>(&BuildAndroid14FontFamily)};
                    if (Bind(e, android14, targets, &where))
                    {
                        bound++;
                        continue;
                    }
                }
                if (Bind(e, method, targets, &where))
                    bound++;
                else
                {
                    missing += std::string(missing.empty() ? "" : ", ") + methods[i].name + methods[i].signature;
                    g_unbound++;
                }
            }
            g_bound += bound;
            g_tables++;
            if (!missing.empty() || targets.empty())
            {
                Log("Android native runtime: %s: %d/%d bound%s%s; not bound: %s", table.c_str(), bound, int(count),
                    where.empty() ? "" : " to ", where.c_str(), missing.c_str());
            }
            for (jclass t : targets)
                if (t != clazz)
                    g_real->DeleteLocalRef(e, t);
            return JNI_OK;
        }
    }

    // Loads <dir>\robolectric-nativeruntime.dll on this thread (see above). Returns a summary.
    std::string LoadNativeRuntime(JNIEnv* e, const std::wstring& dir)
    {
        jclass rt = e->FindClass("dur/android/NativeRuntime");
        if (!rt)
        {
            e->ExceptionClear();
            return "dur.android.NativeRuntime not on the class path (dur.bat jvm GAME)";
        }
        jmethodID prepare = e->GetStaticMethodID(rt, "prepare", "(Ljava/lang/String;)Ljava/lang/String;");
        g_findClass = e->GetStaticMethodID(rt, "findClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        g_classesFor = e->GetStaticMethodID(rt, "frameworkClassesFor", "(Ljava/lang/String;)[Ljava/lang/Class;");
        if (!prepare || !g_findClass || !g_classesFor)
        {
            e->ExceptionClear();
            return "dur.android.NativeRuntime is out of date (dur.bat jvm GAME)";
        }
        g_runtime = static_cast<jclass>(e->NewGlobalRef(rt));
        e->DeleteLocalRef(rt);
        int n = WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string dir8(n > 0 ? n - 1 : 0, '\0');
        WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, dir8.data(), n, nullptr, nullptr);
        jstring d = e->NewStringUTF(dir8.c_str());
        auto r = static_cast<jstring>(e->CallStaticObjectMethod(g_runtime, prepare, d));
        e->DeleteLocalRef(d);
        if (e->ExceptionCheck())
        {
            e->ExceptionDescribe();
            e->ExceptionClear();
            return "NativeRuntime.prepare threw (see stderr)";
        }
        std::string prepared = Str(e, r);
        if (prepared != "ok")
            return "not loaded: " + prepared;

        std::wstring path = dir + L"\\robolectric-nativeruntime.dll";
        HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!m)
            return "LoadLibrary " + dir8 + "\\robolectric-nativeruntime.dll failed (error " + std::to_string(GetLastError()) + ")";
        using OnLoad = jint(JNICALL*)(JavaVM*, void*);
        auto onLoad = reinterpret_cast<OnLoad>(GetProcAddress(m, "JNI_OnLoad"));
        if (!onLoad)
            return "the library has no JNI_OnLoad";
        JavaVM* vm = nullptr;
        e->GetJavaVM(&vm);

        // this thread's JNI function table, with the two functions above, during JNI_OnLoad
        g_real = e->functions;
        g_hooked = *g_real;
        g_hooked.FindClass = &HookFindClass;
        g_hooked.RegisterNatives = &HookRegisterNatives;
        e->functions = &g_hooked;
        jint version = onLoad(vm, nullptr);
        e->functions = g_real;

        std::string out = "robolectric-nativeruntime.dll (JNI " + std::to_string(version >> 16) + "." +
                          std::to_string(version & 0xffff) + "): " + std::to_string(g_tables) + " tables, " +
                          std::to_string(g_bound) + " natives bound to framework classes";
        if (g_unbound)
            out += ", " + std::to_string(g_unbound) + " without a framework method (listed above)";
        if (e->ExceptionCheck())
        {
            e->ExceptionDescribe();
            e->ExceptionClear();
            out += "; JNI_OnLoad left an exception (see stderr)";
        }
        else if (version > 0)
        {
            jstring name = e->NewStringUTF("android/graphics/Typeface");
            auto typeface = static_cast<jclass>(e->CallStaticObjectMethod(g_runtime, g_findClass, name));
            e->DeleteLocalRef(name);
            if (typeface && g_createPaint && g_getPaintFinalizer && g_setPaintLocales)
            {
                #define TYPEFACE_ENTRY(name, desc, func) {const_cast<char*>(name), const_cast<char*>(desc), reinterpret_cast<void*>(func)}
                const JNINativeMethod methods[] = {
                    TYPEFACE_ENTRY("nativeRegisterLocaleList", "(Ljava/lang/String;)V", RegisterTypefaceLocales),
                    TYPEFACE_ENTRY("nativeForceSetStaticFinalField", "(Ljava/lang/String;Landroid/graphics/Typeface;)V", SetTypefaceField),
                    TYPEFACE_ENTRY("nativeWarmUpCache", "(Ljava/lang/String;)V", WarmTypefaceFile),
                };
                #undef TYPEFACE_ENTRY
                for (const auto& method : methods)
                    if (!Bind(e, method, {typeface}, nullptr))
                        Log("Android native runtime: Typeface method not declared: %s", method.name);
            }
            jmethodID loadFonts = e->GetStaticMethodID(g_runtime, "loadFonts", "()I");
            jint families = loadFonts ? e->CallStaticIntMethod(g_runtime, loadFonts) : 0;
            if (e->ExceptionCheck())
            {
                e->ExceptionDescribe();
                e->ExceptionClear();
                out += "; system fonts failed to initialize (see stderr)";
            }
            else
                out += "; " + std::to_string(families) + " configured Android font families";
        }
        return out;
    }
}
