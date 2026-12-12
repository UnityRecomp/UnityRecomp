#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <utility>

#include "initialization/initialization.h"

int main()
{
    using namespace google::play::initialization;
    auto promise = std::make_shared<std::promise<InitializeResult>>();
    auto resultFuture = promise->get_future();
    // The standalone probe has no association with a third-party Play package.
    GooglePlayInitialize([promise](InitializeResult result) {
        promise->set_value(std::move(result));
    });

    if (resultFuture.wait_for(std::chrono::seconds(15)) != std::future_status::ready)
    {
        std::fputs("GooglePlayInitialize did not complete within 15 seconds\n", stderr);
        return 124;
    }

    const auto result = resultFuture.get();
    std::printf("GooglePlayInitialize code=%d\n", static_cast<int>(result.code()));
    if (!result.ok())
        return 1;

    std::printf("environment=%d form_factor=%d\n", static_cast<int>(result.value().environment),
                static_cast<int>(result.value().form_factor));
    return 0;
}
