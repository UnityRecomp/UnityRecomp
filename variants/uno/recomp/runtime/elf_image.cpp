#include "elf_image.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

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
        struct Rela
        {
            uint64_t offset, info;
            int64_t addend;
        };

        constexpr uint32_t PT_LOAD = 1, PT_DYNAMIC = 2;
        constexpr int64_t DT_NULL = 0, DT_PLTRELSZ = 2, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7,
                          DT_RELASZ = 8, DT_JMPREL = 23;
        constexpr uint32_t R_AARCH64_ABS64 = 257, R_AARCH64_GLOB_DAT = 1025, R_AARCH64_JUMP_SLOT = 1026,
                           R_AARCH64_RELATIVE = 1027;
        constexpr uint8_t STT_FUNC = 2;
    }

    ElfImage::~ElfImage()
    {
        // The image stays mapped for the life of the process: translated code
        // and libil2cpp keep pointers into it.
    }

    bool ElfImage::Fail(std::string message)
    {
        m_error = std::move(message);
        return false;
    }

    bool ElfImage::Load(const std::wstring& path)
    {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return Fail("cannot open the image file");
        LARGE_INTEGER size{};
        GetFileSizeEx(h, &size);
        m_file.resize(size_t(size.QuadPart));
        DWORD got = 0;
        bool ok = true;
        for (size_t done = 0; done < m_file.size() && ok;)
        {
            DWORD chunk = DWORD(std::min<size_t>(m_file.size() - done, 1u << 30));
            ok = ReadFile(h, m_file.data() + done, chunk, &got, nullptr) && got == chunk;
            done += got;
        }
        CloseHandle(h);
        if (!ok)
            return Fail("cannot read the image file");

        if (m_file.size() < sizeof(Ehdr))
            return Fail("file too small");
        Ehdr eh;
        memcpy(&eh, m_file.data(), sizeof eh);
        if (memcmp(eh.ident, "\x7f" "ELF", 4) != 0 || eh.ident[4] != 2 || eh.machine != 183)
            return Fail("not an ELF64 AArch64 image");

        std::vector<Phdr> ph(eh.phnum);
        memcpy(ph.data(), m_file.data() + eh.phoff, sizeof(Phdr) * eh.phnum);
        uint64_t end = 0;
        const Phdr* dynamic = nullptr;
        for (auto& p : ph)
        {
            if (p.type == PT_LOAD)
                end = std::max(end, p.vaddr + p.memsz);
            if (p.type == PT_DYNAMIC)
                dynamic = &p;
        }
        m_size = (end + 0xFFFF) & ~uint64_t(0xFFFF);
        m_memory = static_cast<uint8_t*>(VirtualAlloc(nullptr, m_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!m_memory)
            return Fail("cannot allocate the image");
        for (auto& p : ph)
            if (p.type == PT_LOAD)
                memcpy(m_memory + p.vaddr, m_file.data() + p.offset, size_t(p.filesz));

        // sections (for the PLT layout and diagnostics)
        if (eh.shoff && eh.shnum)
        {
            std::vector<Shdr> sh(eh.shnum);
            memcpy(sh.data(), m_file.data() + eh.shoff, sizeof(Shdr) * eh.shnum);
            const char* names = reinterpret_cast<const char*>(m_file.data() + sh[eh.shstrndx].offset);
            for (auto& s : sh)
                if (s.addr)
                    m_sections[names + s.name] = { s.addr, s.addr + s.size };
        }

        if (!dynamic)
            return Fail("no PT_DYNAMIC");
        uint64_t symtab = 0, strtab = 0, rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0;
        for (const Dyn* d = reinterpret_cast<const Dyn*>(m_memory + dynamic->vaddr); d->tag != DT_NULL; d++)
        {
            switch (d->tag)
            {
            case DT_SYMTAB: symtab = d->val; break;
            case DT_STRTAB: strtab = d->val; break;
            case DT_RELA: rela = d->val; break;
            case DT_RELASZ: relasz = d->val; break;
            case DT_JMPREL: jmprel = d->val; break;
            case DT_PLTRELSZ: pltrelsz = d->val; break;
            }
        }
        if (!symtab || !strtab)
            return Fail("no dynamic symbol table");

        // Defined dynamic symbols. The table has no count; it ends where the
        // string table begins (they are adjacent in lld output).
        const Sym* syms = reinterpret_cast<const Sym*>(m_memory + symtab);
        size_t nsyms = strtab > symtab ? (strtab - symtab) / sizeof(Sym) : 0;
        auto dynsym = m_sections.find(".dynsym");  // exact count when sections exist
        if (dynsym != m_sections.end() && dynsym->second.start == symtab)
            nsyms = (dynsym->second.end - dynsym->second.start) / sizeof(Sym);
        const char* str = reinterpret_cast<const char*>(m_memory + strtab);
        for (size_t i = 1; i < nsyms; i++)
            if (syms[i].shndx != 0 && syms[i].value)
                m_defined[str + syms[i].name] = syms[i].value;

        // PLT: lld emits a 32-byte header and 16-byte entries in .rela.plt order.
        auto plt = m_sections.find(".plt");
        if (plt != m_sections.end() && jmprel)
        {
            const Rela* r = reinterpret_cast<const Rela*>(m_memory + jmprel);
            for (size_t i = 0; i < pltrelsz / sizeof(Rela); i++)
            {
                std::string name = str + syms[r[i].info >> 32].name;
                uint64_t entry = plt->second.start + 32 + 16 * i;
                m_plt[name] = entry;
                m_pltNames[entry] = name;
            }
        }

        // keep the relocation ranges for ApplyRelocations
        m_sections["$rela"] = { rela, rela + relasz };
        m_sections["$jmprel"] = { jmprel, jmprel + pltrelsz };
        m_sections["$symtab"] = { symtab, strtab };
        return true;
    }

    std::vector<ElfImage::Import> ElfImage::ApplyRelocations(const std::function<uint64_t(const std::string&, bool)>& resolve)
    {
        std::vector<Import> unresolved;
        const uint64_t base = Base();
        const Sym* syms = reinterpret_cast<const Sym*>(m_memory + m_sections["$symtab"].start);
        const char* str = reinterpret_cast<const char*>(m_memory + m_sections["$symtab"].end);
        std::unordered_map<std::string, uint64_t> cache;

        auto bind = [&](uint64_t slot, uint32_t symIndex, int64_t addend, bool jumpSlot)
        {
            const Sym& s = syms[symIndex];
            std::string name = str + s.name;
            uint64_t value;
            if (s.shndx != 0)
            {
                value = base + s.value;
            }
            else
            {
                bool function = jumpSlot || (s.info & 0xF) == STT_FUNC || PltEntry(name);
                auto it = cache.find(name);
                if (it != cache.end())
                {
                    value = it->second;
                }
                else
                {
                    value = resolve ? resolve(name, function) : 0;
                    if (!value)
                    {
                        unresolved.push_back({ slot, name, addend, function });
                        if (uint64_t plt = PltEntry(name))
                        {
                            value = base + plt;
                        }
                        else
                        {
                            // distinct zeroed storage, so two unknown data
                            // symbols never alias each other
                            value = reinterpret_cast<uint64_t>(calloc(1, 256));
                        }
                    }
                    cache[name] = value;
                }
            }
            uint64_t v = value + uint64_t(addend);
            memcpy(m_memory + slot, &v, 8);
        };

        for (const char* range : { "$rela", "$jmprel" })
        {
            Section r = m_sections[range];
            const Rela* rel = reinterpret_cast<const Rela*>(m_memory + r.start);
            for (size_t i = 0; i < (r.end - r.start) / sizeof(Rela); i++)
            {
                uint32_t type = uint32_t(rel[i].info);
                uint32_t sym = uint32_t(rel[i].info >> 32);
                uint64_t slot = rel[i].offset;
                if (slot + 8 > m_size)
                    continue;
                switch (type)
                {
                case R_AARCH64_RELATIVE:
                {
                    uint64_t v = base + uint64_t(rel[i].addend);
                    memcpy(m_memory + slot, &v, 8);
                    m_relativeCount++;
                    break;
                }
                case R_AARCH64_ABS64:
                case R_AARCH64_GLOB_DAT:
                    bind(slot, sym, rel[i].addend, false);
                    break;
                case R_AARCH64_JUMP_SLOT:
                    bind(slot, sym, 0, true);
                    break;
                default:
                    fprintf(stderr, "recomp: unsupported relocation type %u at 0x%llx\n", type,
                            static_cast<unsigned long long>(slot));
                }
            }
        }
        return unresolved;
    }

    uint64_t ElfImage::PltEntry(const std::string& symbol) const
    {
        auto it = m_plt.find(symbol);
        return it == m_plt.end() ? 0 : it->second;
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
