#include "elf_planned_link.h"
#include "recomp_ctx.h"
#include "recomp_eh.h"

#include <exception>
#include <utility>

namespace recomp
{
    namespace
    {
        // Only serves as an identity in the descriptor. CallIndirect dispatches
        // it through a dedicated ABI, preserving guest registers other than x0.
        void TlsResolverEntry() { std::abort(); }
    }

    const ElfImage& ElfPlannedLink::Image(size_t index) const
    {
        const auto& borrowed = m_borrowed.at(index);
        return borrowed.owner ? borrowed.owner->Image(borrowed.module) : *m_images.at(index);
    }

    ElfPlannedLink::ElfPlannedLink(std::vector<ElfModulePlan> plan, std::vector<Borrowed> borrowed)
        : m_plan(std::move(plan)), m_borrowed(std::move(borrowed)), m_images(m_plan.size()), m_tlsOffsets(m_plan.size()),
          m_tlsSize(sizeof(GuestTls)), m_tlsAlignment(alignof(GuestTls))
    {
        if (m_borrowed.empty())
            m_borrowed.resize(m_plan.size());
        if (m_borrowed.size() != m_plan.size())
            throw std::invalid_argument("Borrowed ELF images differ from the group plan");
        std::vector<size_t> tlsModuleIds(m_plan.size());
        for (size_t i = 0; i < m_plan.size(); ++i)
        {
            const auto& module = m_plan[i];
            if (module.tlsAlignment)
            {
                m_tlsModules.push_back(i);
                tlsModuleIds[i] = m_tlsModules.size();
            }
            if (const auto& shared = m_borrowed[i]; shared.owner)
            {
                const auto& original = shared.owner->Module(shared.module);
                if (module.sha256 != original.sha256 || module.dependencies != original.dependencies ||
                    module.tlsSize != original.tlsSize || module.tlsAlignment != original.tlsAlignment ||
                    module.tlsInitial != original.tlsInitial || module.localExecOffset != original.localExecOffset)
                    throw std::invalid_argument("Shared ELF image identity differs from the loaded module");
                continue;
            }
            auto image = std::make_unique<ElfImage>();
            if (!image->LoadPlanned(module.path, module.sha256))
                throw std::runtime_error(image->GetError());
            if (image->Dependencies() != module.dependencies)
                throw std::runtime_error("ELF dependencies differ from plan");
            const auto tls = image->GetTlsTemplate();
            if (tls.alignment != module.tlsAlignment || tls.memorySize != module.tlsSize ||
                tls.fileSize != module.tlsInitial.size() ||
                (tls.fileSize && std::memcmp(reinterpret_cast<const void*>(image->Base() + tls.address),
                                             module.tlsInitial.data(), module.tlsInitial.size())))
                throw std::runtime_error("ELF TLS template differs from plan");
            if (module.localExecOffset && (i || !image->IsPie() || !module.tlsSize || !module.tlsAlignment ||
                module.localExecOffset < sizeof(GuestTls) || module.localExecOffset % module.tlsAlignment))
                throw std::invalid_argument("Invalid local-exec TLS layout for ELF executable");
            if (module.tlsAlignment)
            {
                const size_t offset = module.localExecOffset ? module.localExecOffset : m_tlsSize;
                const size_t padding = (-offset) & (module.tlsAlignment - 1);
                const size_t remaining = (std::numeric_limits<size_t>::max)() - offset;
                if (padding > remaining || module.tlsSize > remaining - padding)
                    throw std::runtime_error("ELF TLS layout overflows");
                m_tlsOffsets[i] = offset + padding;
                m_tlsSize = m_tlsOffsets[i] + module.tlsSize;
                m_tlsAlignment = (std::max)(m_tlsAlignment, module.tlsAlignment);
            }
            m_images[i] = std::move(image);
        }

        for (size_t i = 0; i < m_plan.size(); ++i)
        {
            if (IsBorrowed(i))
                continue;
            const auto& module = m_plan[i];
            auto& image = *m_images[i];
            std::unordered_map<uint32_t, const ElfModulePlan::Import*> imports;
            for (const auto& import : module.imports)
                if (!imports.emplace(import.index, &import).second)
                    throw std::invalid_argument("Duplicate planned symbol index");
            std::unordered_map<uint64_t, const ElfModulePlan::Descriptor*> descriptors;
            for (const auto& descriptor : module.descriptors)
                if (!descriptors.emplace(descriptor.slot, &descriptor).second)
                    throw std::invalid_argument("Duplicate planned TLS relocation");
            auto takeTls = [&](uint32_t type, uint64_t slot, uint32_t symbol, int64_t addend)
            {
                const auto item = descriptors.find(slot);
                if (item == descriptors.end() || item->second->type != type || item->second->symbol != symbol ||
                    item->second->addend != addend || !item->second->provider)
                    throw std::runtime_error("ELF TLS relocation differs from plan");
                const auto& entry = *item->second;
                const auto& provider = m_plan.at(entry.provider - 1);
                if (!provider.tlsAlignment || entry.offset > provider.tlsSize)
                    throw std::runtime_error("Invalid planned TLS target");
                descriptors.erase(item);
                return TlsTarget{entry.provider - 1, entry.offset};
            };
            const auto unresolved = image.ApplyPlannedRelocations(
                [&](uint32_t index, const std::string& name, bool)
                {
                    const auto item = imports.find(index);
                    if (item == imports.end() || item->second->name != name)
                        throw std::runtime_error("ELF symbol differs from plan: " + name);
                    const auto& import = *item->second;
                    if (!import.provider)
                        return uint64_t(0);
                    const auto& provider = Image(import.provider - 1);
                    if (import.absolute)
                        return import.value;
                    if (import.value >= provider.Size() || import.size > provider.Size() - import.value)
                        throw std::runtime_error("ELF export is outside the provider image: " + name);
                    return provider.Base() + import.value;
                },
                [&](uint64_t slot, uint32_t symbol, int64_t addend)
                {
                    auto target = takeTls(1031, slot, symbol, addend);
                    if (!m_slots.emplace(image.Base() + slot, m_targets.size()).second)
                        throw std::runtime_error("Invalid planned TLS descriptor target");
                    m_targets.push_back(target);
                    return ElfImage::TlsDescriptor{reinterpret_cast<uint64_t>(&TlsResolverEntry),
                                                  m_targets.size() - 1};
                },
                [&](uint32_t type, uint64_t slot, uint32_t symbol, int64_t addend)
                {
                    auto target = takeTls(type, slot, symbol, addend);
                    if (type == 1028)
                        return uint64_t(tlsModuleIds[target.module]);
                    if (type == 1029)
                        return target.offset;
                    if (IsBorrowed(target.module))
                        throw std::runtime_error("Cross-group initial-exec TLS requires a shared static layout");
                    return m_tlsOffsets[target.module] + target.offset;
                });
            if (!descriptors.empty())
                throw std::runtime_error("Planned TLS relocations are missing from the image");
            for (const auto& import : unresolved)
                if (!import.weak)
                    throw std::runtime_error("Unresolved required ELF import: " + import.symbol);
        }
    }

