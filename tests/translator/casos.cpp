// Translator test cases (ARM64 -> x86-64), written for UnityRecomp.
//
// The same source is built twice:
//   * for Android ARM64 (NDK) as libdurtradutor.so, which dur's translator
//     turns into durtradutor.dll (exports dt_*);
//   * for Windows x64 natively, linked into the harness (exports ref_*).
// The harness calls both with the same inputs and compares the results bit
// for bit. Everything here is defined behaviour in C++ (no division by zero,
// no signed overflow, no out-of-range float->int), so both builds must agree.
//
// Exported signatures use only integers, pointers, float and double in
// registers (what tools/native_glue.py exposes); structs, HFAs, stack
// arguments, jump tables, recursion, indirect calls, atomics, libc and C++
// exceptions are exercised inside the library.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <stdexcept>

#ifndef DT_PREFIX
#define DT_PREFIX dt_
#endif
#define DT_CAT2(a, b) a##b
#define DT_CAT(a, b) DT_CAT2(a, b)
#define DT(name) DT_CAT(DT_PREFIX, name)

#if defined(_WIN32)
#define DT_EXPORT extern "C"
#define DT_NOINLINE __declspec(noinline)
#else
#define DT_EXPORT extern "C" __attribute__((visibility("default")))
#define DT_NOINLINE __attribute__((noinline))
#endif

typedef uint64_t u64;
typedef int64_t i64;
typedef uint32_t u32;
typedef int32_t i32;

// ---------------------------------------------------------------- integers

DT_EXPORT u64 DT(add_sub)(u64 a, u64 b, u64 c) { return a + b - c * 3 + (a ^ b); }
DT_EXPORT u64 DT(mul_hi)(u64 a, u64 b, u64 c)
{
    unsigned __int128 p = (unsigned __int128)a * b;
    __int128 s = (__int128)(i64)a * (i64)c;
    return (u64)(p >> 64) ^ (u64)((unsigned __int128)s >> 64) ^ (u64)p;
}
DT_EXPORT u64 DT(div_mod)(u64 a, u64 b, u64 c)
{
    b |= 1;                                       // never zero
    i64 sa = (i64)a, sb = (i64)(b | 0x100);       // |sb| > 1: no INT64_MIN / -1
    i32 wa = (i32)a, wb = (i32)(c | 0x10);
    return a / b + a % b + (u64)(sa / sb) + (u64)(sa % sb) + (u64)(i64)(wa / wb) + (u64)((u32)a / ((u32)c | 1));
}
DT_EXPORT u64 DT(shifts)(u64 a, u64 b, u64 c)
{
    unsigned s = (unsigned)(b & 63), t = (unsigned)(c & 31);
    u64 rotl = (a << s) | (a >> ((64 - s) & 63));
    u32 w = (u32)a;
    u32 rotr32 = (w >> t) | (w << ((32 - t) & 31));
    return rotl ^ ((u64)((i64)a >> s)) ^ rotr32 ^ ((u64)((i32)w >> t) << 7);
}
DT_EXPORT u64 DT(bits)(u64 a, u64 b, u64 c)
{
    u64 r = (u64)__builtin_popcountll(a) | ((u64)__builtin_popcount((u32)b) << 8);
    r |= (u64)(a ? __builtin_clzll(a) : 64) << 16;
    r |= (u64)(b ? __builtin_ctzll(b) : 64) << 24;
    r |= (u64)(c ? __builtin_clz((u32)c | 1) : 32) << 32;
    r ^= __builtin_bswap64(a) ^ __builtin_bswap32((u32)c);
    r ^= __builtin_bitreverse64(b) ^ __builtin_bitreverse32((u32)a);
    return r;
}
DT_EXPORT u64 DT(bitfields)(u64 a, u64 b, u64 c)
{
    // ubfx / sbfx / bfi / extr patterns
    u64 x = (a >> 13) & 0x7FF;
    i64 y = (i64)(b << 20) >> 43;
    u64 z = (c & ~(0xFFull << 17)) | ((a & 0xFF) << 17);
    u64 e = (a >> 21) | (b << 43);
    return x ^ (u64)y ^ z ^ e;
}
DT_EXPORT u64 DT(compare_select)(u64 a, u64 b, u64 c)
{
    i64 sa = (i64)a, sb = (i64)b;
    u64 r = 0;
    r += (sa < sb) ? a : b;                       // csel
    r += (a > b) ? 1 : 0;                         // cset
    r += (sa >= 0) ? c : ~c;                      // csinv
    r += (a == c) ? (b + 1) : (b - 1);            // csinc
    r += (a & 0x80) ? -(i64)c : (i64)c;           // csneg
    r += ((i32)a < (i32)c) + ((u32)a <= (u32)b) * 2;
    return r;
}
DT_EXPORT u64 DT(overflow)(u64 a, u64 b, u64 c)
{
    u64 r1, r2;
    i64 s;
    bool o1 = __builtin_add_overflow(a, b, &r1);
    bool o2 = __builtin_mul_overflow(a, c, &r2);
    bool o3 = __builtin_sub_overflow((i64)a, (i64)b, &s);
    return r1 ^ (r2 << 1) ^ (u64)s ^ ((u64)o1 << 61) ^ ((u64)o2 << 62) ^ ((u64)o3 << 63);
}
DT_EXPORT u64 DT(narrow_widen)(u64 a, u64 b, u64 c)
{
    int8_t i8 = (int8_t)a;
    int16_t i16 = (int16_t)b;
    uint8_t u8 = (uint8_t)c;
    uint16_t u16 = (uint16_t)(a >> 16);
    return (u64)(i64)i8 + (u64)(i64)i16 * 3 + u8 * 5u + u16 * 7u + (u64)(i64)(i32)(a >> 32);
}

