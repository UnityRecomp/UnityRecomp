// Hybrid execution tier of a native module (UnityRecomp, phase 4).
//
// The static tier is the code tools/recomp/arm64_recomp.py translated ahead of
// time (kFunctionTable). The dynamic tier runs the original ARM64 bytes of the
// same image with Unicorn when no translation exists. Both tiers share
// everything:
//
//   - memory: the guest image, the guest stacks, the host heap and the host's
//     TLS blocks are mapped into Unicorn at their own host addresses
//     (uc_mem_map_ptr, identity), so a pointer means the same thing in both
//     tiers; host regions are mapped lazily on the first access;
//   - registers: Ctx (recomp_ctx.h) is the register file of both; it is copied
//     to Unicorn when the dynamic tier starts and back when it stops;
//   - calls, in both directions:
//       static -> dynamic: CallImport / CallIndirect / callbacks of the libc
//         layer reach an image address without translation (HybridCall);
//       dynamic -> static: a block hook stops Unicorn at the import stubs
//         (PLT, host bindings) and, in the "fallback" mode, at the entry of
//         every translated function, which then run as compiled code;
//       dynamic -> host: a fetch outside the guest code (a host function
//         pointer) is handed to CallIndirect;
//       host -> dynamic: HybridThunk gives native code an x64 entry point for
//         a guest function that has no translation (callbacks).
//
// Off by default: UNITYRECOMP_HYBRID unset keeps the module exactly as before
// (untranslated code is still fatal). Values:
//   fallback  translated code runs as before; untranslated code runs dynamically
//   dyn       every guest function runs dynamically (imports still go to the host);
//             a reference for testing the dynamic tier on its own
// UNITYRECOMP_HYBRID_STATS=FILE writes the counters as JSON at exit.
// unicorn.dll is loaded on demand from the module's folder; a module built with
// this file has no load-time dependency on it.
#include "recomp_native_module.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <unicorn/unicorn.h>

#include "elf_image.h"
#include "recomp_bridge.h"

namespace recomp
{
    // native_runtime.cpp
    const ElfImage* NativeImageObject();
    void ForEachImportAddress(void (*cb)(uint64_t offset, void* user), void* user);

    namespace
    {
        // ---- Unicorn, loaded on demand ------------------------------------------
        struct UcApi
        {
            decltype(&::uc_open) open = nullptr;
            decltype(&::uc_close) close = nullptr;
            decltype(&::uc_mem_map_ptr) mem_map_ptr = nullptr;
            decltype(&::uc_mem_unmap) mem_unmap = nullptr;
            decltype(&::uc_reg_write_batch) reg_write_batch = nullptr;
            decltype(&::uc_reg_read_batch) reg_read_batch = nullptr;
            decltype(&::uc_reg_write) reg_write = nullptr;
            decltype(&::uc_reg_read) reg_read = nullptr;
            decltype(&::uc_emu_start) emu_start = nullptr;
            decltype(&::uc_emu_stop) emu_stop = nullptr;
            uc_err (*hook_add)(uc_engine*, uc_hook*, int, void*, void*, uint64_t, uint64_t, ...) = nullptr;
            decltype(&::uc_strerror) strerror = nullptr;
            uc_err (*ctl)(uc_engine*, uc_control_type, ...) = nullptr;
            decltype(&::uc_version) version = nullptr;
            bool ok = false;
        };

        UcApi U;

