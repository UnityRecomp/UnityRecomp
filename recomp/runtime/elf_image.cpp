#include "elf_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

namespace recomp
{
    namespace
    {
        struct Ehdr
        {
            uint8_t ident[16];
            uint16_t type, machine;
            uint32_t version;
            uint64_t entry, phoff, shoff;
            uint32_t flags;
            uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
        };
        struct Phdr
        {
            uint32_t type, flags;
            uint64_t offset, vaddr, paddr, filesz, memsz, align;
        };
        struct Shdr
        {
            uint32_t name, type;
            uint64_t flags, addr, offset, size;
            uint32_t link, info;
            uint64_t addralign, entsize;
        };
        struct Dyn
        {
            int64_t tag;
            uint64_t val;
        };
        struct Sym
        {
            uint32_t name;
            uint8_t info, other;
            uint16_t shndx;
            uint64_t value, size;
        };
        constexpr uint32_t PT_LOAD = 1, PT_DYNAMIC = 2, PT_TLS = 7;
        constexpr int64_t DT_NULL = 0, DT_NEEDED = 1, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5,
                          DT_SYMTAB = 6, DT_RELA = 7, DT_RELASZ = 8, DT_RELAENT = 9, DT_STRSZ = 10,
                          DT_SYMENT = 11, DT_INIT = 12, DT_FINI = 13, DT_PLTREL = 20, DT_JMPREL = 23,
                          DT_INIT_ARRAY = 25, DT_FINI_ARRAY = 26, DT_INIT_ARRAYSZ = 27, DT_FINI_ARRAYSZ = 28;
        constexpr uint32_t R_AARCH64_ABS64 = 257, R_AARCH64_GLOB_DAT = 1025, R_AARCH64_JUMP_SLOT = 1026,
                           R_AARCH64_RELATIVE = 1027, R_AARCH64_DTPMOD64 = 1028, R_AARCH64_DTPREL64 = 1029,
                           R_AARCH64_TPREL64 = 1030, R_AARCH64_TLSDESC = 1031;
        constexpr uint8_t STT_FUNC = 2;
        constexpr uint16_t SHN_ABS = 0xfff1;
        constexpr uint8_t STB_WEAK = 2;
        constexpr int64_t DT_ANDROID_RELA = 0x60000011, DT_ANDROID_RELASZ = 0x60000012;
        constexpr int64_t DT_FLAGS_1 = 0x6ffffffb;
        constexpr uint64_t DF_1_PIE = 0x08000000;

        bool HasDigest(const std::vector<uint8_t>& file, const ElfImage::Sha256& expected)
        {
            BCRYPT_ALG_HANDLE algorithm = nullptr;
            if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
                return false;
            BCRYPT_HASH_HANDLE hash = nullptr;
            NTSTATUS status = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
            for (size_t offset = 0; status >= 0 && offset < file.size();)
            {
                const auto count = static_cast<ULONG>(std::min<size_t>(file.size() - offset, 1u << 30));
                status = BCryptHashData(hash, const_cast<uint8_t*>(file.data() + offset), count, 0);
                offset += count;
            }
            ElfImage::Sha256 actual{};
            if (status >= 0)
                status = BCryptFinishHash(hash, actual.data(), static_cast<ULONG>(actual.size()), 0);
            if (hash)
                BCryptDestroyHash(hash);
            BCryptCloseAlgorithmProvider(algorithm, 0);
            return status >= 0 && actual == expected;
        }

        bool ReadSignedLeb(const uint8_t*& cursor, const uint8_t* end, int64_t& value)
        {
            uint64_t bits = 0;
            for (unsigned shift = 0; cursor != end && shift < 64; shift += 7)
            {
                const unsigned byte = *cursor++;
                const unsigned payload = byte & 0x7f;
                if (shift == 63 && (byte & 0x80 || (payload != 0 && payload != 0x7f)))
                    return false;
                bits |= uint64_t(payload) << shift;
                if (byte & 0x80)
                    continue;
                if ((byte & 0x40) && shift < 63)
                    bits |= UINT64_MAX << (shift + 7);
                std::memcpy(&value, &bits, sizeof value);
                return true;
            }
            return false;
        }

        bool AddSigned(int64_t& value, int64_t delta)
        {
            if ((delta > 0 && value > INT64_MAX - delta) || (delta < 0 && value < INT64_MIN - delta))
                return false;
            value += delta;
            return true;
        }