// ------------------------------------------------------------------ floats

DT_EXPORT double DT(fp_arith)(double a, double b)
{
    return (a + b) * (a - b) / (b == 0 ? 1.0 : b) + std::sqrt(std::fabs(a)) - std::fmin(a, b) + std::fmax(a, b);
}
DT_EXPORT double DT(fp_fma)(double a, double b) { return std::fma(a, b, -a) + std::fma(b, b, a); }
DT_EXPORT float DT(fp_float)(float a, float b)
{
    float r = a * b + a / (b == 0 ? 1.0f : b);
    return r + std::sqrt(std::fabs(b)) + (float)((double)a * 0.1);
}
DT_EXPORT double DT(fp_round)(double a, double b)
{
    // frintn/frinta/frintp/frintm/frintz, plus a to-integer in range
    double c = std::isfinite(a) ? std::fmod(a, 1.0e9) : 0.25;   // finite: (i64) below is defined
    return std::nearbyint(c) * 1 + std::round(c) * 3 + std::ceil(c) * 5 + std::floor(c) * 7 + std::trunc(c) * 11
           + (double)(i64)std::trunc(c) + std::copysign(b, a);
}
DT_EXPORT u64 DT(fp_convert)(double a, double b)
{
    double c = std::isfinite(a) ? std::fmod(a, 2.0e9) : 0.75;   // fits i64/u32 after fabs; i32 after /3
    if (!std::isfinite(b) || std::fabs(b) > 3.0e38) b = 1.0;      // double -> float stays finite
    u64 r = (u64)(i64)c ^ ((u64)(i32)(c / 3) << 1) ^ (u64)(u32)std::fabs(c);
    float f = (float)b;                           // double -> float rounding
    u32 fb;
    std::memcpy(&fb, &f, 4);
    double back = (double)(i64)(r & 0xFFFFFFFFFFFFull);
    u64 bb;
    std::memcpy(&bb, &back, 8);
    return r ^ ((u64)fb << 32) ^ bb;
}
DT_EXPORT u64 DT(fp_compare)(double a, double b)
{
    u64 r = 0;
    r |= (u64)(a < b) << 0;
    r |= (u64)(a <= b) << 1;
    r |= (u64)(a == b) << 2;
    r |= (u64)(a != b) << 3;
    r |= (u64)std::isnan(a) << 4;
    r |= (u64)std::isinf(b) << 5;
    r |= (u64)std::isunordered(a, b) << 6;
    r |= (u64)std::signbit(a) << 7;
    r |= (u64)((float)a > (float)b) << 8;
    return r;
}
DT_EXPORT u64 DT(mixed_args)(u64 a, double b, u64 c, float d)
{
    // integer and FP arguments interleaved (x0/d0/x1/s1)
    double t = b * 2.5 + (double)d;
    u64 tb;
    std::memcpy(&tb, &t, 8);
    return a * 31 + c ^ tb;
}

