// Render performance metrics (port of bot/src/perf.rs).
//
// A RenderTimer measures one render (wall time, the rendering thread's CPU time and,
// when image.memoryMonitor is on, the process's resident memory sampled every 10 ms
// on a helper thread) and logs one INFO line when finished.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace koipy::bot {

// Origin of a rendered image or video.
enum class RenderSource { Task, Guest, Realtime, Checkslaves, Demo, Video };

namespace perf {

using Duration = std::chrono::nanoseconds;

std::string format_duration(Duration duration);
std::string format_bytes(std::uint64_t bytes);
std::string format_optional_duration(std::optional<Duration> value);
std::string format_optional_percent(std::optional<double> value);
std::string format_optional_bytes(std::optional<std::uint64_t> value);
std::string format_optional_byte_delta(std::optional<std::int64_t> value);

std::string format_report(RenderSource source, std::pair<std::uint32_t, std::uint32_t> size, std::size_t nodes,
                          std::size_t bytes, Duration elapsed, std::optional<Duration> cpu,
                          std::optional<double> cpu_pct, std::optional<std::uint64_t> rss,
                          std::optional<std::int64_t> rss_delta, std::optional<std::uint64_t> rss_peak,
                          std::optional<std::int64_t> rss_peak_delta);

// Resident set size of this process, when the platform reports it.
std::optional<std::uint64_t> current_rss();
// after - before as a signed byte count.
std::int64_t delta(std::uint64_t before, std::uint64_t after);
// CPU time used so far by the calling thread, when the platform reports it.
std::optional<Duration> thread_cpu_time();

}  // namespace perf

// Measures one render and emits an INFO performance line on finish().
class RenderTimer {
public:
    static RenderTimer start(RenderSource source, bool memory_monitor);

    RenderTimer(RenderTimer&&) noexcept;
    RenderTimer& operator=(RenderTimer&&) = delete;
    RenderTimer(const RenderTimer&) = delete;
    ~RenderTimer();

    // Builds the summary line (stopping the memory sampler) without logging it.
    std::string report(std::pair<std::uint32_t, std::uint32_t> size, std::size_t nodes, std::size_t bytes);
    // Logs the summary line at INFO.
    void finish(std::pair<std::uint32_t, std::uint32_t> size, std::size_t nodes, std::size_t bytes);

    bool memory_monitor_running() const { return static_cast<bool>(memory_); }

private:
    struct MemorySampler;
    RenderTimer(RenderSource source, bool memory_monitor);

    RenderSource source_;
    std::chrono::steady_clock::time_point started_;
    std::optional<perf::Duration> cpu_started_;
    std::unique_ptr<MemorySampler> memory_;
};

}  // namespace koipy::bot