        // APS2 stores runs of relocations as signed LEB128 deltas.
        template <typename Emit>
        bool DecodePackedRela(const uint8_t* cursor, uint64_t size, uint64_t maxEntries, Emit emit)
        {
            if (size < 4 || std::memcmp(cursor, "APS2", 4) != 0)
                return false;
            const uint8_t* end = cursor + size;
            cursor += 4;
            auto read = [&](int64_t& n) { return ReadSignedLeb(cursor, end, n); };
            constexpr int64_t SharedInfo = 1, SharedOffset = 2, SharedAddend = 4, HasAddend = 8;
            int64_t remaining, offset, info = 0, addend = 0;
            if (!read(remaining) || remaining < 0 || uint64_t(remaining) > maxEntries ||
                !read(offset) || offset < 0)
                return false;
            while (remaining)
            {
                int64_t count, flags, offsetDelta = 0, addendDelta = 0;
                if (!read(count) || count <= 0 || count > remaining ||
                    !read(flags) || flags < 0 || flags > 15 ||
                    ((flags & SharedAddend) && !(flags & HasAddend)))
                    return false;
                if ((flags & SharedOffset) && !read(offsetDelta))
                    return false;
                if ((flags & SharedInfo) && !read(info))
                    return false;
                if (flags & SharedAddend)
                {
                    if (!read(addendDelta) || !AddSigned(addend, addendDelta))
                        return false;
                }
                else if (!(flags & HasAddend))
                    addend = 0;

                for (int64_t i = 0; i < count; ++i)
                {
                    if ((!(flags & SharedOffset) && !read(offsetDelta)) ||
                        !AddSigned(offset, offsetDelta) || offset < 0 ||
                        (!(flags & SharedInfo) && !read(info)))
                        return false;
                    if ((flags & HasAddend) && !(flags & SharedAddend) &&
                        (!read(addendDelta) || !AddSigned(addend, addendDelta)))
                        return false;
                    if (!emit(uint64_t(offset), uint64_t(info), addend))
                        return false;
                }
                remaining -= count;
            }
            return std::all_of(cursor, end, [](uint8_t byte) { return byte == 0; });
        }

        bool Contains(uint64_t size, uint64_t offset, uint64_t length)
        {
            return offset <= size && length <= size - offset;
        }

        bool ValidString(const char* strings, uint64_t size, uint64_t offset)
        {
            return offset < size && std::memchr(strings + offset, 0, size_t(size - offset));
        }
    }

    ElfImage::~ElfImage()
    {
        if (m_memory && m_sections.count("$planned"))
            VirtualFree(m_memory, 0, MEM_RELEASE);
        // The image stays mapped for the life of the process: translated code
        // and libil2cpp keep pointers into legacy single-image mappings.
    }

    bool ElfImage::Fail(std::string message)
    {
        m_error = std::move(message);
        return false;
    }

    bool ElfImage::Load(const std::wstring& path)
    {
        return MapElfFile(path, nullptr);
    }

    bool ElfImage::LoadPlanned(const std::wstring& path, const Sha256& digest)
    {
        return MapElfFile(path, &digest);
    }

    bool ElfImage::MapElfFile(const std::wstring& path, const Sha256* digest)
    {
        const bool allowTlsDesc = digest != nullptr;
        if (m_memory)
            return Fail("image is already loaded");
        m_error.clear();
        m_sections.clear();
        m_dependencies.clear();
        m_loadRanges.clear();
        m_programHeaders.clear();
        m_programHeaderCount = 0;
        std::vector<uint8_t> file;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return Fail("cannot open the image file");
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(h, &size) || size.QuadPart < static_cast<LONGLONG>(sizeof(Ehdr)) ||
            uint64_t(size.QuadPart) > file.max_size())
        {
            CloseHandle(h);
            return Fail("invalid image file size");
        }
        try
        {
            file.resize(size_t(size.QuadPart));
        }
        catch (const std::bad_alloc&)
        {
            CloseHandle(h);
            return Fail("cannot allocate the image file buffer");
        }
        DWORD got = 0;
        bool ok = true;
        for (size_t done = 0; done < file.size() && ok;)
        {
            DWORD chunk = DWORD(std::min<size_t>(file.size() - done, 1u << 30));
            ok = ReadFile(h, file.data() + done, chunk, &got, nullptr) && got == chunk;
            done += got;
        }
        CloseHandle(h);
        if (!ok)
            return Fail("cannot read the image file");
        if (digest && !HasDigest(file, *digest))
            return Fail("ELF SHA-256 differs from plan");

