// Automated tests of the AndroidJNI-on-JVM bridge (recomp/jni), independent of
// any game: every icall is fetched by the exact name games resolve and called
// through a typed pointer, as translated game code does.
//   jni_bridge_test.exe <jvm.dll> <classes dir> [icall names file]
#include "jni_icalls.h"
#include "jni_managed.h"
#include "jvm_host.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>

using namespace dur::jni;
using managed::Elem;

static int g_checks = 0, g_failed = 0;
#define CHECK(cond, what)                                                       \
    do                                                                          \
    {                                                                           \
        g_checks++;                                                             \
        if (!(cond))                                                            \
        {                                                                       \
            g_failed++;                                                         \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, what);               \
        }                                                                       \
    } while (0)

template <class Fn>
static Fn I(const char* name)
{
    std::string n = std::string("UnityEngine.AndroidJNI::") + name;
    void* p = IcallFor(n.c_str());
    if (!p)
    {
        printf("FAIL missing icall %s\n", n.c_str());
        g_failed++;
        exit(2);
    }
    return reinterpret_cast<Fn>(p);
}

static void* S(const char16_t* s)
{
    return managed::NewString(reinterpret_cast<const uint16_t*>(s), int32_t(std::char_traits<char16_t>::length(s)));
}

static bool Eq(void* managedStr, const char16_t* expected)
{
    const uint16_t* c;
    int32_t n;
    if (!managed::StringChars(managedStr, &c, &n))
        return expected == nullptr;
    return n == int32_t(std::char_traits<char16_t>::length(expected)) && memcmp(c, expected, size_t(n) * 2) == 0;
}

using P = intptr_t;
static P (*FindClass)(void*);
static P (*GetStaticMethodID)(P, void*, void*);
static P (*GetMethodID)(P, void*, void*);
static P (*GetFieldID)(P, void*, void*);
static P (*GetStaticFieldID)(P, void*, void*);
static P (*ExceptionOccurred)();
static void (*ExceptionClear)();
static void (*DeleteLocalRef)(P);

static P SM(P cls, const char16_t* n, const char16_t* sig) { return GetStaticMethodID(cls, S(n), S(sig)); }
static P IM(P cls, const char16_t* n, const char16_t* sig) { return GetMethodID(cls, S(n), S(sig)); }

