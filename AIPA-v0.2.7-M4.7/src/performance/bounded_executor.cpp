#include "aipa/performance/bounded_executor.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace aipa {

void BoundedExecutor::parallel_for(const std::size_t item_count,
                                   const std::size_t max_workers,
                                   const std::function<void(std::size_t)>& task) {
    if (item_count == 0U) return;
    if (max_workers == 0U || max_workers > kMaxWorkers) {
        throw std::invalid_argument("BoundedExecutor worker count must be in [1, 4]");
    }
    const std::size_t worker_count = std::min(item_count, max_workers);
    if (worker_count == 1U) {
        for (std::size_t i = 0; i < item_count; ++i) task(i);
        return;
    }

    std::atomic<std::size_t> next{0U};
    std::atomic<bool> stop{false};
    std::exception_ptr first_exception;
    std::mutex exception_mutex;
    std::vector<std::thread> workers;
    workers.reserve(worker_count);

    try {
        for (std::size_t worker = 0; worker < worker_count; ++worker) {
            workers.emplace_back([&] {
                while (!stop.load(std::memory_order_relaxed)) {
                    const std::size_t index = next.fetch_add(1U, std::memory_order_relaxed);
                    if (index >= item_count) break;
                    try {
                        task(index);
                    } catch (...) {
                        {
                            std::lock_guard lock(exception_mutex);
                            if (!first_exception) first_exception = std::current_exception();
                        }
                        stop.store(true, std::memory_order_relaxed);
                        break;
                    }
                }
            });
        }
    } catch (...) {
        // A thread-construction failure must still join any workers that were
        // already launched; destroying a joinable std::thread would terminate.
        stop.store(true, std::memory_order_relaxed);
        for (auto& worker : workers) if (worker.joinable()) worker.join();
        throw;
    }
    for (auto& worker : workers) if (worker.joinable()) worker.join();
    if (first_exception) std::rethrow_exception(first_exception);
}

} // namespace aipa