        Ehdr eh;
        memcpy(&eh, file.data(), sizeof eh);
        if (memcmp(eh.ident, "\x7f" "ELF", 4) != 0 || eh.ident[4] != 2 ||
            eh.ident[5] != 1 || eh.ident[6] != 1 || eh.version != 1 || eh.machine != 183)
            return Fail("not an ELF64 AArch64 image");
        if (eh.ehsize != sizeof(Ehdr) || eh.phentsize != sizeof(Phdr) || !eh.phnum ||
            !Contains(file.size(), eh.phoff, sizeof(Phdr) * eh.phnum))
            return Fail("invalid program header table");

        std::vector<Phdr> ph(eh.phnum);
        memcpy(ph.data(), file.data() + eh.phoff, sizeof(Phdr) * eh.phnum);
        uint64_t end = 0;
        const Phdr* dynamic = nullptr;
        const Phdr* tls = nullptr;
        for (auto& p : ph)
        {
            if (p.type == PT_LOAD)
            {
                if (p.filesz > p.memsz || !Contains(file.size(), p.offset, p.filesz) ||
                    !Contains(UINT64_MAX - 0xffff, p.vaddr, p.memsz) ||
                    (p.align > 1 && ((p.align & (p.align - 1)) || (p.vaddr - p.offset) % p.align)))
                    return Fail("invalid PT_LOAD range or alignment");
                end = std::max(end, p.vaddr + p.memsz);
            }
            if (p.type == PT_DYNAMIC)
            {
                if (dynamic)
                    return Fail("multiple PT_DYNAMIC segments");
                dynamic = &p;
            }
            if (allowTlsDesc && p.type == PT_TLS)
            {
                if (tls)
                    return Fail("multiple PT_TLS segments");
                tls = &p;
            }
        }
        auto mapped = [&](uint64_t address, uint64_t length, bool fileBacked)
        {
            return std::any_of(ph.begin(), ph.end(), [&](const Phdr& p)
            {
                return p.type == PT_LOAD && address >= p.vaddr &&
                       Contains(fileBacked ? p.filesz : p.memsz, address - p.vaddr, length);
            });
        };
        if (!end || !dynamic || dynamic->vaddr % alignof(Dyn) || dynamic->filesz < sizeof(Dyn) ||
            dynamic->filesz % sizeof(Dyn) || !mapped(dynamic->vaddr, dynamic->filesz, true))
            return Fail("invalid or absent PT_DYNAMIC");
        if (tls && (tls->filesz > tls->memsz ||
                    (tls->align && (tls->align & (tls->align - 1))) ||
                    !mapped(tls->vaddr, tls->filesz, true) ||
                    !mapped(tls->vaddr, tls->memsz, false)))
            return Fail("invalid PT_TLS template");
        const uint64_t imageSize = (end + 0xFFFF) & ~uint64_t(0xFFFF);
        auto release = [](uint8_t* ptr) { VirtualFree(ptr, 0, MEM_RELEASE); };
        std::unique_ptr<uint8_t, decltype(release)> allocation(
            static_cast<uint8_t*>(VirtualAlloc(nullptr, imageSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)), release);
        uint8_t* memory = allocation.get();
        if (!memory)
            return Fail("cannot allocate the image");
        for (auto& p : ph)
            if (p.type == PT_LOAD)
                memcpy(memory + p.vaddr, file.data() + p.offset, size_t(p.filesz));

        // sections (for the PLT layout and diagnostics)
        if (eh.shoff && eh.shnum)
        {
            if (eh.shentsize != sizeof(Shdr) || eh.shstrndx >= eh.shnum ||
                !Contains(file.size(), eh.shoff, sizeof(Shdr) * eh.shnum))
                return Fail("invalid section header table");
            std::vector<Shdr> sh(eh.shnum);
            memcpy(sh.data(), file.data() + eh.shoff, sizeof(Shdr) * eh.shnum);
            const auto& namesSection = sh[eh.shstrndx];
            if (namesSection.type != 3 || !Contains(file.size(), namesSection.offset, namesSection.size))
                return Fail("invalid section names table");
            const char* names = reinterpret_cast<const char*>(file.data() + namesSection.offset);
            for (auto& s : sh)
                if (s.addr)
                {
                    if (!ValidString(names, namesSection.size, s.name) || !Contains(UINT64_MAX, s.addr, s.size))
                        return Fail("invalid section range or name");
                    m_sections[names + s.name] = { s.addr, s.addr + s.size };
                }
        }

