// Primitive Parcel wire format for the standalone host Binder tests.
// This file is not linked into the game. Binder handles, interface tokens,
// file descriptors and cross-process transactions require a separate backend.
#include <jni.h>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

namespace
{
    constexpr size_t Limit = 16 * 1024 * 1024;
    struct ParcelData
    {
        std::vector<uint8_t> bytes;
        size_t position = 0;

        bool Resize(size_t size)
        {
            if (size > Limit) return false;
            try { bytes.resize(size); }
            catch (const std::bad_alloc&) { return false; }
            return true;
        }

        uint8_t* Write(size_t count)
        {
            if (position > Limit || count > Limit - position) return nullptr;
            const size_t end = position + count;
            if (end > bytes.size() && !Resize(end)) return nullptr;
            auto result = bytes.data() + position;
            position = end;
            return result;
        }

        const uint8_t* Read(size_t count)
        {
            if (position > bytes.size() || count > bytes.size() - position) return nullptr;
            const auto result = bytes.data() + position;
            position += count;
            return result;
        }
    };

    ParcelData& Data(jlong handle) { return *reinterpret_cast<ParcelData*>(handle); }

    void Raise(JNIEnv* env, const char* type, const char* message)
    {
        if (auto cls = env->FindClass(type))
        {
            env->ThrowNew(cls, message);
            env->DeleteLocalRef(cls);
        }
    }

    jlong JNICALL Create(JNIEnv* env, jclass)
    {
        auto p = new (std::nothrow) ParcelData();
        if (!p) Raise(env, "java/lang/OutOfMemoryError", "Parcel allocation");
        return reinterpret_cast<jlong>(p);
    }
    void JNICALL Destroy(JNIEnv*, jclass, jlong handle) { delete &Data(handle); }
    void JNICALL Free(JNIEnv*, jclass, jlong handle)
    {
        auto& data = Data(handle);
        std::vector<uint8_t>().swap(data.bytes);
        data.position = 0;
    }
    jint JNICALL Size(JNIEnv*, jclass, jlong handle) { return static_cast<jint>(Data(handle).bytes.size()); }
    jint JNICALL Capacity(JNIEnv*, jclass, jlong handle) { return static_cast<jint>(Data(handle).bytes.capacity()); }
    jint JNICALL Position(JNIEnv*, jclass, jlong handle) { return static_cast<jint>(Data(handle).position); }
    jint JNICALL Available(JNIEnv*, jclass, jlong handle)
    {
        const auto& data = Data(handle);
        return data.position < data.bytes.size() ? static_cast<jint>(data.bytes.size() - data.position) : 0;
    }
    void JNICALL SetPosition(JNIEnv* env, jclass, jlong handle, jint position)
    {
        if (position < 0)
            Raise(env, "java/lang/IllegalArgumentException", "Negative Parcel position");
        else
            Data(handle).position = static_cast<size_t>(position);
    }
    void JNICALL SetSize(JNIEnv* env, jclass, jlong handle, jint size)
    {
        auto& data = Data(handle);
        if (size < 0)
            Raise(env, "java/lang/IllegalArgumentException", "Negative Parcel size");
        else if (!data.Resize(static_cast<size_t>(size)))
            Raise(env, "java/lang/OutOfMemoryError", "Parcel size limit");
        else if (data.position > data.bytes.size())
            data.position = data.bytes.size();
    }

    template<class T>
    jint JNICALL WriteNumber(JNIEnv* env, jclass, jlong handle, T value)
    {
        if (auto dest = Data(handle).Write(sizeof(T)))
        {
            std::memcpy(dest, &value, sizeof(T));
            return 0;
        }
        Raise(env, "java/lang/OutOfMemoryError", "Parcel write exceeds capacity");
        return -12;
    }

    template<class T>
    T JNICALL ReadNumber(JNIEnv*, jclass, jlong handle)
    {
        T value{};
        if (auto src = Data(handle).Read(sizeof(T)))
            std::memcpy(&value, src, sizeof(T));
        return value;
    }

    size_t PaddedString(size_t length) { return ((length + 1) * sizeof(jchar) + 3) & ~size_t(3); }

