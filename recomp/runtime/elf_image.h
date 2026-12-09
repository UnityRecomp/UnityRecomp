#pragma once

// Loads the game's ARM64 Android shared object (libil2cpp.so) as data: its
// PT_LOAD segments are copied into one host allocation and its relocations
// applied against that base. The ARM64 code is never executed; translated
// functions and the native libil2cpp read the image (metadata registration,
// constants, static storage) through these host addresses.
//
// Equivalent of GoSRecomp's MachOImage for ELF.

#include <cstdint>
#include <array>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace recomp
{
    class ElfImage
    {
    public:
        // A relocation against a symbol the image does not define.
        struct Import
        {
            uint64_t slot;  // image offset of the pointer
            std::string symbol;
            int64_t addend;
            bool function;
            bool weak;
        };

        struct Section
        {
            uint64_t start = 0, end = 0;
        };

        ~ElfImage();

        bool Load(const std::wstring& path);
        using Sha256 = std::array<uint8_t, 32>;
        bool LoadPlanned(const std::wstring& path, const Sha256& digest);

        // Applies every relocation. Symbols the image defines bind to their
        // image address. Undefined ones ask resolve(symbol, isFunction); a
        // function it returns 0 for can use its guest PLT entry. Unresolved
        // data is left null. Returns imports still needing runtime bindings.
        std::vector<Import> ApplyRelocations(const std::function<uint64_t(const std::string&, bool)>& resolve);
        using IndexedResolver = std::function<uint64_t(uint32_t, const std::string&, bool)>;
        using TlsDescriptor = std::array<uint64_t, 2>;
        using TlsResolver = std::function<TlsDescriptor(uint64_t, uint32_t, int64_t)>;
        using StaticTlsResolver = std::function<uint64_t(uint32_t, uint64_t, uint32_t, int64_t)>;
        // The indexed resolver receives the exact dynsym index, including version identity.
        std::vector<Import> ApplyPlannedRelocations(const IndexedResolver& resolve, const TlsResolver& tls,
                                                     const StaticTlsResolver& staticTls = {});

        uint64_t PltEntry(const std::string& symbol) const;  // image offset, or 0
        uint64_t PltTarget(uint64_t entry) const; // relocated address, or 0
        std::vector<uint64_t> Lifecycle(bool initialize) const;
        uint64_t Symbol(const std::string& symbol) const;    // defined symbol's image offset, or 0
        Section GetSection(const std::string& name) const;
        const std::unordered_map<uint64_t, std::string>& PltNames() const { return m_pltNames; }
        const std::vector<std::string>& Dependencies() const { return m_dependencies; }
        struct TlsTemplate { uint64_t address, fileSize, memorySize, alignment; };
        TlsTemplate GetTlsTemplate() const;
        bool IsPie() const;
        bool ContainsLoadAddress(uint64_t address) const;
        const void* ProgramHeaders() const { return m_programHeaders.data(); }
        uint16_t ProgramHeaderCount() const { return m_programHeaderCount; }
        struct AddressSymbol { const char* name; uint64_t address; };
        AddressSymbol FindAddressSymbol(uint64_t address) const;

        uint64_t Base() const { return reinterpret_cast<uint64_t>(m_memory); }
        uint64_t Size() const { return m_size; }
        const std::string& GetError() const { return m_error; }
        size_t RelativeCount() const { return m_relativeCount; }

    private:
        struct Rela
        {
            uint64_t offset, info;
            int64_t addend;
        };

        bool Fail(std::string message);
        bool MapElfFile(const std::wstring&, const Sha256* digest);
        std::vector<Import> Relocate(const IndexedResolver&, const TlsResolver&, const StaticTlsResolver&, bool planned);

        uint8_t* m_memory = nullptr;
        uint64_t m_size = 0;
        std::vector<uint8_t> m_packedRelas;  // normalized Rela records
        std::unordered_map<std::string, uint64_t> m_plt;
        std::unordered_map<uint64_t, std::string> m_pltNames;
        std::unordered_map<uint64_t, uint64_t> m_pltSlots;  // PLT stub -> GOT slot it loads
        std::unordered_map<std::string, uint64_t> m_defined;
        std::unordered_map<std::string, Section> m_sections;
        std::vector<std::string> m_dependencies;
        std::vector<Section> m_loadRanges;
        std::vector<uint64_t> m_programHeaders;
        uint16_t m_programHeaderCount = 0;
        size_t m_relativeCount = 0;
        std::string m_error;
    };
}