        uint64_t symtab = 0, strtab = 0, rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0;
        uint64_t strsz = 0, syment = 0, relaent = 0, pltrel = 0, hash = 0;
        uint64_t init = 0, fini = 0, initArray = 0, finiArray = 0, initSize = 0, finiSize = 0;
        uint64_t flags1 = 0;
        uint64_t packed = 0, packedSize = 0;
        std::vector<uint64_t> dependencies;
        const auto* d = reinterpret_cast<const Dyn*>(memory + dynamic->vaddr);
        const auto* dynamicEnd = d + dynamic->filesz / sizeof(Dyn);
        for (; d != dynamicEnd && d->tag != DT_NULL; ++d)
        {
            switch (d->tag)
            {
            case DT_SYMTAB: symtab = d->val; break;
            case DT_STRTAB: strtab = d->val; break;
            case DT_RELA: rela = d->val; break;
            case DT_RELASZ: relasz = d->val; break;
            case DT_JMPREL: jmprel = d->val; break;
            case DT_PLTRELSZ: pltrelsz = d->val; break;
            case DT_STRSZ: strsz = d->val; break;
            case DT_SYMENT: syment = d->val; break;
            case DT_RELAENT: relaent = d->val; break;
            case DT_PLTREL: pltrel = d->val; break;
            case DT_HASH: hash = d->val; break;
            case DT_INIT: init = d->val; break;
            case DT_FINI: fini = d->val; break;
            case DT_INIT_ARRAY: initArray = d->val; break;
            case DT_FINI_ARRAY: finiArray = d->val; break;
            case DT_INIT_ARRAYSZ: initSize = d->val; break;
            case DT_FINI_ARRAYSZ: finiSize = d->val; break;
            case DT_FLAGS_1: flags1 = d->val; break;
            case DT_NEEDED: dependencies.push_back(d->val); break;
            case DT_ANDROID_RELA: packed = d->val; break;
            case DT_ANDROID_RELASZ: packedSize = d->val; break;
            case 17: case 18: case 35: case 36: case 37:  // REL and RELR
            case 0x6000000f: case 0x60000010:
            case 0x6fffe000: case 0x6fffe001: case 0x6fffe003:
                return Fail("unsupported dynamic relocation table tag " + std::to_string(d->tag));
            }
        }
        if (d == dynamicEnd)
            return Fail("unterminated PT_DYNAMIC");
        if (!symtab || !strtab || !strsz || syment != sizeof(Sym) || symtab % alignof(Sym) ||
            !mapped(strtab, strsz, true))
            return Fail("invalid dynamic symbol or string table");

        // Defined dynamic symbols. The table has no count; it ends where the
        // string table begins (they are adjacent in lld output).
        uint64_t nsyms = 0;
        auto dynsym = m_sections.find(".dynsym");  // exact count when sections exist
        if (dynsym != m_sections.end() && dynsym->second.start == symtab)
        {
            if ((dynsym->second.end - dynsym->second.start) % sizeof(Sym))
                return Fail("invalid .dynsym entry count");
            nsyms = (dynsym->second.end - dynsym->second.start) / sizeof(Sym);
        }
        else if (hash && mapped(hash, 8, true))
        {
            uint32_t count;
            memcpy(&count, memory + hash + 4, sizeof count);  // DT_HASH nchain
            nsyms = count;
        }
        else if (strtab > symtab)
            nsyms = (strtab - symtab) / sizeof(Sym);  // legacy layout with adjacent tables
        if (!nsyms || nsyms > UINT64_MAX / sizeof(Sym) || !mapped(symtab, nsyms * sizeof(Sym), true))
            return Fail("dynamic symbol table outside a file-backed segment");
        const Sym* syms = reinterpret_cast<const Sym*>(memory + symtab);
        const char* str = reinterpret_cast<const char*>(memory + strtab);
        for (uint64_t i = 0; i < nsyms; i++)
            if (!ValidString(str, strsz, syms[i].name))
                return Fail("dynamic symbol has an invalid name");
        for (auto name : dependencies)
        {
            if (!ValidString(str, strsz, name) || !str[name])
                return Fail("DT_NEEDED has an invalid name");
            m_dependencies.emplace_back(str + name);
        }

