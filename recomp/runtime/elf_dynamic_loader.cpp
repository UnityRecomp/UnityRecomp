#include "elf_dynamic_loader.h"
#include "recomp_ctx.h"

#include <atomic>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <optional>
#include <unordered_set>
#include <utility>

namespace recomp
{
    struct ElfDynamicLoader::Group
    {
        std::vector<ElfModulePlan> plan;
        std::vector<std::string> names;
        std::vector<std::string> paths;
        std::vector<ElfExecution::Table> tables;
        std::vector<ElfExecution::Bridge> bridges;
        std::vector<uint64_t> handles;
        std::vector<std::pair<Group*, size_t>> borrowed;
        std::vector<std::pair<Group*, std::string>> dependencies;
        size_t pinned = 0;
        std::unique_ptr<ElfExecution> execution;
        size_t references = 0, threads = 0;
        bool changing = false, stopping = false;
    };

    struct ElfDynamicLoader::Thread::Scope
    {
        Thread& thread;
        Group& group;
        Scope* previous;
        decltype(ElfExecution::externalCall) previousCall;
        decltype(ElfTlsThread::externalAddress) previousAddress;
        ElfTlsThread::Scope tls;

        Scope(Thread& thread, Group& group, ElfTlsThread& attach)
            : thread(thread), group(group), previous(s_scope), previousCall(ElfExecution::externalCall),
              previousAddress(ElfTlsThread::externalAddress), tls(attach)
        {
            s_scope = this;
            ElfExecution::externalCall = Dispatch;
            ElfTlsThread::externalAddress = DispatchTls;
        }

        ~Scope()
        {
            ElfExecution::externalCall = previousCall;
            ElfTlsThread::externalAddress = previousAddress;
            s_scope = previous;
        }
    };

    thread_local ElfDynamicLoader::Thread::Scope* ElfDynamicLoader::Thread::s_scope = nullptr;

    ElfDynamicLoader::~ElfDynamicLoader() = default;

    void ElfDynamicLoader::Register(std::vector<std::string> names, std::vector<ElfModulePlan> plan,
                                    std::vector<ElfExecution::Table> tables, std::vector<ElfExecution::Bridge> bridges)
    {
        RegisterGroup(std::move(names), std::move(plan), std::move(tables), std::move(bridges), false);
    }

    void ElfDynamicLoader::RegisterShared(std::vector<std::string> names, std::vector<ElfModulePlan> plan,
                                          std::vector<ElfExecution::Table> tables,
                                          std::vector<ElfExecution::Bridge> bridges)
    {
        RegisterGroup(std::move(names), std::move(plan), std::move(tables), std::move(bridges), true);
    }

