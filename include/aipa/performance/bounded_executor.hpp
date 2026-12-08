#pragma once

#include <cstddef>
#include <functional>

namespace aipa {

// Runs indexed work using at most max_workers threads. Results are expected to
// be written into caller-owned, index-stable slots so completion order cannot
// affect output ordering.
class BoundedExecutor {
public:
    static constexpr std::size_t kMaxWorkers = 4U;

    static void parallel_for(std::size_t item_count,
                             std::size_t max_workers,
                             const std::function<void(std::size_t)>& task);
};

} // namespace aipa