        if (((relasz || packedSize) && relaent != sizeof(Rela)) || (pltrelsz && pltrel != DT_RELA))
            return Fail("invalid RELA entry format");
        if ((packed == 0) != (packedSize == 0) || (packedSize && !mapped(packed, packedSize, true)))
            return Fail("invalid Android packed RELA range");
        auto validArray = [&](uint64_t address, uint64_t size)
        {
            return !size || (address && !(address % 8) && !(size % 8) && mapped(address, size, true));
        };
        if (allowTlsDesc && ((!validArray(initArray, initSize) || !validArray(finiArray, finiSize)) ||
            (init && (init % 4 || !mapped(init, 4, true))) || (fini && (fini % 4 || !mapped(fini, 4, true)))))
            return Fail("invalid ELF lifecycle entry");
        auto validateRela = [&](const Rela& entry, bool pltTable)
        {
            const auto type = uint32_t(entry.info);
            const bool tlsReloc = type >= R_AARCH64_DTPMOD64 && type <= R_AARCH64_TLSDESC;
            // some linkers resolve calls to local functions at link time and leave
            // R_AARCH64_RELATIVE in .rela.plt (Unity 2018 libil2cpp): same meaning there
            if (pltTable && type != R_AARCH64_JUMP_SLOT && type != R_AARCH64_RELATIVE)
                return Fail("unsupported relocation in PLT: " + std::to_string(type));
            if (type == 0)
                return true;
            if (type != R_AARCH64_ABS64 && type != R_AARCH64_GLOB_DAT &&
                type != R_AARCH64_JUMP_SLOT && type != R_AARCH64_RELATIVE &&
                !(allowTlsDesc && tlsReloc))
                return Fail("unsupported AArch64 relocation: " + std::to_string(type));
            const uint64_t width = type == R_AARCH64_TLSDESC ? 16 : 8;
            if (!mapped(entry.offset, width, false))
                return Fail("relocation target outside PT_LOAD");
            const auto symbolIndex = uint32_t(entry.info >> 32);
            if (symbolIndex >= nsyms)
                return Fail("relocation symbol index outside .dynsym");
            const auto& symbol = syms[symbolIndex];
            if (type == R_AARCH64_RELATIVE && symbolIndex)
                return Fail("relative relocation has a symbol index");
            if (tlsReloc && symbolIndex && (symbol.info & 0xf) != 6)
                return Fail("TLS relocation references a non-TLS symbol");
            if (!tlsReloc && symbol.shndx && symbol.shndx != SHN_ABS &&
                !mapped(symbol.value, symbol.size, false))
                return Fail("relocation references a symbol outside PT_LOAD");
            auto overlaps = [&](uint64_t begin, uint64_t size)
            {
                return size && entry.offset < begin + size && begin < entry.offset + width;
            };
            if (overlaps(symtab, nsyms * sizeof(Sym)) || overlaps(strtab, strsz) ||
                overlaps(rela, relasz) || overlaps(jmprel, pltrelsz))
                return Fail("relocation target overlaps linker tables");
            return true;
        };
        auto validateRelas = [&](uint64_t start, uint64_t length, bool pltTable)
        {
            if (!length)
                return true;
            if (!start || start % alignof(Rela) || length % sizeof(Rela) || !mapped(start, length, true))
                return Fail("invalid relocation table range");
            const auto* entries = reinterpret_cast<const Rela*>(memory + start);
            for (uint64_t i = 0; i < length / sizeof(Rela); ++i)
                if (!validateRela(entries[i], pltTable))
                    return false;
            return true;
        };
        if (!validateRelas(rela, relasz, false) || !validateRelas(jmprel, pltrelsz, true))
            return false;
        std::vector<Rela> decoded;
        if (packedSize && !DecodePackedRela(memory + packed, packedSize, imageSize / sizeof(uint64_t),
            [&](uint64_t offset, uint64_t info, int64_t addend)
            {
                Rela entry{offset, info, addend};
                if (!validateRela(entry, false))
                    return false;
                decoded.push_back(entry);
                return true;
            }))
        {
            if (m_error.empty())
                return Fail("invalid Android APS2 relocation encoding");
            return false;
        }
        auto plt = m_sections.find(".plt");
        if (plt != m_sections.end() && pltrelsz &&
            (!mapped(plt->second.start, plt->second.end - plt->second.start, true) ||
             plt->second.end - plt->second.start < 32))
            return Fail("invalid AArch64 PLT range");
        for (uint64_t i = 1; i < nsyms; i++)
            if (syms[i].shndx != 0 && syms[i].value)
                m_defined[str + syms[i].name] = syms[i].value;

