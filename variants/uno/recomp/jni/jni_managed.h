// The managed (IL2CPP) values the AndroidJNI icalls exchange, behind a small
// interface so the JNI bridge can be tested without a game
// (jni_managed_il2cpp.cpp in the game, tests/jni/managed_fake.cpp in tests).
#pragma once

#include <cstdint>

namespace dur::jni::managed
{
    enum class Elem { Bool, SByte, Byte, Char, Short, Int, Long, Float, Double, IntPtr };

    // System.String
    void* NewString(const uint16_t* chars, int32_t length);
    // chars/length of a System.String; false for null
    bool StringChars(void* str, const uint16_t** chars, int32_t* length);
    // T[] arrays of the element types above
    void* NewArray(Elem elem, int32_t length);
    void* ArrayData(void* array);
    int32_t ArrayLength(void* array);
}