    thread_local ElfTlsThread* ElfTlsThread::s_current = nullptr;

    ElfTlsThread::ElfTlsThread(const ElfPlannedLink& link, bool attach)
        : m_link(link), m_previous(s_current), m_attached(attach)
    {
        if (m_attached)
            s_current = this;
    }

    ElfTlsThread::~ElfTlsThread()
    {
        if (m_attached)
            s_current = m_previous;
    }

    ElfTlsThread::Scope::Scope(ElfTlsThread& thread) : m_previous(s_current) { s_current = &thread; }
    ElfTlsThread::Scope::~Scope() { s_current = m_previous; }

    bool ElfTlsThread::TryResolve(Ctx& ctx, uint64_t target)
    {
        if (target != reinterpret_cast<uint64_t>(&TlsResolverEntry))
            return false;
        if (!s_current)
            throw std::logic_error("Translated TLS used before attaching the guest thread");
        auto& thread = *s_current;
        const auto descriptor = thread.m_link.m_slots.find(ctx.x[0]);
        if (descriptor == thread.m_link.m_slots.end() ||
            Load<uint64_t>(ctx.x[0] + 8) != descriptor->second)
            throw std::runtime_error("Unrecognized translated TLS descriptor");
        const auto& data = thread.m_link.m_targets.at(descriptor->second);
        ctx.x[0] = thread.Address(data.module, data.offset) - ThreadPointer();
        return true;
    }