        // PLT: lld emits a 32-byte header and 16-byte stubs (ADRP x16; LDR x17,
        // [x16, #off]; ADD; BR x17). Stub i usually serves .rela.plt entry i, but
        // not always (Unity 2018 libil2cpp: RELATIVE entries, JUMP_SLOTs outside
        // .got.plt without a stub), so each stub is matched by the GOT slot it
        // loads (tools/elf_plt.py does the same); the index is the fallback.
        if (plt != m_sections.end() && pltrelsz)
        {
            const Rela* r = reinterpret_cast<const Rela*>(memory + jmprel);
            const size_t relCount = pltrelsz / sizeof(Rela);
            std::unordered_map<uint64_t, size_t> bySlot;
            auto nameOf = [&](size_t i)
            {
                if (uint32_t(r[i].info) == R_AARCH64_RELATIVE)  // no symbol: named by its target
                {
                    char buf[48];
                    snprintf(buf, sizeof buf, "$relative:0x%llx", static_cast<unsigned long long>(r[i].addend));
                    return std::string(buf);
                }
                return std::string(str + syms[r[i].info >> 32].name);
            };
            for (size_t i = 0; i < relCount; i++)
                bySlot[r[i].offset] = i;
            const size_t stubs = (plt->second.end - plt->second.start - 32) / 16;
            for (size_t i = 0; i < stubs; i++)
            {
                const uint64_t entry = plt->second.start + 32 + 16 * i;
                uint32_t adrp, ldr;
                memcpy(&adrp, memory + entry, 4);
                memcpy(&ldr, memory + entry + 4, 4);
                size_t index = SIZE_MAX;
                if ((adrp & 0x9F000000u) == 0x90000000u && (ldr & 0xFFC00000u) == 0xF9400000u)
                {
                    int64_t imm = int64_t(((adrp >> 29) & 3) | (((adrp >> 5) & 0x7FFFF) << 2));
                    if (imm & (int64_t(1) << 20))
                        imm -= int64_t(1) << 21;
                    const uint64_t slot = (entry & ~uint64_t(0xFFF)) + uint64_t(imm << 12) + ((ldr >> 10) & 0xFFF) * 8;
                    auto it = bySlot.find(slot);
                    if (it != bySlot.end())
                        index = it->second;
                }
                if (index == SIZE_MAX && i < relCount)
                    index = i;
                if (index == SIZE_MAX)
                    continue;
                const std::string name = nameOf(index);
                m_plt[name] = entry;
                m_pltNames[entry] = name;
                m_pltSlots[entry] = r[index].offset;
            }
        }

