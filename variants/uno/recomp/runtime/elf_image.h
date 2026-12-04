#pragma once

// Loads the game's ARM64 Android shared object (libil2cpp.so) as data: its
// PT_LOAD segments are copied into one host allocation and its relocations
// applied against that base. The ARM64 code is never executed; translated
// functions and the native libil2cpp read the image (metadata registration,
// constants, static storage) through these host addresses.
//
// Equivalent of GoSRecomp's MachOImage for ELF.

#include <cstdint>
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
        };

        struct Section
        {
            uint64_t start = 0, end = 0;
        };

        ~ElfImage();

        bool Load(const std::wstring& path);

        // Applies every relocation. Symbols the image defines bind to their
        // image address. Undefined ones ask resolve(symbol, isFunction); a
        // function it returns 0 for binds to its PLT entry in the image (so a
        // call through the pointer reaches the runtime's import handlers by
        // that address), data gets a distinct zeroed block. Returns the
        // imports resolve() did not answer.
        std::vector<Import> ApplyRelocations(const std::function<uint64_t(const std::string&, bool)>& resolve);

        uint64_t PltEntry(const std::string& symbol) const;  // image offset, or 0
        uint64_t Symbol(const std::string& symbol) const;    // defined symbol's image offset, or 0
        Section GetSection(const std::string& name) const;
        const std::unordered_map<uint64_t, std::string>& PltNames() const { return m_pltNames; }

        uint64_t Base() const { return reinterpret_cast<uint64_t>(m_memory); }
        uint64_t Size() const { return m_size; }
        const std::string& GetError() const { return m_error; }
        size_t RelativeCount() const { return m_relativeCount; }

    private:
        bool Fail(std::string message);

        uint8_t* m_memory = nullptr;
        uint64_t m_size = 0;
        std::vector<uint8_t> m_file;
        std::unordered_map<std::string, uint64_t> m_plt;
        std::unordered_map<uint64_t, std::string> m_pltNames;
        std::unordered_map<std::string, uint64_t> m_defined;
        std::unordered_map<std::string, Section> m_sections;
        size_t m_relativeCount = 0;
        std::string m_error;
    };
}
