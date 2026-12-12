#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <new>
#include <unordered_map>

namespace recomp::web
{
    using Method = void (*)();

    struct Snapshot
    {
        int64_t http = -1;
        int32_t error = -1;
        int done = -1;
        int httpError = -1;
        int networkError = -1;
        int retryAfter = -1;
    };

    // Unity 2018 UnityWebRequest bindings: Int64 responseCode, Int32 error enum.
    template <void (*Record)(uint64_t, const char*, int64_t),
              Snapshot (*Inspect)(void*) = nullptr,
              void (*Complete)(uint64_t, int64_t, const Snapshot&) = nullptr>
    class Results
    {
        using Response = int64_t (*)(void*);
        using Error = int32_t (*)(void*);
        using Done = bool (*)(void*);
        using Begin = void* (*)(void*);
        using Release = void (*)(void*);
        using Clock = std::chrono::steady_clock;
        static inline std::atomic<Response> response{nullptr};
        static inline std::atomic<Error> error{nullptr};
        static inline std::atomic<Done> done{nullptr};
        static inline std::atomic<Begin> begin{nullptr};
        static inline std::atomic<Release> release{nullptr};

        struct Observation
        {
            uint64_t id = 0;
            int64_t http = 0;
            int64_t error = 0;
            Clock::time_point started{};
            bool reported = false;
        };
        static inline std::mutex mutex;
        static inline std::unordered_map<void*, Observation> running;
        static inline Observation untracked;
        static inline uint64_t next = 0;
        static inline unsigned HTTP2xxLogged = 0;
        static inline unsigned otherLogged = 0;

        static void Report(void* self, const char* key, int64_t value, int64_t Observation::*field)
        {
            uint64_t id;
            {
                std::lock_guard<std::mutex> lock(mutex);
                auto it = running.find(self);
                auto& item = it == running.end() ? untracked : it->second;
                if (item.*field == value)
                    return;
                item.*field = value;
                auto& budget = field == &Observation::http && value >= 200 && value < 300 ? HTTP2xxLogged : otherLogged;
                if (budget >= 256)
                    return;
                ++budget;
                id = item.id;
            }
            Record(id, key, value);
        }

        static void* BeginRequest(void* self)
        {
            const auto started = Clock::now();
            void* op = begin.load()(self);
            if (op)
            {
                uint64_t id = 0;
                try
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (running.size() < 4096 || running.find(self) != running.end())
                    {
                        id = ++next;
                        running.insert_or_assign(self, Observation{id, 0, 0, started});
                    }
                }
                catch (const std::bad_alloc&) { id = 0; }
                if constexpr (Complete != nullptr)
                    if (id)
                        Record(id, "begin", 1);
            }
            return op;
        }

        static void Observe(void* self, bool releasing)
        {
            if constexpr (Inspect != nullptr && Complete != nullptr)
            {
                uint64_t id = 0;
                int64_t ms = 0;
                Snapshot snapshot;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    const auto it = running.find(self);
                    if (it == running.end() || it->second.reported)
                        return;
                    auto& item = it->second;
                    if (releasing)
                    {
                        // Release can run in a finalizer. Keep the last observed values.
                        snapshot.http = item.http == 0 ? -1 : item.http;
                        snapshot.error = item.error == 0 ? -1 : static_cast<int32_t>(item.error);
                    }
                    else
                    {
                        snapshot = Inspect(self);
                        if (snapshot.done != 1)
                            return;
                    }
                    item.reported = true;
                    id = item.id;
                    ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now() - item.started).count();
                }
                Complete(id, ms, snapshot);
            }
        }

        static void ReleaseRequest(void* self)
        {
            Observe(self, true);
            {
                std::lock_guard<std::mutex> lock(mutex);
                running.erase(self);
            }
            release.load()(self);
        }

        static int64_t ResponseCode(void* self)
        {
            const int64_t value = response.load()(self);
            if (value >= 100 && value <= 599)
                Report(self, "http", value, &Observation::http);
            Observe(self, false);
            return value;
        }

        static int32_t TransportError(void* self)
        {
            const int32_t value = error.load()(self);
            if (value != 0)
                Report(self, "error_enum", value, &Observation::error);
            Observe(self, false);
            return value;
        }

        static bool IsDone(void* self)
        {
            const bool value = done.load()(self);
            if (value)
                Observe(self, false);
            return value;
        }

        template <class Target>
        static Method Bind(Method method, std::atomic<Target>& slot, Target wrapper)
        {
            Target expected = nullptr;
            const auto target = reinterpret_cast<Target>(method);
            if (slot.compare_exchange_strong(expected, target) || expected == target)
                return reinterpret_cast<Method>(wrapper);
            return method;
        }

    public:
        static Method Wrap(const char* name, Method method)
        {
            if (!name || !method) return method;
            if (std::strcmp(name, "UnityEngine.Networking.UnityWebRequest::get_responseCode()") == 0)
                return Bind(method, response, &ResponseCode);
            if (std::strcmp(name, "UnityEngine.Networking.UnityWebRequest::GetError()") == 0)
                return Bind(method, error, &TransportError);
            if constexpr (Inspect != nullptr)
                if (std::strcmp(name, "UnityEngine.Networking.UnityWebRequest::get_isDone()") == 0)
                    return Bind(method, done, &IsDone);
            if (std::strcmp(name, "UnityEngine.Networking.UnityWebRequest::BeginWebRequest()") == 0)
                return Bind(method, begin, &BeginRequest);
            if (std::strcmp(name, "UnityEngine.Networking.UnityWebRequest::Release()") == 0)
                return Bind(method, release, &ReleaseRequest);
            return method;
        }
    };
}