        // keep the relocation ranges for ApplyRelocations
        m_sections["$rela"] = { rela, rela + relasz };
        m_sections["$jmprel"] = { jmprel, jmprel + pltrelsz };
        m_sections["$symtab"] = { symtab, strtab };
        if (allowTlsDesc)
        {
            m_sections["$planned"] = {};
            m_sections["$flags1"] = {flags1, 0};
            m_sections["$init"] = {init, fini};
            m_sections["$initArray"] = {initArray, initSize};
            m_sections["$finiArray"] = {finiArray, finiSize};
        }
        if (tls)
        {
            m_sections["$tls"] = { tls->vaddr, tls->filesz };
            m_sections["$tlsLayout"] = { tls->memsz, tls->align ? tls->align : 1 };
        }
        m_packedRelas.resize(decoded.size() * sizeof(Rela));
        if (!decoded.empty())
            std::memcpy(m_packedRelas.data(), decoded.data(), m_packedRelas.size());
        if (allowTlsDesc)
        {
            static_assert(sizeof(Phdr) == 56);
            m_programHeaders.resize(sizeof(Phdr) * ph.size() / sizeof(uint64_t));
            std::memcpy(m_programHeaders.data(), ph.data(), sizeof(Phdr) * ph.size());
            m_programHeaderCount = eh.phnum;
        }
        for (const auto& program : ph)
            if (program.type == PT_LOAD && program.memsz)
                m_loadRanges.push_back({program.vaddr, program.vaddr + program.memsz});
        m_sections["$symbolCount"] = {nsyms, 0};
        m_size = imageSize;
        m_memory = allocation.release();
        return true;
    }

    bool ElfImage::ContainsLoadAddress(uint64_t address) const
    {
        const auto offset = address - Base();
        return m_memory && std::any_of(m_loadRanges.begin(), m_loadRanges.end(), [offset](const Section& range)
        {
            return offset >= range.start && offset < range.end;
        });
    }

    ElfImage::AddressSymbol ElfImage::FindAddressSymbol(uint64_t address) const
    {
        if (!ContainsLoadAddress(address))
            return {};
        const auto tables = GetSection("$symtab");
        const auto* symbols = reinterpret_cast<const Sym*>(m_memory + tables.start);
        const auto* strings = reinterpret_cast<const char*>(m_memory + tables.end);
        const auto offset = address - Base();
        const Sym* best = nullptr;
        for (size_t i = 1; i < GetSection("$symbolCount").start; ++i)
        {
            const auto& symbol = symbols[i];
            const auto binding = symbol.info >> 4, visibility = symbol.other & 3, type = symbol.info & 15;
            if (!symbol.name || symbol.shndx == 0 || symbol.shndx >= 0xff00 ||
                (binding != 1 && binding != STB_WEAK) || (visibility != 0 && visibility != 3) ||
                (type != 1 && type != STT_FUNC) || symbol.value > offset ||
                (symbol.size ? offset - symbol.value >= symbol.size : offset != symbol.value))
                continue;
            if (!best || symbol.value > best->value)
                best = &symbol;
        }
        return best ? AddressSymbol{strings + best->name, Base() + best->value} : AddressSymbol{};
    }

    std::vector<ElfImage::Import> ElfImage::ApplyRelocations(const std::function<uint64_t(const std::string&, bool)>& resolve)
    {
        if (m_sections.count("$planned"))
            throw std::logic_error("A planned ELF needs indexed relocation resolvers");
        return Relocate([&](uint32_t, const std::string& name, bool function)
        {
            return resolve ? resolve(name, function) : 0;
        }, {}, {}, false);
    }

    std::vector<ElfImage::Import> ElfImage::ApplyPlannedRelocations(const IndexedResolver& resolve,
                                                                   const TlsResolver& tls,
                                                                   const StaticTlsResolver& staticTls)
    {
        if (!m_sections.count("$planned") || !resolve || !tls)
            throw std::invalid_argument("An opted-in ELF and both relocation resolvers are required");
        return Relocate(resolve, tls, staticTls, true);
    }

    std::vector<ElfImage::Import> ElfImage::Relocate(const IndexedResolver& resolve, const TlsResolver& tls,
                                                    const StaticTlsResolver& staticTls, bool planned)
    {
        std::vector<Import> unresolved;
        if (!m_memory)
            return unresolved;
        m_relativeCount = 0;
        const uint64_t base = Base();
        const Sym* syms = reinterpret_cast<const Sym*>(m_memory + m_sections["$symtab"].start);
        const char* str = reinterpret_cast<const char*>(m_memory + m_sections["$symtab"].end);
        std::unordered_map<uint32_t, uint64_t> cache;

        auto bind = [&](uint64_t slot, uint32_t symIndex, int64_t addend, bool jumpSlot)
        {
            if (!symIndex)
            {
                memcpy(m_memory + slot, &addend, sizeof addend);
                return;
            }
            const Sym& s = syms[symIndex];
            std::string name = str + s.name;
            uint64_t value;
            if (s.shndx != 0)
            {
                value = s.shndx == SHN_ABS ? s.value : base + s.value;
            }
            else
            {
                bool function = jumpSlot || (s.info & 0xF) == STT_FUNC || PltEntry(name);
                auto it = cache.find(symIndex);
                if (it != cache.end())
                {
                    value = it->second;
                }
                else
                {
                    value = resolve(symIndex, name, function);
                    if (!value)
                    {
                        unresolved.push_back({ slot, name, addend, function, (s.info >> 4) == STB_WEAK });
                        if (!planned && function)
                            if (uint64_t plt = PltEntry(name))
                                value = base + plt;
                    }
                    cache[symIndex] = value;
                }
            }
            uint64_t v = value ? value + uint64_t(addend) : 0;
            memcpy(m_memory + slot, &v, 8);
        };

        auto apply = [&](const Rela& entry)
        {
            uint32_t type = uint32_t(entry.info);
            uint32_t sym = uint32_t(entry.info >> 32);
            uint64_t slot = entry.offset;
            switch (type)
            {
            case 0:
                break;
            case R_AARCH64_RELATIVE:
            {
                uint64_t v = base + uint64_t(entry.addend);
                memcpy(m_memory + slot, &v, 8);
                m_relativeCount++;
                break;
            }
            case R_AARCH64_ABS64:
            case R_AARCH64_GLOB_DAT:
                bind(slot, sym, entry.addend, false);
                break;
            case R_AARCH64_JUMP_SLOT:
                bind(slot, sym, 0, true);
                break;
            case R_AARCH64_DTPMOD64:
            case R_AARCH64_DTPREL64:
            case R_AARCH64_TPREL64:
            {
                if (!staticTls)
                    throw std::runtime_error("Missing ELF TLS relocation resolver");
                const uint64_t value = staticTls(type, slot, sym, entry.addend);
                memcpy(m_memory + slot, &value, sizeof value);
                break;
            }
            case R_AARCH64_TLSDESC:
            {
                const auto descriptor = tls(slot, sym, entry.addend);
                memcpy(m_memory + slot, descriptor.data(), sizeof descriptor);
                break;
            }
            }
        };
        for (size_t offset = 0; offset < m_packedRelas.size(); offset += sizeof(Rela))
        {
            Rela entry;
            std::memcpy(&entry, m_packedRelas.data() + offset, sizeof entry);
            apply(entry);
        }
        for (const char* range : { "$rela", "$jmprel" })
        {
            Section r = m_sections[range];
            const Rela* rel = reinterpret_cast<const Rela*>(m_memory + r.start);
            for (size_t i = 0; i < (r.end - r.start) / sizeof(Rela); i++)
                apply(rel[i]);
        }
        return unresolved;
    }

    uint64_t ElfImage::PltEntry(const std::string& symbol) const
    {
        auto it = m_plt.find(symbol);
        return it == m_plt.end() ? 0 : it->second;
    }

    uint64_t ElfImage::PltTarget(uint64_t entry) const
    {
        if (!m_pltNames.count(entry))
            return 0;
        uint64_t target;
        memcpy(&target, m_memory + m_pltSlots.at(entry), sizeof target);
        return target;
    }

    std::vector<uint64_t> ElfImage::Lifecycle(bool initialize) const
    {
        const auto initFini = GetSection("$init");
        const auto array = GetSection(initialize ? "$initArray" : "$finiArray");
        std::vector<uint64_t> entries;
        if (initialize && initFini.start)
            entries.push_back(Base() + initFini.start);
        for (uint64_t i = 0; i < array.end; i += 8)
        {
            const auto offset = initialize ? i : array.end - 8 - i;
            uint64_t target;
            memcpy(&target, m_memory + array.start + offset, sizeof target);
            if (target && target != UINT64_MAX)
                entries.push_back(target);
        }
        if (!initialize && initFini.end)
            entries.push_back(Base() + initFini.end);
        return entries;
    }

    ElfImage::TlsTemplate ElfImage::GetTlsTemplate() const
    {
        const auto data = GetSection("$tls");
        const auto layout = GetSection("$tlsLayout");
        return {data.start, data.end, layout.start, layout.end};
    }

    bool ElfImage::IsPie() const
    {
        return (GetSection("$flags1").start & DF_1_PIE) != 0;
    }

    uint64_t ElfImage::Symbol(const std::string& symbol) const
    {
        auto it = m_defined.find(symbol);
        return it == m_defined.end() ? 0 : it->second;
    }

    ElfImage::Section ElfImage::GetSection(const std::string& name) const
    {
        auto it = m_sections.find(name);
        return it == m_sections.end() ? Section{} : it->second;
    }
}
