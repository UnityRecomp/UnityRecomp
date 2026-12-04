#pragma once

#include "elf_planned_link.h"
#include <condition_variable>

namespace recomp
{
    // Each loader is an isolated namespace with a catalog of authorized AOT groups.
    class ElfDynamicLoader
    {
        struct Group;
        struct Handle { Group* group; size_t root, references; };

    public:
        static constexpr uint64_t DefaultHandle = UINT64_MAX - 1;
        static constexpr int Lazy = 1, Now = 2, Global = 0x100;

        ElfDynamicLoader() = default;
        ~ElfDynamicLoader();
        void Register(std::vector<std::string> names, std::vector<ElfModulePlan>,
                      std::vector<ElfExecution::Table>, std::vector<ElfExecution::Bridge> = {});
        // Reuse same-name dependencies already cataloged in this namespace.
        // The root is new and no dependency may change its planned identity.
        void RegisterShared(std::vector<std::string> names, std::vector<ElfModulePlan>,
                            std::vector<ElfExecution::Table>, std::vector<ElfExecution::Bridge> = {});

        // Thread is used from one host thread and must finish before the loader.
        class Thread
        {
        public:
            class EntryPin
            {
            public:
                ~EntryPin();
                EntryPin(EntryPin&& other) noexcept;
                EntryPin(const EntryPin&) = delete;
                EntryPin& operator=(const EntryPin&) = delete;
                void Invoke(Ctx&);

            private:
                EntryPin(ElfDynamicLoader& loader, Group& group, uint64_t address)
                    : m_loader(loader), m_group(&group), m_address(address) {}
                ElfDynamicLoader& m_loader;
                Group* m_group;
                uint64_t m_address;
                friend class Thread;
            };

            explicit Thread(ElfDynamicLoader& loader) : m_loader(loader) {}
            ~Thread();
            Thread(const Thread&) = delete;
            Thread& operator=(const Thread&) = delete;

            uint64_t Open(Ctx&, const std::string& name, int flags);
            uint64_t Symbol(uint64_t handle, const std::string& name);
            void Close(Ctx&, uint64_t handle);
            void Invoke(Ctx&, uint64_t address);
            void Finish(Ctx&);

            static void GuestOpen(Ctx&);
            static void GuestSymbol(Ctx&);
            static void GuestClose(Ctx&);
            static void GuestError(Ctx&);
            static void GuestAddress(Ctx&);
            static void GuestIterateProgramHeaders(Ctx&);
            static void GuestThreadAtExit(Ctx&);
            static EntryPin PinEntry(uint64_t address);

        private:
            struct Scope;
            struct Destructor { Group* group; uint64_t address, object; };
            ElfTlsThread& Attach(Group&);
            void Release(Ctx&, Group&, ElfTlsThread&);
            void DropReference(Ctx&, Group&, std::unique_lock<std::recursive_mutex>&);
            void ReleaseDependencies(Ctx&, Group&);
            uint64_t Open(Ctx&, const std::string&, int flags, bool dependency);
            void Call(Ctx&, Group&, uint64_t address);
            static bool Dispatch(Ctx&, uint64_t address);
            static uint64_t DispatchTls(const ElfPlannedLink&, size_t module, uint64_t offset);
            static Thread& Current();

            ElfDynamicLoader& m_loader;
            std::unordered_map<Group*, std::unique_ptr<ElfTlsThread>> m_attached;
            std::vector<Destructor> m_destructors;
            std::string m_error;
            bool m_pendingError = false;
            bool m_finishing = false;
            static thread_local Scope* s_scope;
        };

    private:
        void RegisterGroup(std::vector<std::string>, std::vector<ElfModulePlan>,
                           std::vector<ElfExecution::Table>, std::vector<ElfExecution::Bridge>, bool share);
        Group* Owner(uint64_t address) const;
        uint64_t Search(const Group&, size_t root, const std::string& symbol) const;
        std::recursive_mutex m_mutex;
        std::condition_variable_any m_changed;
        std::vector<std::shared_ptr<Group>> m_groups;
        std::unordered_map<std::string, std::pair<Group*, size_t>> m_catalog;
        std::unordered_map<uint64_t, Handle> m_handles;
        std::vector<std::pair<Group*, size_t>> m_global;
    };
}