// ------------------------------------------- structs, HFAs, stack arguments

struct Vec3 { float x, y, z; };                   // HFA: returned in s0..s2
struct Big { u64 a, b, c, d, e; };                // returned through x8
struct Pair { u64 lo; double hi; };

DT_NOINLINE static Vec3 Cross(Vec3 a, Vec3 b)
{
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}
DT_NOINLINE static Big MakeBig(u64 s)
{
    Big g = { s, s * 3, s ^ 0x5555, s >> 7, ~s };
    return g;
}
DT_NOINLINE static Pair MakePair(u64 a, double b) { return { a + 1, b * 2 }; }
DT_NOINLINE static u64 ManyArgs(u64 a, u64 b, u64 c, u64 d, u64 e, u64 f, u64 g, u64 h, u64 i, u64 j, u64 k,
                                double p, double q, double r, double s, double t, double u, double v, double w, double x, double y)
{
    // 11 integer + 10 FP arguments: the last ones go on the stack
    double fs = p + q * 2 + r * 3 + s * 4 + t * 5 + u * 6 + v * 7 + w * 8 + x * 9 + y * 10;
    return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8 + i * 9 + j * 10 + k * 11 + (u64)(i64)fs;
}

DT_EXPORT u64 DT(structs)(u64 a, u64 b, u64 c)
{
    Vec3 v = Cross({ (float)(a & 0xFF), (float)(b & 0xFF), 1.5f }, { 2.0f, (float)(c & 0xF), (float)(a >> 60) });
    Big g = MakeBig(a ^ b);
    Pair p = MakePair(c, (double)(b & 0xFFFF));
    u32 vx, vy, vz;
    std::memcpy(&vx, &v.x, 4);
    std::memcpy(&vy, &v.y, 4);
    std::memcpy(&vz, &v.z, 4);
    return vx ^ ((u64)vy << 16) ^ ((u64)vz << 32) ^ g.a ^ g.b ^ g.c ^ g.d ^ g.e ^ p.lo ^ (u64)(i64)p.hi;
}
DT_EXPORT u64 DT(stack_args)(u64 a, u64 b, u64 c)
{
    return ManyArgs(a, b, c, a ^ b, b ^ c, a + 1, b + 2, c + 3, a * 5, b * 7, c * 9,
                    1.5, (double)(a & 0xFF), 3.25, (double)(b & 0xFF), 5.0, 6.5, (double)(c & 0xFF), 8.0, 9.75, 10.5);
}

// ------------------------------------------ control flow, recursion, pointers

DT_NOINLINE static u64 Op(int k, u64 a, u64 b)
{
    switch (k)                                    // dense switch: jump table
    {
    case 0: return a + b;
    case 1: return a - b;
    case 2: return a * b;
    case 3: return a ^ b;
    case 4: return a | b;
    case 5: return a & b;
    case 6: return a << (b & 63);
    case 7: return a >> (b & 63);
    case 8: return ~a + b;
    case 9: return a * 3 + b * 5;
    case 10: return (a + b) >> 1;
    case 11: return a > b ? a : b;
    default: return a;
    }
}
DT_EXPORT u64 DT(jump_table)(u64 a, u64 b, u64 c)
{
    u64 r = a;
    for (int i = 0; i < 40; ++i)
        r = Op((int)((c >> (i % 60)) % 13), r, b + i);
    return r;
}
DT_NOINLINE static u64 Ackermannish(u64 m, u64 n)
{
    if (m == 0) return n + 1;
    if (n == 0) return Ackermannish(m - 1, 1);
    return Ackermannish(m - 1, Ackermannish(m, n - 1));
}
DT_NOINLINE static u64 Fib(u64 n) { return n < 2 ? n : Fib(n - 1) + Fib(n - 2); }
DT_EXPORT u64 DT(recursion)(u64 a, u64 b, u64 c)
{
    return Ackermannish(a % 3, b % 5) * 1000 + Fib(c % 22);
}

