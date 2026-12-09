#pragma once

#include "elf_image.h"
#include "guest_module_tls.h"

#include <memory>
#include <mutex>

namespace recomp
{
    struct Ctx;
    struct FunctionEntry;

    struct ElfModulePlan
    {
        struct Import
        {
            uint32_t index;
            std::string name;
            size_t provider; // Zero means undefined weak, otherwise 1-based module index.
            uint64_t value, size;
            bool absolute;
        };
        struct Descriptor
        {
            uint64_t slot;
            uint32_t symbol;
            int64_t addend;
            size_t provider;
            uint64_t offset;
            uint32_t type = 1031;
        };
        struct Export
        {
            std::string name, version;
            uint64_t address;
            bool defaultVersion;
        };

        std::wstring path;
        ElfImage::Sha256 sha256;
        std::vector<std::string> dependencies;
        std::vector<Import> imports;
        std::vector<Descriptor> descriptors;
        std::vector<uint8_t> tlsInitial;
        size_t tlsSize, tlsAlignment;
        std::vector<size_t> dependencyModules; // 1-based indices in DT_NEEDED order.
        std::vector<Export> functions;
        std::vector<Export> objects;
        size_t localExecOffset = 0; // Explicit TP offset from the linked executable.
    };

    // All modules are explicit and immutable after construction. Callers keep
    // the link set alive until the translated work and its threads finish.
    class ElfPlannedLink
    {
    public:
        struct Borrowed { const ElfPlannedLink* owner = nullptr; size_t module = 0; };
        explicit ElfPlannedLink(std::vector<ElfModulePlan> plan, std::vector<Borrowed> borrowed = {});
        const ElfImage& Image(size_t index) const;
        const ElfModulePlan& Module(size_t index) const { return m_plan.at(index); }
        bool IsBorrowed(size_t index) const { return m_borrowed.at(index).owner != nullptr; }

    private:
        struct TlsTarget { size_t module; uint64_t offset; };
        const std::vector<ElfModulePlan> m_plan;
        std::vector<Borrowed> m_borrowed;
        std::vector<std::unique_ptr<ElfImage>> m_images;
        std::vector<TlsTarget> m_targets;
        std::unordered_map<uint64_t, size_t> m_slots;
        std::vector<size_t> m_tlsOffsets, m_tlsModules;
        size_t m_tlsSize, m_tlsAlignment;
        friend class ElfTlsThread;
        friend class ElfExecution;
    };

    // Attach at the boundary of each host thread that runs translated code.
    // Nested attachment restores the outer thread's previous guest context.
    class ElfTlsThread
    {
    public:
        explicit ElfTlsThread(const ElfPlannedLink& link, bool attach = true);
        ~ElfTlsThread();
        ElfTlsThread(const ElfTlsThread&) = delete;
        ElfTlsThread& operator=(const ElfTlsThread&) = delete;
        static bool TryResolve(Ctx&, uint64_t target);
        // Bridge for an explicitly linked __tls_get_addr ABI (x0 -> {module, offset}).
        static void ResolveDynamic(Ctx&);
        static uint64_t ResolveAttached(const ElfPlannedLink&, size_t module, uint64_t offset);
        static inline thread_local uint64_t (*externalAddress)(const ElfPlannedLink&, size_t, uint64_t) = nullptr;

        class Scope
        {
        public:
            explicit Scope(ElfTlsThread& thread);
            ~Scope();
            Scope(const Scope&) = delete;
            Scope& operator=(const Scope&) = delete;
        private:
            ElfTlsThread* m_previous;
        };

    private:
        const ElfPlannedLink& m_link;
        ElfTlsThread* m_previous;
        bool m_attached;
        std::unique_ptr<GuestModuleTls> m_storage;
        uint64_t Address(size_t module, uint64_t offset);
        static uint64_t Activate(const ElfPlannedLink&);
        static thread_local ElfTlsThread* s_current;
        friend class ElfExecution;
    };

    // An explicit group of mapped ELF files and their ahead-of-time translations.
    // Attach one ElfTlsThread per participating host thread. Stop the group and
    // release those attachments before destroying it or releasing guest addresses.
    class ElfExecution
    {
    public:
        struct Table { const FunctionEntry* entries; size_t count; ElfImage::Sha256 sha256; };
        using Bridge = void (*)(Ctx&);

        ElfExecution(std::vector<ElfModulePlan>, std::vector<Table>, std::vector<Bridge> bridges = {},
                     std::vector<ElfPlannedLink::Borrowed> borrowed = {});
        const ElfPlannedLink& Link() const { return m_link; }
        uint64_t Entry(size_t module, const std::string& symbol, const std::string& version = {}) const;
        uint64_t Export(size_t module, const std::string& symbol) const;
        void Start(Ctx&);
        void Stop(Ctx&);
        void Invoke(Ctx&, uint64_t address);

        static bool TryImport(Ctx&, uint64_t offset);
        static bool TryIndirect(Ctx&, uint64_t address);
        static inline thread_local bool (*externalCall)(Ctx&, uint64_t) = nullptr;

    private:
        struct Frame;
        enum class State { Fresh, Starting, Ready, Stopping, Closed };
        Bridge Find(size_t module, uint64_t offset) const;
        void Dispatch(Ctx&, uint64_t address);
        void Finalize(Ctx&);

        ElfPlannedLink m_link;
        std::vector<Table> m_tables;
        std::unordered_map<uint64_t, Bridge> m_bridges;
        std::vector<size_t> m_order;
        std::vector<std::vector<uint64_t>> m_init, m_fini;
        size_t m_initialized = 0;
        size_t m_activeCalls = 0;
        State m_state = State::Fresh;
        std::recursive_mutex m_mutex;
        static thread_local Frame* s_frame;
        friend uint64_t ActiveElfBase();
    };
}
