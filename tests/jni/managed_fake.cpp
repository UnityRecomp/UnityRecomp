// jni_managed.h without a game: strings and arrays as plain heap blocks, and
// logging to stdout (tests/jni).
#include "jni_managed.h"
#include "jvm_host.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dur::jni
{
    void Log(const char* fmt, ...)
    {
        va_list ap;
        va_start(ap, fmt);
        printf("  [log] ");
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
    }

    namespace managed
    {
        struct Str { int32_t length; uint16_t chars[1]; };
        struct Arr { int32_t length; int32_t size; alignas(8) unsigned char data[1]; };

        void* NewString(const uint16_t* chars, int32_t length)
        {
            auto* s = static_cast<Str*>(calloc(1, sizeof(Str) + sizeof(uint16_t) * (length + 1)));
            s->length = length;
            memcpy(s->chars, chars, sizeof(uint16_t) * length);
            return s;
        }

        bool StringChars(void* str, const uint16_t** chars, int32_t* length)
        {
            if (!str)
                return false;
            *chars = static_cast<Str*>(str)->chars;
            *length = static_cast<Str*>(str)->length;
            return true;
        }

        void* NewArray(Elem e, int32_t length)
        {
            static const int sizes[] = { 1, 1, 1, 2, 2, 4, 8, 4, 8, 8 };
            int size = sizes[int(e)];
            auto* a = static_cast<Arr*>(calloc(1, sizeof(Arr) + size_t(size) * (length + 1)));
            a->length = length;
            a->size = size;
            return a;
        }

        void* ArrayData(void* array) { return static_cast<Arr*>(array)->data; }
        int32_t ArrayLength(void* array) { return static_cast<Arr*>(array)->length; }
    }
}