typedef u64 (*BinFn)(u64, u64);
DT_NOINLINE static u64 FAdd(u64 a, u64 b) { return a + b; }
DT_NOINLINE static u64 FMul(u64 a, u64 b) { return a * b + 1; }
DT_NOINLINE static u64 FXor(u64 a, u64 b) { return (a ^ b) * 7; }
static BinFn const kFns[3] = { FAdd, FMul, FXor };  // relocated pointers in .data.rel.ro
DT_EXPORT u64 DT(indirect)(u64 a, u64 b, u64 c)
{
    u64 r = a;
    volatile u64 sel = c;
    for (int i = 0; i < 24; ++i)
        r = kFns[(sel >> i) % 3](r, b + i);
    return r;
}

struct Shape
{
    virtual ~Shape() {}
    virtual u64 Area(u64 k) const = 0;
};
struct Sq : Shape { u64 s; explicit Sq(u64 v) : s(v) {} u64 Area(u64 k) const override { return s * s + k; } };
struct Tri : Shape { u64 b, h; Tri(u64 x, u64 y) : b(x), h(y) {} u64 Area(u64 k) const override { return b * h / 2 + k * 3; } };
DT_EXPORT u64 DT(virtual_calls)(u64 a, u64 b, u64 c)
{
    Sq s(a & 0xFFFF);
    Tri t(b & 0xFFFF, c & 0xFFFF);
    const Shape* list[2] = { &s, &t };
    u64 r = 0;
    for (int i = 0; i < 6; ++i)
        r = r * 31 + list[(a >> i) & 1]->Area(i);
    return r;
}

// -------------------------------------------------- memory, libc, atomics

DT_EXPORT u64 DT(memory)(u64 a, u64 b, u64 c)
{
    size_t n = 64 + (size_t)(a % 4000);
    uint8_t* p = (uint8_t*)std::malloc(n);
    uint8_t* q = (uint8_t*)std::calloc(n, 1);
    if (!p || !q) return 0;
    std::memset(p, (int)(b & 0xFF), n);
    for (size_t i = 0; i < n; i += 7)
        p[i] = (uint8_t)(i * c);
    std::memcpy(q + 1, p, n - 1);
    std::memmove(p + 3, p, n - 3);               // overlapping
    u64 h = 1469598103934665603ull;               // FNV-1a over both
    for (size_t i = 0; i < n; ++i)
        h = (h ^ p[i] ^ ((u64)q[i] << 8)) * 1099511628211ull;
    h ^= (u64)std::memcmp(p, q, n) > 0;
    std::free(p);
    std::free(q);
    return h;
}
DT_EXPORT u64 DT(strings)(u64 a, u64 b, u64 c)
{
    char buf[160];
    int len = std::snprintf(buf, sizeof buf, "%llu|%lld|%x|%08.3f|%s|%c|%e",
                            (unsigned long long)a, (long long)(i64)b, (unsigned)(c & 0xFFFFFFFF),
                            (double)(i64)(a % 100000) / 7.0, "dur", (char)('A' + c % 26), (double)(b & 0xFFFFF) * 1.25e-3);
    u64 h = (u64)len * 0x9E3779B97F4A7C15ull;
    for (int i = 0; buf[i]; ++i)
        h = (h ^ (uint8_t)buf[i]) * 0x100000001B3ull;
    h ^= std::strlen(buf) << 40;
    h ^= (u64)(std::strchr(buf, '|') - buf) << 48;
    h ^= (u64)std::strtoull(buf, nullptr, 10);
    return h;
}
DT_EXPORT u64 DT(atomics)(u64 a, u64 b, u64 c)
{
    std::atomic<u64> x(a);
    std::atomic<u32> y((u32)b);
    u64 r = x.fetch_add(b) ^ x.fetch_xor(c) ^ x.fetch_or(1) ^ x.fetch_and(~2ull) ^ x.exchange(a + c);
    u64 expect = a + c;
    bool ok1 = x.compare_exchange_strong(expect, 42);
    u32 e2 = (u32)c;
    bool ok2 = y.compare_exchange_strong(e2, 7);
    r ^= x.load() ^ ((u64)y.fetch_sub(3) << 20) ^ ((u64)ok1 << 62) ^ ((u64)ok2 << 63) ^ ((u64)e2 << 1);
    return r;
}

