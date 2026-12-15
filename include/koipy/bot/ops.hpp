// Port of the process accounting in bot/src/ops.rs (ActiveWork / ProcessUsage).
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace koipy::bot {

enum class ActiveWork { Chat, Guest, Backend };

// Counts one running job while alive.
class ActiveWorkGuard {
public:
    explicit ActiveWorkGuard(ActiveWork kind);
    ~ActiveWorkGuard();
    ActiveWorkGuard(const ActiveWorkGuard&) = delete;
    ActiveWorkGuard& operator=(const ActiveWorkGuard&) = delete;

private:
    std::atomic<std::size_t>* counter_;
};

struct ProcessUsage {
    std::size_t chat = 0, guest = 0, backend = 0;
    std::optional<std::uint64_t> rss, peak_rss;  // bytes
    std::optional<std::chrono::duration<double>> cpu_time;

    static ProcessUsage sample();
};

}  // namespace koipy::bot