    uint64_t ElfTlsThread::Address(size_t module, uint64_t offset)
    {
        const auto& plan = m_link.m_plan.at(module);
        if (!plan.tlsAlignment || offset > plan.tlsSize)
            throw std::out_of_range("ELF TLS address outside module");
        if (const auto& shared = m_link.m_borrowed[module]; shared.owner)
        {
            if (!externalAddress)
                throw std::logic_error("Shared TLS resolution requires an active namespace");
            return externalAddress(*shared.owner, shared.module, offset);
        }
        return Activate(m_link) + m_link.m_tlsOffsets[module] + offset;
    }

    uint64_t ElfTlsThread::ResolveAttached(const ElfPlannedLink& link, size_t module, uint64_t offset)
    {
        if (!s_current || &s_current->m_link != &link)
            throw std::logic_error("Shared ELF TLS provider has no attached thread");
        return s_current->Address(module, offset);
    }

    uint64_t ElfTlsThread::Activate(const ElfPlannedLink& link)
    {
        if (!s_current || &s_current->m_link != &link)
            throw std::logic_error("Attach the translated ELF group to the current thread");
        auto& storage = s_current->m_storage;
        if (!storage)
        {
            auto instance = std::make_unique<GuestModuleTls>(&t_guestTls, sizeof(t_guestTls), link.m_tlsSize,
                                                            link.m_tlsAlignment);
            for (size_t i = 0; i < link.m_images.size(); ++i)
            {
                if (link.IsBorrowed(i))
                    continue;
                const auto& image = link.Image(i);
                const auto tls = image.GetTlsTemplate();
                if (tls.fileSize)
                    std::memcpy(instance->Address(link.m_tlsOffsets[i], tls.fileSize),
                                reinterpret_cast<const void*>(image.Base() + tls.address), tls.fileSize);
            }
            storage = std::move(instance);
        }
        return reinterpret_cast<uint64_t>(storage->Address(0, sizeof(GuestTls)));
    }

    void ElfTlsThread::ResolveDynamic(Ctx& ctx)
    {
        if (!s_current || !ctx.x[0])
            throw std::logic_error("ELF TLS lookup requires an attachment and a TLS index");
        const uint64_t index = Load<uint64_t>(ctx.x[0]);
        const uint64_t offset = Load<uint64_t>(ctx.x[0] + 8);
        const auto& modules = s_current->m_link.m_tlsModules;
        if (!index || index > modules.size())
            throw std::out_of_range("Invalid ELF TLS module ID");
        ctx.x[0] = s_current->Address(modules[static_cast<size_t>(index - 1)], offset);
    }

    struct ElfExecution::Frame
    {
        ElfExecution& execution;
        size_t module;
        Frame* previous;
        uint64_t previousTp;

        Frame(ElfExecution& execution, size_t module)
            : execution(execution), module(module), previous(s_frame), previousTp(t_elfThreadPointer)
        {
            if (module == SIZE_MAX)
                t_elfThreadPointer = ElfTlsThread::Activate(execution.m_link);
            s_frame = this;
        }

        ~Frame()
        {
            s_frame = previous;
            t_elfThreadPointer = previousTp;
        }
    };

    thread_local ElfExecution::Frame* ElfExecution::s_frame = nullptr;

    uint64_t ActiveElfBase()
    {
        const auto* frame = ElfExecution::s_frame;
        if (!frame || frame->module == SIZE_MAX)
            throw std::logic_error("No translated ELF image is active");
        return frame->execution.Link().Image(frame->module).Base();
    }

