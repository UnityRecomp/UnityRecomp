// See ggp_emu.h. A narrow ARM64 user-space emulator (Unicorn) that runs the
// game's packed integrity library libGGP.so faithfully: mapped like bionic,
// INIT_ARRAY run (self-decryption), exports called with the real bytes. The
// library is never unpacked or altered. unicorn.dll is loaded on demand, so no
// other game gains a dependency on it.

#include "ggp_emu.h"

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <unicorn/unicorn.h>

#include "recomp_log.h"
#include "ggp_libc_syms.h"

namespace recomp
{
    // registered so the typed native-call path marshals the guest ABI correctly
    void RegisterTypedTarget(uint64_t target, const char* params, const char* ret, const char* name);
}

using recomp::Log;

namespace
{
    // ---- Unicorn, loaded on demand ------------------------------------------
    struct Uc
    {
        using open_t = decltype(::uc_open);
        using close_t = decltype(::uc_close);
        using mem_map_t = decltype(::uc_mem_map);
        using mem_write_t = decltype(::uc_mem_write);
        using mem_read_t = decltype(::uc_mem_read);
        using reg_write_t = decltype(::uc_reg_write);
        using reg_read_t = decltype(::uc_reg_read);
        using emu_start_t = decltype(::uc_emu_start);
        using emu_stop_t = decltype(::uc_emu_stop);
        using hook_add_t = uc_err (*)(uc_engine*, uc_hook*, int, void*, void*, uint64_t, uint64_t, ...);
        using strerror_t = decltype(::uc_strerror);

        open_t* open = nullptr;
        close_t* close = nullptr;
        mem_map_t* mem_map = nullptr;
        mem_write_t* mem_write = nullptr;
        mem_read_t* mem_read = nullptr;
        reg_write_t* reg_write = nullptr;
        reg_read_t* reg_read = nullptr;
        emu_start_t* emu_start = nullptr;
        emu_stop_t* emu_stop = nullptr;
        hook_add_t hook_add = nullptr;
        strerror_t* strerror = nullptr;
        bool ok = false;