    void ElfDynamicLoader::RegisterGroup(std::vector<std::string> names, std::vector<ElfModulePlan> plan,
                                         std::vector<ElfExecution::Table> tables,
                                         std::vector<ElfExecution::Bridge> bridges, bool share)
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        if (names.empty() || names.size() != plan.size() || names.size() != tables.size())
            throw std::invalid_argument("Each ELF image requires a catalog name and a translation table");
        auto catalog = m_catalog;
        auto group = std::make_shared<Group>();
        std::unordered_set<std::string> uniqueNames;
        group->borrowed.resize(names.size());
        for (size_t i = 0; i < names.size(); ++i)
        {
            if (names[i].empty())
                throw std::invalid_argument("Empty dynamic ELF catalog name");
            if (!uniqueNames.insert(names[i]).second)
                throw std::invalid_argument("Duplicate name inside dynamic ELF group");
            auto [entry, inserted] = catalog.emplace(names[i], std::make_pair(group.get(), i));
            if (inserted)
                continue;
            auto* owner = entry->second.first;
            const auto index = entry->second.second;
            if (!share || !i || owner == group.get())
                throw std::invalid_argument("Duplicate dynamic ELF catalog name");
            if (plan[i].sha256 != owner->plan[index].sha256 || tables[i].sha256 != plan[i].sha256)
                throw std::invalid_argument("Conflicting shared ELF identity: " + names[i]);
            const auto& original = owner->plan[index];
            // The owner's original dependency mappings and symbol bindings remain in effect.
            if (plan[i].dependencies != original.dependencies)
                throw std::invalid_argument("Conflicting shared ELF dependencies: " + names[i]);
            if (plan[i].dependencyModules.size() != original.dependencyModules.size())
                throw std::invalid_argument("Conflicting shared ELF dependency mapping: " + names[i]);
            for (size_t j = 0; j < original.dependencyModules.size(); ++j)
                if (names.at(plan[i].dependencyModules[j] - 1) !=
                    owner->names.at(original.dependencyModules[j] - 1))
                    throw std::invalid_argument("Conflicting shared ELF dependency mapping: " + names[i]);
            group->borrowed[i] = entry->second;
            if (std::none_of(group->dependencies.begin(), group->dependencies.end(),
                [owner](const auto& item) { return item.first == owner; }))
                group->dependencies.emplace_back(owner, names[i]);
        }
        group->plan = std::move(plan);
        group->names = std::move(names);
        for (const auto& module : group->plan)
        {
            const auto path = std::filesystem::path(module.path).generic_u8string();
            group->paths.emplace_back(path.begin(), path.end());
        }
        group->tables = std::move(tables);
        group->bridges = std::move(bridges);
        for (const auto bridge : {Thread::GuestOpen, Thread::GuestSymbol, Thread::GuestClose, Thread::GuestError,
                                  Thread::GuestThreadAtExit, Thread::GuestAddress, Thread::GuestIterateProgramHeaders})
            group->bridges.push_back(bridge);
        group->handles.resize(group->names.size());
        m_groups.push_back(std::move(group));
        m_catalog.swap(catalog);
    }

    ElfDynamicLoader::Group* ElfDynamicLoader::Owner(uint64_t address) const
    {
        for (const auto& group : m_groups)
        {
            if (!group->execution)
                continue;
            for (size_t i = 0; i < group->plan.size(); ++i)
            {
                if (group->borrowed[i].first)
                    continue;
                const auto& image = group->execution->Link().Image(i);
                if (image.ContainsLoadAddress(address))
                    return group.get();
            }
        }
        return nullptr;
    }

    uint64_t ElfDynamicLoader::Search(const Group& group, size_t root, const std::string& symbol) const
    {
        std::vector<bool> seen(group.plan.size());
        std::vector<size_t> queue{root};
        seen[root] = true;
        for (size_t i = 0; i < queue.size(); ++i)
        {
            const auto module = queue[i];
            const auto [owner, index] = group.borrowed[module];
            const auto address = owner ? owner->execution->Export(index, symbol) : group.execution->Export(module, symbol);
            if (address)
                return address;
            for (size_t index : group.plan[module].dependencyModules)
                if (!seen.at(index - 1))
                {
                    seen[index - 1] = true;
                    queue.push_back(index - 1);
                }
        }
        return 0;
    }

    ElfTlsThread& ElfDynamicLoader::Thread::Attach(Group& group)
    {
        const auto existing = m_attached.find(&group);
        if (existing != m_attached.end())
            return *existing->second;
        auto tls = std::make_unique<ElfTlsThread>(group.execution->Link(), false);
        auto& result = *m_attached.emplace(&group, std::move(tls)).first->second;
        ++group.threads;
        return result;
    }

    uint64_t ElfDynamicLoader::Thread::Open(Ctx& ctx, const std::string& name, int flags)
    {
        return Open(ctx, name, flags, false);
    }

    uint64_t ElfDynamicLoader::Thread::Open(Ctx& ctx, const std::string& name, int flags, bool dependency)
    {
        if (flags & ~(Lazy | Now | Global) || ((flags & (Lazy | Now)) != Lazy && (flags & (Lazy | Now)) != Now))
            throw std::invalid_argument("Unsupported dlopen flags");
        if (name.empty())
            return DefaultHandle;
        std::unique_lock<std::recursive_mutex> lock(m_loader.m_mutex);
        const auto item = m_loader.m_catalog.find(name);
        if (item == m_loader.m_catalog.end())
            throw std::invalid_argument("ELF library is absent from this namespace catalog");
        const auto key = item->second;
        auto* const group = key.first;
        const auto root = key.second;
        if (s_scope && group->changing)
            throw std::logic_error("ELF group is changing state");
        m_loader.m_changed.wait(lock, [&] { return !group->changing; });
        if (!group->execution)
        {
            group->changing = true;
            try
            {
                lock.unlock();
                for (const auto& [provider, providerName] : group->dependencies)
                {
                    Open(ctx, providerName, Now, true);
                    ++group->pinned;
                }
                lock.lock();
                std::vector<ElfPlannedLink::Borrowed> links(group->plan.size());
                for (size_t i = 0; i < links.size(); ++i)
                {
                    const auto [provider, index] = group->borrowed[i];
                    if (provider)
                        links[i] = {&provider->execution->Link(), index};
                }
                group->execution = std::make_unique<ElfExecution>(group->plan, group->tables, group->bridges,
                                                                  std::move(links));
                Scope scope(*this, *group, Attach(*group));
                lock.unlock();
                group->execution->Start(ctx);
                lock.lock();
            }
            catch (...)
            {
                if (!lock.owns_lock())
                    lock.lock();
                m_destructors.erase(std::remove_if(m_destructors.begin(), m_destructors.end(),
                    [&](const Destructor& destructor) { return destructor.group == group; }), m_destructors.end());
                group->threads -= m_attached.erase(group);
                group->execution.reset();
                lock.unlock();
                try { ReleaseDependencies(ctx, *group); }
                catch (...) {} // Preserve the original load error.
                lock.lock();
                group->changing = false;
                m_loader.m_changed.notify_all();
                throw;
            }
            group->changing = false;
            m_loader.m_changed.notify_all();
        }
        if (dependency)
        {
            ++group->references;
            return 0;
        }
        auto& handle = group->handles[root];
        if ((flags & Global) && std::find(m_loader.m_global.begin(), m_loader.m_global.end(), key) == m_loader.m_global.end())
            m_loader.m_global.push_back(key);
        if (!handle)
        {
            static std::atomic<uint64_t> next{1};
            const auto id = next.fetch_add(1, std::memory_order_relaxed);
            m_loader.m_handles.emplace(id, Handle{group, root, 0});
            handle = id;
        }
        ++m_loader.m_handles.at(handle).references;
        ++group->references;
        return handle;
    }

    uint64_t ElfDynamicLoader::Thread::Symbol(uint64_t handle, const std::string& name)
    {
        std::lock_guard<std::recursive_mutex> lock(m_loader.m_mutex);
        if (!handle || handle == DefaultHandle)
        {
            for (const auto& item : m_loader.m_global)
                if (item.first->references && !item.first->changing)
                    if (const auto result = m_loader.Search(*item.first, item.second, name))
                        return result;
        }
        else
        {
            const auto item = m_loader.m_handles.find(handle);
            if (item == m_loader.m_handles.end())
                throw std::invalid_argument("Invalid dynamic ELF handle");
            const auto& value = item->second;
            if (const auto result = m_loader.Search(*value.group, value.root, name))
                return result;
        }
        throw std::invalid_argument("Symbol is absent from the ELF lookup scope");
    }

    void ElfDynamicLoader::Thread::Close(Ctx& ctx, uint64_t handle)
    {
        if (handle == DefaultHandle)
            return;
        std::unique_lock<std::recursive_mutex> lock(m_loader.m_mutex);
        const auto item = m_loader.m_handles.find(handle);
        if (item == m_loader.m_handles.end())
            throw std::invalid_argument("Invalid dynamic ELF handle");
        auto& value = item->second;
        auto& group = *value.group;
        if (!--value.references)
        {
            group.handles[value.root] = 0;
            m_loader.m_handles.erase(item);
        }
        DropReference(ctx, group, lock);
    }

    void ElfDynamicLoader::Thread::DropReference(Ctx& ctx, Group& group,
                                                  std::unique_lock<std::recursive_mutex>& lock)
    {
        std::unique_ptr<ElfTlsThread> finalThread;
        std::optional<ElfTlsThread> temporaryThread;
        const auto attach = m_attached.find(&group);
        bool inUse = std::any_of(m_destructors.begin(), m_destructors.end(),
                                [&](const Destructor& destructor) { return destructor.group == &group; });
        for (auto* scope = s_scope; scope && !inUse; scope = scope->previous)
            inUse = &scope->group == &group;
        if (group.references == 1 && !group.threads)
        {
            temporaryThread.emplace(group.execution->Link(), false);
            ++group.threads;
        }
        else if (group.references == 1 && !inUse && attach != m_attached.end())
            finalThread = std::move(m_attached.extract(attach).mapped());
        --group.references;
        if (finalThread || temporaryThread)
        {
            lock.unlock();
            Release(ctx, group, finalThread ? *finalThread : *temporaryThread);
        }
    }

    void ElfDynamicLoader::Thread::ReleaseDependencies(Ctx& ctx, Group& group)
    {
        std::exception_ptr error;
        while (group.pinned)
        {
            std::unique_lock<std::recursive_mutex> lock(m_loader.m_mutex);
            try { DropReference(ctx, *group.dependencies[--group.pinned].first, lock); }
            catch (...) { if (!error) error = std::current_exception(); }
        }
        if (error)
            std::rethrow_exception(error);
    }

    void ElfDynamicLoader::Thread::Call(Ctx& ctx, Group& group, uint64_t address)
    {
        ElfTlsThread* tls;
        {
            std::lock_guard<std::recursive_mutex> lock(m_loader.m_mutex);
            if (group.changing || (!group.references && !m_attached.count(&group)))
                throw std::logic_error("ELF group is unavailable for execution");
            tls = &Attach(group);
        }
        Scope scope(*this, group, *tls);
        group.execution->Invoke(ctx, address);
    }

    void ElfDynamicLoader::Thread::Invoke(Ctx& ctx, uint64_t address)
    {
        Group* group;
        {
            std::lock_guard<std::recursive_mutex> lock(m_loader.m_mutex);
            group = m_loader.Owner(address);
            if (!group || !group->references || group->changing)
                throw std::invalid_argument("Address is outside the open ELF namespace");
            Attach(*group);
        }
        Call(ctx, *group, address);
    }

    bool ElfDynamicLoader::Thread::Dispatch(Ctx& ctx, uint64_t address)
    {
        auto& thread = Current();
        Group* group;
        {
            std::lock_guard<std::recursive_mutex> lock(thread.m_loader.m_mutex);
            group = thread.m_loader.Owner(address);
            if (!group || group == &s_scope->group || !group->references || group->changing)
                return false;
            thread.Attach(*group);
        }
        thread.Call(ctx, *group, address);
        return true;
    }

    uint64_t ElfDynamicLoader::Thread::DispatchTls(const ElfPlannedLink& link, size_t module, uint64_t offset)
    {
        auto& thread = Current();
        ElfTlsThread* tls = nullptr;
        {
            std::lock_guard<std::recursive_mutex> lock(thread.m_loader.m_mutex);
            for (const auto& owner : thread.m_loader.m_groups)
                if (owner->execution && &owner->execution->Link() == &link && owner->references && !owner->changing)
                {
                    tls = &thread.Attach(*owner);
                    break;
                }
        }
        if (!tls)
            throw std::logic_error("Shared ELF TLS provider is unavailable");
        ElfTlsThread::Scope scope(*tls);
        return ElfTlsThread::ResolveAttached(link, module, offset);
    }

    void ElfDynamicLoader::Thread::Release(Ctx& ctx, Group& group, ElfTlsThread& tls)
    {
        {
            std::lock_guard<std::recursive_mutex> lock(m_loader.m_mutex);
            if (--group.threads || group.references)
                return;
            group.changing = true;
            group.stopping = true;
        }
        std::exception_ptr error;
        try
        {
            Scope scope(*this, group, tls);
            group.execution->Stop(ctx);
        }
        catch (...) { error = std::current_exception(); }
        {
            std::lock_guard<std::recursive_mutex> lock(m_loader.m_mutex);
            group.execution.reset();
            auto& globals = m_loader.m_global;
            globals.erase(std::remove_if(globals.begin(), globals.end(), [&](const auto& item)
            {
                return item.first == &group;
            }), globals.end());
        }
        try { ReleaseDependencies(ctx, group); }
        catch (...) { if (!error) error = std::current_exception(); }
        {
            std::lock_guard<std::recursive_mutex> lock(m_loader.m_mutex);
            group.changing = false;
            group.stopping = false;
            m_loader.m_changed.notify_all();
        }
        if (error)
            std::rethrow_exception(error);
    }

    void ElfDynamicLoader::Thread::Finish(Ctx& ctx)
    {
        if (m_finishing || (s_scope && &s_scope->thread == this))
            throw std::logic_error("Cannot detach a thread while running translated ELF code");
        m_finishing = true;
        std::exception_ptr error;
        while (!m_destructors.empty())
        {
            const auto destructor = m_destructors.back();
            m_destructors.pop_back();
            ctx.x[0] = destructor.object;
            try { Call(ctx, *destructor.group, destructor.address); }
            catch (...) { if (!error) error = std::current_exception(); }
        }
        while (!m_attached.empty())
        {
            auto item = m_attached.extract(m_attached.begin());
            try { Release(ctx, *item.key(), *item.mapped()); }
            catch (...) { if (!error) error = std::current_exception(); }
        }
        m_finishing = false;
        if (error)
            std::rethrow_exception(error);
    }

    ElfDynamicLoader::Thread::~Thread()
    {
        if (m_attached.empty())
            return;
        alignas(16) uint8_t stack[64 * 1024];
        Ctx ctx{};
        ctx.sp = reinterpret_cast<uint64_t>(stack + sizeof stack);
        try { Finish(ctx); }
        catch (const std::exception& error) { std::fprintf(stderr, "ELF thread shutdown: %s\n", error.what()); }
        catch (...) { std::fputs("ELF thread shutdown failed\n", stderr); }
    }

    ElfDynamicLoader::Thread& ElfDynamicLoader::Thread::Current()
    {
        if (!s_scope)
            throw std::logic_error("ELF libdl bridge requires an active namespace");
        return s_scope->thread;
    }

    ElfDynamicLoader::Thread::EntryPin ElfDynamicLoader::Thread::PinEntry(uint64_t address)
    {
        auto& loader = Current().m_loader;
        std::lock_guard<std::recursive_mutex> guard(loader.m_mutex);
        auto* group = loader.Owner(address);
        if (!group || !group->references || group->changing)
            throw std::invalid_argument("Thread entry requires an open ELF image");
        ++group->references;
        return EntryPin(loader, *group, address);
    }

    ElfDynamicLoader::Thread::EntryPin::EntryPin(EntryPin&& other) noexcept
        : m_loader(other.m_loader), m_group(std::exchange(other.m_group, nullptr)), m_address(other.m_address) {}

    void ElfDynamicLoader::Thread::EntryPin::Invoke(Ctx& ctx)
    {
        if (!m_group)
            throw std::logic_error("Cannot invoke a moved ELF thread pin");
        Thread thread(m_loader);
        thread.Invoke(ctx, m_address);
        const auto result = ctx.x[0];
        thread.Finish(ctx);
        ctx.x[0] = result;
    }

    ElfDynamicLoader::Thread::EntryPin::~EntryPin()
    {
        if (!m_group)
            return;
        try
        {
            alignas(16) uint8_t stack[65536];
            Ctx ctx{};
            ctx.sp = reinterpret_cast<uint64_t>(stack + sizeof stack);
            Thread thread(m_loader);
            std::unique_lock<std::recursive_mutex> lock(m_loader.m_mutex);
            thread.DropReference(ctx, *m_group, lock);
        }
        catch (const std::exception& error) { std::fprintf(stderr, "ELF entry pin shutdown: %s\n", error.what()); }
        catch (...) { std::fputs("ELF entry pin shutdown failed\n", stderr); }
    }

    void ElfDynamicLoader::Thread::GuestOpen(Ctx& ctx)
    {
        auto& thread = Current();
        try
        {
            const auto* name = reinterpret_cast<const char*>(ctx.x[0]);
            ctx.x[0] = thread.Open(ctx, name ? name : "", static_cast<int>(ctx.x[1]));
        }
        catch (const std::exception& error)
        {
            thread.m_pendingError = true;
            thread.m_error = error.what();
            ctx.x[0] = 0;
        }
    }

    void ElfDynamicLoader::Thread::GuestSymbol(Ctx& ctx)
    {
        auto& thread = Current();
        try
        {
            if (!ctx.x[1])
                throw std::invalid_argument("Missing dlsym name");
            ctx.x[0] = thread.Symbol(ctx.x[0], reinterpret_cast<const char*>(ctx.x[1]));
        }
        catch (const std::exception& error)
        {
            thread.m_pendingError = true;
            thread.m_error = error.what();
            ctx.x[0] = 0;
        }
    }

    void ElfDynamicLoader::Thread::GuestClose(Ctx& ctx)
    {
        auto& thread = Current();
        try { thread.Close(ctx, ctx.x[0]); ctx.x[0] = 0; }
        catch (const std::exception& error)
        {
            thread.m_pendingError = true;
            thread.m_error = error.what();
            ctx.x[0] = uint64_t(-1);
        }
    }

    void ElfDynamicLoader::Thread::GuestError(Ctx& ctx)
    {
        auto& thread = Current();
        ctx.x[0] = thread.m_pendingError ? reinterpret_cast<uint64_t>(thread.m_error.c_str()) : 0;
        thread.m_pendingError = false;
    }

    void ElfDynamicLoader::Thread::GuestAddress(Ctx& ctx)
    {
        struct Info { const char* file; uint64_t base; const char* symbol; uint64_t address; };
        auto* output = reinterpret_cast<Info*>(ctx.x[1]);
        const auto address = ctx.x[0];
        auto& thread = Current();
        std::lock_guard<std::recursive_mutex> lock(thread.m_loader.m_mutex);
        const auto* owner = thread.m_loader.Owner(address);
        ctx.x[0] = 0;
        if (!owner || !output)
            return;
        for (size_t i = 0; i < owner->plan.size(); ++i)
        {
            if (owner->borrowed[i].first)
                continue;
            const auto& image = owner->execution->Link().Image(i);
            if (image.ContainsLoadAddress(address))
            {
                const auto symbol = image.FindAddressSymbol(address);
                *output = {owner->paths[i].c_str(), image.Base(), symbol.name, symbol.address};
                ctx.x[0] = 1;
                return;
            }
        }
    }

    void ElfDynamicLoader::Thread::GuestIterateProgramHeaders(Ctx& ctx)
    {
        struct Info { uint64_t base; const char* file; const void* headers; uint16_t count; };
        static_assert(sizeof(Info) == 32);
        const auto callback = ctx.x[0], data = ctx.x[1];
        if (!callback)
            throw std::invalid_argument("Missing program-header iteration callback");
        auto& thread = Current();
        std::vector<Group*> held;
        std::vector<Info> images;
        {
            std::lock_guard<std::recursive_mutex> lock(thread.m_loader.m_mutex);
            for (const auto& group : thread.m_loader.m_groups)
            {
                const bool own = group.get() == &s_scope->group;
                if (!group->execution || (!own && (!group->references || group->changing)))
                    continue;
                for (size_t i = 0; i < group->plan.size(); ++i)
                {
                    if (group->borrowed[i].first)
                        continue;
                    const auto& image = group->execution->Link().Image(i);
                    images.push_back({image.Base(), group->paths[i].c_str(), image.ProgramHeaders(),
                                      image.ProgramHeaderCount()});
                }
                if (!own)
                    held.push_back(group.get());
            }
            for (auto* group : held)
                ++group->references;
        }
        std::exception_ptr error;
        uint32_t result = 0;
        try
        {
            for (auto& image : images)
            {
                auto call = ctx;
                call.x[0] = reinterpret_cast<uint64_t>(&image);
                call.x[1] = sizeof image;
                call.x[2] = data;
                CallIndirect(call, callback);
                result = static_cast<uint32_t>(call.x[0]);
                if (result)
                    break;
            }
        }
        catch (...) { error = std::current_exception(); }
        for (auto it = held.rbegin(); it != held.rend(); ++it)
        {
            std::unique_lock<std::recursive_mutex> lock(thread.m_loader.m_mutex);
            try { thread.DropReference(ctx, **it, lock); }
            catch (...) { if (!error) error = std::current_exception(); }
        }
        if (error)
            std::rethrow_exception(error);
        ctx.x[0] = result;
    }

    void ElfDynamicLoader::Thread::GuestThreadAtExit(Ctx& ctx)
    {
        auto& thread = Current();
        std::lock_guard<std::recursive_mutex> lock(thread.m_loader.m_mutex);
        auto& group = s_scope->group;
        if (group.stopping || thread.m_loader.Owner(ctx.x[0]) != &group || thread.m_loader.Owner(ctx.x[2]) != &group)
        {
            ctx.x[0] = uint64_t(-1);
            return;
        }
        thread.m_destructors.push_back({&group, ctx.x[0], ctx.x[1]});
        ctx.x[0] = 0;
    }
}
