#include <cstring>
#include "recomp_eh.h"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <vector>

#include "recomp_bridge.h"

namespace recomp
{
    namespace
    {
        // Typeinfo of Il2CppExceptionWrapper in the game image (game_config).
        uint64_t kWrapperTypeInfo = 0;

        // An exception in flight between a landing pad and __cxa_end_catch or
        // _Unwind_Resume. x0 handed to the game points at `object`, which
        // starts with the Il2CppException* like the original wrapper.
        struct InFlight
        {
            Il2CppException* object = nullptr;
            void* translated = nullptr;
            uint64_t destructor = 0;
            std::exception_ptr native;
        };

        thread_local std::vector<InFlight*> t_inFlight;

        InFlight* Push()
        {
            auto* e = new InFlight;
            e->native = std::current_exception();
            t_inFlight.push_back(e);
            return e;
        }

        InFlight* FromGuest(uint64_t x0)
        {
            for (auto it = t_inFlight.rbegin(); it != t_inFlight.rend(); ++it)
            {
                if (reinterpret_cast<uint64_t>(&(*it)->object) == x0)
                    return *it;
            }
            return nullptr;
        }

        void Pop(InFlight* e)
        {
            for (auto it = t_inFlight.begin(); it != t_inFlight.end(); ++it)
            {
                if (*it == e)
                {
                    t_inFlight.erase(it);
                    break;
                }
            }
            delete e;
        }

        [[noreturn]] void Fatal(const char* what)
        {
            fprintf(stderr, "recomp: %s\n", what);
            fflush(stderr);
            abort();
        }

        void BeginCatch(Ctx& c)
        {
            // The pointer we handed to the landing pad already points at the
            // caught object.
        }

        void EndCatch(Ctx&)
        {
            if (!t_inFlight.empty())
                Pop(t_inFlight.back());
        }

        void Rethrow(Ctx&)
        {
            if (t_inFlight.empty())
                Fatal("__cxa_rethrow without a caught exception");
            InFlight* e = t_inFlight.back();
            std::exception_ptr native = e->native;
            Pop(e);
            std::rethrow_exception(native);
        }

        void AllocateException(Ctx& c)
        {
            c.x[0] = reinterpret_cast<uint64_t>(calloc(1, c.x[0] < 16 ? 16 : c.x[0]));
        }

        void FreeException(Ctx& c)
        {
            free(reinterpret_cast<void*>(c.x[0]));
        }

        void Throw(Ctx& c)
        {
            void* object = reinterpret_cast<void*>(c.x[0]);
            uint64_t typeInfo = c.x[1];
            if (typeInfo != g_imageBase + kWrapperTypeInfo)
                Fatal("game code threw a C++ exception of an unsupported type");
            Il2CppException* ex = *static_cast<Il2CppException**>(object);
            free(object);
            throw Il2CppExceptionWrapper(ex);
        }

        void Terminate(Ctx&)
        {
            Fatal("std::terminate called in game code");
        }
    }

    void LandingCatch(Ctx& c, const Il2CppExceptionWrapper& e, int selector)
    {
        InFlight* f = Push();
        f->object = e.ex;
        c.x[0] = reinterpret_cast<uint64_t>(&f->object);
        c.x[1] = uint64_t(uint32_t(selector));
    }

    void LandingCatchAll(Ctx& c, int selector)
    {
        InFlight* f = Push();
        c.x[0] = reinterpret_cast<uint64_t>(&f->object);
        c.x[1] = uint64_t(uint32_t(selector));
    }

    void LandingCleanup(Ctx& c)
    {
        InFlight* f = Push();
        c.x[0] = reinterpret_cast<uint64_t>(&f->object);
        c.x[1] = 0;
    }

    [[noreturn]] void ResumeTranslatedException(Ctx& c)
    {
        InFlight* e = FromGuest(c.x[0]);
        if (!e)
            Fatal("_Unwind_Resume with an unknown exception");
        std::exception_ptr native = e->native;
        Pop(e);
        std::rethrow_exception(native);
    }

    namespace custom
    {
        // Some Android builds link these C++ ABI entry points into .text (UNO).
        void ResumeUnwind(Ctx& c) { ResumeTranslatedException(c); }
        void ClangCallTerminate(Ctx& c)
        {
            BeginCatch(c);
            Terminate(c);
        }
    }

    uint64_t TranslatedRtti(uint64_t offset, bool indirect)
    {
        const auto address = ActiveElfBase() + offset;
        return indirect ? Load<uint64_t>(address) : address;
    }

    void LandingTranslatedCatch(Ctx& c, const TranslatedCppException& e, int selector)
    {
        auto* flight = Push();
        flight->translated = e.object.get();
        flight->destructor = e.destructor;
        c.x[0] = reinterpret_cast<uint64_t>(&flight->object);
        c.x[1] = uint64_t(uint32_t(selector));
    }

    void AllocateTranslatedCppException(Ctx& c)
    {
        auto* data = std::malloc(c.x[0] ? c.x[0] : 1);
        if (!data)
            throw std::bad_alloc();
        c.x[0] = reinterpret_cast<uint64_t>(data);
    }

    [[noreturn]] void ThrowTranslatedCppException(Ctx& c)
    {
        throw TranslatedCppException{std::shared_ptr<void>(reinterpret_cast<void*>(c.x[0]), std::free),
                                     c.x[1], c.x[2]};
    }

    void BeginTranslatedCppCatch(Ctx& c)
    {
        auto* flight = FromGuest(c.x[0]);
        if (!flight)
            throw std::logic_error("Unknown translated C++ exception");
        c.x[0] = reinterpret_cast<uint64_t>(flight->translated);
    }

    void EndTranslatedCppCatch(Ctx& c)
    {
        if (t_inFlight.empty())
            throw std::logic_error("No translated C++ exception is being handled");
        auto* flight = t_inFlight.back();
        const auto exception = flight->native;
        const auto destructor = flight->destructor;
        const auto object = reinterpret_cast<uint64_t>(flight->translated);
        Pop(flight);
        if (destructor)
        {
            c.x[0] = object;
            CallIndirect(c, destructor);
        }
    }

    // The C++ ABI functions the game code calls are PLT entries of the ELF
    // image (UnityRecomp); see runtime_glue.cpp.
    uint64_t ImportAddress(const char* symbol);
    uint64_t WrapperTypeInfoAddress();
    // ...or functions of the image itself (static libc++abi/libunwind), listed by
    // the generated glue with their $relative PLT stubs (gen_runtime_imports.py)
    struct InImageSymbol { const char* name; uint64_t address; };
    extern const InImageSymbol g_inImageAbi[];

    void RegisterExceptionImports()
    {
        kWrapperTypeInfo = WrapperTypeInfoAddress();
        struct { const char* symbol; Function handler; } table[] = {
            { "_Unwind_Resume", ResumeTranslatedException }, { "_ZSt9terminatev", Terminate },
            { "__cxa_allocate_exception", AllocateException }, { "__cxa_begin_catch", BeginCatch },
            { "__cxa_end_catch", EndCatch }, { "__cxa_free_exception", FreeException },
            { "__cxa_rethrow", Rethrow }, { "__cxa_throw", Throw },
        };
        for (auto& e : table)
            if (uint64_t a = ImportAddress(e.symbol))
                RegisterImport(a, e.handler);
        for (auto* s = g_inImageAbi; s->name; ++s)
            for (auto& e : table)
                if (!strcmp(s->name, e.symbol))
                    RegisterImport(s->address, e.handler);
    }
}