// -------------------------------------------------------- C++ exceptions

struct DurError { u64 code; };
DT_NOINLINE static u64 MayThrow(u64 v, int kind)
{
    if (kind == 1 && (v & 3) == 0) throw DurError{ v };
    if (kind == 2 && (v & 5) == 0) throw std::runtime_error("dur");
    if (kind == 3 && (v & 6) == 0) throw (int)(v & 0xFF);
    return v * 3;
}
struct Guard
{
    u64* p;
    explicit Guard(u64* q) : p(q) {}
    ~Guard() { *p += 1000; }                      // runs during unwinding
};
DT_EXPORT u64 DT(exceptions)(u64 a, u64 b, u64 c)
{
    u64 r = 0, cleanups = 0;
    for (u64 i = 0; i < 24; ++i)
    {
        u64 v = a + i * b + c;
        try
        {
            Guard g(&cleanups);
            r += MayThrow(v, (int)(i % 4));
        }
        catch (const DurError& e) { r ^= e.code * 5; }
        catch (const std::exception& e) { r += std::strlen(e.what()) * 11; }
        catch (int k) { r += (u64)k * 13; }
    }
    try
    {
        try { MayThrow(0, 1); }
        catch (...) { r += 17; throw; }           // rethrow
    }
    catch (const DurError&) { r += 19; }
    return r ^ cleanups;
}

// ------------------------------------------------- loops / vectorization

DT_EXPORT u64 DT(vector_loops)(u64 a, u64 b, u64 c)
{
    // -O2 auto-vectorizes these into NEON (add/mul/min/max/shuffles, reductions)
    alignas(16) uint32_t u[67];
    alignas(16) float f[67];
    alignas(16) int16_t s[67];
    for (int i = 0; i < 67; ++i)
    {
        u[i] = (uint32_t)(a * (i + 1) ^ (b >> (i % 40)));
        f[i] = (float)((c >> (i % 50)) & 0xFFF) * 0.25f - 100.0f;
        s[i] = (int16_t)(a >> (i % 48));
    }
    u64 su = 0;
    uint32_t mx = 0, mn = 0xFFFFFFFFu;
    for (int i = 0; i < 67; ++i)
    {
        su += u[i] * 3u + (u[i] >> 3);
        mx = u[i] > mx ? u[i] : mx;
        mn = u[i] < mn ? u[i] : mn;
    }
    float sf = 0;
    for (int i = 0; i < 67; ++i)
        sf += f[i] * f[i];                         // order-sensitive: no -ffast-math
    int32_t ss = 0;
    for (int i = 0; i < 67; ++i)
        ss += s[i] * (int32_t)s[66 - i];
    u32 fb;
    std::memcpy(&fb, &sf, 4);
    return su ^ ((u64)mx << 32) ^ mn ^ ((u64)fb << 13) ^ (u64)(i64)ss;
}

// ------------------------------------------------ FreeFire2026 phase: more coverage

#include <cstdarg>
#include <map>
#include <string>
#include <vector>
#include <algorithm>

#if defined(_WIN32)
// clang-cl's x64 reference has no compiler-rt: plain shift-subtract division, written
// independently of the NDK's __udivti3 that the ARM64 build (and the translator) uses.
typedef unsigned __int128 u128_t;
static u128_t DurUDivMod128(u128_t n, u128_t d, u128_t* rem)
{
    u128_t q = 0, r = 0;
    for (int i = 127; i >= 0; --i)
    {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= (u128_t)1 << i; }
    }
    if (rem) *rem = r;
    return q;
}
extern "C" u128_t __udivti3(u128_t n, u128_t d) { return DurUDivMod128(n, d, nullptr); }
extern "C" u128_t __umodti3(u128_t n, u128_t d) { u128_t r; DurUDivMod128(n, d, &r); return r; }
extern "C" __int128 __divti3(__int128 n, __int128 d)
{
    bool neg = (n < 0) != (d < 0);
    u128_t q = DurUDivMod128(n < 0 ? (u128_t)0 - (u128_t)n : (u128_t)n, d < 0 ? (u128_t)0 - (u128_t)d : (u128_t)d, nullptr);
    return neg ? (__int128)((u128_t)0 - q) : (__int128)q;
}
#endif