    ElfExecution::ElfExecution(std::vector<ElfModulePlan> plan, std::vector<Table> tables,
                               std::vector<Bridge> bridges, std::vector<ElfPlannedLink::Borrowed> borrowed)
        : m_link(std::move(plan), std::move(borrowed)), m_tables(std::move(tables)),
          m_init(m_tables.size()), m_fini(m_tables.size())
    {
        if (m_tables.empty() || m_tables.size() != m_link.m_plan.size())
            throw std::invalid_argument("ELF execution requires a table for each image");
        for (const auto bridge : bridges)
        {
            if (!bridge || !m_bridges.emplace(reinterpret_cast<uint64_t>(bridge), bridge).second)
                throw std::invalid_argument("Invalid ELF host bridge");
        }
        for (size_t i = 0; i < m_tables.size(); ++i)
        {
            const auto& table = m_tables[i];
            if (table.sha256 != m_link.m_plan[i].sha256 || (table.count && !table.entries))
                throw std::invalid_argument("ELF translation table differs from the image");
            if (m_link.IsBorrowed(i))
                continue;
            const auto& image = m_link.Image(i);
            for (size_t j = 0; j < table.count; ++j)
                if (!table.entries[j].function || table.entries[j].address >= image.Size() ||
                    (j && table.entries[j - 1].address >= table.entries[j].address))
                    throw std::invalid_argument("Invalid translated ELF function table");
            m_init[i] = image.Lifecycle(true);
            m_fini[i] = image.Lifecycle(false);
        }
        // Validate lifecycle dispatches before any constructor can run.
        for (const auto* lists : {&m_init, &m_fini})
        {
            for (const auto& list : *lists)
                for (uint64_t address : list)
                {
                    bool found = false;
                    for (size_t i = 0; i < m_tables.size() && !found; ++i)
                        found = Find(i, address - m_link.Image(i).Base()) != nullptr;
                    if (!found)
                        throw std::invalid_argument("ELF lifecycle entry has no translation");
                }
        }
        enum class Visit { Unseen, Visiting, Done };
        std::vector<Visit> visited(m_tables.size());
        std::function<void(size_t)> visit = [&](size_t index)
        {
            if (visited.at(index) != Visit::Unseen)
                return;
            visited[index] = Visit::Visiting;
            const auto& module = m_link.m_plan[index];
            if (module.dependencies.size() != module.dependencyModules.size())
                throw std::invalid_argument("ELF lifecycle dependency indices are missing");
            for (size_t dependency : module.dependencyModules)
                visit(dependency - 1);
            visited[index] = Visit::Done;
            m_order.push_back(index);
        };
        for (size_t i = 0; i < m_tables.size(); ++i)
            visit(i);
    }

    ElfExecution::Bridge ElfExecution::Find(size_t module, uint64_t offset) const
    {
        if (m_link.IsBorrowed(module))
            return nullptr;
        const auto& table = m_tables.at(module);
        if (!table.count)
            return nullptr;
        const auto* end = table.entries + table.count;
        const auto* item = std::lower_bound(table.entries, end, offset,
            [](const FunctionEntry& entry, uint64_t address) { return entry.address < address; });
        return item != end && item->address == offset ? item->function : nullptr;
    }

    uint64_t ElfExecution::Entry(size_t module, const std::string& symbol, const std::string& version) const
    {
        for (const auto& item : m_link.m_plan.at(module).functions)
            if (item.name == symbol && (version.empty() ? item.defaultVersion : item.version == version))
                return Find(module, item.address) ? m_link.Image(module).Base() + item.address : 0;
        return 0;
    }

    uint64_t ElfExecution::Export(size_t module, const std::string& symbol) const
    {
        if (const auto entry = Entry(module, symbol))
            return entry;
        const auto& image = Link().Image(module);
        for (const auto& item : Link().Module(module).objects)
            if (item.name == symbol && item.defaultVersion && item.address < image.Size())
                return image.Base() + item.address;
        return 0;
    }