static int JNICALL NativeTwice(JNIEnv*, jclass, jint v) { return v * 2; }

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        printf("usage: jni_bridge_test <jvm.dll> <classes dir> [icall names file]\n");
        return 2;
    }
    Config cfg;
    cfg.jvmDll = std::wstring(argv[1], argv[1] + strlen(argv[1]));
    cfg.options = { std::string("-Djava.class.path=") + argv[2], "-Xrs", "-Xcheck:jni" };
    Configure(cfg);

    // 1. coverage: every AndroidJNI icall the games resolve has an implementation
    if (argc > 3)
    {
        std::ifstream f(argv[3]);
        std::string line;
        int total = 0, missing = 0;
        while (std::getline(f, line))
        {
            if (line.rfind("UnityEngine.AndroidJNI::", 0) != 0)
                continue;
            total++;
            if (!IcallFor(line.c_str()))
            {
                missing++;
                printf("FAIL not implemented: %s\n", line.c_str());
            }
        }
        g_checks++;
        if (missing)
            g_failed++;
        printf("coverage: %d of %d AndroidJNI icalls used by the games implemented\n", total - missing, total);
    }

    FindClass = I<decltype(FindClass)>("FindClass(System.String)");
    GetStaticMethodID = I<decltype(GetStaticMethodID)>("GetStaticMethodID(System.IntPtr,System.String,System.String)");
    GetMethodID = I<decltype(GetMethodID)>("GetMethodID(System.IntPtr,System.String,System.String)");
    GetFieldID = I<decltype(GetFieldID)>("GetFieldID(System.IntPtr,System.String,System.String)");
    GetStaticFieldID = I<decltype(GetStaticFieldID)>("GetStaticFieldID(System.IntPtr,System.String,System.String)");
    ExceptionOccurred = I<decltype(ExceptionOccurred)>("ExceptionOccurred()");
    ExceptionClear = I<decltype(ExceptionClear)>("ExceptionClear()");
    DeleteLocalRef = I<decltype(DeleteLocalRef)>("DeleteLocalRef(System.IntPtr)");
    auto NewGlobalRef = I<P (*)(P)>("NewGlobalRef(System.IntPtr)");
    auto DeleteGlobalRef = I<void (*)(P)>("DeleteGlobalRef(System.IntPtr)");

    // 2. VM and classes
    CHECK(I<int32_t (*)()>("GetVersion()")() >= 0x000A0000, "JNI version >= 10");
    CHECK(I<P (*)()>("GetJavaVM()")() != 0, "GetJavaVM");
    P local = FindClass(S(u"dur/test/DurJniTest"));
    CHECK(local != 0, "FindClass(slashes)");
    P dotted = FindClass(S(u"dur.test.DurJniTest"));
    CHECK(dotted != 0, "FindClass(dots)");
    DeleteLocalRef(dotted);
    P cls = NewGlobalRef(local);
    DeleteLocalRef(local);
    CHECK(cls != 0 && ExceptionOccurred() == 0, "global class ref");

    // 3. static fields, every type
    auto fid = [&](const char16_t* n, const char16_t* s) { return GetStaticFieldID(cls, S(n), S(s)); };
    CHECK(I<bool (*)(P, P)>("GetStaticBooleanField(System.IntPtr,System.IntPtr)")(cls, fid(u"sBool", u"Z")) == true, "static boolean");
    CHECK(I<int8_t (*)(P, P)>("GetStaticSByteField(System.IntPtr,System.IntPtr)")(cls, fid(u"sByte", u"B")) == -5, "static byte");
    CHECK(I<uint16_t (*)(P, P)>("GetStaticCharField(System.IntPtr,System.IntPtr)")(cls, fid(u"sChar", u"C")) == u'Ω', "static char");
    CHECK(I<int16_t (*)(P, P)>("GetStaticShortField(System.IntPtr,System.IntPtr)")(cls, fid(u"sShort", u"S")) == -1234, "static short");
    CHECK(I<int32_t (*)(P, P)>("GetStaticIntField(System.IntPtr,System.IntPtr)")(cls, fid(u"sInt", u"I")) == 123456789, "static int");
    CHECK(I<int64_t (*)(P, P)>("GetStaticLongField(System.IntPtr,System.IntPtr)")(cls, fid(u"sLong", u"J")) == 1234567890123LL, "static long");
    CHECK(I<float (*)(P, P)>("GetStaticFloatField(System.IntPtr,System.IntPtr)")(cls, fid(u"sFloat", u"F")) == 1.5f, "static float");
    CHECK(I<double (*)(P, P)>("GetStaticDoubleField(System.IntPtr,System.IntPtr)")(cls, fid(u"sDouble", u"D")) == -2.25, "static double");
    CHECK(Eq(I<void* (*)(P, P)>("GetStaticStringField(System.IntPtr,System.IntPtr)")(cls, fid(u"sString", u"Ljava/lang/String;")), u"estático ✓"), "static string");
    I<void (*)(P, P, int32_t)>("SetStaticIntField(System.IntPtr,System.IntPtr,System.Int32)")(cls, fid(u"sInt", u"I"), 41);
    I<void (*)(P, P, double)>("SetStaticDoubleField(System.IntPtr,System.IntPtr,System.Double)")(cls, fid(u"sDouble", u"D"), 0.125);
    I<void (*)(P, P, void*)>("SetStaticStringField(System.IntPtr,System.IntPtr,System.String)")(cls, fid(u"sString", u"Ljava/lang/String;"), S(u"novo"));
    I<void (*)(P, P, bool)>("SetStaticBooleanField(System.IntPtr,System.IntPtr,System.Boolean)")(cls, fid(u"sBool", u"Z"), false);
    CHECK(I<int32_t (*)(P, P)>("GetStaticIntField(System.IntPtr,System.IntPtr)")(cls, fid(u"sInt", u"I")) == 41, "set static int");
    CHECK(I<double (*)(P, P)>("GetStaticDoubleField(System.IntPtr,System.IntPtr)")(cls, fid(u"sDouble", u"D")) == 0.125, "set static double");
    CHECK(Eq(I<void* (*)(P, P)>("GetStaticStringField(System.IntPtr,System.IntPtr)")(cls, fid(u"sString", u"Ljava/lang/String;")), u"novo"), "set static string");
    CHECK(I<bool (*)(P, P)>("GetStaticBooleanField(System.IntPtr,System.IntPtr)")(cls, fid(u"sBool", u"Z")) == false, "set static boolean");

    // 4. static methods, arguments of every class (x and v registers on the guest side)
    jvalue a[4]{};
    a[0].i = 2; a[1].i = 3;
    CHECK(I<int32_t (*)(P, P, jvalue*)>("CallStaticIntMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"add", u"(II)I"), a) == 5, "static int call");
    a[0].j = 1LL << 40; a[1].i = 3;
    CHECK(I<int64_t (*)(P, P, jvalue*)>("CallStaticLongMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"mulLong", u"(JI)J"), a) == 3LL << 40, "static long call");
    a[0].f = 5.0f;
    CHECK(I<float (*)(P, P, jvalue*)>("CallStaticFloatMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"halfFloat", u"(F)F"), a) == 2.5f, "static float call");
    a[0].i = 1; a[1].f = 2.5f; a[2].d = 3.25; a[3].j = 4;
    CHECK(I<double (*)(P, P, jvalue*)>("CallStaticDoubleMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"sumMixed", u"(IFDJ)D"), a) == 10.75, "static mixed-argument call");
    a[0].z = JNI_TRUE;
    CHECK(I<bool (*)(P, P, jvalue*)>("CallStaticBooleanMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"notBool", u"(Z)Z"), a) == false, "static boolean call");
    a[0].b = 9;
    CHECK(I<int8_t (*)(P, P, jvalue*)>("CallStaticSByteMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"negByte", u"(B)B"), a) == -9, "static byte call");
    a[0].c = u'a';
    CHECK(I<uint16_t (*)(P, P, jvalue*)>("CallStaticCharMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"nextChar", u"(C)C"), a) == u'b', "static char call");
    a[0].s = -300;
    CHECK(I<int16_t (*)(P, P, jvalue*)>("CallStaticShortMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"twiceShort", u"(S)S"), a) == -600, "static short call");
    auto NewStringFromStr = I<P (*)(void*)>("NewStringFromStr(System.String)");
    P s1 = NewStringFromStr(S(u"ação "));
    P s2 = NewStringFromStr(S(u"✓"));
    a[0].l = reinterpret_cast<jobject>(s1); a[1].l = reinterpret_cast<jobject>(s2);
    CHECK(Eq(I<void* (*)(P, P, jvalue*)>("CallStaticStringMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"concat", u"(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"), a), u"ação ✓"), "static string call (UTF-16)");
    a[0].l = reinterpret_cast<jobject>(s1);
    P same = I<P (*)(P, P, jvalue*)>("CallStaticObjectMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"identity", u"(Ljava/lang/Object;)Ljava/lang/Object;"), a);
    CHECK(I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(same, s1), "static object call / IsSameObject");
    I<void (*)(P, P, jvalue*)>("CallStaticVoidMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"touch", u"()V"), nullptr);
    CHECK(I<int32_t (*)(P, P)>("GetStaticIntField(System.IntPtr,System.IntPtr)")(cls, fid(u"sInt", u"I")) == 42, "static void call side effect");

    // 5. objects: constructor, instance methods and fields
    a[0].i = 40; a[1].l = reinterpret_cast<jobject>(NewStringFromStr(S(u"obj")));
    P obj = I<P (*)(P, P, jvalue*)>("NewObjectA(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, IM(cls, u"<init>", u"(ILjava/lang/String;)V"), a);
    CHECK(obj != 0, "NewObjectA");
    a[0].i = 2;
    CHECK(I<int32_t (*)(P, P, jvalue*)>("CallIntMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(obj, IM(cls, u"addInstance", u"(I)I"), a) == 42, "instance int call");
    CHECK(Eq(I<void* (*)(P, P, jvalue*)>("CallStringMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(obj, IM(cls, u"describe", u"()Ljava/lang/String;"), nullptr), u"obj:42"), "instance string call");
    I<void (*)(P, P, jvalue*)>("CallVoidMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(obj, IM(cls, u"run", u"()V"), nullptr);
    auto ifid = [&](const char16_t* n, const char16_t* s) { return GetFieldID(cls, S(n), S(s)); };
    CHECK(I<int32_t (*)(P, P)>("GetIntField(System.IntPtr,System.IntPtr)")(obj, ifid(u"runs", u"I")) == 1, "instance void call side effect");
    I<void (*)(P, P, int64_t)>("SetLongField(System.IntPtr,System.IntPtr,System.Int64)")(obj, ifid(u"iLong", u"J"), -77);
    I<void (*)(P, P, float)>("SetFloatField(System.IntPtr,System.IntPtr,System.Single)")(obj, ifid(u"iFloat", u"F"), 0.5f);
    I<void (*)(P, P, uint16_t)>("SetCharField(System.IntPtr,System.IntPtr,System.Char)")(obj, ifid(u"iChar", u"C"), u'ç');
    I<void (*)(P, P, int8_t)>("SetSByteField(System.IntPtr,System.IntPtr,System.SByte)")(obj, ifid(u"iByte", u"B"), -1);
    I<void (*)(P, P, int16_t)>("SetShortField(System.IntPtr,System.IntPtr,System.Int16)")(obj, ifid(u"iShort", u"S"), 32000);
    I<void (*)(P, P, bool)>("SetBooleanField(System.IntPtr,System.IntPtr,System.Boolean)")(obj, ifid(u"iBool", u"Z"), true);
    I<void (*)(P, P, double)>("SetDoubleField(System.IntPtr,System.IntPtr,System.Double)")(obj, ifid(u"iDouble", u"D"), 1e300);
    I<void (*)(P, P, void*)>("SetStringField(System.IntPtr,System.IntPtr,System.String)")(obj, ifid(u"iString", u"Ljava/lang/String;"), S(u"campo"));
    I<void (*)(P, P, P)>("SetObjectField(System.IntPtr,System.IntPtr,System.IntPtr)")(obj, ifid(u"iObject", u"Ljava/lang/Object;"), s1);
    CHECK(I<int64_t (*)(P, P)>("GetLongField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iLong", u"J")) == -77, "long field");
    CHECK(I<float (*)(P, P)>("GetFloatField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iFloat", u"F")) == 0.5f, "float field");
    CHECK(I<uint16_t (*)(P, P)>("GetCharField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iChar", u"C")) == u'ç', "char field");
    CHECK(I<int8_t (*)(P, P)>("GetSByteField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iByte", u"B")) == -1, "byte field");
    CHECK(I<int16_t (*)(P, P)>("GetShortField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iShort", u"S")) == 32000, "short field");
    CHECK(I<bool (*)(P, P)>("GetBooleanField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iBool", u"Z")) == true, "boolean field");
    CHECK(I<double (*)(P, P)>("GetDoubleField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iDouble", u"D")) == 1e300, "double field");
    CHECK(Eq(I<void* (*)(P, P)>("GetStringField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iString", u"Ljava/lang/String;")), u"campo"), "string field");
    P got = I<P (*)(P, P)>("GetObjectField(System.IntPtr,System.IntPtr)")(obj, ifid(u"iObject", u"Ljava/lang/Object;"));
    CHECK(I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(got, s1), "object field");
    P oc = I<P (*)(P)>("GetObjectClass(System.IntPtr)")(obj);
    CHECK(I<bool (*)(P, P)>("IsInstanceOf(System.IntPtr,System.IntPtr)")(obj, cls) && I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(oc, cls), "GetObjectClass / IsInstanceOf");
    P alloc = I<P (*)(P)>("AllocObject(System.IntPtr)")(cls);
    CHECK(alloc != 0 && I<int32_t (*)(P, P)>("GetIntField(System.IntPtr,System.IntPtr)")(alloc, ifid(u"iInt", u"I")) == 0, "AllocObject skips the constructor");

    // 6. inheritance and virtual dispatch
    P super = I<P (*)(P)>("GetSuperclass(System.IntPtr)")(cls);
    CHECK(super != 0 && I<bool (*)(P, P)>("IsAssignableFrom(System.IntPtr,System.IntPtr)")(cls, super), "GetSuperclass / IsAssignableFrom");
    CHECK(Eq(I<void* (*)(P, P, jvalue*)>("CallStringMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(obj, IM(super, u"baseName", u"()Ljava/lang/String;"), nullptr), u"derived"), "virtual call through the base class id");

    // 7. arrays
    int32_t ints[] = { 1, 2, 3, 4, 5 };
    P ja = I<P (*)(const int32_t*, int32_t)>("ToIntArray(System.Int32*,System.Int32)")(ints, 5);
    a[0].l = reinterpret_cast<jobject>(ja);
    CHECK(I<int32_t (*)(P, P, jvalue*)>("CallStaticIntMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"sum", u"([I)I"), a) == 15, "ToIntArray passed to Java");
    void* back = I<void* (*)(P)>("FromIntArray(System.IntPtr)")(ja);
    CHECK(managed::ArrayLength(back) == 5 && static_cast<int32_t*>(managed::ArrayData(back))[4] == 5, "FromIntArray");
    CHECK(I<int32_t (*)(P)>("GetArrayLength(System.IntPtr)")(ja) == 5, "GetArrayLength");
    P da = I<P (*)(int32_t)>("NewDoubleArray(System.Int32)")(3);
    I<void (*)(P, int32_t, double)>("SetDoubleArrayElement(System.IntPtr,System.Int32,System.Double)")(da, 2, 6.5);
    CHECK(I<double (*)(P, int32_t)>("GetDoubleArrayElement(System.IntPtr,System.Int32)")(da, 2) == 6.5, "double array element");
    P ca = I<P (*)(int32_t)>("NewCharArray(System.Int32)")(2);
    I<void (*)(P, int32_t, uint16_t)>("SetCharArrayElement(System.IntPtr,System.Int32,System.Char)")(ca, 1, u'ã');
    CHECK(I<uint16_t (*)(P, int32_t)>("GetCharArrayElement(System.IntPtr,System.Int32)")(ca, 1) == u'ã', "char array element");
    P ba = I<P (*)(int32_t)>("NewBooleanArray(System.Int32)")(2);
    I<void (*)(P, int32_t, bool)>("SetBooleanArrayElement(System.IntPtr,System.Int32,System.Boolean)")(ba, 0, true);
    CHECK(I<bool (*)(P, int32_t)>("GetBooleanArrayElement(System.IntPtr,System.Int32)")(ba, 0), "boolean array element");
    void* mb = managed::NewArray(Elem::Byte, 3);
    static_cast<uint8_t*>(managed::ArrayData(mb))[2] = 200;
    P jb = I<P (*)(void*)>("ToByteArray(System.Byte[])")(mb);
    void* mb2 = I<void* (*)(P)>("FromByteArray(System.IntPtr)")(jb);
    CHECK(managed::ArrayLength(mb2) == 3 && static_cast<uint8_t*>(managed::ArrayData(mb2))[2] == 200, "byte[] round trip");
    CHECK(I<int8_t (*)(P, int32_t)>("GetSByteArrayElement(System.IntPtr,System.Int32)")(jb, 2) == int8_t(200), "byte element is signed in Java");
    void* mz = managed::NewArray(Elem::Bool, 2);
    static_cast<bool*>(managed::ArrayData(mz))[1] = true;
    void* mz2 = I<void* (*)(P)>("FromBooleanArray(System.IntPtr)")(I<P (*)(void*)>("ConvertToBooleanArray(System.Boolean[])")(mz));
    CHECK(managed::ArrayLength(mz2) == 2 && static_cast<bool*>(managed::ArrayData(mz2))[1], "bool[] round trip");
    P words = I<P (*)(P, P, jvalue*)>("CallStaticObjectMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"words", u"()[Ljava/lang/String;"), nullptr);
    void* refs = I<void* (*)(P)>("FromObjectArray(System.IntPtr)")(words);
    CHECK(managed::ArrayLength(refs) == 3, "FromObjectArray length");
    CHECK(Eq(I<void* (*)(P)>("GetStringChars(System.IntPtr)")(static_cast<P*>(managed::ArrayData(refs))[2]), u"três"), "object array element string");
    P elems[2] = { s1, s2 };
    P oa = I<P (*)(const P*, int32_t, P)>("ToObjectArray(System.IntPtr*,System.Int32,System.IntPtr)")(elems, 2, 0);
    CHECK(I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(I<P (*)(P, int32_t)>("GetObjectArrayElement(System.IntPtr,System.Int32)")(oa, 1), s2), "ToObjectArray / GetObjectArrayElement");
    P strCls = FindClass(S(u"java/lang/String"));
    P na = I<P (*)(int32_t, P, P)>("NewObjectArray(System.Int32,System.IntPtr,System.IntPtr)")(2, strCls, s1);
    I<void (*)(P, int32_t, P)>("SetObjectArrayElement(System.IntPtr,System.Int32,System.IntPtr)")(na, 1, s2);
    CHECK(I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(I<P (*)(P, int32_t)>("GetObjectArrayElement(System.IntPtr,System.Int32)")(na, 0), s1), "NewObjectArray initial element");

    // 8. strings
    P js = NewStringFromStr(S(u"ação ✓"));
    CHECK(I<int32_t (*)(P)>("GetStringLength(System.IntPtr)")(js) == 6, "GetStringLength (UTF-16 units)");
    CHECK(I<int32_t (*)(P)>("GetStringUTFLength(System.IntPtr)")(js) == 10, "GetStringUTFLength (modified UTF-8 bytes)");
    CHECK(Eq(I<void* (*)(P)>("GetStringUTFChars(System.IntPtr)")(js), u"ação ✓"), "GetStringUTFChars");
    void* chars = managed::NewArray(Elem::Char, 2);
    static_cast<uint16_t*>(managed::ArrayData(chars))[0] = u'o';
    static_cast<uint16_t*>(managed::ArrayData(chars))[1] = u'k';
    CHECK(Eq(I<void* (*)(P)>("GetStringChars(System.IntPtr)")(I<P (*)(void*)>("NewString(System.Char[])")(chars)), u"ok"), "NewString(char[])");
    CHECK(Eq(I<void* (*)(P)>("GetStringChars(System.IntPtr)")(I<P (*)(void*)>("NewStringUTF(System.String)")(S(u"ü"))), u"ü"), "NewStringUTF");

    // 9. exceptions: thrown by Java, missing classes, null handles
    a[0].l = reinterpret_cast<jobject>(NewStringFromStr(S(u"boom")));
    I<int32_t (*)(P, P, jvalue*)>("CallStaticIntMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"fail", u"(Ljava/lang/String;)I"), a);
    P ex = ExceptionOccurred();
    CHECK(ex != 0, "Java exception is pending");
    ExceptionClear();
    P thr = FindClass(S(u"java/lang/Throwable"));
    CHECK(Eq(I<void* (*)(P, P, jvalue*)>("CallStringMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(ex, IM(thr, u"toString", u"()Ljava/lang/String;"), nullptr), u"java.lang.IllegalStateException: boom"), "exception message (as AndroidJNISafe.CheckException reads it)");
    CHECK(ExceptionOccurred() == 0, "ExceptionClear");
    CHECK(FindClass(S(u"does/not/Exist")) == 0 && ExceptionOccurred() != 0, "missing class: NoClassDefFoundError, as on a device");
    ExceptionClear();
    CHECK(GetStaticMethodID(0, S(u"x"), S(u"()V")) == 0 && ExceptionOccurred() != 0, "null class: NullPointerException instead of a VM crash");
    ExceptionClear();
    CHECK(I<int32_t (*)(P, P, jvalue*)>("CallIntMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(0, 0, nullptr) == 0 && ExceptionOccurred() != 0, "null object: NullPointerException");
    ExceptionClear();
    P iae = FindClass(S(u"java/lang/IllegalArgumentException"));
    CHECK(I<int32_t (*)(P, void*)>("ThrowNew(System.IntPtr,System.String)")(iae, S(u"bad")) == 0 && ExceptionOccurred() != 0, "ThrowNew");
    ExceptionClear();
    CHECK(I<int32_t (*)(P)>("Throw(System.IntPtr)")(ex) == 0 && I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(ExceptionOccurred(), ex), "Throw");
    ExceptionClear();

    // 10. references: weak, frames, many locals
    P weak = I<P (*)(P)>("NewWeakGlobalRef(System.IntPtr)")(obj);
    CHECK(weak != 0 && I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(weak, obj), "weak global ref");
    I<void (*)(P)>("DeleteWeakGlobalRef(System.IntPtr)")(weak);
    P lr = I<P (*)(P)>("NewLocalRef(System.IntPtr)")(obj);
    CHECK(lr != 0, "NewLocalRef");
    DeleteLocalRef(lr);
    CHECK(I<int32_t (*)(int32_t)>("EnsureLocalCapacity(System.Int32)")(64) == 0, "EnsureLocalCapacity");
    auto Push = I<int32_t (*)(int32_t)>("PushLocalFrame(System.Int32)");
    auto Pop = I<P (*)(P)>("PopLocalFrame(System.IntPtr)");
    bool frames = true;
    for (int round = 0; round < 200 && frames; round++)
    {
        frames = Push(16) == 0;
        P keep = 0;
        for (int i = 0; i < 1000; i++)
            keep = NewStringFromStr(S(u"x"));
        P kept = Pop(keep);
        frames = frames && kept != 0;
        DeleteLocalRef(kept);
    }
    CHECK(frames, "200k local refs released through Push/PopLocalFrame");
    P g = NewGlobalRef(obj);
    DeleteGlobalRef(g);
    I<void (*)(P)>("QueueDeleteGlobalRef(System.IntPtr)")(NewGlobalRef(obj));
    CHECK(ExceptionOccurred() == 0, "global ref lifetime");

    // 11. other threads attach on first use, detach on request
    int fromThread = 0;
    std::thread t([&] {
        P c = FindClass(S(u"dur/test/DurJniTest"));
        jvalue b[2]{};
        b[0].i = 20; b[1].i = 22;
        fromThread = I<int32_t (*)(P, P, jvalue*)>("CallStaticIntMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(c, SM(c, u"add", u"(II)I"), b);
        DeleteLocalRef(c);
        I<int32_t (*)()>("DetachCurrentThread()")();
    });
    t.join();
    CHECK(fromThread == 42, "call from another thread (auto attach) and detach");
    CHECK(I<int32_t (*)()>("AttachCurrentThread()")() == 0, "AttachCurrentThread");

    // 12. reflection round trips
    P mid = SM(cls, u"add", u"(II)I");
    P refl = I<P (*)(P, P, bool)>("ToReflectedMethod(System.IntPtr,System.IntPtr,System.Boolean)")(cls, mid, true);
    CHECK(refl != 0 && I<P (*)(P)>("FromReflectedMethod(System.IntPtr)")(refl) == mid, "To/FromReflectedMethod");
    P sf = fid(u"sInt", u"I");
    P reflf = I<P (*)(P, P, bool)>("ToReflectedField(System.IntPtr,System.IntPtr,System.Boolean)")(cls, sf, true);
    CHECK(reflf != 0 && I<P (*)(P)>("FromReflectedField(System.IntPtr)")(reflf) == sf, "To/FromReflectedField");

    // 13. natives registered from managed code
    P natives = I<P (*)(int32_t)>("RegisterNativesAllocate(System.Int32)")(1);
    I<bool (*)(P, int32_t, void*, void*, P)>("RegisterNativesSet(System.IntPtr,System.Int32,System.String,System.String,System.IntPtr)")(natives, 0, S(u"nativeTwice"), S(u"(I)I"), reinterpret_cast<P>(&NativeTwice));
    CHECK(I<int32_t (*)(P, P, int32_t)>("RegisterNativesAndFree(System.IntPtr,System.IntPtr,System.Int32)")(cls, natives, 1) == 0, "RegisterNatives");
    a[0].i = 21;
    CHECK(I<int32_t (*)(P, P, jvalue*)>("CallStaticIntMethodUnsafe(System.IntPtr,System.IntPtr,UnityEngine.jvalue*)")(cls, SM(cls, u"callNative", u"(I)I"), a) == 43, "Java calling a registered native");
    CHECK(I<int32_t (*)(P)>("UnregisterNatives(System.IntPtr)")(cls) == 0, "UnregisterNatives");

    // 14. direct buffers
    uint8_t buffer[16] = {};
    P bb = I<P (*)(uint8_t*, int64_t)>("NewDirectByteBuffer(System.Byte*,System.Int64)")(buffer, 16);
    CHECK(I<P (*)(P)>("GetDirectBufferAddress(System.IntPtr)")(bb) == reinterpret_cast<P>(buffer) &&
          I<int64_t (*)(P)>("GetDirectBufferCapacity(System.IntPtr)")(bb) == 16, "direct byte buffer");

    // 15. Unity 2019 / 2021 forms: arguments as a managed jvalue[], To*Array(T[])
    {
        auto args = [](std::initializer_list<jvalue> v) {
            void* m = managed::NewArray(managed::Elem::Long, int32_t(v.size()));
            memcpy(managed::ArrayData(m), v.begin(), v.size() * sizeof(jvalue));
            return m;
        };
        jvalue x{}, y{};
        x.i = 2; y.i = 3;
        static std::string key;
        auto N = [](const char* name) { key = std::string(name) + "(System.IntPtr,System.IntPtr,UnityEngine.jvalue[])"; return key.c_str(); };
        CHECK(I<int32_t (*)(P, P, void*)>(N("CallStaticIntMethod"))(cls, SM(cls, u"add", u"(II)I"), args({ x, y })) == 5, "2021 static int call (jvalue[])");
        x.f = 5.0f;
        CHECK(I<float (*)(P, P, void*)>(N("CallStaticFloatMethod"))(cls, SM(cls, u"halfFloat", u"(F)F"), args({ x })) == 2.5f, "2021 static float call (jvalue[])");
        x.l = reinterpret_cast<jobject>(s1); y.l = reinterpret_cast<jobject>(s2);
        CHECK(Eq(I<void* (*)(P, P, void*)>(N("CallStaticStringMethod"))(cls, SM(cls, u"concat", u"(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"), args({ x, y })), u"ação ✓"), "2021 static string call (jvalue[])");
        P same2 = I<P (*)(P, P, void*)>(N("CallStaticObjectMethod"))(cls, SM(cls, u"identity", u"(Ljava/lang/Object;)Ljava/lang/Object;"), args({ x }));
        CHECK(I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(same2, s1), "2021 static object call (jvalue[])");
        I<void (*)(P, P, void*)>(N("CallStaticVoidMethod"))(cls, SM(cls, u"touch", u"()V"), nullptr);
        CHECK(I<int32_t (*)(P, P)>("GetStaticIntField(System.IntPtr,System.IntPtr)")(cls, fid(u"sInt", u"I")) == 43, "2021 static void call, null args");
        x.i = 40; y.l = reinterpret_cast<jobject>(NewStringFromStr(S(u"old")));
        P o2 = I<P (*)(P, P, void*)>(N("NewObject"))(cls, IM(cls, u"<init>", u"(ILjava/lang/String;)V"), args({ x, y }));
        CHECK(o2 != 0, "2021 NewObject (jvalue[])");
        x.i = 2;
        CHECK(I<int32_t (*)(P, P, void*)>(N("CallIntMethod"))(o2, IM(cls, u"addInstance", u"(I)I"), args({ x })) == 42, "2021 instance int call (jvalue[])");
        CHECK(Eq(I<void* (*)(P, P, void*)>(N("CallStringMethod"))(o2, IM(cls, u"describe", u"()Ljava/lang/String;"), nullptr), u"old:42"), "2021 instance string call (jvalue[])");
        void* mi = managed::NewArray(managed::Elem::Int, 5);
        for (int i = 0; i < 5; i++)
            static_cast<int32_t*>(managed::ArrayData(mi))[i] = i + 1;
        x.l = reinterpret_cast<jobject>(I<P (*)(void*)>("ToIntArray(System.Int32[])")(mi));
        CHECK(I<int32_t (*)(P, P, void*)>(N("CallStaticIntMethod"))(cls, SM(cls, u"sum", u"([I)I"), args({ x })) == 15, "2021 ToIntArray(int[]) passed to Java");
        void* mo = managed::NewArray(managed::Elem::IntPtr, 2);
        static_cast<P*>(managed::ArrayData(mo))[0] = s1;
        static_cast<P*>(managed::ArrayData(mo))[1] = s2;
        P oa2 = I<P (*)(void*, P)>("ToObjectArray(System.IntPtr[],System.IntPtr)")(mo, 0);
        CHECK(I<bool (*)(P, P)>("IsSameObject(System.IntPtr,System.IntPtr)")(I<P (*)(P, int32_t)>("GetObjectArrayElement(System.IntPtr,System.Int32)")(oa2, 1), s2), "2019 ToObjectArray(IntPtr[])");
    }

    DeleteGlobalRef(cls);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
