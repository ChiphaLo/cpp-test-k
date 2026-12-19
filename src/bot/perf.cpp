#include "koipy/bot/perf.hpp"

#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <system_error>

#include <unistd.h>

#include "koipy/log.hpp"

namespace koipy::bot {
namespace perf {
namespace {

const char* label(RenderSource source) { return source == RenderSource::Video ? "video render" : "image render"; }

const char* name(RenderSource source) {
    switch (source) {
        case RenderSource::Task: return "task";
        case RenderSource::Guest: return "guest";
        case RenderSource::Realtime: return "realtime";
        case RenderSource::Checkslaves: return "checkslaves";
        case RenderSource::Demo: return "demo";
        case RenderSource::Video: return "video";
    }
    return "task";
}

std::string fmt(const char* format, double value) {
    char buf[64];
    std::snprintf(buf, sizeof buf, format, value);
    return buf;
}

double seconds_of(Duration d) { return std::chrono::duration<double>(d).count(); }

std::string format_memory(std::optional<std::uint64_t> rss, std::optional<std::int64_t> rss_delta,
                          std::optional<std::uint64_t> rss_peak, std::optional<std::int64_t> rss_peak_delta) {
    if (!rss && !rss_peak) return {};
    return "|rss=" + format_optional_bytes(rss) + "|rss_delta=" + format_optional_byte_delta(rss_delta) +
           "|rss_peak=" + format_optional_bytes(rss_peak) +
           "|rss_peak_delta=" + format_optional_byte_delta(rss_peak_delta);
}

}  // namespace

std::int64_t delta(std::uint64_t before, std::uint64_t after) {
    return after >= before ? static_cast<std::int64_t>(after - before) : -static_cast<std::int64_t>(before - after);
}

std::string format_duration(Duration duration) {
    const double seconds = seconds_of(duration);
    const double millis = seconds * 1000.0;
    if (millis < 1000.0) return fmt("%.0fms", millis);
    if (seconds < 60.0) return fmt("%.2fs", seconds);
    if (seconds < 3600.0) {
        const double whole_minutes = std::floor(seconds / 60.0);
        return fmt("%.0fm ", whole_minutes) + fmt("%.2fs", seconds - whole_minutes * 60.0);
    }
    const double whole_hours = std::floor(seconds / 3600.0);
    const double whole_minutes = std::floor((seconds - whole_hours * 3600.0) / 60.0);
    return fmt("%.0fh ", whole_hours) + fmt("%.0fm", whole_minutes);
}

std::string format_bytes(std::uint64_t bytes) {
    constexpr std::uint64_t KIB = 1024, MIB = KIB * 1024, GIB = MIB * 1024;
    if (bytes < KIB) return std::to_string(bytes) + "B";
    if (bytes < MIB) return fmt("%.1fKiB", static_cast<double>(bytes) / KIB);
    if (bytes < GIB) return fmt("%.1fMiB", static_cast<double>(bytes) / MIB);
    return fmt("%.2fGiB", static_cast<double>(bytes) / GIB);
}

std::string format_optional_duration(std::optional<Duration> value) {
    return value ? format_duration(*value) : "n/a";
}

std::string format_optional_percent(std::optional<double> value) {
    return value ? fmt("%.1f%%", *value) : "n/a";
}

std::string format_optional_bytes(std::optional<std::uint64_t> value) { return value ? format_bytes(*value) : "n/a"; }

std::string format_optional_byte_delta(std::optional<std::int64_t> value) {
    if (!value) return "n/a";
    const std::uint64_t magnitude =
        *value < 0 ? static_cast<std::uint64_t>(-(*value + 1)) + 1 : static_cast<std::uint64_t>(*value);
    return (*value < 0 ? "-" : "") + format_bytes(magnitude);
}

std::string format_report(RenderSource source, std::pair<std::uint32_t, std::uint32_t> size, std::size_t nodes,
                          std::size_t bytes, Duration elapsed, std::optional<Duration> cpu,
                          std::optional<double> cpu_pct, std::optional<std::uint64_t> rss,
                          std::optional<std::int64_t> rss_delta, std::optional<std::uint64_t> rss_peak,
                          std::optional<std::int64_t> rss_peak_delta) {
    return std::string(label(source)) + " source=" + name(source) + "|size=" + std::to_string(size.first) + "x" +
           std::to_string(size.second) + "|nodes=" + std::to_string(nodes) +
           "|bytes=" + format_bytes(static_cast<std::uint64_t>(bytes)) + "|elapsed=" + format_duration(elapsed) +
           "|cpu=" + format_optional_duration(cpu) + "|cpu_pct=" + format_optional_percent(cpu_pct) +
           format_memory(rss, rss_delta, rss_peak, rss_peak_delta);
}

std::optional<std::uint64_t> current_rss() {
#if defined(__linux__)
    std::ifstream statm("/proc/self/statm");
    std::uint64_t size = 0, resident = 0;
    if (!(statm >> size >> resident)) return std::nullopt;
    const long page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) return std::nullopt;
    return resident * static_cast<std::uint64_t>(page);
#else
    return std::nullopt;
#endif
}

std::optional<Duration> thread_cpu_time() {
#if defined(CLOCK_THREAD_CPUTIME_ID)
    timespec ts{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return std::nullopt;
    return std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec);
#else
    return std::nullopt;
#endif
}

}  // namespace perf

