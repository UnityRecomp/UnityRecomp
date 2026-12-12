#include "../../recomp/xlat/unity_web_trace.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    struct Request { int64_t http; int32_t error; bool starts; bool done = false; };
    std::vector<std::tuple<uint64_t, std::string, int64_t>> seen;
    int released = 0;
    void Record(uint64_t id, const char* field, int64_t value) { seen.emplace_back(id, field, value); }
    int64_t Code(void* self) { return static_cast<Request*>(self)->http; }
    int64_t OtherCode(void*) { return 418; }
    int32_t Error(void* self) { return static_cast<Request*>(self)->error; }
    void* Begin(void* self) { return static_cast<Request*>(self)->starts ? self : nullptr; }
    void Release(void*) { ++released; }
    bool Done(void* self) { return static_cast<Request*>(self)->done; }
    std::vector<recomp::web::Snapshot> completed;
    recomp::web::Snapshot Inspect(void* self)
    {
        recomp::web::Snapshot snapshot;
        snapshot.done = Done(self);
        snapshot.http = Code(self);
        snapshot.error = Error(self);
        snapshot.retryAfter = 1;
        return snapshot;
    }
    void Complete(uint64_t id, int64_t elapsed, const recomp::web::Snapshot& snapshot)
    {
        assert(id != 0 && elapsed >= 0);
        completed.push_back(snapshot);
    }
    using Trace = recomp::web::Results<Record>;
    using DetailedTrace = recomp::web::Results<Record, Inspect, Complete>;
    using Method = recomp::web::Method;
}

int main()
{
    const char* statusName = "UnityEngine.Networking.UnityWebRequest::get_responseCode()";
    auto status = reinterpret_cast<decltype(&Code)>(Trace::Wrap(statusName, reinterpret_cast<Method>(&Code)));
    auto error = reinterpret_cast<decltype(&Error)>(Trace::Wrap(
        "UnityEngine.Networking.UnityWebRequest::GetError()", reinterpret_cast<Method>(&Error)));
    auto begin = reinterpret_cast<decltype(&Begin)>(Trace::Wrap(
        "UnityEngine.Networking.UnityWebRequest::BeginWebRequest()", reinterpret_cast<Method>(&Begin)));
    auto release = reinterpret_cast<decltype(&Release)>(Trace::Wrap(
        "UnityEngine.Networking.UnityWebRequest::Release()", reinterpret_cast<Method>(&Release)));
    Request first{503, 13, true}, second{503, 0, true}, failed{0, 5, false};
    assert(begin(&first) == &first && begin(&second) == &second);
    for (int i = 0; i != 20; ++i) assert(status(&first) == 503 && error(&first) == 13);
    assert(seen.size() == 2 && seen[0] == std::make_tuple(uint64_t(1), std::string("http"), int64_t(503))
           && seen[1] == std::make_tuple(uint64_t(1), std::string("error_enum"), int64_t(13)));
    puts("PASS repeated reads are deduplicated by request and result field");
    assert(status(&second) == 503 && seen.size() == 3 && std::get<0>(seen.back()) == 2);
    puts("PASS distinct requests with the same HTTP code remain distinct");
    release(&first);
    assert(released == 1 && begin(&first) == &first && status(&first) == 503 && std::get<0>(seen.back()) == 3);
    puts("PASS Release forwards and address reuse receives a new identifier");
    assert(begin(&failed) == nullptr && status(&failed) == 0 && error(&failed) == 5 && std::get<0>(seen.back()) == 0);
    puts("PASS failed native start is not counted as a tracked request");
    assert(Trace::Wrap("UnityEngine.Networking.UnityWebRequest::SetUrl(System.String)",
        reinterpret_cast<Method>(&Code)) == reinterpret_cast<Method>(&Code));
    assert(Trace::Wrap("UnityEngine.Networking.DownloadHandler::InternalGetByteArray(UnityEngine.Networking.DownloadHandler)",
        reinterpret_cast<Method>(&Code)) == reinterpret_cast<Method>(&Code));
    puts("PASS URL setters and response bodies are untouched");
    assert(Trace::Wrap(statusName, reinterpret_cast<Method>(&OtherCode)) == reinterpret_cast<Method>(&OtherCode));
    puts("PASS a distinct resolver target stays unwrapped");
    for (int i = 0; i < 300; ++i)
    {
        assert(begin(&first) == &first);
        first.http = 200;
        assert(status(&first) == 200);
        release(&first);
    }
    assert(seen.size() == 261 && released == 301);
    first.http = 503;
    assert(begin(&first) == &first && status(&first) == 503 && seen.size() == 262);
    puts("PASS HTTP successes are bounded independently of later failures");

    auto detailedBegin = reinterpret_cast<decltype(&Begin)>(DetailedTrace::Wrap(
        "UnityEngine.Networking.UnityWebRequest::BeginWebRequest()", reinterpret_cast<Method>(&Begin)));
    auto detailedDone = reinterpret_cast<decltype(&Done)>(DetailedTrace::Wrap(
        "UnityEngine.Networking.UnityWebRequest::get_isDone()", reinterpret_cast<Method>(&Done)));
    auto detailedRelease = reinterpret_cast<decltype(&Release)>(DetailedTrace::Wrap(
        "UnityEngine.Networking.UnityWebRequest::Release()", reinterpret_cast<Method>(&Release)));
    const auto detailedStatus = reinterpret_cast<decltype(&Code)>(
        DetailedTrace::Wrap(statusName, reinterpret_cast<Method>(&Code)));
    Request active{503, 0, true};
    assert(detailedBegin(&active) == &active && std::get<1>(seen.back()) == "begin");
    assert(!detailedDone(&active) && detailedStatus(&active) == 503 && completed.empty());
    active.done = true;
    assert(detailedDone(&active) && detailedStatus(&active) == 503 && completed.size() == 1);
    assert(completed[0].done == 1 && completed[0].http == 503 && completed[0].retryAfter == 1);
    detailedRelease(&active);
    assert(completed.size() == 1);
    assert(detailedBegin(&active) == &active);
    detailedRelease(&active);
    assert(completed.size() == 2 && completed[1].done == -1 && completed[1].retryAfter == -1);
    puts("PASS detailed trace records completion once and preserves unknowns at unobserved release");
}
