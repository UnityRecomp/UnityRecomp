// Native calls with floating point values or structs passed by value: P/Invoke
// wrappers (tools/gen_pinvoke_abi.py lists them per game) and engine icalls that
// custom_imports.cpp registers with RegisterTypedTarget when it resolves them.
// Original note: native calls of P/Invoke wrappers whose signature has floating point values or
// structs passed by value (tools/gen_pinvoke_abi.py lists them per game).
//
// The translated wrapper placed the arguments as AAPCS64 does: integers in
// x0-x7, float/double in v0-v7, homogeneous float aggregates (Vector3...) in
// consecutive v registers, the rest on the guest stack. The Windows function
// takes the Win64 convention: one slot per argument, the first four in
// RCX/RDX/R8/R9 or XMM0-3 by position, structs other than 1/2/4/8 bytes
// through a pointer to a copy. Integer-only signatures are the same in both and
// never reach this file.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "recomp_ctx.h"
#include "recomp_log.h"

namespace recomp
{
    struct PInvokeAbi { uint64_t start, end; const char* params; const char* ret; const char* name; };
    extern const PInvokeAbi kPInvokeAbi[];
    extern const size_t kPInvokeAbiCount;
    void SetGuestStackPointer(uint64_t sp);

    namespace
    {
        const PInvokeAbi* Find(uint64_t guestLr)
        {
            size_t lo = 0, hi = kPInvokeAbiCount;
            while (lo < hi)
            {
                size_t mid = (lo + hi) / 2;
                if (kPInvokeAbi[mid].start <= guestLr)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            if (lo == 0)
                return nullptr;
            const PInvokeAbi& a = kPInvokeAbi[lo - 1];
            return guestLr < a.end ? &a : nullptr;
        }

        enum class K { Int, F32, F64, Hfa, Struct, Bad };
        struct Kind
        {
            K k = K::Bad;
            int size = 0, count = 0;  // struct size; HFA element count
            bool dbl = false;         // HFA of doubles
        };

        Kind Parse(const std::string& s)
        {
            Kind r;
            if (s == "float") { r.k = K::F32; return r; }
            if (s == "double") { r.k = K::F64; return r; }
            static const char* ints[] = { "intptr_t", "P", "int32_t", "uint32_t", "uint64_t", "int64_t", "uint16_t",
                                          "int16_t", "uint8_t", "int8_t", "bool", "char16_t" };
            for (const char* i : ints)
                if (s == i) { r.k = K::Int; return r; }
            int size = 0, align = 0, n = 0;
            char what[8] = {};
            if (sscanf(s.c_str(), "S%d_%d_hfa%d%1s", &size, &align, &n, what) == 4 && (what[0] == 'f' || what[0] == 'd'))
            {
                r.k = K::Hfa;
                r.size = size;
                r.count = n;
                r.dbl = what[0] == 'd';
                return r;
            }
            if (sscanf(s.c_str(), "S%d_%d_", &size, &align) == 2 && size > 0)
            {
                r.k = K::Struct;
                r.size = size;
            }
            return r;
        }

        std::vector<std::string> Split(const char* s)
        {
            std::vector<std::string> out;
            std::string cur;
            for (; *s; ++s)
            {
                if (*s == ',') { out.push_back(cur); cur.clear(); }
                else cur += *s;
            }
            if (!cur.empty())
                out.push_back(cur);
            return out;
        }

        // Win64 call with up to 16 argument slots; the first four go to XMM
        // instead of a general register when their bit in `fp` is set.
        constexpr int kMaxSlots = 16;
        using U = uint64_t;

        double D(U bits) { double d; memcpy(&d, &bits, 8); return d; }

        template <int Mask, typename R>
        R CallMask(uint64_t target, const U* s)
        {
            using A0 = std::conditional_t<(Mask & 1) != 0, double, U>;
            using A1 = std::conditional_t<(Mask & 2) != 0, double, U>;
            using A2 = std::conditional_t<(Mask & 4) != 0, double, U>;
            using A3 = std::conditional_t<(Mask & 8) != 0, double, U>;
            auto pick = [](U v, auto tag) -> decltype(tag) {
                if constexpr (std::is_same_v<decltype(tag), double>) return D(v); else return v;
            };
            using F = R (*)(A0, A1, A2, A3, U, U, U, U, U, U, U, U, U, U, U, U);
            return reinterpret_cast<F>(target)(pick(s[0], A0{}), pick(s[1], A1{}), pick(s[2], A2{}), pick(s[3], A3{}),
                                               s[4], s[5], s[6], s[7], s[8], s[9], s[10], s[11], s[12], s[13], s[14], s[15]);
        }

        template <typename R, int... M>
        R Dispatch(int mask, uint64_t target, const U* s, std::integer_sequence<int, M...>)
        {
            using Fn = R (*)(uint64_t, const U*);
            static constexpr Fn table[] = { &CallMask<M, R>... };
            return table[mask](target, s);
        }

        template <typename R>
        R Call(int mask, uint64_t target, const U* s)
        {
            return Dispatch<R>(mask, target, s, std::make_integer_sequence<int, 16>{});
        }

        void Unsupported(const PInvokeAbi& a, const char* why)
        {
            static std::mutex lock;
            static std::unordered_set<const PInvokeAbi*> seen;
            std::lock_guard<std::mutex> guard(lock);
            if (seen.insert(&a).second)
                Log("FATAL: native call %s(%s) -> %s: %s; the call cannot be made with the right arguments",
                    a.name, a.params, a.ret, why);
        }

        // native targets registered with their signature (engine icalls resolved at run
        // time, see RegisterTypedTarget); looked up before the per-caller P/Invoke table
        std::mutex g_targetsLock;
        std::unordered_map<uint64_t, PInvokeAbi>& Targets()
        {
            static std::unordered_map<uint64_t, PInvokeAbi> t;
            return t;
        }

        bool CallTyped(Ctx& c, uint64_t target, const PInvokeAbi* a);

        bool TypedPInvoke(Ctx& c, uint64_t target)
        {
            // per-thread memo of the registry (hot path: every native call through a
            // pointer comes here). A target is registered when its icall is resolved,
            // before the translated code can call it, so a cached miss stays a miss.
            thread_local std::unordered_map<uint64_t, const PInvokeAbi*> memo;
            const PInvokeAbi* a = nullptr;
            auto m = memo.find(target);
            if (m != memo.end())
                a = m->second;
            else
            {
                std::lock_guard<std::mutex> hold(g_targetsLock);
                auto it = Targets().find(target);
                if (it != Targets().end())
                    a = &it->second;  // entries are never erased: the pointer stays valid
                memo.emplace(target, a);
            }
            if (!a && kPInvokeAbiCount)
                a = Find(c.x[30] - g_imageBase);
            if (!a)
                return false;
            return CallTyped(c, target, a);
        }

        bool CallTyped(Ctx& c, uint64_t target, const PInvokeAbi* a)
        {
            std::vector<std::string> params = Split(a->params);
            U slots[kMaxSlots] = {};
            int fp = 0;
            alignas(16) uint8_t copies[kMaxSlots][64];
            int ngrn = 0, nsrn = 0;
            uint64_t stack = c.sp;  // next stacked argument (NSAA)
            if (params.size() > kMaxSlots)
            {
                Unsupported(*a, "more than 16 arguments");
                abort();
            }
            for (size_t i = 0; i < params.size(); ++i)
            {
                Kind k = Parse(params[i]);
                switch (k.k)
                {
                case K::Int:
                    if (ngrn < 8)
                        slots[i] = c.x[ngrn++];
                    else
                    {
                        memcpy(&slots[i], reinterpret_cast<void*>(stack), 8);
                        stack += 8;
                    }
                    break;
                case K::F32:
                case K::F64:
                    if (nsrn < 8)
                        slots[i] = k.k == K::F32 ? c.v[nsrn++].u32[0] : c.v[nsrn++].u64[0];
                    else
                    {
                        memcpy(&slots[i], reinterpret_cast<void*>(stack), k.k == K::F32 ? 4 : 8);
                        stack += 8;
                    }
                    if (i < 4)
                        fp |= 1 << i;
                    break;
                case K::Hfa:
                {
                    if (k.size > 64)
                    {
                        Unsupported(*a, "aggregate larger than 64 bytes");
                        abort();
                    }
                    uint8_t* copy = copies[i];
                    int elem = k.dbl ? 8 : 4;
                    if (nsrn + k.count <= 8)
                    {
                        for (int e = 0; e < k.count; ++e, ++nsrn)
                            memcpy(copy + e * elem, &c.v[nsrn], elem);
                    }
                    else
                    {
                        nsrn = 8;
                        memcpy(copy, reinterpret_cast<void*>(stack), k.size);
                        stack += (k.size + 7) & ~7;
                    }
                    if (k.size == 1 || k.size == 2 || k.size == 4 || k.size == 8)
                        memcpy(&slots[i], copy, k.size);  // Win64: by value
                    else
                        slots[i] = reinterpret_cast<U>(copy);  // Win64: pointer to a copy
                    break;
                }
                case K::Struct:
                {
                    uint8_t* copy = copies[i];
                    if (k.size > 16)
                    {
                        // AAPCS64 already passes a pointer to a caller copy; Win64 the same.
                        if (ngrn < 8)
                            slots[i] = c.x[ngrn++];
                        else
                        {
                            memcpy(&slots[i], reinterpret_cast<void*>(stack), 8);
                            stack += 8;
                        }
                        break;
                    }
                    int regs = (k.size + 7) / 8;
                    if (ngrn + regs <= 8)
                    {
                        memcpy(copy, &c.x[ngrn], k.size);
                        ngrn += regs;
                    }
                    else
                    {
                        ngrn = 8;
                        memcpy(copy, reinterpret_cast<void*>(stack), k.size);
                        stack += regs * 8;
                    }
                    if (k.size == 1 || k.size == 2 || k.size == 4 || k.size == 8)
                        memcpy(&slots[i], copy, k.size);
                    else
                        slots[i] = reinterpret_cast<U>(copy);
                    break;
                }
                default:
                    Unsupported(*a, ("argument kind " + params[i]).c_str());
                    abort();
                }
            }
            SetGuestStackPointer(c.sp);
            Kind r = Parse(a->ret);
            std::string ret = a->ret;
            if (ret == "void" || r.k == K::Int)
                c.x[0] = Call<U>(fp, target, slots);
            else if (r.k == K::F32 || r.k == K::F64)
            {
                double d = Call<double>(fp, target, slots);
                U bits;
                memcpy(&bits, &d, 8);
                memset(&c.v[0], 0, sizeof c.v[0]);
                if (r.k == K::F32)
                    c.v[0].u32[0] = static_cast<uint32_t>(bits);
                else
                    c.v[0].u64[0] = bits;
            }
            else
            {
                Unsupported(*a, "struct return");
                abort();
            }
            return true;
        }

        struct Install
        {
            Install() { g_typedNativeCall = &TypedPInvoke; }
        } g_install;
    }

    // A native function the translated code reaches through a pointer, with its
    // signature in the kinds Parse() reads (params comma-separated, ret "void" or a
    // kind). The strings must stay valid for the life of the process.
    void RegisterTypedTarget(uint64_t target, const char* params, const char* ret, const char* name)
    {
        std::lock_guard<std::mutex> hold(g_targetsLock);
        Targets().emplace(target, PInvokeAbi{ 0, 0, params, ret, name });
    }
}
