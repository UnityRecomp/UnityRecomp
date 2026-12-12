// UnityEngine.AndroidJNI icalls on a real Java VM (layer 1 of the Android
// compatibility layer, UnityRecomp). Unity's managed AndroidJNI API is the
// JNI function table one to one, so each icall is the matching JNIEnv call:
// handles (local, global, weak global references, method and field IDs) are
// the VM's own and Unity's managed code manages their lifetime, as on Android.
//
// Differences from calling JNIEnv directly: a null class, object or member ID
// would crash HotSpot; here it raises java.lang.NullPointerException in the
// calling thread instead, which Unity reports as AndroidJavaException (the
// same outcome as an exception thrown by the Java side). Nothing else is added.
#include "jni_icalls.h"
#include "jni_managed.h"
#include "jvm_host.h"
#if DUR_TYPED_ANDROID_JNI
#include "native_adapter.h"
#endif

#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace dur::jni
{
    namespace
    {
        using managed::Elem;

        JNIEnv* E() { return Env(); }

        jclass g_npe;

        bool Need(JNIEnv* e, const void* p, const char* what)
        {
            if (p)
                return true;
            if (!e->ExceptionCheck())
            {
                if (!g_npe)
                {
                    jclass c = e->FindClass("java/lang/NullPointerException");
                    g_npe = static_cast<jclass>(e->NewGlobalRef(c));
                    e->DeleteLocalRef(c);
                }
                e->ThrowNew(g_npe, what);
            }
            return false;
        }

        std::string Utf8(void* str)
        {
            const uint16_t* chars;
            int32_t n;
            if (!managed::StringChars(str, &chars, &n))
                return std::string();
            int len = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(chars), n, nullptr, 0, nullptr, nullptr);
            std::string s(len, '\0');
            if (len)
                WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(chars), n, &s[0], len, nullptr, nullptr);
            return s;
        }

        void* ToManaged(JNIEnv* e, jstring s, bool deleteLocal)
        {
            if (e->ExceptionCheck() || !s)
                return nullptr;
            jsize n = e->GetStringLength(s);
            const jchar* c = e->GetStringChars(s, nullptr);
            if (!c)
            {
                if (deleteLocal)
                    e->DeleteLocalRef(s);
                return nullptr;
            }
            void* r = managed::NewString(reinterpret_cast<const uint16_t*>(c), n);
            e->ReleaseStringChars(s, c);
            if (deleteLocal)
                e->DeleteLocalRef(s);
            return r;
        }

        jstring ToJava(JNIEnv* e, void* str)
        {
            const uint16_t* chars;
            int32_t n;
            if (!managed::StringChars(str, &chars, &n))
                return nullptr;
            return e->NewString(reinterpret_cast<const jchar*>(chars), n);
        }

        // ---- version, threads, VM ------------------------------------------------
        int32_t GetVersion() { JNIEnv* e = E(); return e ? e->GetVersion() : 0; }
        intptr_t GetJavaVM() { return reinterpret_cast<intptr_t>(Vm()); }
        int32_t AttachCurrentThread() { return E() ? JNI_OK : JNI_ERR; }
        int32_t DetachCurrentThread()
        {
            JavaVM* vm = Vm();
            if (!vm)
                return JNI_ERR;
            jint r = vm->DetachCurrentThread();
            ForgetThread();
            return r;
        }

        // ---- classes and members ---------------------------------------------------
        intptr_t FindClass(void* name)
        {
            JNIEnv* e = E();
            std::string n = Utf8(name);
            if (!e || !Need(e, name, "FindClass(null)"))
                return 0;
            for (char& ch : n)
                if (ch == '.')
                    ch = '/';
            jclass c = e->FindClass(n.c_str());
            if (Trace())
                Log("JNI FindClass(\"%s\") -> %s", n.c_str(), c ? "class" : e->ExceptionCheck() ? "exception" : "NULL");
            return reinterpret_cast<intptr_t>(c);
        }

        template <int Kind>
        intptr_t MemberID(intptr_t clazz, void* name, void* sig)
        {
            static const char* const kinds[] = { "GetMethodID", "GetStaticMethodID", "GetFieldID", "GetStaticFieldID" };
            JNIEnv* e = E();
            if (!e || !Need(e, reinterpret_cast<void*>(clazz), "member lookup on a null class") ||
                !Need(e, name, "null member name") || !Need(e, sig, "null member signature"))
                return 0;
            std::string n = Utf8(name), s = Utf8(sig);
            auto c = reinterpret_cast<jclass>(clazz);
            intptr_t r = 0;
            switch (Kind)
            {
            case 0: r = reinterpret_cast<intptr_t>(e->GetMethodID(c, n.c_str(), s.c_str())); break;
            case 1: r = reinterpret_cast<intptr_t>(e->GetStaticMethodID(c, n.c_str(), s.c_str())); break;
            case 2: r = reinterpret_cast<intptr_t>(e->GetFieldID(c, n.c_str(), s.c_str())); break;
            case 3: r = reinterpret_cast<intptr_t>(e->GetStaticFieldID(c, n.c_str(), s.c_str())); break;
            }
            if (Trace())
                Log("JNI %s(\"%s\", \"%s\") -> %s", kinds[Kind], n.c_str(), s.c_str(), r ? "id" : "exception");
            return r;
        }

        intptr_t GetSuperclass(intptr_t c)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(c), "GetSuperclass(null)")
                ? reinterpret_cast<intptr_t>(e->GetSuperclass(reinterpret_cast<jclass>(c))) : 0;
        }
        bool IsAssignableFrom(intptr_t a, intptr_t b)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(a), "IsAssignableFrom(null)") &&
                   Need(e, reinterpret_cast<void*>(b), "IsAssignableFrom(null)") &&
                   e->IsAssignableFrom(reinterpret_cast<jclass>(a), reinterpret_cast<jclass>(b));
        }
        intptr_t FromReflectedMethod(intptr_t m)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(m), "FromReflectedMethod(null)")
                ? reinterpret_cast<intptr_t>(e->FromReflectedMethod(reinterpret_cast<jobject>(m))) : 0;
        }
        intptr_t FromReflectedField(intptr_t f)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(f), "FromReflectedField(null)")
                ? reinterpret_cast<intptr_t>(e->FromReflectedField(reinterpret_cast<jobject>(f))) : 0;
        }
        intptr_t ToReflectedMethod(intptr_t c, intptr_t m, bool isStatic)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(c), "ToReflectedMethod(null class)") &&
                   Need(e, reinterpret_cast<void*>(m), "ToReflectedMethod(null id)")
                ? reinterpret_cast<intptr_t>(e->ToReflectedMethod(reinterpret_cast<jclass>(c), reinterpret_cast<jmethodID>(m), isStatic)) : 0;
        }
        intptr_t ToReflectedField(intptr_t c, intptr_t f, bool isStatic)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(c), "ToReflectedField(null class)") &&
                   Need(e, reinterpret_cast<void*>(f), "ToReflectedField(null id)")
                ? reinterpret_cast<intptr_t>(e->ToReflectedField(reinterpret_cast<jclass>(c), reinterpret_cast<jfieldID>(f), isStatic)) : 0;
        }

        // ---- exceptions ---------------------------------------------------------------
        int32_t Throw(intptr_t t)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(t), "Throw(null)") ? e->Throw(reinterpret_cast<jthrowable>(t)) : JNI_ERR;
        }
        int32_t ThrowNew(intptr_t c, void* msg)
        {
            JNIEnv* e = E();
            if (!e || !Need(e, reinterpret_cast<void*>(c), "ThrowNew(null class)"))
                return JNI_ERR;
            std::string m = Utf8(msg);
            return e->ThrowNew(reinterpret_cast<jclass>(c), msg ? m.c_str() : nullptr);
        }
        intptr_t ExceptionOccurred() { JNIEnv* e = E(); return e ? reinterpret_cast<intptr_t>(e->ExceptionOccurred()) : 0; }
        void ExceptionDescribe() { if (JNIEnv* e = E()) e->ExceptionDescribe(); }
        void ExceptionClear() { if (JNIEnv* e = E()) e->ExceptionClear(); }
        void FatalError(void* msg)
        {
            std::string m = Utf8(msg);
            Log("JNI FatalError: %s", m.c_str());
            if (JNIEnv* e = E())
                e->FatalError(m.c_str());
        }

        // ---- references ---------------------------------------------------------------
        int32_t PushLocalFrame(int32_t n) { JNIEnv* e = E(); return e ? e->PushLocalFrame(n) : JNI_ERR; }
        intptr_t PopLocalFrame(intptr_t r) { JNIEnv* e = E(); return e ? reinterpret_cast<intptr_t>(e->PopLocalFrame(reinterpret_cast<jobject>(r))) : 0; }
        intptr_t NewGlobalRef(intptr_t r) { JNIEnv* e = E(); return e && r ? reinterpret_cast<intptr_t>(e->NewGlobalRef(reinterpret_cast<jobject>(r))) : 0; }
        void DeleteGlobalRef(intptr_t r) { JNIEnv* e = E(); if (e && r) e->DeleteGlobalRef(reinterpret_cast<jobject>(r)); }
        // Unity queues global references released by finalizers; any attached thread may delete them
        void QueueDeleteGlobalRef(intptr_t r) { DeleteGlobalRef(r); }
        uint32_t GetQueueGlobalRefsCount() { return 0; }
        intptr_t NewWeakGlobalRef(intptr_t r) { JNIEnv* e = E(); return e && r ? reinterpret_cast<intptr_t>(e->NewWeakGlobalRef(reinterpret_cast<jobject>(r))) : 0; }
        void DeleteWeakGlobalRef(intptr_t r) { JNIEnv* e = E(); if (e && r) e->DeleteWeakGlobalRef(reinterpret_cast<jweak>(r)); }
        intptr_t NewLocalRef(intptr_t r) { JNIEnv* e = E(); return e && r ? reinterpret_cast<intptr_t>(e->NewLocalRef(reinterpret_cast<jobject>(r))) : 0; }
        void DeleteLocalRef(intptr_t r) { JNIEnv* e = E(); if (e && r) e->DeleteLocalRef(reinterpret_cast<jobject>(r)); }
        bool IsSameObject(intptr_t a, intptr_t b) { JNIEnv* e = E(); return e && e->IsSameObject(reinterpret_cast<jobject>(a), reinterpret_cast<jobject>(b)); }
        int32_t EnsureLocalCapacity(int32_t n) { JNIEnv* e = E(); return e ? e->EnsureLocalCapacity(n) : JNI_ERR; }

        // ---- objects ------------------------------------------------------------------
        intptr_t AllocObject(intptr_t c)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(c), "AllocObject(null)")
                ? reinterpret_cast<intptr_t>(e->AllocObject(reinterpret_cast<jclass>(c))) : 0;
        }
        intptr_t NewObjectA(intptr_t c, intptr_t m, jvalue* args)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(c), "NewObject(null class)") &&
                   Need(e, reinterpret_cast<void*>(m), "NewObject(null constructor)")
                ? reinterpret_cast<intptr_t>(e->NewObjectA(reinterpret_cast<jclass>(c), reinterpret_cast<jmethodID>(m), args)) : 0;
        }
        intptr_t GetObjectClass(intptr_t o)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(o), "GetObjectClass(null)")
                ? reinterpret_cast<intptr_t>(e->GetObjectClass(reinterpret_cast<jobject>(o))) : 0;
        }
        bool IsInstanceOf(intptr_t o, intptr_t c)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(c), "IsInstanceOf(null class)") &&
                   e->IsInstanceOf(reinterpret_cast<jobject>(o), reinterpret_cast<jclass>(c));
        }

        // ---- strings --------------------------------------------------------------------
        intptr_t NewStringFromStr(void* s) { JNIEnv* e = E(); return e ? reinterpret_cast<intptr_t>(ToJava(e, s)) : 0; }
        intptr_t NewStringUTF(void* s) { return NewStringFromStr(s); }
        intptr_t NewString(void* chars)
        {
            JNIEnv* e = E();
            if (!e || !chars)
                return 0;
            return reinterpret_cast<intptr_t>(e->NewString(static_cast<const jchar*>(managed::ArrayData(chars)), managed::ArrayLength(chars)));
        }
        void* GetStringChars(intptr_t s) { JNIEnv* e = E(); return e ? ToManaged(e, reinterpret_cast<jstring>(s), false) : nullptr; }
        void* GetStringUTFChars(intptr_t s) { return GetStringChars(s); }
        int32_t GetStringLength(intptr_t s)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(s), "GetStringLength(null)") ? e->GetStringLength(reinterpret_cast<jstring>(s)) : 0;
        }
        int32_t GetStringUTFLength(intptr_t s)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(s), "GetStringUTFLength(null)") ? e->GetStringUTFLength(reinterpret_cast<jstring>(s)) : 0;
        }

        bool CallOk(JNIEnv* e, intptr_t target, intptr_t id, const char* what)
        {
            return e && !e->ExceptionCheck() && Need(e, reinterpret_cast<void*>(target), what)
                && Need(e, reinterpret_cast<void*>(id), "null method/field id");
        }

        template<class T> T CheckedResult(JNIEnv* e, T value)
        {
            // Preserve the pending exception for AndroidJNI.ExceptionOccurred.
            return e->ExceptionCheck() ? T{} : value;
        }

        // ---- calls and fields: one family per primitive type ---------------------------