    void ElfExecution::Dispatch(Ctx& ctx, uint64_t address)
    {
        const auto bridge = m_bridges.find(address);
        if (bridge != m_bridges.end())
        {
            bridge->second(ctx);
            return;
        }
        for (size_t i = 0; i < m_tables.size(); ++i)
        {
            const auto offset = address - m_link.Image(i).Base();
            if (const auto function = Find(i, offset))
            {
                Frame frame(*this, i);
                function(ctx);
                return;
            }
        }
        if (externalCall && externalCall(ctx, address))
            return;
        throw std::runtime_error("Untranslated ELF call target");
    }

    namespace
    {
        template <typename Action>
        void RestoreOnException(Ctx& ctx, Action&& action)
        {
            const CalleeSaved saved(ctx);
            const auto linkRegister = ctx.x[30];
            try { action(); }
            catch (...)
            {
                saved.Restore(ctx);
                ctx.x[30] = linkRegister;
                throw;
            }
        }
    }

    void ElfExecution::Start(Ctx& ctx)
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        if (m_state != State::Fresh)
            throw std::logic_error("ELF group cannot start in this context");
        Frame frame(*this, SIZE_MAX);
        m_state = State::Starting;
        try
        {
            for (size_t module : m_order)
            {
                for (uint64_t address : m_init[module])
                    RestoreOnException(ctx, [&] { Dispatch(ctx, address); });
                ++m_initialized;
            }
            m_state = State::Ready;
        }
        catch (...)
        {
            m_state = State::Stopping;
            try { Finalize(ctx); }
            catch (...) {} // Keep the initialization exception.
            m_state = State::Closed;
            throw;
        }
    }

    void ElfExecution::Finalize(Ctx& ctx)
    {
        std::exception_ptr error;
        while (m_initialized)
        {
            for (uint64_t address : m_fini[m_order[--m_initialized]])
            {
                try { RestoreOnException(ctx, [&] { Dispatch(ctx, address); }); }
                catch (...) { if (!error) error = std::current_exception(); }
            }
        }
        if (error)
            std::rethrow_exception(error);
    }

    void ElfExecution::Stop(Ctx& ctx)
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        if (m_state != State::Ready || m_activeCalls)
            throw std::logic_error("ELF group cannot stop in this context");
        Frame frame(*this, SIZE_MAX);
        m_state = State::Stopping;
        try { Finalize(ctx); }
        catch (...) { m_state = State::Closed; throw; }
        m_state = State::Closed;
    }

    void ElfExecution::Invoke(Ctx& ctx, uint64_t address)
    {
        {
            std::lock_guard<std::recursive_mutex> lock(m_mutex);
            if (m_state != State::Ready)
                throw std::logic_error("ELF group cannot invoke in this context");
            ++m_activeCalls;
        }
        struct Release
        {
            ElfExecution& execution;
            ~Release()
            {
                std::lock_guard<std::recursive_mutex> lock(execution.m_mutex);
                --execution.m_activeCalls;
            }
        } release{*this};
        Frame frame(*this, SIZE_MAX);
        RestoreOnException(ctx, [&] { Dispatch(ctx, address); });
    }

    bool ElfExecution::TryImport(Ctx& ctx, uint64_t offset)
    {
        if (!s_frame)
            return false;
        auto& execution = s_frame->execution;
        const auto& image = execution.Link().Image(s_frame->module);
        const auto target = image.PltNames().count(offset) ? image.PltTarget(offset) : image.Base() + offset;
        CallIndirect(ctx, target);
        return true;
    }

    bool ElfExecution::TryIndirect(Ctx& ctx, uint64_t address)
    {
        if (!s_frame)
            return false;
        auto& execution = s_frame->execution;
        for (size_t i = 0; i < execution.m_tables.size(); ++i)
        {
            if (execution.m_link.IsBorrowed(i))
                continue;
            const auto& image = execution.Link().Image(i);
            const auto offset = address - image.Base();
            if (image.PltNames().count(offset))
            {
                address = image.PltTarget(offset);
                break;
            }
        }
        execution.Dispatch(ctx, address);
        return true;
    }
}