        std::wstring ModuleDir()
        {
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&ModuleDir), &self);
            wchar_t path[MAX_PATH * 4];
            DWORD n = GetModuleFileNameW(self, path, DWORD(MAX_PATH * 4));
            std::wstring p(path, n);
            return p.substr(0, p.find_last_of(L"\\/") + 1);
        }

        bool LoadUnicorn()
        {
            HMODULE h = LoadLibraryW((ModuleDir() + L"unicorn.dll").c_str());
            if (!h)
                h = LoadLibraryW(L"unicorn.dll");
            if (!h)
                return false;
            auto get = [&](auto& fn, const char* name) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(h, name));
                return fn != nullptr;
            };
            U.ok = get(U.open, "uc_open") && get(U.close, "uc_close") && get(U.mem_map_ptr, "uc_mem_map_ptr") &&
                   get(U.mem_unmap, "uc_mem_unmap") && get(U.reg_write_batch, "uc_reg_write_batch") &&
                   get(U.reg_read_batch, "uc_reg_read_batch") && get(U.reg_write, "uc_reg_write") &&
                   get(U.reg_read, "uc_reg_read") && get(U.emu_start, "uc_emu_start") && get(U.emu_stop, "uc_emu_stop") &&
                   get(U.hook_add, "uc_hook_add") && get(U.strerror, "uc_strerror") && get(U.ctl, "uc_ctl") &&
                   get(U.version, "uc_version");
            return U.ok;
        }

        // ---- configuration and counters -----------------------------------------
        enum Mode { kOff = 0, kFallback = 1, kDyn = 2 };

        struct Stats
        {
            std::atomic<uint64_t> calls{ 0 };          // HybridCall (entries into the dynamic tier)
            std::atomic<uint64_t> runs{ 0 };           // uc_emu_start
            std::atomic<uint64_t> toImport{ 0 };       // dynamic -> import / host binding
            std::atomic<uint64_t> toStatic{ 0 };       // dynamic -> translated function
            std::atomic<uint64_t> toHost{ 0 };         // dynamic -> host function pointer
            std::atomic<uint64_t> syscalls{ 0 };
            std::atomic<uint64_t> lazyMaps{ 0 };       // host regions mapped on first access
            std::atomic<uint64_t> staleUnmaps{ 0 };
            std::atomic<uint64_t> engines{ 0 };
            std::atomic<uint64_t> thunks{ 0 };
            std::atomic<uint64_t> nsDynamic{ 0 };      // wall time inside uc_emu_start
            std::atomic<uint64_t> enterForced{ 0 };    // exports run dynamically (mode dyn)
        };

        struct Global
        {
            Mode mode = kOff;
            bool ready = false;
            std::string why;
            uint64_t base = 0, size = 0;
            uint64_t sentinel = 0;  // reserved, never committed: the return address of the dynamic tier
            std::vector<uint8_t> dispatch;  // 1 bit per instruction of the image: stop here
            std::vector<uint8_t> isImport;  // same index: an import (else a translated entry)
            std::unordered_map<Function, uint64_t> functionAddress;  // translated function -> image offset
            Stats st;
        };

        Global& G()
        {
            static Global g;
            return g;
        }

        void SetBit(std::vector<uint8_t>& v, uint64_t off)
        {
            uint64_t i = off >> 2;
            if ((i >> 3) < v.size())
                v[i >> 3] |= uint8_t(1u << (i & 7));
        }

        bool Bit(const std::vector<uint8_t>& v, uint64_t off)
        {
            uint64_t i = off >> 2;
            return (i >> 3) < v.size() && (v[i >> 3] >> (i & 7)) & 1;
        }

        void WriteStats();

        void Init()
        {
            Global& g = G();
            const char* v = getenv("UNITYRECOMP_HYBRID");
            std::string s = v ? v : "";
            if (s.empty() || s == "0" || s == "off")
                return;
            g.mode = (s == "dyn" || s == "dinamico") ? kDyn : kFallback;
            if (!LoadUnicorn())
            {
                g.why = "unicorn.dll não encontrado";
                NativeLog("hybrid: %s; tier dinâmico desligado", g.why.c_str());
                g.mode = kOff;
                return;
            }
            const ElfImage* image = NativeImageObject();
            if (!image)
            {
                g.mode = kOff;
                return;
            }
            g.base = g_imageBase;
            g.size = g_imageSize;
            g.sentinel = reinterpret_cast<uint64_t>(VirtualAlloc(nullptr, 1 << 16, MEM_RESERVE, PAGE_NOACCESS));
            g.dispatch.assign(size_t((g.size >> 5) + 1), 0);
            g.isImport.assign(g.dispatch.size(), 0);
            size_t imports = 0, entries = 0;
            ForEachImportAddress([](uint64_t off, void* n) {
                SetBit(G().dispatch, off);
                SetBit(G().isImport, off);
                ++*static_cast<size_t*>(n);
            }, &imports);
            size_t local = 0;
            for (const auto& [addr, name] : image->PltNames())
            {
                // mode dyn: a PLT entry of a symbol the library defines itself
                // stays guest code (the stub jumps through the relocated GOT to
                // the original definition), so the dynamic tier runs the
                // library's own C++ runtime (__cxa_throw, the unwinder...)
                // instead of the host implementations the static tier binds
                if (g.mode == kDyn && image->Symbol(name) && image->PltTarget(addr) == g.base + image->Symbol(name))
                {
                    uint64_t i = addr >> 2;
                    g.dispatch[i >> 3] &= uint8_t(~(1u << (i & 7)));
                    g.isImport[i >> 3] &= uint8_t(~(1u << (i & 7)));
                    local++;
                    continue;
                }
                if (!Bit(g.isImport, addr))
                    imports++;
                SetBit(g.dispatch, addr);
                SetBit(g.isImport, addr);
            }
            if (local)
                NativeLog("hybrid: %zu entradas PLT de símbolos da própria biblioteca ficam no tier dinâmico", local);
            for (size_t i = 0; i < kFunctionCount; i++)
            {
                g.functionAddress[kFunctionTable[i].function] = kFunctionTable[i].address;
                if (g.mode == kFallback && !Bit(g.isImport, kFunctionTable[i].address))
                {
                    SetBit(g.dispatch, kFunctionTable[i].address);
                    entries++;
                }
            }
            unsigned maj = 0, min = 0;
            U.version(&maj, &min);
            NativeLog("hybrid: modo %s, Unicorn %u.%u; imagem %p (%.1f MB); %zu imports, %zu funções traduzidas como "
                      "pontos de despacho",
                      g.mode == kDyn ? "dyn" : "fallback", maj, min, reinterpret_cast<void*>(g.base), g.size / 1048576.0,
                      imports, entries);
            g.ready = true;
            atexit(WriteStats);
        }

        Global& Ready()
        {
            static std::once_flag once;
            std::call_once(once, Init);
            return G();
        }

        // ---- one Unicorn engine per host thread ---------------------------------
        enum PendingKind { kNone, kReturn, kDispatch, kHost, kSyscall, kTrap, kFault, kError };

        struct Pending
        {
            PendingKind kind = kNone;
            uint64_t address = 0;
            uint64_t detail = 0;
        };

        struct Engine
        {
            uc_engine* uc = nullptr;
            std::map<uint64_t, uint64_t> mapped;  // start -> end (host regions, not the image)
            Pending p;
            int depth = 0;
            uint64_t lastCheck = 0;
            ~Engine()
            {
                if (uc && U.ok)
                    U.close(uc);
            }
        };

        thread_local Engine t_engine;

        bool MapHost(Engine& e, uint64_t addr)
        {
            MEMORY_BASIC_INFORMATION mbi{};
            if (addr < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof mbi))
                return false;
            if (mbi.State != MEM_COMMIT || !mbi.Protect || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
                return false;
            uint64_t lo = reinterpret_cast<uint64_t>(mbi.BaseAddress), hi = lo + mbi.RegionSize;
            auto it = e.mapped.upper_bound(addr);
            if (it != e.mapped.end())
                hi = std::min(hi, it->first);
            if (it != e.mapped.begin())
            {
                auto p = std::prev(it);
                if (p->second > addr)
                    return false;  // mapped already: a permission fault, not a missing page
                lo = std::max(lo, p->second);
            }
            Global& g = G();
            if (lo < g.base + g.size && hi > g.base)
                return false;  // the image is mapped once, with its own permissions
            bool write = mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
            // host code is mapped without UC_PROT_EXEC: jumping into it is a call to the host
            uint32_t perms = UC_PROT_READ | (write ? UC_PROT_WRITE : 0);
            if (U.mem_map_ptr(e.uc, lo, hi - lo, perms, reinterpret_cast<void*>(lo)) != UC_ERR_OK)
                return false;
            e.mapped[lo] = hi;
            g.st.lazyMaps++;
            return true;
        }

        // host regions freed since they were mapped (outermost entry only)
        void DropStale(Engine& e)
        {
            for (auto it = e.mapped.begin(); it != e.mapped.end();)
            {
                MEMORY_BASIC_INFORMATION mbi{};
                bool ok = VirtualQuery(reinterpret_cast<void*>(it->first), &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
                          !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
                          reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize >= it->second;
                if (ok)
                {
                    ++it;
                    continue;
                }
                U.mem_unmap(e.uc, it->first, it->second - it->first);
                G().st.staleUnmaps++;
                it = e.mapped.erase(it);
            }
        }

        void HookBlock(uc_engine* uc, uint64_t address, uint32_t, void* user)
        {
            Global& g = G();
            uint64_t off = address - g.base;
            if (off >= g.size || !Bit(g.dispatch, off))
                return;
            auto* e = static_cast<Engine*>(user);
            e->p = { kDispatch, address, 0 };
            U.emu_stop(uc);
            // writing the PC inside a hook leaves the block before it executes
            U.reg_write(uc, UC_ARM64_REG_PC, &address);
        }

        bool HookUnmapped(uc_engine*, uc_mem_type type, uint64_t address, int, int64_t, void* user)
        {
            auto* e = static_cast<Engine*>(user);
            if (type == UC_MEM_FETCH_UNMAPPED)
            {
                e->p = { address == G().sentinel ? kReturn : kHost, address, 0 };
                return false;
            }
            if (MapHost(*e, address))
                return true;
            e->p = { kFault, address, uint64_t(type) };
            return false;
        }

        bool HookProt(uc_engine*, uc_mem_type type, uint64_t address, int, int64_t, void* user)
        {
            auto* e = static_cast<Engine*>(user);
            e->p = { type == UC_MEM_FETCH_PROT ? kHost : kFault, address, uint64_t(type) };
            return false;
        }

        void HookIntr(uc_engine* uc, uint32_t intno, void* user)
        {
            auto* e = static_cast<Engine*>(user);
            uint64_t pc = 0;
            U.reg_read(uc, UC_ARM64_REG_PC, &pc);
            e->p = { intno == 2 ? kSyscall : kTrap, pc, intno };  // 2 = EXCP_SWI (svc)
            U.emu_stop(uc);
        }

        Engine& Eng()
        {
            Engine& e = t_engine;
            if (e.uc)
                return e;
            Global& g = G();
            if (U.open(UC_ARCH_ARM64, UC_MODE_ARM, &e.uc) != UC_ERR_OK)
                NativeFatal("hybrid: uc_open falhou");
            U.ctl(e.uc, UC_CTL_WRITE(UC_CTL_CPU_MODEL, 1), int(UC_CPU_ARM64_MAX));
            if (U.mem_map_ptr(e.uc, g.base, (g.size + 0xFFF) & ~uint64_t(0xFFF), UC_PROT_ALL, reinterpret_cast<void*>(g.base)) !=
                UC_ERR_OK)
                NativeFatal("hybrid: não foi possível mapear a imagem no Unicorn");
            uc_hook h;
            U.hook_add(e.uc, &h, UC_HOOK_BLOCK, reinterpret_cast<void*>(&HookBlock), &e, g.base, g.base + g.size - 1);
            U.hook_add(e.uc, &h, UC_HOOK_MEM_UNMAPPED, reinterpret_cast<void*>(&HookUnmapped), &e, uint64_t(1), uint64_t(0));
            U.hook_add(e.uc, &h, UC_HOOK_MEM_PROT, reinterpret_cast<void*>(&HookProt), &e, uint64_t(1), uint64_t(0));
            U.hook_add(e.uc, &h, UC_HOOK_INTR, reinterpret_cast<void*>(&HookIntr), &e, uint64_t(1), uint64_t(0));
            g.st.engines++;
            return e;
        }

        // ---- Ctx <-> Unicorn ------------------------------------------------------
        struct RegIds
        {
            int ids[31 + 1 + 1 + 1 + 32 + 1 + 1];
            int count = 0;
            RegIds()
            {
                for (int i = 0; i <= 28; i++)
                    ids[count++] = UC_ARM64_REG_X0 + i;
                ids[count++] = UC_ARM64_REG_X29;
                ids[count++] = UC_ARM64_REG_X30;
                ids[count++] = UC_ARM64_REG_SP;
                ids[count++] = UC_ARM64_REG_NZCV;
                ids[count++] = UC_ARM64_REG_TPIDR_EL0;
                ids[count++] = UC_ARM64_REG_FPCR;
                for (int i = 0; i < 32; i++)
                    ids[count++] = UC_ARM64_REG_Q0 + i;
            }
        };

        const RegIds& Ids()
        {
            static RegIds r;
            return r;
        }

        void ToUnicorn(Engine& e, Ctx& c, uint64_t pc)
        {
            const RegIds& r = Ids();
            uint64_t nzcv = (uint64_t(c.n) << 31) | (uint64_t(c.z) << 30) | (uint64_t(c.c) << 29) | (uint64_t(c.vf) << 28);
            uint64_t tp = ThreadPointer(), fpcr = GuestFpcr();
            void* vals[31 + 1 + 1 + 1 + 32 + 1 + 1];
            int n = 0;
            for (int i = 0; i < 31; i++)
                vals[n++] = &c.x[i];
            vals[n++] = &c.sp;
            vals[n++] = &nzcv;
            vals[n++] = &tp;
            vals[n++] = &fpcr;
            for (int i = 0; i < 32; i++)
                vals[n++] = &c.v[i];
            U.reg_write_batch(e.uc, r.ids, vals, r.count);
            U.reg_write(e.uc, UC_ARM64_REG_PC, &pc);
        }

        uint64_t FromUnicorn(Engine& e, Ctx& c)
        {
            const RegIds& r = Ids();
            uint64_t nzcv = 0, tp = 0, fpcr = 0, pc = 0;
            void* vals[31 + 1 + 1 + 1 + 32 + 1 + 1];
            int n = 0;
            for (int i = 0; i < 31; i++)
                vals[n++] = &c.x[i];
            vals[n++] = &c.sp;
            vals[n++] = &nzcv;
            vals[n++] = &tp;
            vals[n++] = &fpcr;
            for (int i = 0; i < 32; i++)
                vals[n++] = &c.v[i];
            U.reg_read_batch(e.uc, r.ids, vals, r.count);
            U.reg_read(e.uc, UC_ARM64_REG_PC, &pc);
            c.n = uint8_t((nzcv >> 31) & 1);
            c.z = uint8_t((nzcv >> 30) & 1);
            c.c = uint8_t((nzcv >> 29) & 1);
            c.vf = uint8_t((nzcv >> 28) & 1);
            if (fpcr != GuestFpcr())
                SetGuestFpcr(fpcr);
            return pc;
        }

        const char* NameOf(uint64_t off)
        {
            const ElfImage* image = NativeImageObject();
            if (!image)
                return "?";
            auto p = image->PltNames().find(off);
            if (p != image->PltNames().end())
                return p->second.c_str();
            auto s = image->FindAddressSymbol(off);
            return s.name ? s.name : "?";
        }

        // Runs guest code at `pc` (a host address) until it returns to the sentinel.
        void Run(Ctx& c, uint64_t pc)
        {
            Global& g = Ready();
            Engine& e = Eng();
            if (e.depth == 0)
            {
                // host regions freed since they were mapped: checked at most every
                // 2 ms (a VirtualQuery per region), not on every entry
                uint64_t now = GetTickCount64();
                if (now - e.lastCheck >= 2)
                {
                    DropStale(e);
                    e.lastCheck = now;
                }
            }
            e.depth++;
            struct DepthGuard
            {
                Engine& e;
                ~DepthGuard() { e.depth--; }
            } guard{ e };
            for (;;)
            {
                ToUnicorn(e, c, pc);
                e.p = {};
                auto t0 = std::chrono::steady_clock::now();
                uc_err err = U.emu_start(e.uc, pc, 0, 0, 0);
                g.st.nsDynamic += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - t0).count());
                g.st.runs++;
                pc = FromUnicorn(e, c);
                Pending p = e.p;
                if (p.kind == kNone && err != UC_ERR_OK)
                    p = { kError, pc, uint64_t(err) };
                switch (p.kind)
                {
                case kReturn:
                    return;
                case kDispatch:
                {
                    uint64_t lr = c.x[30], off = p.address - g.base;
                    if (Bit(g.isImport, off))
                    {
                        g.st.toImport++;
                        CallImport(c, off);
                    }
                    else
                    {
                        g.st.toStatic++;
                        Function f = FindFunction(off);
                        if (!f)
                            NativeFatal("hybrid: ponto de despacho 0x%" PRIx64 " sem função", off);
                        f(c);
                    }
                    pc = lr;
                    break;
                }
                case kHost:
                {
                    uint64_t lr = c.x[30];
                    g.st.toHost++;
                    CallIndirect(c, p.address);
                    pc = lr;
                    break;
                }
                case kSyscall:
                    g.st.syscalls++;
                    GuestSyscall(c, p.address - 4 - g.base);
                    break;  // the PC is already past the svc
                case kTrap:
                    NativeFatal("hybrid: exceção %" PRIu64 " (brk/udf) em 0x%" PRIx64 " (%s+?)", p.detail,
                                p.address - g.base, NameOf(p.address - g.base));
                case kFault:
                    NativeFatal("hybrid: acesso inválido (tipo %" PRIu64 ") a %p, pc 0x%" PRIx64 " (imagem+0x%" PRIx64 ")",
                                p.detail, reinterpret_cast<void*>(p.address), pc, pc - g.base);
                case kError:
                    NativeFatal("hybrid: Unicorn parou em 0x%" PRIx64 " (imagem+0x%" PRIx64 "): %s", pc, pc - g.base,
                                U.strerror(uc_err(p.detail)));
                case kNone:
                    NativeFatal("hybrid: Unicorn parou sem motivo em 0x%" PRIx64, pc);
                }
            }
        }

        // ---- x64 entry points for guest functions without translation -----------
        constexpr int kThunkSlots = 512;
        std::atomic<int> g_thunkCount{ 0 };
        uint64_t g_thunkTarget[kThunkSlots];
        std::mutex g_thunkLock;
        std::unordered_map<uint64_t, uint64_t> g_thunkOf;

        template <int I>
        uint64_t ThunkFn(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6,
                         uint64_t a7)
        {
            Ctx c{};
            c.x[0] = a0, c.x[1] = a1, c.x[2] = a2, c.x[3] = a3;
            c.x[4] = a4, c.x[5] = a5, c.x[6] = a6, c.x[7] = a7;
            GuestStackScope scope;
            c.sp = scope.Top();
            c.x[30] = G().sentinel;
            Run(c, g_thunkTarget[I]);
            return c.x[0];
        }

        using ThunkPtr = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

        template <int... I>
        constexpr std::array<ThunkPtr, sizeof...(I)> MakeThunks(std::integer_sequence<int, I...>)
        {
            return { &ThunkFn<I>... };
        }

        const std::array<ThunkPtr, kThunkSlots>& Thunks()
        {
            static const auto t = MakeThunks(std::make_integer_sequence<int, kThunkSlots>{});
            return t;
        }

        void WriteStats()
        {
            Global& g = G();
            const Stats& s = g.st;
            char buf[1024];
            snprintf(buf, sizeof buf,
                     "{\"modo\": \"%s\", \"entradas_dinamicas\": %" PRIu64 ", \"execucoes_unicorn\": %" PRIu64
                     ", \"para_import\": %" PRIu64 ", \"para_estatico\": %" PRIu64 ", \"para_host\": %" PRIu64
                     ", \"syscalls\": %" PRIu64 ", \"mapeamentos_preguicosos\": %" PRIu64 ", \"remapeados_obsoletos\": %" PRIu64
                     ", \"motores\": %" PRIu64 ", \"thunks\": %" PRIu64 ", \"exports_forcados\": %" PRIu64
                     ", \"ms_no_unicorn\": %.3f}",
                     g.mode == kDyn ? "dyn" : "fallback", s.calls.load(), s.runs.load(), s.toImport.load(),
                     s.toStatic.load(), s.toHost.load(), s.syscalls.load(), s.lazyMaps.load(), s.staleUnmaps.load(),
                     s.engines.load(), s.thunks.load(), s.enterForced.load(), s.nsDynamic.load() / 1e6);
            NativeLog("hybrid: %s", buf);
            if (const char* path = getenv("UNITYRECOMP_HYBRID_STATS"))
                if (FILE* f = fopen(path, "w"))
                {
                    fputs(buf, f);
                    fclose(f);
                }
        }
    }

    // ---- interface used by native_runtime.cpp / native_libc.cpp ---------------------

    bool HybridActive()
    {
        return Ready().ready;
    }

    bool HybridCanRun(uint64_t hostAddress)
    {
        Global& g = Ready();
        if (!g.ready)
            return false;
        uint64_t off = hostAddress - g.base;
        return off < g.size && !Bit(g.isImport, off);
    }

    void HybridCall(Ctx& c, uint64_t hostAddress)
    {
        Global& g = Ready();
        if (!g.ready)
            NativeFatal("hybrid: tier dinâmico desligado (0x%" PRIx64 ")", hostAddress - g_imageBase);
        g.st.calls++;
        uint64_t lr = c.x[30];
        c.x[30] = g.sentinel;
        Run(c, hostAddress);
        c.x[30] = lr;
    }

    bool HybridEnter(Function f, Ctx& c)
    {
        Global& g = Ready();
        if (!g.ready || g.mode != kDyn)
            return false;
        auto it = g.functionAddress.find(f);
        if (it == g.functionAddress.end())
            return false;
        g.st.enterForced++;
        HybridCall(c, g.base + it->second);
        return true;
    }

    uint64_t HybridThunk(uint64_t hostAddress)
    {
        Global& g = Ready();
        if (!g.ready)
            return 0;
        std::lock_guard<std::mutex> lock(g_thunkLock);
        auto it = g_thunkOf.find(hostAddress);
        if (it != g_thunkOf.end())
            return it->second;
        int i = g_thunkCount.load();
        if (i >= kThunkSlots)
            NativeFatal("hybrid: mais de %d funções dinâmicas passadas ao código nativo", kThunkSlots);
        g_thunkTarget[i] = hostAddress;
        g_thunkCount = i + 1;
        uint64_t t = reinterpret_cast<uint64_t>(Thunks()[size_t(i)]);
        g_thunkOf[hostAddress] = t;
        g.st.thunks++;
        return t;
    }
}