DT_EXPORT u64 DT(int128)(u64 a, u64 b, u64 c)
{
    unsigned __int128 x = (unsigned __int128)a * b + c;          // umulh / madd / adds-adc
    __int128 y = (__int128)(i64)a * (i64)(b | 1);
    unsigned __int128 q = x / ((unsigned __int128)(c | 1) << 7);  // __udivti3
    unsigned __int128 r = x % ((c >> 3) | 3);                     // __umodti3
    __int128 s = y / (i64)((b >> 5) | 5);                         // __divti3
    return (u64)(x >> 64) ^ (u64)x ^ (u64)(q >> 3) ^ (u64)r * 7 ^ (u64)(s >> 11) ^ (u64)(y < 0);
}

DT_EXPORT u64 DT(hashing)(u64 a, u64 b, u64 c)
{
    unsigned char buf[97];
    for (int i = 0; i < 97; ++i)
        buf[i] = (unsigned char)((a >> (i % 57)) ^ (b * (i + 1)) ^ (c >> (i % 13)));
    u64 fnv = 1469598103934665603ull;
    for (int i = 0; i < 97; ++i) { fnv ^= buf[i]; fnv *= 1099511628211ull; }
    uint32_t mm = (uint32_t)c;                                    // murmur3-like 32-bit mixing
    for (int i = 0; i + 4 <= 96; i += 4)
    {
        uint32_t k;
        std::memcpy(&k, buf + i, 4);
        k *= 0xcc9e2d51u; k = (k << 15) | (k >> 17); k *= 0x1b873593u;
        mm ^= k; mm = (mm << 13) | (mm >> 19); mm = mm * 5 + 0xe6546b64u;
    }
    mm ^= mm >> 16; mm *= 0x85ebca6bu; mm ^= mm >> 13;
    uint32_t crc = 0xFFFFFFFFu;                                   // bitwise CRC-32
    for (int i = 0; i < 97; ++i)
    {
        crc ^= buf[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return fnv ^ ((u64)mm << 17) ^ ((u64)~crc << 32);
}

static int CmpU32(const void* x, const void* y)
{
    uint32_t a = *(const uint32_t*)x, b = *(const uint32_t*)y;
    return a < b ? -1 : a > b ? 1 : 0;
}
DT_EXPORT u64 DT(sorting)(u64 a, u64 b, u64 c)
{
    uint32_t v[61];
    for (int i = 0; i < 61; ++i) v[i] = (uint32_t)(a * (i + 7) ^ (b >> (i % 31)) ^ c * i);
    std::qsort(v, 61, 4, CmpU32);                                 // libc calling back into guest code
    std::vector<int64_t> w;
    for (int i = 0; i < 45; ++i) w.push_back((int64_t)(c * (i + 3)) ^ (int64_t)(a >> (i % 20)));
    std::sort(w.begin(), w.end(), [](int64_t x, int64_t y) { return (x % 1000) < (y % 1000) || ((x % 1000) == (y % 1000) && x < y); });
    u64 r = 0;
    for (int i = 0; i < 61; ++i) r = r * 31 + v[i];
    for (size_t i = 0; i < w.size(); ++i) r = r * 17 + (u64)w[i];
    return r;
}

DT_NOINLINE static u64 SumVa(int n, ...)
{
    va_list ap;
    va_start(ap, n);
    u64 s = 0;
    for (int i = 0; i < n; ++i)
    {
        if (i % 3 == 2) { double d = va_arg(ap, double); s = s * 3 + (u64)(i64)(d * 8); }
        else s = s * 5 + va_arg(ap, u64);
    }
    va_end(ap);
    return s;
}
DT_EXPORT u64 DT(varargs)(u64 a, u64 b, u64 c)
{
    char text[96];
    int n = std::snprintf(text, sizeof text, "%llu|%llx|%d|%.3f|%s", (unsigned long long)a, (unsigned long long)b,
                          (int)(c & 0xFFFF), (double)(c & 0xFFFFF) / 7.0, "dur");
    u64 h = 0;
    for (int i = 0; i < n; ++i) h = h * 131 + (unsigned char)text[i];
    double d1 = (double)(a & 0xFFFF) / 3.0, d2 = (double)(b & 0xFFF) * 0.5;
    return h ^ SumVa(9, a, b, d1, c, a ^ b, d2, b + c, c * 3, (double)(c & 0xFF)) ^ (u64)n;
}

DT_EXPORT u64 DT(state_machine)(u64 a, u64 b, u64 c)
{
    // DFA over a pseudo-random symbol stream: dense switch (jump table) + loop-carried state
    int st = 0;
    u64 out = 0, x = a | 1;
    for (int i = 0; i < 300; ++i)
    {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        int sym = (int)((x ^ b) % 6);
        switch (st * 6 + sym)
        {
        case 0: case 7: case 14: st = 1; out += 3; break;
        case 1: case 8: st = 2; out ^= x; break;
        case 2: case 15: case 22: st = 3; out = out * 7 + sym; break;
        case 3: st = 0; out += c; break;
        case 9: case 16: case 23: st = (int)(c & 3); out -= sym; break;
        case 10: case 17: st = 1; out ^= out >> 9; break;
        case 18: case 19: case 20: case 21: st = 2; out += (u64)i * sym; break;
        default: st = (st + sym) & 3; out = (out << 1) | (out >> 63); break;
        }
    }
    return out ^ (u64)st;
}

DT_EXPORT u64 DT(matrix_f32)(u64 a, u64 b, u64 c)
{
    alignas(16) float m[4][4], n[4][4], r[4][4];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
        {
            m[i][j] = (float)(int)((a >> ((i * 4 + j) % 48)) & 0x3FF) / 64.0f - 8.0f;
            n[i][j] = (float)(int)((b >> ((i * 3 + j) % 48)) & 0x3FF) / 32.0f - 16.0f;
        }
    for (int rep = 0; rep < (int)(c % 4) + 1; ++rep)
    {
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
            {
                float s = 0;
                for (int k = 0; k < 4; ++k) s += m[i][k] * n[k][j];
                r[i][j] = s;
            }
        std::memcpy(m, r, sizeof r);
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) m[i][j] = m[i][j] * 0.125f;
    }
    u64 h = 0;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
        {
            uint32_t bits;
            std::memcpy(&bits, &m[i][j], 4);
            h = h * 1000003 ^ bits;
        }
    return h;
}

DT_EXPORT u64 DT(unaligned)(u64 a, u64 b, u64 c)
{
    unsigned char buf[80];
    for (int i = 0; i < 80; ++i) buf[i] = (unsigned char)(a >> (i % 56) ^ b * i);
    u64 r = 0;
    for (int off = 1; off < 40; off += 3)
    {
        u64 v; uint32_t w; uint16_t h;
        std::memcpy(&v, buf + off, 8);                          // unaligned ldr/str
        std::memcpy(&w, buf + off + 9, 4);
        std::memcpy(&h, buf + off + 17, 2);
        r = r * 7 ^ v ^ ((u64)w << 5) ^ h;
        v += c;
        std::memcpy(buf + off + 2, &v, 8);
    }
    std::memmove(buf + 3, buf + 1, 60);                         // overlapping move
    for (int i = 0; i < 80; ++i) r = r * 3 + buf[i];
    return r;
}

DT_EXPORT u64 DT(std_containers)(u64 a, u64 b, u64 c)
{
    std::map<u64, std::string> m;
    for (int i = 0; i < 40; ++i)
        m[(a * (i + 1)) % 97] += std::string(1 + (int)((b >> i) & 7), (char)('a' + (int)((c + i) % 26)));
    std::vector<std::string> keys;
    for (auto& kv : m) keys.push_back(std::to_string(kv.first) + ":" + kv.second);
    std::string joined;
    for (auto& k : keys) joined += k + ";";
    u64 h = 0;
    for (char ch : joined) h = h * 257 + (unsigned char)ch;
    return h ^ (u64)m.size() ^ ((u64)joined.size() << 40);
}