struct RenderTimer::MemorySampler {
    std::optional<std::uint64_t> baseline;
    std::atomic<std::uint64_t> peak{0};
    std::mutex mu;
    std::condition_variable wake;
    bool stop = false;
    std::thread thread;

    MemorySampler() : baseline(perf::current_rss()) {
        peak.store(baseline.value_or(0));
        if (!baseline) return;
        try {
            thread = std::thread([this] { run(); });
        } catch (const std::system_error&) {
            // Like upstream, a sampler thread that cannot start just leaves the peak at the baseline.
        }
    }

    ~MemorySampler() { stop_and_join(); }

    void bump() {
        if (auto rss = perf::current_rss()) {
            std::uint64_t seen = peak.load(std::memory_order_relaxed);
            while (*rss > seen && !peak.compare_exchange_weak(seen, *rss, std::memory_order_relaxed)) {
            }
        }
    }

    void run() {
        std::unique_lock lock(mu);
        while (!stop) {
            lock.unlock();
            bump();
            lock.lock();
            wake.wait_for(lock, std::chrono::milliseconds(10), [this] { return stop; });
        }
        lock.unlock();
        bump();
    }

    void stop_and_join() {
        {
            std::lock_guard lock(mu);
            stop = true;
        }
        wake.notify_all();
        if (thread.joinable()) thread.join();
    }
};

RenderTimer::RenderTimer(RenderSource source, bool memory_monitor)
    : source_(source), started_(std::chrono::steady_clock::now()), cpu_started_(perf::thread_cpu_time()) {
    if (memory_monitor) memory_ = std::make_unique<MemorySampler>();
}

RenderTimer::RenderTimer(RenderTimer&&) noexcept = default;
RenderTimer::~RenderTimer() = default;

RenderTimer RenderTimer::start(RenderSource source, bool memory_monitor) { return RenderTimer(source, memory_monitor); }

std::string RenderTimer::report(std::pair<std::uint32_t, std::uint32_t> size, std::size_t nodes, std::size_t bytes) {
    const auto elapsed =
        std::chrono::duration_cast<perf::Duration>(std::chrono::steady_clock::now() - started_);
    std::optional<perf::Duration> cpu;
    if (cpu_started_) {
        if (auto now = perf::thread_cpu_time(); now && *now >= *cpu_started_) cpu = *now - *cpu_started_;
    }
    std::optional<double> cpu_pct;
    if (cpu && elapsed.count() > 0) {
        cpu_pct = std::chrono::duration<double>(*cpu).count() / std::chrono::duration<double>(elapsed).count() * 100.0;
    }
    std::optional<std::uint64_t> rss, rss_peak;
    std::optional<std::int64_t> rss_delta, rss_peak_delta;
    if (memory_) {
        memory_->stop_and_join();
        rss = perf::current_rss();
        const auto baseline = memory_->baseline;
        if (baseline) rss_peak = memory_->peak.load();
        if (baseline && rss) rss_delta = perf::delta(*baseline, *rss);
        if (baseline && rss_peak) rss_peak_delta = perf::delta(*baseline, *rss_peak);
        memory_.reset();
    }
    return perf::format_report(source_, size, nodes, bytes, elapsed, cpu, cpu_pct, rss, rss_delta, rss_peak,
                               rss_peak_delta);
}

void RenderTimer::finish(std::pair<std::uint32_t, std::uint32_t> size, std::size_t nodes, std::size_t bytes) {
    log::info(report(size, nodes, bytes));
}

}  // namespace koipy::bot