    void JNICALL WriteString(JNIEnv* env, jclass cls, jlong handle, jstring value)
    {
        if (!value) { WriteNumber<jint>(env, cls, handle, -1); return; }
        const jint length = env->GetStringLength(value);
        if (size_t(length) > Limit / sizeof(jchar))
        {
            Raise(env, "java/lang/OutOfMemoryError", "Parcel string limit");
            return;
        }
        const jchar* chars = env->GetStringChars(value, nullptr);
        if (!chars) return;
        const size_t padded = PaddedString(length);
        if (auto dest = Data(handle).Write(sizeof(jint) + padded))
        {
            std::memcpy(dest, &length, sizeof(jint));
            std::memset(dest + sizeof(jint), 0, padded);
            std::memcpy(dest + sizeof(jint), chars, size_t(length) * sizeof(jchar));
        }
        else
            Raise(env, "java/lang/OutOfMemoryError", "Parcel string exceeds capacity");
        env->ReleaseStringChars(value, chars);
    }

    jstring JNICALL ReadString(JNIEnv* env, jclass cls, jlong handle)
    {
        if (Available(env, cls, handle) < static_cast<jint>(sizeof(jint))) return nullptr;
        const jint length = ReadNumber<jint>(env, cls, handle);
        if (length < 0 || size_t(length) > Limit / sizeof(jchar)) return nullptr;
        auto src = Data(handle).Read(PaddedString(length));
        if (!src) return nullptr;
        jchar delimiter;
        std::memcpy(&delimiter, src + size_t(length) * sizeof(jchar), sizeof delimiter);
        if (delimiter != 0) return nullptr;
        try
        {
            std::vector<jchar> chars(static_cast<size_t>(length) + 1);
            std::memcpy(chars.data(), src, chars.size() * sizeof(jchar));
            return env->NewString(chars.data(), length);
        }
        catch (const std::bad_alloc&)
        {
            Raise(env, "java/lang/OutOfMemoryError", "Parcel string allocation");
            return nullptr;
        }
    }
}

bool RegisterLocalParcelTestNatives(JNIEnv* env)
{
    const auto cls = env->FindClass("android/os/Parcel");
    if (!cls) return false;
#define JNI_METHOD(name, signature, fn) {const_cast<char*>(name), const_cast<char*>(signature), reinterpret_cast<void*>(fn)}
    const JNINativeMethod methods[] = {
        JNI_METHOD("nativeCreate", "()J", Create),
        JNI_METHOD("nativeDestroy", "(J)V", Destroy),
        JNI_METHOD("nativeFreeBuffer", "(J)V", Free),
        JNI_METHOD("nativeDataSize", "(J)I", Size),
        JNI_METHOD("nativeDataCapacity", "(J)I", Capacity),
        JNI_METHOD("nativeDataPosition", "(J)I", Position),
        JNI_METHOD("nativeDataAvail", "(J)I", Available),
        JNI_METHOD("nativeSetDataPosition", "(JI)V", SetPosition),
        JNI_METHOD("nativeSetDataSize", "(JI)V", SetSize),
        JNI_METHOD("nativeWriteInt", "(JI)I", WriteNumber<jint>),
        JNI_METHOD("nativeWriteLong", "(JJ)I", WriteNumber<jlong>),
        JNI_METHOD("nativeReadInt", "(J)I", ReadNumber<jint>),
        JNI_METHOD("nativeReadLong", "(J)J", ReadNumber<jlong>),
        JNI_METHOD("nativeWriteFloat", "(JF)I", WriteNumber<jfloat>),
        JNI_METHOD("nativeReadFloat", "(J)F", ReadNumber<jfloat>),
        JNI_METHOD("nativeWriteDouble", "(JD)I", WriteNumber<jdouble>),
        JNI_METHOD("nativeReadDouble", "(J)D", ReadNumber<jdouble>),
        JNI_METHOD("nativeWriteString16", "(JLjava/lang/String;)V", WriteString),
        JNI_METHOD("nativeReadString16", "(J)Ljava/lang/String;", ReadString),
    };
#undef JNI_METHOD
    const bool ok = env->RegisterNatives(cls, methods, sizeof(methods) / sizeof(methods[0])) == JNI_OK;
    env->DeleteLocalRef(cls);
    return ok;
}