#define DUR_PRIMS(X)                                                      \
    X(Boolean, Boolean, jboolean, bool, "System.Boolean", Bool)           \
    X(SByte, Byte, jbyte, int8_t, "System.SByte", SByte)                  \
    X(Char, Char, jchar, uint16_t, "System.Char", Char)                   \
    X(Short, Short, jshort, int16_t, "System.Int16", Short)               \
    X(Int, Int, jint, int32_t, "System.Int32", Int)                       \
    X(Long, Long, jlong, int64_t, "System.Int64", Long)                   \
    X(Float, Float, jfloat, float, "System.Single", Float)                \
    X(Double, Double, jdouble, double, "System.Double", Double)

#define DUR_PRIM_FUNCS(U, J, jt, ct, cs, el)                                                                         \
    ct Call##U##MethodUnsafe(intptr_t o, intptr_t m, jvalue* a)                                                      \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        return CallOk(e, o, m, "method call on a null object")                                                       \
            ? ct(CheckedResult(e, e->Call##J##MethodA(reinterpret_cast<jobject>(o), reinterpret_cast<jmethodID>(m), a))) : ct(); \
    }                                                                                                                \
    ct CallStatic##U##MethodUnsafe(intptr_t c, intptr_t m, jvalue* a)                                                \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        return CallOk(e, c, m, "static call on a null class")                                                        \
            ? ct(CheckedResult(e, e->CallStatic##J##MethodA(reinterpret_cast<jclass>(c), reinterpret_cast<jmethodID>(m), a))) : ct(); \
    }                                                                                                                \
    ct Get##U##Field(intptr_t o, intptr_t f)                                                                         \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        return CallOk(e, o, f, "field read on a null object")                                                        \
            ? ct(e->Get##J##Field(reinterpret_cast<jobject>(o), reinterpret_cast<jfieldID>(f))) : ct();              \
    }                                                                                                                \
    void Set##U##Field(intptr_t o, intptr_t f, ct v)                                                                 \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        if (CallOk(e, o, f, "field write on a null object"))                                                         \
            e->Set##J##Field(reinterpret_cast<jobject>(o), reinterpret_cast<jfieldID>(f), jt(v));                    \
    }                                                                                                                \
    ct GetStatic##U##Field(intptr_t c, intptr_t f)                                                                   \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        return CallOk(e, c, f, "static field read on a null class")                                                  \
            ? ct(e->GetStatic##J##Field(reinterpret_cast<jclass>(c), reinterpret_cast<jfieldID>(f))) : ct();         \
    }                                                                                                                \
    void SetStatic##U##Field(intptr_t c, intptr_t f, ct v)                                                           \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        if (CallOk(e, c, f, "static field write on a null class"))                                                   \
            e->SetStatic##J##Field(reinterpret_cast<jclass>(c), reinterpret_cast<jfieldID>(f), jt(v));               \
    }                                                                                                                \
    intptr_t New##U##Array(int32_t n)                                                                                \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        return e ? reinterpret_cast<intptr_t>(e->New##J##Array(n)) : 0;                                              \
    }                                                                                                                \
    ct Get##U##ArrayElement(intptr_t a, int32_t i)                                                                   \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        jt v{};                                                                                                      \
        if (e && Need(e, reinterpret_cast<void*>(a), "element read on a null array"))                                \
            e->Get##J##ArrayRegion(reinterpret_cast<jt##Array>(a), i, 1, &v);                                        \
        return ct(v);                                                                                                \
    }                                                                                                                \
    void Set##U##ArrayElement(intptr_t a, int32_t i, ct v)                                                           \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        jt t = jt(v);                                                                                                \
        if (e && Need(e, reinterpret_cast<void*>(a), "element write on a null array"))                               \
            e->Set##J##ArrayRegion(reinterpret_cast<jt##Array>(a), i, 1, &t);                                        \
    }                                                                                                                \
    void* From##U##Array(intptr_t a)                                                                                 \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        if (!e || !a)                                                                                                \
            return nullptr;                                                                                          \
        jsize n = e->GetArrayLength(reinterpret_cast<jarray>(a));                                                    \
        void* m = managed::NewArray(Elem::el, n);                                                                    \
        e->Get##J##ArrayRegion(reinterpret_cast<jt##Array>(a), 0, n, static_cast<jt*>(managed::ArrayData(m)));       \
        return m;                                                                                                    \
    }                                                                                                                \
    intptr_t To##U##ArrayPtr(const ct* data, int32_t n)                                                              \
    {                                                                                                                \
        JNIEnv* e = E();                                                                                             \
        if (!e)                                                                                                      \
            return 0;                                                                                                \
        jt##Array r = e->New##J##Array(n);                                                                           \
        if (r && n)                                                                                                  \
            e->Set##J##ArrayRegion(r, 0, n, reinterpret_cast<const jt*>(data));                                      \
        return reinterpret_cast<intptr_t>(r);                                                                        \
    }
        DUR_PRIMS(DUR_PRIM_FUNCS)

        // byte[] (unsigned on the managed side) and bool[] come as managed arrays
        void* FromByteArray(intptr_t a)
        {
            JNIEnv* e = E();
            if (!e || !a)
                return nullptr;
            jsize n = e->GetArrayLength(reinterpret_cast<jarray>(a));
            void* m = managed::NewArray(Elem::Byte, n);
            e->GetByteArrayRegion(reinterpret_cast<jbyteArray>(a), 0, n, static_cast<jbyte*>(managed::ArrayData(m)));
            return m;
        }
        intptr_t ToByteArray(void* m)
        {
            return m ? ToSByteArrayPtr(static_cast<const int8_t*>(managed::ArrayData(m)), managed::ArrayLength(m)) : 0;
        }
        intptr_t ConvertToBooleanArray(void* m)
        {
            return m ? ToBooleanArrayPtr(static_cast<const bool*>(managed::ArrayData(m)), managed::ArrayLength(m)) : 0;
        }

        // ---- object, string calls and fields ------------------------------------------
        intptr_t CallObjectMethodUnsafe(intptr_t o, intptr_t m, jvalue* a)
        {
            JNIEnv* e = E();
            return CallOk(e, o, m, "method call on a null object")
                ? reinterpret_cast<intptr_t>(CheckedResult(e, e->CallObjectMethodA(
                    reinterpret_cast<jobject>(o), reinterpret_cast<jmethodID>(m), a))) : 0;
        }
        // java.lang.Class.forName(String) resolves with the caller's class loader. On a
        // device Unity's main thread is started by the app's Java code, so that loader
        // is the application's; here the Unity thread is a native thread attached to
        // the VM with no Java frame, and HotSpot falls back to the bootstrap loader,
        // which cannot see the APK's classes. The call keeps its device meaning: the
        // loader that defined com.unity3d.player.UnityPlayer (the app's).
        struct ForName
        {
            jmethodID one = nullptr, three = nullptr;
            jclass klass = nullptr;
            jobject loader = nullptr;
        };
        const ForName& ForNameIds(JNIEnv* e)
        {
            static ForName f = [e] {
                ForName r;
                jclass k = e->FindClass("java/lang/Class");
                if (!k) return r;
                r.one = e->GetStaticMethodID(k, "forName", "(Ljava/lang/String;)Ljava/lang/Class;");
                if (r.one)
                    r.three = e->GetStaticMethodID(k, "forName", "(Ljava/lang/String;ZLjava/lang/ClassLoader;)Ljava/lang/Class;");
                if (r.three)
                {
                    if (auto getLoader = e->GetMethodID(k, "getClassLoader", "()Ljava/lang/ClassLoader;"))
                    {
                        if (auto up = e->FindClass("com/unity3d/player/UnityPlayer"))
                        {
                            if (jobject loader = CheckedResult(e, e->CallObjectMethod(up, getLoader)))
                            {
                                r.klass = static_cast<jclass>(e->NewGlobalRef(k));
                                if (r.klass) r.loader = e->NewGlobalRef(loader);
                                e->DeleteLocalRef(loader);
                            }
                            e->DeleteLocalRef(up);
                        }
                        else if (e->ExceptionCheck())
                            e->ExceptionClear(); // UnityPlayer is optional in the standalone host.
                    }
                }
                e->DeleteLocalRef(k);
                Log("JNI: Class.forName(String) from the Unity thread resolves with %s",
                    r.loader ? "the class loader of com.unity3d.player.UnityPlayer (the app's)"
                             : "the caller's loader (UnityPlayer not on the class path)");
                return r;
            }();
            return f;
        }

        intptr_t CallStaticObjectMethodUnsafe(intptr_t c, intptr_t m, jvalue* a)
        {
            JNIEnv* e = E();
            if (!CallOk(e, c, m, "static call on a null class"))
                return 0;
            const ForName& f = ForNameIds(e);
            if (e->ExceptionCheck())
                return 0;
            if (f.loader && f.three && reinterpret_cast<jmethodID>(m) == f.one)
            {
                jvalue args[3];
                args[0] = a[0];
                args[1].z = JNI_TRUE;
                args[2].l = f.loader;
                return reinterpret_cast<intptr_t>(CheckedResult(e, e->CallStaticObjectMethodA(f.klass, f.three, args)));
            }
            return reinterpret_cast<intptr_t>(CheckedResult(e, e->CallStaticObjectMethodA(
                reinterpret_cast<jclass>(c), reinterpret_cast<jmethodID>(m), a)));
        }
        void* CallStringMethodUnsafe(intptr_t o, intptr_t m, jvalue* a)
        {
            JNIEnv* e = E();
            return CallOk(e, o, m, "method call on a null object")
                ? ToManaged(e, static_cast<jstring>(e->CallObjectMethodA(reinterpret_cast<jobject>(o), reinterpret_cast<jmethodID>(m), a)), true) : nullptr;
        }
        void* CallStaticStringMethodUnsafe(intptr_t c, intptr_t m, jvalue* a)
        {
            JNIEnv* e = E();
            return CallOk(e, c, m, "static call on a null class")
                ? ToManaged(e, static_cast<jstring>(e->CallStaticObjectMethodA(reinterpret_cast<jclass>(c), reinterpret_cast<jmethodID>(m), a)), true) : nullptr;
        }
        void CallVoidMethodUnsafe(intptr_t o, intptr_t m, jvalue* a)
        {
            JNIEnv* e = E();
            if (CallOk(e, o, m, "method call on a null object"))
            {
                e->CallVoidMethodA(reinterpret_cast<jobject>(o), reinterpret_cast<jmethodID>(m), a);
                e->ExceptionCheck();
            }
        }
        void CallStaticVoidMethodUnsafe(intptr_t c, intptr_t m, jvalue* a)
        {
            JNIEnv* e = E();
            if (CallOk(e, c, m, "static call on a null class"))
            {
                e->CallStaticVoidMethodA(reinterpret_cast<jclass>(c), reinterpret_cast<jmethodID>(m), a);
                e->ExceptionCheck();
            }
        }
        intptr_t GetObjectField(intptr_t o, intptr_t f)
        {
            JNIEnv* e = E();
            return CallOk(e, o, f, "field read on a null object")
                ? reinterpret_cast<intptr_t>(e->GetObjectField(reinterpret_cast<jobject>(o), reinterpret_cast<jfieldID>(f))) : 0;
        }
        intptr_t GetStaticObjectField(intptr_t c, intptr_t f)
        {
            JNIEnv* e = E();
            return CallOk(e, c, f, "static field read on a null class")
                ? reinterpret_cast<intptr_t>(e->GetStaticObjectField(reinterpret_cast<jclass>(c), reinterpret_cast<jfieldID>(f))) : 0;
        }
        void SetObjectField(intptr_t o, intptr_t f, intptr_t v)
        {
            JNIEnv* e = E();
            if (CallOk(e, o, f, "field write on a null object"))
                e->SetObjectField(reinterpret_cast<jobject>(o), reinterpret_cast<jfieldID>(f), reinterpret_cast<jobject>(v));
        }
        void SetStaticObjectField(intptr_t c, intptr_t f, intptr_t v)
        {
            JNIEnv* e = E();
            if (CallOk(e, c, f, "static field write on a null class"))
                e->SetStaticObjectField(reinterpret_cast<jclass>(c), reinterpret_cast<jfieldID>(f), reinterpret_cast<jobject>(v));
        }
        void* GetStringField(intptr_t o, intptr_t f)
        {
            JNIEnv* e = E();
            return CallOk(e, o, f, "field read on a null object")
                ? ToManaged(e, static_cast<jstring>(e->GetObjectField(reinterpret_cast<jobject>(o), reinterpret_cast<jfieldID>(f))), true) : nullptr;
        }
        void* GetStaticStringField(intptr_t c, intptr_t f)
        {
            JNIEnv* e = E();
            return CallOk(e, c, f, "static field read on a null class")
                ? ToManaged(e, static_cast<jstring>(e->GetStaticObjectField(reinterpret_cast<jclass>(c), reinterpret_cast<jfieldID>(f))), true) : nullptr;
        }
        void SetStringField(intptr_t o, intptr_t f, void* v)
        {
            JNIEnv* e = E();
            if (!CallOk(e, o, f, "field write on a null object"))
                return;
            jstring s = ToJava(e, v);
            e->SetObjectField(reinterpret_cast<jobject>(o), reinterpret_cast<jfieldID>(f), s);
            if (s)
                e->DeleteLocalRef(s);
        }
        void SetStaticStringField(intptr_t c, intptr_t f, void* v)
        {
            JNIEnv* e = E();
            if (!CallOk(e, c, f, "static field write on a null class"))
                return;
            jstring s = ToJava(e, v);
            e->SetStaticObjectField(reinterpret_cast<jclass>(c), reinterpret_cast<jfieldID>(f), s);
            if (s)
                e->DeleteLocalRef(s);
        }

        // ---- arrays ----------------------------------------------------------------------
        int32_t GetArrayLength(intptr_t a)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(a), "GetArrayLength(null)") ? e->GetArrayLength(reinterpret_cast<jarray>(a)) : 0;
        }
        intptr_t NewObjectArray(int32_t n, intptr_t c, intptr_t init)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(c), "NewObjectArray(null class)")
                ? reinterpret_cast<intptr_t>(e->NewObjectArray(n, reinterpret_cast<jclass>(c), reinterpret_cast<jobject>(init))) : 0;
        }
        intptr_t GetObjectArrayElement(intptr_t a, int32_t i)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(a), "element read on a null array")
                ? reinterpret_cast<intptr_t>(e->GetObjectArrayElement(reinterpret_cast<jobjectArray>(a), i)) : 0;
        }
        void SetObjectArrayElement(intptr_t a, int32_t i, intptr_t v)
        {
            JNIEnv* e = E();
            if (e && Need(e, reinterpret_cast<void*>(a), "element write on a null array"))
                e->SetObjectArrayElement(reinterpret_cast<jobjectArray>(a), i, reinterpret_cast<jobject>(v));
        }
        intptr_t ToObjectArray(const intptr_t* elems, int32_t n, intptr_t c)
        {
            JNIEnv* e = E();
            if (!e)
                return 0;
            jclass cls = reinterpret_cast<jclass>(c);
            jclass object = nullptr;
            if (!cls)
                cls = object = e->FindClass("java/lang/Object");
            jobjectArray r = e->NewObjectArray(n, cls, nullptr);
            for (int32_t i = 0; r && i < n; i++)
                e->SetObjectArrayElement(r, i, reinterpret_cast<jobject>(elems[i]));
            if (object)
                e->DeleteLocalRef(object);
            return reinterpret_cast<intptr_t>(r);
        }
        void* FromObjectArray(intptr_t a)
        {
            JNIEnv* e = E();
            if (!e || !a)
                return nullptr;
            jsize n = e->GetArrayLength(reinterpret_cast<jarray>(a));
            void* m = managed::NewArray(Elem::IntPtr, n);
            auto* out = static_cast<intptr_t*>(managed::ArrayData(m));
            for (jsize i = 0; i < n; i++)
                out[i] = reinterpret_cast<intptr_t>(e->GetObjectArrayElement(reinterpret_cast<jobjectArray>(a), i));
            return m;
        }

        // ---- direct buffers ------------------------------------------------------------
        intptr_t NewDirectByteBuffer(uint8_t* p, int64_t cap) { JNIEnv* e = E(); return e ? reinterpret_cast<intptr_t>(e->NewDirectByteBuffer(p, cap)) : 0; }
        intptr_t GetDirectBufferAddress(intptr_t b) { JNIEnv* e = E(); return e && b ? reinterpret_cast<intptr_t>(e->GetDirectBufferAddress(reinterpret_cast<jobject>(b))) : 0; }
        int64_t GetDirectBufferCapacity(intptr_t b) { JNIEnv* e = E(); return e && b ? e->GetDirectBufferCapacity(reinterpret_cast<jobject>(b)) : -1; }

        // ---- natives registered from managed code (AndroidJNI.RegisterNatives) -----------
        intptr_t RegisterNativesAllocate(int32_t n)
        {
            return reinterpret_cast<intptr_t>(calloc(size_t(n > 0 ? n : 1), sizeof(JNINativeMethod)));
        }
        bool RegisterNativesSet(intptr_t natives, int32_t i, void* name, void* sig, intptr_t fn)
        {
            auto* m = reinterpret_cast<JNINativeMethod*>(natives);
            if (!m)
                return false;
            m[i].name = _strdup(Utf8(name).c_str());
            m[i].signature = _strdup(Utf8(sig).c_str());
            m[i].fnPtr = reinterpret_cast<void*>(fn);
            return true;
        }
        int32_t RegisterNativesAndFree(intptr_t c, intptr_t natives, int32_t n)
        {
            JNIEnv* e = E();
            auto* m = reinterpret_cast<JNINativeMethod*>(natives);
            jint r = JNI_ERR;
            if (e && m && Need(e, reinterpret_cast<void*>(c), "RegisterNatives(null class)"))
                r = e->RegisterNatives(reinterpret_cast<jclass>(c), m, n);
            for (int32_t i = 0; m && i < n; i++)
            {
                free(m[i].name);
                free(m[i].signature);
            }
            free(m);
            return r;
        }
        int32_t UnregisterNatives(intptr_t c)
        {
            JNIEnv* e = E();
            return e && Need(e, reinterpret_cast<void*>(c), "UnregisterNatives(null)") ? e->UnregisterNatives(reinterpret_cast<jclass>(c)) : JNI_ERR;
        }

        // ---- Unity 2019 / 2021 forms of the same icalls ------------------------------------
        // Before Unity 2022 the call arguments arrive as a managed jvalue[] (UnityEngine.jvalue
        // is the 8-byte JNI union) and To*Array takes a managed T[]; Unity 2022 passes pointers
        // (Call*MethodUnsafe(..., jvalue*), To*Array(T*, int)). Same JNI calls behind both.
        jvalue* ArgsOf(void* args) { return args ? static_cast<jvalue*>(managed::ArrayData(args)) : nullptr; }

        template <class R, R (*F)(intptr_t, intptr_t, jvalue*)>
        R WithArgsArray(intptr_t a, intptr_t b, void* args) { return F(a, b, ArgsOf(args)); }

        template <class T, intptr_t (*F)(const T*, int32_t)>
        intptr_t FromManagedArray(void* m)
        {
            return m ? F(static_cast<const T*>(managed::ArrayData(m)), managed::ArrayLength(m)) : 0;
        }

        intptr_t ToObjectArrayManaged(void* m, intptr_t c)
        {
            return m ? ToObjectArray(static_cast<const intptr_t*>(managed::ArrayData(m)), managed::ArrayLength(m), c) : 0;
        }

        // ---- the icall table ------------------------------------------------------------
        struct IcallBinding
        {
            void* entry;
#if DUR_TYPED_ANDROID_JNI
            recomp::Function invoke;
#endif
        };

        template <auto Entry>
        IcallBinding Binding()
        {
#if DUR_TYPED_ANDROID_JNI
            return { reinterpret_cast<void*>(Entry), recomp::native::N<Entry> };
#else
            return { reinterpret_cast<void*>(Entry) };
#endif
        }

        const std::unordered_map<std::string, IcallBinding>& Table()
        {
            static const auto table = []
            {
            std::unordered_map<std::string, IcallBinding> t;
            const std::string P = "UnityEngine.AndroidJNI::";
            const std::string II = "(System.IntPtr,System.IntPtr)", IIJ = "(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)";
            auto add = [&](const std::string& n, IcallBinding binding) { t.emplace(P + n, binding); };
#define F(fn) Binding<&fn>()
#if DUR_TYPED_ANDROID_JNI
            t.emplace("UnityEngine.AndroidJNIHelper::CreateJavaProxy(UnityEngine.AndroidJavaProxy)",
                      F(CreateLegacyProxy));
#endif
            add("GetVersion()", F(GetVersion));
            add("GetJavaVM()", F(GetJavaVM));
            add("AttachCurrentThread()", F(AttachCurrentThread));
            add("DetachCurrentThread()", F(DetachCurrentThread));
            add("FindClass(System.String)", F(FindClass));
            add("GetMethodID(System.IntPtr,System.String,System.String)", F(MemberID<0>));
            add("GetStaticMethodID(System.IntPtr,System.String,System.String)", F(MemberID<1>));
            add("GetFieldID(System.IntPtr,System.String,System.String)", F(MemberID<2>));
            add("GetStaticFieldID(System.IntPtr,System.String,System.String)", F(MemberID<3>));
            add("GetSuperclass(System.IntPtr)", F(GetSuperclass));
            add("IsAssignableFrom(System.IntPtr,System.IntPtr)", F(IsAssignableFrom));
            add("FromReflectedMethod(System.IntPtr)", F(FromReflectedMethod));
            add("FromReflectedField(System.IntPtr)", F(FromReflectedField));
            add("ToReflectedMethod(System.IntPtr,System.IntPtr,System.Boolean)", F(ToReflectedMethod));
            add("ToReflectedField(System.IntPtr,System.IntPtr,System.Boolean)", F(ToReflectedField));
            add("Throw(System.IntPtr)", F(Throw));
            add("ThrowNew(System.IntPtr,System.String)", F(ThrowNew));
            add("ExceptionOccurred()", F(ExceptionOccurred));
            add("ExceptionDescribe()", F(ExceptionDescribe));
            add("ExceptionClear()", F(ExceptionClear));
            add("FatalError(System.String)", F(FatalError));
            add("PushLocalFrame(System.Int32)", F(PushLocalFrame));
            add("PopLocalFrame(System.IntPtr)", F(PopLocalFrame));
            add("NewGlobalRef(System.IntPtr)", F(NewGlobalRef));
            add("DeleteGlobalRef(System.IntPtr)", F(DeleteGlobalRef));
            add("QueueDeleteGlobalRef(System.IntPtr)", F(QueueDeleteGlobalRef));
            add("GetQueueGlobalRefsCount()", F(GetQueueGlobalRefsCount));
            add("NewWeakGlobalRef(System.IntPtr)", F(NewWeakGlobalRef));
            add("DeleteWeakGlobalRef(System.IntPtr)", F(DeleteWeakGlobalRef));
            add("NewLocalRef(System.IntPtr)", F(NewLocalRef));
            add("DeleteLocalRef(System.IntPtr)", F(DeleteLocalRef));
            add("IsSameObject(System.IntPtr,System.IntPtr)", F(IsSameObject));
            add("EnsureLocalCapacity(System.Int32)", F(EnsureLocalCapacity));
            add("AllocObject(System.IntPtr)", F(AllocObject));
            add("NewObjectA" + IIJ, F(NewObjectA));
            add("GetObjectClass(System.IntPtr)", F(GetObjectClass));
            add("IsInstanceOf(System.IntPtr,System.IntPtr)", F(IsInstanceOf));
            add("NewStringFromStr(System.String)", F(NewStringFromStr));
            add("NewStringUTF(System.String)", F(NewStringUTF));
            add("NewString(System.Char[])", F(NewString));
            add("GetStringChars(System.IntPtr)", F(GetStringChars));
            add("GetStringUTFChars(System.IntPtr)", F(GetStringUTFChars));
            add("GetStringLength(System.IntPtr)", F(GetStringLength));
            add("GetStringUTFLength(System.IntPtr)", F(GetStringUTFLength));
            add("CallObjectMethodUnsafe" + IIJ, F(CallObjectMethodUnsafe));
            add("CallStaticObjectMethodUnsafe" + IIJ, F(CallStaticObjectMethodUnsafe));
            add("CallStringMethodUnsafe" + IIJ, F(CallStringMethodUnsafe));
            add("CallStaticStringMethodUnsafe" + IIJ, F(CallStaticStringMethodUnsafe));
            add("CallVoidMethodUnsafe" + IIJ, F(CallVoidMethodUnsafe));
            add("CallStaticVoidMethodUnsafe" + IIJ, F(CallStaticVoidMethodUnsafe));
            add("GetObjectField" + II, F(GetObjectField));
            add("GetStaticObjectField" + II, F(GetStaticObjectField));
            add("SetObjectField(System.IntPtr,System.IntPtr,System.IntPtr)", F(SetObjectField));
            add("SetStaticObjectField(System.IntPtr,System.IntPtr,System.IntPtr)", F(SetStaticObjectField));
            add("GetStringField" + II, F(GetStringField));
            add("GetStaticStringField" + II, F(GetStaticStringField));
            add("SetStringField(System.IntPtr,System.IntPtr,System.String)", F(SetStringField));
            add("SetStaticStringField(System.IntPtr,System.IntPtr,System.String)", F(SetStaticStringField));
            add("GetArrayLength(System.IntPtr)", F(GetArrayLength));
            add("NewObjectArray(System.Int32,System.IntPtr,System.IntPtr)", F(NewObjectArray));
            add("GetObjectArrayElement(System.IntPtr,System.Int32)", F(GetObjectArrayElement));
            add("SetObjectArrayElement(System.IntPtr,System.Int32,System.IntPtr)", F(SetObjectArrayElement));
            add("ToObjectArray(System.IntPtr*,System.Int32,System.IntPtr)", F(ToObjectArray));
            add("FromObjectArray(System.IntPtr)", F(FromObjectArray));
            add("FromByteArray(System.IntPtr)", F(FromByteArray));
            add("ToByteArray(System.Byte[])", F(ToByteArray));
            add("ConvertToBooleanArray(System.Boolean[])", F(ConvertToBooleanArray));
            add("NewDirectByteBuffer(System.Byte*,System.Int64)", F(NewDirectByteBuffer));
            add("GetDirectBufferAddress(System.IntPtr)", F(GetDirectBufferAddress));
            add("GetDirectBufferCapacity(System.IntPtr)", F(GetDirectBufferCapacity));
            add("RegisterNativesAllocate(System.Int32)", F(RegisterNativesAllocate));
            add("RegisterNativesSet(System.IntPtr,System.Int32,System.String,System.String,System.IntPtr)", F(RegisterNativesSet));
            add("RegisterNativesAndFree(System.IntPtr,System.IntPtr,System.Int32)", F(RegisterNativesAndFree));
            add("UnregisterNatives(System.IntPtr)", F(UnregisterNatives));
            // Unity 2019 / 2021 (managed arrays instead of pointers)
            const std::string IIA = "(System.IntPtr,System.IntPtr,UnityEngine.jvalue[])";
            add("NewObject" + IIA, F((WithArgsArray<intptr_t, &NewObjectA>)));
            add("CallObjectMethod" + IIA, F((WithArgsArray<intptr_t, &CallObjectMethodUnsafe>)));
            add("CallStaticObjectMethod" + IIA, F((WithArgsArray<intptr_t, &CallStaticObjectMethodUnsafe>)));
            add("CallStringMethod" + IIA, F((WithArgsArray<void*, &CallStringMethodUnsafe>)));
            add("CallStaticStringMethod" + IIA, F((WithArgsArray<void*, &CallStaticStringMethodUnsafe>)));
            add("CallVoidMethod" + IIA, F((WithArgsArray<void, &CallVoidMethodUnsafe>)));
            add("CallStaticVoidMethod" + IIA, F((WithArgsArray<void, &CallStaticVoidMethodUnsafe>)));
            add("ToObjectArray(System.IntPtr[],System.IntPtr)", F(ToObjectArrayManaged));
#define DUR_PRIM_TABLE(U, J, jt, ct, cs, el)                                                   \
    add("Call" #U "MethodUnsafe" + IIJ, F(Call##U##MethodUnsafe));                             \
    add("CallStatic" #U "MethodUnsafe" + IIJ, F(CallStatic##U##MethodUnsafe));                 \
    add("Get" #U "Field" + II, F(Get##U##Field));                                              \
    add("Set" #U "Field(System.IntPtr,System.IntPtr," cs ")", F(Set##U##Field));               \
    add("GetStatic" #U "Field" + II, F(GetStatic##U##Field));                                  \
    add("SetStatic" #U "Field(System.IntPtr,System.IntPtr," cs ")", F(SetStatic##U##Field));   \
    add("New" #U "Array(System.Int32)", F(New##U##Array));                                     \
    add("Get" #U "ArrayElement(System.IntPtr,System.Int32)", F(Get##U##ArrayElement));         \
    add("Set" #U "ArrayElement(System.IntPtr,System.Int32," cs ")", F(Set##U##ArrayElement));  \
    add("From" #U "Array(System.IntPtr)", F(From##U##Array));                                  \
    add("To" #U "Array(" cs "*,System.Int32)", F(To##U##ArrayPtr));                             add("Call" #U "Method" + IIA, F((WithArgsArray<ct, &Call##U##MethodUnsafe>)));                add("CallStatic" #U "Method" + IIA, F((WithArgsArray<ct, &CallStatic##U##MethodUnsafe>)));     add("To" #U "Array(" cs "[])", F((FromManagedArray<ct, &To##U##ArrayPtr>)));
            DUR_PRIMS(DUR_PRIM_TABLE)
#undef DUR_PRIM_TABLE
#undef F
            return t;
            }();
            return table;
        }
    }

    void* IcallFor(const char* name)
    {
        if (!name || (strncmp(name, "UnityEngine.AndroidJNI::", 24) != 0
#if DUR_TYPED_ANDROID_JNI
            && strcmp(name, "UnityEngine.AndroidJNIHelper::CreateJavaProxy(UnityEngine.AndroidJavaProxy)") != 0
#endif
            ) || !Configured())
            return nullptr;
        auto& t = Table();
        auto it = t.find(name);
        if (it == t.end())
            return nullptr;
        // the VM starts here, on the first AndroidJNI icall the game resolves
        return Vm() ? it->second.entry : nullptr;
    }

    size_t IcallCount() { return Table().size(); }

#if DUR_TYPED_ANDROID_JNI
    bool TryCallIcall(recomp::Ctx& context, uint64_t target)
    {
        static const auto byAddress = []
        {
            std::unordered_map<uint64_t, recomp::Function> handlers;
            for (const auto& entry : Table())
                handlers.emplace(reinterpret_cast<uint64_t>(entry.second.entry), entry.second.invoke);
            return handlers;
        }();
        auto handler = byAddress.find(target);
        if (handler == byAddress.end())
            return false;
        handler->second(context);
        return true;
    }
#endif
}