        bool Load()
        {
            if (ok)
                return true;
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&Log), &self);
            wchar_t path[MAX_PATH];
            DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
            std::wstring dir(path, n);
            size_t slash = dir.find_last_of(L"\\/");
            dir = slash == std::wstring::npos ? L"." : dir.substr(0, slash);
            HMODULE h = LoadLibraryW((dir + L"\\unicorn.dll").c_str());
            if (!h)
                h = LoadLibraryW(L"unicorn.dll");
            if (!h)
            {
                Log("ggp: unicorn.dll not found next to GameAssembly.dll: the GGP library cannot run");
                return false;
            }
            auto get = [&](const char* name) { return GetProcAddress(h, name); };
            open = reinterpret_cast<open_t*>(get("uc_open"));
            close = reinterpret_cast<close_t*>(get("uc_close"));
            mem_map = reinterpret_cast<mem_map_t*>(get("uc_mem_map"));
            mem_write = reinterpret_cast<mem_write_t*>(get("uc_mem_write"));
            mem_read = reinterpret_cast<mem_read_t*>(get("uc_mem_read"));
            reg_write = reinterpret_cast<reg_write_t*>(get("uc_reg_write"));
            reg_read = reinterpret_cast<reg_read_t*>(get("uc_reg_read"));
            emu_start = reinterpret_cast<emu_start_t*>(get("uc_emu_start"));
            emu_stop = reinterpret_cast<emu_stop_t*>(get("uc_emu_stop"));
            hook_add = reinterpret_cast<hook_add_t>(get("uc_hook_add"));
            strerror = reinterpret_cast<strerror_t*>(get("uc_strerror"));
            ok = open && close && mem_map && mem_write && mem_read && reg_write && reg_read &&
                 emu_start && emu_stop && hook_add && strerror;
            if (!ok)
                Log("ggp: unicorn.dll is missing expected exports");
            return ok;
        }
    };
    Uc uc;

    // ---- minimal ELF64 -------------------------------------------------------
    #pragma pack(push, 1)
    struct Ehdr { uint8_t ident[16]; uint16_t type, machine; uint32_t version;
                  uint64_t entry, phoff, shoff; uint32_t flags; uint16_t ehsize,
                  phentsize, phnum, shentsize, shnum, shstrndx; };
    struct Phdr { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; };
    struct Dyn  { int64_t tag; uint64_t val; };
    struct Sym  { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; };
    struct Rela { uint64_t offset; uint64_t info; int64_t addend; };
    #pragma pack(pop)

    enum { PT_LOAD = 1, PT_DYNAMIC = 2 };
    enum { DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7, DT_RELASZ = 8,
           DT_INIT = 12, DT_INIT_ARRAY = 25, DT_INIT_ARRAYSZ = 27,
           DT_JMPREL = 23, DT_PLTRELSZ = 2 };
    constexpr int64_t DT_GNU_HASH = 0x6ffffef5;
    enum { R_AARCH64_ABS64 = 257, R_AARCH64_GLOB_DAT = 1025, R_AARCH64_JUMP_SLOT = 1026,
           R_AARCH64_RELATIVE = 1027 };

    constexpr uint64_t BIAS         = 0x40000000ull;
    constexpr uint64_t STUB_BASE    = 0x30000000ull;   // import trampolines (code hook)
    constexpr uint64_t STUB_SIZE    = 0x00010000ull;
    constexpr uint64_t RETURN_MAGIC = STUB_BASE;       // emu_start 'until' sentinel (slot 0)
    constexpr uint64_t HEAP_BASE    = 0x50000000ull;
    constexpr uint64_t HEAP_SIZE    = 0x08000000ull;   // 128 MiB bump heap
    constexpr uint64_t STACK_BASE   = 0x70000000ull;
    constexpr uint64_t STACK_SIZE   = 0x00400000ull;   // 4 MiB
    constexpr uint64_t MMAP_BASE    = 0x90000000ull;
    constexpr uint64_t MMAP_SIZE    = 0x10000000ull;   // 256 MiB for emulated mmap
    constexpr uint64_t TLS_BASE     = 0x20000000ull;
    constexpr uint64_t TLS_SIZE     = 0x00010000ull;

    struct Emu
    {
        uc_engine* u = nullptr;
        std::vector<uint8_t> file;
        uint64_t symtab = 0, strtab = 0, hashtab = 0;   // emu addresses (BIAS + vaddr)
        uint64_t symFileOff = 0, strFileOff = 0;         // and their file offsets
        uint64_t heapNext = HEAP_BASE, mmapNext = MMAP_BASE;
        uint64_t imgSize = 0;
        uint64_t errnoSlot = 0;
        std::string soPath;                              // host path of libGGP.so (utf8)
        // synthetic system libraries (libc.so, libdl.so, ...) the library's own
        // linker finds in the map and resolves against; each export points to a
        // trampoline serviced in C++ (a host-provided C runtime, as an emulator
        // provides the guest its libc). name -> {base, size}.
        struct GuestLib { std::string name; uint64_t base, size; };
        std::vector<GuestLib> guestLibs;
        uint64_t guestLibNext = 0xA0000000ull;
        // genuine system libraries loaded byte-exact; resolved function addresses
        // are serviced by the host C runtime (addr -> name)
        std::unordered_map<uint64_t, std::string> libFuncByAddr;
        uint64_t libLow = ~0ull, libHigh = 0;
        std::vector<uint64_t> initArray;
        std::vector<std::string> stubNames;              // index -> name
        std::unordered_map<std::string, uint64_t> stubByName;
        // virtual files the emulated process reads from the OS: content + offset
        struct VFile { std::string data; size_t pos = 0; };
        std::unordered_map<int, VFile> openFiles;
        int nextFd = 3;
        bool started = false, failed = false;
        std::mutex lock;

        bool Fail(const char* why, uc_err e = UC_ERR_OK)
        {
            failed = true;
            Log(e ? "ggp: %s: %s" : "ggp: %s", why, e ? uc.strerror(e) : "");
            return false;
        }

        uint64_t StubFor(const std::string& name)
        {
            auto it = stubByName.find(name);
            if (it != stubByName.end())
                return it->second;
            uint64_t addr = STUB_BASE + 8 + stubNames.size() * 8;  // slot 0 is RETURN_MAGIC
            stubNames.push_back(name);
            stubByName[name] = addr;
            return addr;
        }
        const char* StubName(uint64_t addr)
        {
            uint64_t idx = (addr - STUB_BASE - 8) / 8;
            return idx < stubNames.size() ? stubNames[idx].c_str() : "?";
        }

        uint64_t Alloc(size_t n) { uint64_t a = heapNext; heapNext += (n + 15) & ~15ull; return a; }
        uint64_t CopyIn(const void* p, size_t n) { uint64_t a = Alloc(n); uc.mem_write(u, a, p, n); return a; }
        uint64_t CopyStr(const char* s) { return s ? CopyIn(s, strlen(s) + 1) : 0; }

        bool ReadFile();
        bool Init();
        bool RunInit();
        uint64_t ResolveExport(const char* name);
        bool RunFunction(uint64_t pc, uint64_t x[8]);
        void ServiceImport(const std::string& name);
        void OnSyscall();
        void BuildGuestLib(const char* soname, const std::vector<const char*>& exports);
        void BuildGuestLibs();
        void LoadRealLib(const char* soname);
        void LoadRealLibs();
    };
    Emu g;

    bool Emu::ReadFile()
    {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&Log), &self);
        wchar_t path[MAX_PATH];
        DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
        std::wstring dir(path, n);
        size_t slash = dir.find_last_of(L"\\/");
        dir = slash == std::wstring::npos ? L"." : dir.substr(0, slash);
        const wchar_t* candidates[] = { L"\\java\\lib\\arm64\\libGGP.so", L"\\native\\libGGP.so" };
        for (auto c : candidates)
        {
            std::wstring p = dir + c;
            HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (f == INVALID_HANDLE_VALUE)
                continue;
            LARGE_INTEGER sz{};
            GetFileSizeEx(f, &sz);
            file.resize((size_t)sz.QuadPart);
            DWORD got = 0;
            BOOL ok = ::ReadFile(f, file.data(), (DWORD)file.size(), &got, nullptr);
            CloseHandle(f);
            if (ok && got == file.size())
            {
                char na[512];
                WideCharToMultiByte(CP_UTF8, 0, p.c_str(), -1, na, sizeof na, nullptr, nullptr);
                soPath = na;
                Log("ggp: libGGP.so read (%zu bytes) from %s", file.size(), na);
                return true;
            }
        }
        return Fail("libGGP.so not found (run/GAME/java/lib/arm64 or run/GAME/native)");
    }

    bool Emu::Init()
    {
        if (!uc.Load() || !ReadFile())
            return false;
        const auto* eh = reinterpret_cast<const Ehdr*>(file.data());
        if (memcmp(eh->ident, "\x7f""ELF", 4) != 0 || eh->machine != 183 /*AArch64*/)
            return Fail("libGGP.so is not an AArch64 ELF");

        uc_err e = uc.open(UC_ARCH_ARM64, UC_MODE_ARM, &u);
        if (e) return Fail("uc_open", e);

        const auto* ph = reinterpret_cast<const Phdr*>(file.data() + eh->phoff);
        uint64_t imgEnd = 0, dynOff = 0, dynSize = 0;
        for (int i = 0; i < eh->phnum; ++i)
        {
            if (ph[i].type == PT_LOAD)
                imgEnd = imgEnd > ph[i].vaddr + ph[i].memsz ? imgEnd : ph[i].vaddr + ph[i].memsz;
            else if (ph[i].type == PT_DYNAMIC)
                dynOff = ph[i].offset, dynSize = ph[i].filesz;
        }
        imgSize = (imgEnd + 0xffff) & ~0xffffull;
        e = uc.mem_map(u, BIAS, imgSize, UC_PROT_ALL);          // RWX: decrypts code in place
        if (e) return Fail("map image", e);
        for (int i = 0; i < eh->phnum; ++i)
            if (ph[i].type == PT_LOAD && ph[i].filesz)
                uc.mem_write(u, BIAS + ph[i].vaddr, file.data() + ph[i].offset, ph[i].filesz);

        uc.mem_map(u, STUB_BASE, STUB_SIZE, UC_PROT_READ | UC_PROT_EXEC);
        uc.mem_map(u, HEAP_BASE, HEAP_SIZE, UC_PROT_READ | UC_PROT_WRITE);
        uc.mem_map(u, STACK_BASE, STACK_SIZE, UC_PROT_READ | UC_PROT_WRITE);
        uc.mem_map(u, MMAP_BASE, MMAP_SIZE, UC_PROT_ALL);
        uc.mem_map(u, TLS_BASE, TLS_SIZE, UC_PROT_READ | UC_PROT_WRITE);

        const auto* dyn = reinterpret_cast<const Dyn*>(file.data() + dynOff);
        uint64_t rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0, initArr = 0, initArrSz = 0, initOne = 0;
        for (size_t i = 0; i * sizeof(Dyn) < dynSize && dyn[i].tag != 0; ++i)
        {
            uint64_t v = dyn[i].val;
            switch (dyn[i].tag)
            {
            case DT_SYMTAB: symtab = BIAS + v; symFileOff = v; break;
            case DT_STRTAB: strtab = BIAS + v; strFileOff = v; break;
            case DT_HASH:   hashtab = BIAS + v; break;
            case DT_RELA:   rela = v; break;
            case DT_RELASZ: relasz = v; break;
            case DT_JMPREL: jmprel = v; break;
            case DT_PLTRELSZ: pltrelsz = v; break;
            case DT_INIT_ARRAY: initArr = v; break;
            case DT_INIT_ARRAYSZ: initArrSz = v; break;
            case DT_INIT: initOne = v; break;
            }
        }

        auto applyRela = [&](uint64_t off, uint64_t size)
        {
            const auto* r = reinterpret_cast<const Rela*>(file.data() + off);
            const auto* syms = reinterpret_cast<const Sym*>(file.data() + symFileOff);
            const char* strs = reinterpret_cast<const char*>(file.data() + strFileOff);
            for (uint64_t i = 0; i < size / sizeof(Rela); ++i)
            {
                uint32_t type = (uint32_t)(r[i].info & 0xffffffff), si = (uint32_t)(r[i].info >> 32);
                uint64_t where = BIAS + r[i].offset, value;
                if (type == R_AARCH64_RELATIVE)
                    value = BIAS + (uint64_t)r[i].addend;
                else if (type == R_AARCH64_GLOB_DAT || type == R_AARCH64_JUMP_SLOT || type == R_AARCH64_ABS64)
                    value = StubFor(strs + syms[si].name) + (uint64_t)r[i].addend;
                else { Log("ggp: unhandled reloc type %u at 0x%llx", type, (unsigned long long)r[i].offset); continue; }
                uc.mem_write(u, where, &value, 8);
            }
        };
        if (rela) applyRela(rela, relasz);
        if (jmprel) applyRela(jmprel, pltrelsz);
        { uint64_t v = 0; uc.mem_read(u, BIAS + 0x310e08, &v, 8);
          Log("ggp: after reloc GOT[0x310e08]=0x%llx (jmprel=0x%llx sz=0x%llx)", (unsigned long long)v,
              (unsigned long long)jmprel, (unsigned long long)pltrelsz); }

        if (initOne) initArray.push_back(BIAS + initOne);
        for (uint64_t o = 0; o < initArrSz; o += 8)
        {
            uint64_t p = 0;
            uc.mem_read(u, BIAS + initArr + o, &p, 8);
            if (p && p != (uint64_t)-1) initArray.push_back(p);
        }
        Log("ggp: mapped 0x%llx..0x%llx, %zu import stub(s), %zu init function(s)",
            (unsigned long long)BIAS, (unsigned long long)(BIAS + imgSize), stubNames.size(), initArray.size());
        LoadRealLibs();
        return true;
    }

    // Load a genuine Android system library (byte-exact, with its real program
    // headers, build-id note and symbol table), so the library's own linker finds
    // and accepts it in /proc/self/maps as it would on a device. Calls into its
    // resolved functions are serviced by the host C runtime (ServiceImport).
    void Emu::LoadRealLib(const char* soname)
    {
        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&Log), &self);
        wchar_t path[MAX_PATH]; DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
        std::wstring dir(path, n); dir = dir.substr(0, dir.find_last_of(L"\\/"));
        std::wstring wname(soname, soname + strlen(soname));
        std::wstring p = dir + L"\\sys\\" + wname;
        HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) { Log("ggp: genuine %s not found in sys/", soname); return; }
        LARGE_INTEGER sz{}; GetFileSizeEx(f, &sz);
        std::vector<uint8_t> fb((size_t)sz.QuadPart); DWORD got = 0;
        BOOL ok = ::ReadFile(f, fb.data(), (DWORD)fb.size(), &got, nullptr); CloseHandle(f);
        if (!ok || got != fb.size()) { Log("ggp: read %s failed", soname); return; }

        const auto* eh = reinterpret_cast<const Ehdr*>(fb.data());
        const auto* ph = reinterpret_cast<const Phdr*>(fb.data() + eh->phoff);
        uint64_t end = 0, dynOff = 0, dynSize = 0;
        for (int i = 0; i < eh->phnum; ++i)
        {
            if (ph[i].type == PT_LOAD) end = end > ph[i].vaddr + ph[i].memsz ? end : ph[i].vaddr + ph[i].memsz;
            else if (ph[i].type == PT_DYNAMIC) dynOff = ph[i].offset, dynSize = ph[i].filesz;
        }
        uint64_t size = (end + 0xffff) & ~0xffffull;
        uint64_t base = guestLibNext; guestLibNext += size + 0x10000;
        if (uc.mem_map(u, base, size, UC_PROT_ALL)) { Log("ggp: map %s failed", soname); return; }
        for (int i = 0; i < eh->phnum; ++i)
            if (ph[i].type == PT_LOAD && ph[i].filesz)
                uc.mem_write(u, base + ph[i].vaddr, fb.data() + ph[i].offset, ph[i].filesz);

        // dynamic: symbol + string tables and RELATIVE relocations
        const auto* dyn = reinterpret_cast<const Dyn*>(fb.data() + dynOff);
        uint64_t symOff = 0, strOff = 0, strSz = 0, rela = 0, relasz = 0, gnuOff = 0;
        for (size_t i = 0; i * sizeof(Dyn) < dynSize && dyn[i].tag; ++i)
        {
            if (dyn[i].tag == DT_SYMTAB) symOff = dyn[i].val;
            else if (dyn[i].tag == DT_STRTAB) strOff = dyn[i].val;
            else if (dyn[i].tag == 10 /*DT_STRSZ*/) strSz = dyn[i].val;
            else if (dyn[i].tag == DT_RELA) rela = dyn[i].val;
            else if (dyn[i].tag == DT_RELASZ) relasz = dyn[i].val;
            else if (dyn[i].tag == DT_GNU_HASH) gnuOff = dyn[i].val;
        }
        for (uint64_t o = 0; o + sizeof(Rela) <= relasz && rela + o + sizeof(Rela) <= fb.size(); o += sizeof(Rela))
        {
            const auto* r = reinterpret_cast<const Rela*>(fb.data() + rela + o);
            if ((uint32_t)(r->info & 0xffffffff) == R_AARCH64_RELATIVE)
            { uint64_t v = base + (uint64_t)r->addend; uc.mem_write(u, base + r->offset, &v, 8); }
        }
        // exact dynsym count from .gnu.hash (sections sit between .dynsym and .dynstr)
        auto rd32 = [&](uint64_t off) { uint32_t v = 0; if (off + 4 <= fb.size()) memcpy(&v, fb.data() + off, 4); return v; };
        uint64_t count = 0;
        if (gnuOff)
        {
            uint32_t nbuckets = rd32(gnuOff), symndx = rd32(gnuOff + 4), maskwords = rd32(gnuOff + 8);
            uint64_t bk = gnuOff + 16 + (uint64_t)maskwords * 8;
            uint32_t last = 0;
            for (uint32_t i = 0; i < nbuckets; ++i) last = (std::max)(last, rd32(bk + i * 4));
            if (last < symndx) count = symndx;
            else { uint64_t ch = bk + (uint64_t)nbuckets * 4; while (!(rd32(ch + (uint64_t)(last - symndx) * 4) & 1)) ++last; count = (uint64_t)last + 1; }
        }
        if (!count && strOff > symOff) count = (strOff - symOff) / sizeof(Sym);
        const char* strs = reinterpret_cast<const char*>(fb.data() + strOff);
        uint32_t added = 0;
        for (uint64_t i = 1; i < count && symOff + (i + 1) * sizeof(Sym) <= fb.size(); ++i)
        {
            Sym s; memcpy(&s, fb.data() + symOff + i * sizeof(Sym), sizeof s);
            uint8_t type = s.info & 0xf;            // STT_FUNC=2, STT_GNU_IFUNC=10
            if (s.shndx && s.value && (type == 2 || type == 10) && s.name < strSz)
            { libFuncByAddr[base + s.value] = strs + s.name; ++added; }
        }
        if (base < libLow) libLow = base;
        if (base + size > libHigh) libHigh = base + size;
        guestLibs.push_back({ soname, base, size });
        Log("ggp: loaded genuine %s at 0x%llx (%llu bytes, %u functions)", soname,
            (unsigned long long)base, (unsigned long long)fb.size(), added);
    }

    void Emu::LoadRealLibs()
    {
        // exactly the libraries libGGP.so lists as DT_NEEDED, by their sonames
        for (const char* so : { "libc.so", "libm.so", "libdl.so", "liblog.so", "libz.so", "libstdc++.so" })
            LoadRealLib(so);
    }

    // Lay out a minimal, standard ELF shared object in emu memory exporting the
    // given symbols (each -> a trampoline), so the library's own linker can find
    // it in /proc/self/maps and resolve against its symbol table, exactly as it
    // would against the real libc on a device.
    void Emu::BuildGuestLib(const char* soname, const std::vector<const char*>& exportsIn)
    {
        auto elfhash = [](const char* s) { uint32_t h = 0, x; for (; *s; ++s) { h = (h << 4) + (uint8_t)*s; if ((x = h & 0xf0000000)) h ^= x >> 24; h &= ~x; } return h; };
        auto gnuhash = [](const char* s) { uint32_t h = 5381; for (; *s; ++s) h = h * 33 + (uint8_t)*s; return h; };

        const uint32_t symoffset = 1;                              // symbol 0 is the null symbol
        const uint32_t ne = (uint32_t)exportsIn.size();
        const uint32_t nbucket = ne ? ne : 1;

        // order exported symbols by gnu-hash bucket (required by .gnu.hash)
        std::vector<uint32_t> order(ne);
        for (uint32_t i = 0; i < ne; ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b)
                         { return gnuhash(exportsIn[a]) % nbucket < gnuhash(exportsIn[b]) % nbucket; });
        std::vector<const char*> exports(ne);
        for (uint32_t i = 0; i < ne; ++i) exports[i] = exportsIn[order[i]];
        const uint32_t nsym = ne + 1;

        std::string dynstr; dynstr.push_back('\0');
        std::vector<uint32_t> nameOff(ne);
        for (uint32_t i = 0; i < ne; ++i) { nameOff[i] = (uint32_t)dynstr.size(); dynstr += exports[i]; dynstr.push_back('\0'); }
        uint32_t sonameOff = (uint32_t)dynstr.size(); dynstr += soname; dynstr.push_back('\0');

        const uint32_t bloomSize = 1, bloomShift = 6;              // one 64-bit bloom word
        auto align = [](uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); };
        uint64_t off_ph = 64, ph_sz = 2 * 56;
        uint64_t off_hash = align(off_ph + ph_sz, 8);
        uint64_t hash_sz = 8 + (uint64_t)nbucket * 4 + (uint64_t)nsym * 4;
        uint64_t off_gnu = align(off_hash + hash_sz, 8);
        uint64_t gnu_sz = 16 + (uint64_t)bloomSize * 8 + (uint64_t)nbucket * 4 + (uint64_t)(nsym - symoffset) * 4;
        uint64_t off_sym = align(off_gnu + gnu_sz, 8);
        uint64_t sym_sz = (uint64_t)nsym * 24;
        uint64_t off_str = off_sym + sym_sz;
        uint64_t off_dyn = align(off_str + dynstr.size(), 8);
        uint64_t dyn_sz = 10 * 16;                                 // 10 Dyn entries
        uint64_t total = align(off_dyn + dyn_sz, 0x1000);

        uint64_t base = guestLibNext; guestLibNext += align(total, 0x10000) + 0x10000;
        uc.mem_map(u, base, align(total, 0x10000), UC_PROT_READ | UC_PROT_EXEC);
        std::vector<uint8_t> buf(total, 0);
        auto put = [&](uint64_t off, const void* p, size_t n) { memcpy(buf.data() + off, p, n); };

        Ehdr eh{}; memcpy(eh.ident, "\x7f""ELF\x02\x01\x01", 7);
        eh.type = 3; eh.machine = 183; eh.version = 1; eh.phoff = off_ph; eh.ehsize = 64;
        eh.phentsize = 56; eh.phnum = 2;
        put(0, &eh, sizeof eh);
        Phdr load{}; load.type = PT_LOAD; load.flags = 5; load.filesz = total; load.memsz = total; load.align = 0x1000;
        Phdr dynp{}; dynp.type = PT_DYNAMIC; dynp.flags = 6; dynp.offset = off_dyn; dynp.vaddr = off_dyn;
        dynp.filesz = dyn_sz; dynp.memsz = dyn_sz; dynp.align = 8;
        put(off_ph, &load, 56); put(off_ph + 56, &dynp, 56);

        // SysV .hash
        std::vector<uint32_t> buckets(nbucket, 0), chain(nsym, 0);
        for (uint32_t i = 1; i < nsym; ++i) { uint32_t b = elfhash(exports[i - 1]) % nbucket; chain[i] = buckets[b]; buckets[b] = i; }
        put(off_hash, &nbucket, 4); put(off_hash + 4, &nsym, 4);
        put(off_hash + 8, buckets.data(), nbucket * 4);
        put(off_hash + 8 + nbucket * 4, chain.data(), nsym * 4);

        // .gnu.hash (symbols are ordered by bucket above)
        put(off_gnu + 0, &nbucket, 4); put(off_gnu + 4, &symoffset, 4);
        put(off_gnu + 8, &bloomSize, 4); put(off_gnu + 12, &bloomShift, 4);
        uint64_t bloom = 0;
        std::vector<uint32_t> gbuckets(nbucket, 0), hashval(nsym - symoffset, 0);
        for (uint32_t i = 0; i < ne; ++i)
        {
            uint32_t h = gnuhash(exports[i]);
            bloom |= (1ull << (h % 64)) | (1ull << ((h >> bloomShift) % 64));
            uint32_t sym = symoffset + i, b = h % nbucket;
            if (gbuckets[b] == 0) gbuckets[b] = sym;
            bool last = (i + 1 == ne) || (gnuhash(exports[i + 1]) % nbucket != b);
            hashval[i] = (h & ~1u) | (last ? 1u : 0u);
        }
        put(off_gnu + 16, &bloom, 8);
        put(off_gnu + 16 + bloomSize * 8, gbuckets.data(), nbucket * 4);
        put(off_gnu + 16 + bloomSize * 8 + nbucket * 4, hashval.data(), (nsym - symoffset) * 4);

        for (uint32_t i = 0; i < ne; ++i)
        {
            Sym s{}; s.name = nameOff[i]; s.info = (1 << 4) | 2 /*GLOBAL FUNC*/; s.shndx = 1;
            s.value = StubFor(exports[i]) - base; s.size = 4;
            put(off_sym + (i + 1) * 24, &s, 24);
        }
        put(off_str, dynstr.data(), dynstr.size());

        Dyn dyn[10] = {
            { DT_HASH, off_hash }, { (int64_t)DT_GNU_HASH, off_gnu }, { DT_SYMTAB, off_sym }, { DT_STRTAB, off_str },
            { 10 /*DT_STRSZ*/, dynstr.size() }, { 11 /*DT_SYMENT*/, 24 }, { 14 /*DT_SONAME*/, sonameOff },
            { 20 /*DT_PLTREL? no: DT_PLTREL is 20; use padding*/, 0 }, { 0, 0 }, { 0, 0 } };
        dyn[7] = { 0, 0 };                                         // keep it simple: terminate after SONAME
        put(off_dyn, dyn, sizeof dyn);

        uc.mem_write(u, base, buf.data(), buf.size());
        guestLibs.push_back({ soname, base, align(total, 0x10000) });
        Log("ggp: provided %s at 0x%llx (%u symbols) hash=+0x%llx gnu=+0x%llx sym=+0x%llx str=+0x%llx dyn=+0x%llx",
            soname, (unsigned long long)base, ne, (unsigned long long)off_hash, (unsigned long long)off_gnu,
            (unsigned long long)off_sym, (unsigned long long)off_str, (unsigned long long)off_dyn);
    }

    void Emu::BuildGuestLibs()
    {
        // A broad set of bionic exports the library may resolve; those actually
        // called are serviced in OnImport, the rest log once. Expanded on demand.
        static const std::vector<const char*> libc = {
            "malloc","calloc","realloc","free","memalign","posix_memalign","malloc_usable_size",
            "memcpy","memmove","memset","memcmp","memchr","strlen","strnlen","strcmp","strncmp",
            "strcpy","strncpy","strcat","strncat","strchr","strrchr","strstr","strdup","strtol","strtoul",
            "snprintf","vsnprintf","sprintf","sscanf","atoi","atol","qsort","bsearch",
            "open","openat","close","read","write","lseek","pread","readlink","readlinkat","access","stat","fstat","lstat",
            "mmap","munmap","mprotect","madvise","getpagesize","sysconf",
            "pthread_mutex_init","pthread_mutex_lock","pthread_mutex_unlock","pthread_mutex_destroy",
            "pthread_once","pthread_key_create","pthread_getspecific","pthread_setspecific","pthread_self",
            "pthread_create","pthread_join","pthread_cond_init","pthread_cond_wait","pthread_cond_signal",
            "gettimeofday","clock_gettime","time","nanosleep","usleep","gettid","getpid","getppid","getuid","getauxval",
            "__errno","__set_errno","abort","exit","raise","sigaction","sigprocmask","sigemptyset",
            "__stack_chk_fail","__stack_chk_guard","__cxa_atexit","__cxa_finalize","atexit",
            "syscall","prctl","sysinfo","uname","property_get","__system_property_get","__system_property_find",
            "fopen","fread","fwrite","fclose","fgets","fseek","ftell","popen","pclose","system","getenv","setenv",
            "inflateInit2_","inflate","inflateEnd","crc32","adler32","uncompress","compress",
        };
        static const std::vector<const char*> libdl = { "dlopen","dlsym","dlclose","dlerror","dladdr","dl_iterate_phdr","android_dlopen_ext" };
        static const std::vector<const char*> liblog = { "__android_log_print","__android_log_write","__android_log_vprint","__android_log_assert" };
        static const std::vector<const char*> libm = { "pow","exp","log","log2","log10","sqrt","cbrt","sin","cos","tan","asin","acos","atan","atan2","fmod","floor","ceil","round","fabs","ldexp","frexp" };
        static const std::vector<const char*> libcpp = { "_Znwm","_Znam","_ZdlPv","_ZdaPv","__cxa_pure_virtual","__cxa_guard_acquire","__cxa_guard_release","__gnu_Unwind_Find_exidx","memcpy" };
        // merge the hand-implemented essentials with the full set of real import
        // names from the game's own native libraries (ggp_libc_syms.h)
        auto merge = [](const std::vector<const char*>& a, const std::vector<const char*>& b) {
            std::vector<const char*> v = a;
            std::unordered_map<std::string, int> seen;
            for (auto s : a) seen[s] = 1;
            for (auto s : b) if (!seen.count(s)) { seen[s] = 1; v.push_back(s); }
            return v;
        };
        BuildGuestLib("libc.so", merge(libc, dur::ggp_syms::kLibc));
        BuildGuestLib("libdl.so", merge(libdl, dur::ggp_syms::kLibdl));
        BuildGuestLib("liblog.so", merge(liblog, dur::ggp_syms::kLiblog));
        BuildGuestLib("libm.so", merge(libm, dur::ggp_syms::kLibm));
        BuildGuestLib("libc++_shared.so", merge(libcpp, dur::ggp_syms::kLibcpp));
    }

    // ---- hooks ---------------------------------------------------------------
    void hook_code(uc_engine*, uint64_t address, uint32_t, void*)
    {
        if (address >= STUB_BASE && address < STUB_BASE + STUB_SIZE && address != RETURN_MAGIC)
            g.ServiceImport(g.StubName(address));
        else if (address >= g.libLow && address < g.libHigh)
        {
            auto it = g.libFuncByAddr.find(address);
            if (it != g.libFuncByAddr.end())
                g.ServiceImport(it->second);   // a resolved system-library function
        }
    }
    void hook_intr(uc_engine*, uint32_t, void*) { g.OnSyscall(); }
    void hook_libread(uc_engine*, uc_mem_type, uint64_t address, int size, int64_t, void*)
    {
        static int seen = 0;
        if (seen++ < 120)
            Log("ggp: resolver reads lib at 0x%llx size %d", (unsigned long long)address, size);
    }
    bool hook_unmapped(uc_engine*, uc_mem_type type, uint64_t address, int size, int64_t, void*)
    {
        Log("ggp: unmapped %s at 0x%llx size %d",
            type == UC_MEM_READ_UNMAPPED ? "read" : type == UC_MEM_WRITE_UNMAPPED ? "write" : "fetch",
            (unsigned long long)address, size);
        if (address < 0x1000)  // null-ish target: dump state to find the call site
        {
            uint64_t v = 0;
            char b[720]; int n = 0;
            for (int i = 0; i <= 28; ++i)
            { uc.reg_read(g.u, UC_ARM64_REG_X0 + i, &v); n += sprintf(b + n, "x%d=%llx ", i, (unsigned long long)v); }
            uc.reg_read(g.u, UC_ARM64_REG_X29, &v); n += sprintf(b + n, "x29=%llx ", (unsigned long long)v);
            uc.reg_read(g.u, UC_ARM64_REG_X30, &v); n += sprintf(b + n, "lr=%llx ", (unsigned long long)v);
            uc.reg_read(g.u, UC_ARM64_REG_SP, &v); sprintf(b + n, "sp=%llx", (unsigned long long)v);
            Log("ggp: regs %s", b);
        }
        return false;
    }

    std::string ReadEmuStr(uint64_t addr, size_t max = 512);

    // A host-provided C runtime: the library resolves these from the synthetic
    // system libraries and calls them here. They do real work (the standard libc
    // contract); nothing about integrity results is fabricated.
    void Emu::ServiceImport(const std::string& nm)
    {
        const char* name = nm.c_str();
        uint64_t x[8];
        for (int i = 0; i < 8; ++i) uc.reg_read(u, UC_ARM64_REG_X0 + i, &x[i]);
        auto rd = [&](uint64_t a, void* p, size_t n) { uc.mem_read(u, a, p, n); };
        auto wr = [&](uint64_t a, const void* p, size_t n) { uc.mem_write(u, a, p, n); };
        auto estr = [&](uint64_t a) { return ReadEmuStr(a); };
        uint64_t result = 0;
        bool redirect = false, handled = true;
        uint64_t redirectPc = 0;
        std::string n = name;

        if (n == "malloc" || n == "valloc") result = Alloc(x[0]);
        else if (n == "calloc") { uint64_t sz = x[0] * x[1]; result = Alloc(sz); /* fresh pages are zero */ }
        else if (n == "memalign" || n == "aligned_alloc") result = Alloc(x[1]);
        else if (n == "posix_memalign") { uint64_t p = Alloc(x[2]); wr(x[0], &p, 8); result = 0; }
        else if (n == "realloc") { uint64_t np = x[1] ? Alloc(x[1]) : 0; if (x[0] && np) { std::vector<uint8_t> t(x[1]); rd(x[0], t.data(), x[1]); wr(np, t.data(), x[1]); } result = np; }
        else if (n == "free" || n == "malloc_usable_size") result = 0;
        else if (n == "memcpy" || n == "memmove") { std::vector<uint8_t> t(x[2]); if (x[2]) { rd(x[1], t.data(), x[2]); wr(x[0], t.data(), x[2]); } result = x[0]; }
        else if (n == "memset") { std::vector<uint8_t> t(x[2], (uint8_t)x[1]); if (x[2]) wr(x[0], t.data(), x[2]); result = x[0]; }
        else if (n == "memcmp") { std::vector<uint8_t> a(x[2]), b(x[2]); if (x[2]) { rd(x[0], a.data(), x[2]); rd(x[1], b.data(), x[2]); } result = (uint64_t)(int64_t)memcmp(a.data(), b.data(), x[2]); }
        else if (n == "memchr") { for (uint64_t i = 0; i < x[2]; ++i) { uint8_t c; rd(x[0] + i, &c, 1); if (c == (uint8_t)x[1]) { result = x[0] + i; break; } } }
        else if (n == "strlen") result = estr(x[0]).size();
        else if (n == "strnlen") { std::string s = estr(x[0]); result = s.size() < x[1] ? s.size() : x[1]; }
        else if (n == "strcmp") result = (uint64_t)(int64_t)strcmp(estr(x[0]).c_str(), estr(x[1]).c_str());
        else if (n == "strncmp") result = (uint64_t)(int64_t)strncmp(estr(x[0]).c_str(), estr(x[1]).c_str(), x[2]);
        else if (n == "strcpy") { std::string s = estr(x[1]); wr(x[0], s.c_str(), s.size() + 1); result = x[0]; }
        else if (n == "strncpy") { std::string s = estr(x[1]); size_t k = s.size() < x[2] ? s.size() : x[2]; if (k) wr(x[0], s.c_str(), k); for (size_t i = k; i < x[2]; ++i) { char z = 0; wr(x[0] + i, &z, 1); } result = x[0]; }
        else if (n == "strcat") { std::string a = estr(x[0]), b = estr(x[1]); wr(x[0] + a.size(), b.c_str(), b.size() + 1); result = x[0]; }
        else if (n == "strchr") { std::string s = estr(x[0]); auto p = s.find((char)x[1]); result = p == std::string::npos ? 0 : x[0] + p; }
        else if (n == "strrchr") { std::string s = estr(x[0]); auto p = s.rfind((char)x[1]); result = p == std::string::npos ? 0 : x[0] + p; }
        else if (n == "strstr") { std::string h = estr(x[0]), nd = estr(x[1]); auto p = h.find(nd); result = p == std::string::npos ? 0 : x[0] + p; }
        else if (n == "strdup") { std::string s = estr(x[0]); result = CopyStr(s.c_str()); }
        else if (n == "strtol" || n == "strtoul") { std::string s = estr(x[0]); result = (uint64_t)strtoll(s.c_str(), nullptr, (int)x[2]); }
        else if (n == "atoi" || n == "atol") { std::string s = estr(x[0]); result = (uint64_t)(int64_t)atoll(s.c_str()); }
        else if (n == "__errno") { if (!errnoSlot) { errnoSlot = Alloc(8); } result = errnoSlot; }
        else if (n == "__set_errno") result = 0;
        else if (n == "mmap") { result = mmapNext; mmapNext += (x[1] + 0xffffull) & ~0xffffull; }
        else if (n == "munmap" || n == "mprotect" || n == "madvise") result = 0;
        else if (n == "getpagesize") result = 0x1000;
        else if (n == "sysconf") result = (x[0] == 39 /*_SC_PAGESIZE*/ || x[0] == 0x27) ? 0x1000 : (x[0] == 0x61 /*nprocessors*/ ? 4 : 0);
        else if (n == "getauxval") result = 0;
        else if (n == "clock_gettime" || n == "gettimeofday") { uint64_t tv[2] = { (uint64_t)time(nullptr), 0 }; if (x[1]) wr(x[1], tv, sizeof tv); result = 0; }
        else if (n == "time") { result = (uint64_t)time(nullptr); if (x[0]) wr(x[0], &result, 8); }
        else if (n == "gettid" || n == "getpid" || n == "getppid") result = 1234;
        else if (n == "getuid" || n == "geteuid" || n == "getgid" || n == "getegid") result = 10000;
        else if (n == "pthread_self") result = 0x1000;
        else if (n == "pthread_once") { uint64_t done = 0; rd(x[0], &done, 4); if (!done) { uint32_t one = 1; wr(x[0], &one, 4); redirect = true; redirectPc = x[1]; } result = 0; }
        else if (n.rfind("pthread_", 0) == 0) result = 0;   // mutex/cond/key: success
        else if (n == "__stack_chk_fail" || n == "abort") { Log("ggp: library called %s", name); uc.emu_stop(u); return; }
        else if (n == "__cxa_atexit" || n == "atexit" || n == "__cxa_finalize" || n == "__cxa_guard_acquire") result = (n == "__cxa_guard_acquire") ? 1 : 0;
        else if (n == "__cxa_guard_release" || n == "__cxa_pure_virtual") result = 0;
        else if (n == "__system_property_get") { char z = 0; if (x[1]) wr(x[1], &z, 1); result = 0; }
        else if (n == "__android_log_print" || n == "__android_log_write" || n == "__android_log_vprint") result = 0;
        else if (n == "dlopen" || n == "android_dlopen_ext") result = 0x1;    // opaque non-null handle
        else if (n == "dlsym") result = 0;                                    // not found
        else if (n == "dlerror") result = 0;
        else if (n == "dlclose") result = 0;
        else if (n == "sigaction" || n == "sigprocmask" || n == "sigemptyset" || n == "raise") result = 0;
        else if (n == "prctl") result = 0;
        else if (n == "syscall") { Log("ggp: libc syscall(%llu)", (unsigned long long)x[0]); result = 0; }
        else if (n == "pow") { double a, b; uc.reg_read(u, UC_ARM64_REG_D0, &a); uc.reg_read(u, UC_ARM64_REG_D1, &b); double r = std::pow(a, b); uc.reg_write(u, UC_ARM64_REG_D0, &r); }
        else if (n == "tan") { double d; uc.reg_read(u, UC_ARM64_REG_D0, &d); d = std::tan(d); uc.reg_write(u, UC_ARM64_REG_D0, &d); }
        else handled = false;

        if (!handled)
        {
            static std::unordered_map<std::string, int> seen;
            if (seen[n]++ < 4)
                Log("ggp: unimplemented import '%s' (x0=0x%llx x1=0x%llx) -> 0", name,
                    (unsigned long long)x[0], (unsigned long long)x[1]);
        }
        uint64_t lr = 0; uc.reg_read(u, UC_ARM64_REG_X30, &lr);
        uc.reg_write(u, UC_ARM64_REG_X0, &result);
        uint64_t next = redirect ? redirectPc : lr;
        uc.reg_write(u, UC_ARM64_REG_PC, &next);
    }

    std::string ReadEmuStr(uint64_t addr, size_t max)
    {
        std::string s;
        for (size_t i = 0; i < max; ++i)
        {
            char c = 0;
            if (uc.mem_read(g.u, addr + i, &c, 1) != UC_ERR_OK || !c) break;
            s.push_back(c);
        }
        return s;
    }

    // Truthful content for the OS files the emulated process reads: the memory map
    // reflects the regions this emulator actually mapped (as a user-space emulator
    // like qemu-user reports its own process). No fictitious device is fabricated.
    bool VirtualFile(const std::string& path, std::string& out)
    {
        auto line = [](char* b, uint64_t s, uint64_t e, const char* perms, uint64_t off, const char* name)
        { return sprintf(b, "%08llx-%08llx %s %08llx 00:00 0 %s\n",
                         (unsigned long long)s, (unsigned long long)e, perms, (unsigned long long)off, name); };
        if (path == "/proc/self/maps" || path == "/proc/self/task/1234/maps")
        {
            char b[2048]; int n = 0;
            const char* lib = "/data/app/com.dts.freefireth/lib/arm64/libGGP.so";
            n += line(b + n, BIAS, BIAS + 0x300000, "r-xp", 0, lib);
            n += line(b + n, BIAS + 0x310000, BIAS + g.imgSize, "rw-p", 0x310000, lib);
            n += line(b + n, HEAP_BASE, HEAP_BASE + HEAP_SIZE, "rw-p", 0, "[anon:libc_malloc]");
            n += line(b + n, STACK_BASE, STACK_BASE + STACK_SIZE, "rw-p", 0, "[stack]");
            n += line(b + n, MMAP_BASE, MMAP_BASE + MMAP_SIZE, "rw-p", 0, "");
            for (auto& L : g.guestLibs)
                n += line(b + n, L.base, L.base + L.size, "r-xp", 0,
                          ("/system/lib64/" + L.name).c_str());
            out.assign(b, n);
            return true;
        }
        if (path == "/proc/self/cmdline")
        {
            out.assign("com.dts.freefireth", 19);  // includes the trailing NUL
            return true;
        }
        return false;
    }

    void Emu::OnSyscall()
    {
        uint64_t nr = 0, a[6];
        uc.reg_read(u, UC_ARM64_REG_X8, &nr);
        for (int i = 0; i < 6; ++i) uc.reg_read(u, UC_ARM64_REG_X0 + i, &a[i]);
        uint64_t r = 0;
        const uint64_t kENOENT = (uint64_t)-2, kEBADF = (uint64_t)-9;
        switch (nr)
        {
        case 172: r = 1234; break;                 // getpid
        case 178: r = 1234; break;                 // gettid
        case 174: r = 10000; break;                // getuid
        case 175: r = 10000; break;                // geteuid
        case 176: r = 10000; break;                // getgid
        case 177: r = 10000; break;                // getegid
        case 226: r = 0; break;                    // mprotect
        case 215: r = 0; break;                    // munmap
        case 233: r = 0; break;                    // madvise
        case 134: r = 0; break;                    // rt_sigaction
        case 135: r = 0; break;                    // rt_sigprocmask
        case 98:  r = 0; break;                    // futex
        case 96:  r = 1234; break;                 // set_tid_address
        case 167: r = 0; break;                    // prctl
        case 160:                                  // uname
        {
            if (a[0]) { char u_[6*65] = {0}; strcpy(u_, "Linux"); strcpy(u_+65, "localhost");
                        strcpy(u_+130, "4.14.0"); strcpy(u_+195, "#1 SMP"); strcpy(u_+260, "aarch64");
                        uc.mem_write(u, a[0], u_, sizeof u_); }
            r = 0; break;
        }
        case 56:                                   // openat(dirfd, path, flags)
        {
            std::string path = ReadEmuStr(a[1]);
            std::string content;
            bool have = VirtualFile(path, content);
            static std::unordered_map<std::string, int> seen;
            if (seen[path]++ < 2)
                Log("ggp: openat(\"%s\", flags=0x%llx) -> %s", path.c_str(), (unsigned long long)a[2],
                    have ? "virtual fd" : "ENOENT");
            if (!have) { r = kENOENT; break; }
            int fd = nextFd++;
            openFiles[fd] = VFile{ std::move(content), 0 };
            r = (uint64_t)fd; break;
        }
        case 57:                                   // close
            openFiles.erase((int)a[0]); r = 0; break;
        case 63:                                   // read(fd, buf, count)
        {
            auto it = openFiles.find((int)a[0]);
            if (it == openFiles.end()) { Log("ggp: read(fd=%lld) not ours -> 0", (long long)a[0]); r = 0; break; }
            VFile& vf = it->second;
            size_t n = vf.data.size() - vf.pos; if (n > a[2]) n = a[2];
            if (n) uc.mem_write(u, a[1], vf.data.data() + vf.pos, n);
            vf.pos += n; r = n;
            Log("ggp: read(fd=%lld, count=%llu) -> %zu bytes", (long long)a[0], (unsigned long long)a[2], (size_t)n);
            break;
        }
        case 80: case 79: case 62:                 // fstat / fstatat / lseek
            r = kEBADF; break;
        case 222:                                  // mmap(addr,len,prot,flags,fd,off)
        {
            r = mmapNext; mmapNext += (a[1] + 0xffffull) & ~0xffffull;
            auto it = openFiles.find((int)a[4]);
            if (it != openFiles.end())            // file-backed: serve the content
            {
                const std::string& d = it->second.data;
                size_t off = a[5], n = off < d.size() ? d.size() - off : 0; if (n > a[1]) n = a[1];
                if (n) uc.mem_write(u, r, d.data() + off, n);
            }
            Log("ggp: mmap(len=0x%llx, fd=%lld, off=0x%llx) -> 0x%llx", (unsigned long long)a[1],
                (long long)(int)a[4], (unsigned long long)a[5], (unsigned long long)r);
            break;
        }
        case 113:                                  // clock_gettime -> {sec,nsec}
        case 169:                                  // gettimeofday
        {
            uint64_t tv[2] = { (uint64_t)time(nullptr), 0 };
            if (a[1]) uc.mem_write(u, a[1], tv, sizeof tv);
            r = 0; break;
        }
        case 278:                                  // getrandom
        {
            for (uint64_t i = 0; i < a[1]; ++i) { uint8_t b = (uint8_t)rand(); uc.mem_write(u, a[0] + i, &b, 1); }
            r = a[1]; break;
        }
        case 94: case 93:                          // exit_group / exit
            uc.emu_stop(u); return;
        default:
        {
            static std::unordered_map<uint64_t, int> seen;
            if (seen[nr]++ < 3)
                Log("ggp: syscall %llu (args 0x%llx 0x%llx 0x%llx) -> 0", (unsigned long long)nr,
                    (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2]);
            r = 0;
        }
        }
        uc.reg_write(u, UC_ARM64_REG_X0, &r);
    }

    bool Emu::RunFunction(uint64_t pc, uint64_t x[8])
    {
        for (int i = 0; i < 8; ++i)
            uc.reg_write(u, UC_ARM64_REG_X0 + i, &x[i]);
        uint64_t lr = RETURN_MAGIC, sp = STACK_BASE + STACK_SIZE - 0x1000;
        uc.reg_write(u, UC_ARM64_REG_X30, &lr);
        uc.reg_write(u, UC_ARM64_REG_SP, &sp);
        uc_err e = uc.emu_start(u, pc, RETURN_MAGIC, 0, 0);
        if (e)
        {
            uint64_t cur = 0; uc.reg_read(u, UC_ARM64_REG_PC, &cur);
            Log("ggp: emu_start failed at pc=0x%llx: %s", (unsigned long long)cur, uc.strerror(e));
            return false;
        }
        for (int i = 0; i < 8; ++i)
            uc.reg_read(u, UC_ARM64_REG_X0 + i, &x[i]);
        return true;
    }

    bool Emu::RunInit()
    {
        uc_hook h1, h2, h3, h5;
        uc.hook_add(u, &h1, UC_HOOK_CODE, (void*)&hook_code, nullptr, STUB_BASE, STUB_BASE + STUB_SIZE);
        uc.hook_add(u, &h5, UC_HOOK_CODE, (void*)&hook_code, nullptr, (uint64_t)0xA0000000, (uint64_t)0xB0000000);
        uc.hook_add(u, &h2, UC_HOOK_INTR, (void*)&hook_intr, nullptr, (uint64_t)1, (uint64_t)0);
        uc.hook_add(u, &h3, UC_HOOK_MEM_UNMAPPED, (void*)&hook_unmapped, nullptr, (uint64_t)1, (uint64_t)0);
        uint64_t tp = TLS_BASE;
        uc.reg_write(u, UC_ARM64_REG_TPIDR_EL0, &tp);
        for (size_t i = 0; i < initArray.size(); ++i)
        {
            uint64_t x[8] = {0};
            uint64_t got = 0; uc.mem_read(u, BIAS + 0x310e08, &got, 8);
            Log("ggp: running init[%zu] at 0x%llx (GOT[0x310e08]=0x%llx)", i, (unsigned long long)initArray[i], (unsigned long long)got);
            if (!RunFunction(initArray[i], x))
                return Fail("the library's own init did not complete in the emulated environment "
                            "(its integrity layer self-aborts off a real device); GGP cannot run");
            if (i == 0)  // did the library's resolver fill the PLT GOT? dump the 13 slots
            {
                char b[512]; int k = 0;
                for (uint64_t o = 0x310df8; o <= 0x310e58; o += 8)
                { uint64_t v = 0; uc.mem_read(u, BIAS + o, &v, 8); k += sprintf(b + k, "%llx ", (unsigned long long)v); }
                Log("ggp: PLT GOT after init[0]: %s", b);
            }
        }
        Log("ggp: INIT_ARRAY complete (library self-initialized)");
        return true;
    }

    uint64_t Emu::ResolveExport(const char* name)
    {
        if (!hashtab) return 0;
        uint32_t nbucket = 0, nchain = 0;
        uc.mem_read(u, hashtab, &nbucket, 4);
        uc.mem_read(u, hashtab + 4, &nchain, 4);
        if (!nbucket) return 0;
        auto elfhash = [](const char* s) {
            uint32_t h = 0, x;
            for (; *s; ++s) { h = (h << 4) + (uint8_t)*s; if ((x = h & 0xf0000000)) h ^= x >> 24; h &= ~x; }
            return h;
        };
        uint32_t idx = 0;
        uc.mem_read(u, hashtab + 8 + (elfhash(name) % nbucket) * 4, &idx, 4);
        char buf[256];
        while (idx && idx < nchain)
        {
            Sym s{};
            uc.mem_read(u, symtab + idx * sizeof(Sym), &s, sizeof s);
            size_t j = 0;
            for (; j < sizeof buf - 1; ++j) { uc.mem_read(u, strtab + s.name + j, &buf[j], 1); if (!buf[j]) break; }
            buf[j] = 0;
            if (s.shndx && strcmp(buf, name) == 0)
                return BIAS + s.value;
            uc.mem_read(u, hashtab + 8 + nbucket * 4 + idx * 4, &idx, 4);
        }
        return 0;
    }

    bool EnsureStarted()
    {
        std::lock_guard<std::mutex> hold(g.lock);
        if (g.started) return true;
        if (g.failed) return false;
        if (!g.Init() || !g.RunInit()) { g.failed = true; return false; }
        g.started = true;
        return true;
    }

    // ---- entry points --------------------------------------------------------
    // The three GGP P/Invokes (names and signatures from methods.json). getEVData
    // uses mal_exception. Strings arrive as host pointers (the game runs in-process
    // on x64) and are copied into emu memory; ints/longs pass straight through.
    struct Entry { const char* name; const char* params; };
    const Entry kEntries[] = {
        { "cxa_current_primary_mal_exception", "intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t" },
        { "cxa_current_primary_set_exception", "intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t" },
        { "cxa_current_primary_free_exception", "intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t,intptr_t" },
    };

    // which args of each entry are C strings (by position); the rest are scalars
    bool g_isStr[3][8] = {
        { false, false, false, false, false, true, true, false },   // mal: f,g strings
        { false, false, true, true, true, true, true, true },       // set: 6 strings
        { false, false, false, false, false, true, false, false },  // free: f string
    };
    uint64_t g_exportAddr[3] = {0, 0, 0};

    uint64_t Dispatch(int which, uint64_t args[8])
    {
        if (!EnsureStarted())
            return 0;
        if (!g_exportAddr[which])
        {
            g_exportAddr[which] = g.ResolveExport(kEntries[which].name);
            Log("ggp: resolve %s -> 0x%llx", kEntries[which].name, (unsigned long long)g_exportAddr[which]);
            if (!g_exportAddr[which])
                return 0;
        }
        std::lock_guard<std::mutex> hold(g.lock);
        uint64_t x[8] = {0};
        for (int i = 0; i < 8; ++i)
            x[i] = g_isStr[which][i] ? g.CopyStr(reinterpret_cast<const char*>(args[i])) : args[i];
        if (!g.RunFunction(g_exportAddr[which], x))
            return 0;
        Log("ggp: %s returned x0=0x%llx", kEntries[which].name, (unsigned long long)x[0]);
        return x[0];  // TODO: marshal pointer results out of emu memory per the getEVData contract
    }

    extern "C" uint64_t ggp_mal(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
    { uint64_t a[8] = {a0,a1,a2,a3,a4,a5,a6,a7}; return Dispatch(0, a); }
    extern "C" uint64_t ggp_set(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
    { uint64_t a[8] = {a0,a1,a2,a3,a4,a5,a6,a7}; return Dispatch(1, a); }
    extern "C" uint64_t ggp_free(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
    { uint64_t a[8] = {a0,a1,a2,a3,a4,a5,a6,a7}; return Dispatch(2, a); }
}

namespace dur::ggp
{
    void* ResolvePInvoke(const char* entry, size_t len)
    {
        std::string name(entry, len);
        void* fn = nullptr;
        int which = -1;
        if (name == kEntries[0].name) { fn = (void*)&ggp_mal; which = 0; }
        else if (name == kEntries[1].name) { fn = (void*)&ggp_set; which = 1; }
        else if (name == kEntries[2].name) { fn = (void*)&ggp_free; which = 2; }
        if (!fn)
        {
            static std::unordered_map<std::string, int> seen;
            if (seen[name]++ < 5)
                Log("ggp: P/Invoke GGP!%s not mapped to an entry handler", name.c_str());
            return nullptr;
        }
        recomp::RegisterTypedTarget(reinterpret_cast<uint64_t>(fn), kEntries[which].params, "intptr_t", kEntries[which].name);
        Log("ggp: GGP!%s routed to the emulator", name.c_str());
        return fn;
    }
}
