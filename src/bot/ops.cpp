#include "koipy/bot/ops.hpp"

#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace koipy::bot {

namespace {

std::atomic<std::size_t> g_chat{0}, g_guest{0}, g_backend{0};
std::atomic<std::uint64_t> g_peak{0};

std::atomic<std::size_t>& counter_for(ActiveWork kind) {
    switch (kind) {
        case ActiveWork::Chat:
            return g_chat;
        case ActiveWork::Guest:
            return g_guest;
        case ActiveWork::Backend:
            break;
    }
    return g_backend;
}

// memory_stats' physical_mem on Linux: resident pages from /proc/self/statm.
std::optional<std::uint64_t> current_rss() {
    std::ifstream in("/proc/self/statm");
    std::uint64_t size = 0, resident = 0;
    if (!(in >> size >> resident)) return std::nullopt;
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) return std::nullopt;
    return resident * static_cast<std::uint64_t>(page);
}

std::optional<std::uint64_t> system_peak_rss() {
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("VmHWM:", 0) != 0) continue;
        std::istringstream rest(line.substr(6));
        std::uint64_t kb = 0;
        if (!(rest >> kb)) return std::nullopt;
        return kb * 1024;
    }
    return std::nullopt;
}

}  // namespace

ActiveWorkGuard::ActiveWorkGuard(ActiveWork kind) : counter_(&counter_for(kind)) {
    counter_->fetch_add(1, std::memory_order_relaxed);
}

ActiveWorkGuard::~ActiveWorkGuard() { counter_->fetch_sub(1, std::memory_order_relaxed); }

ProcessUsage ProcessUsage::sample() {
    ProcessUsage usage;
    usage.rss = current_rss();
    std::optional<std::uint64_t> peak = system_peak_rss();
    if (!peak) peak = usage.rss;
    if (peak) {
        std::uint64_t prev = g_peak.load(std::memory_order_relaxed);
        while (prev < *peak && !g_peak.compare_exchange_weak(prev, *peak, std::memory_order_relaxed)) {
        }
    }
    std::uint64_t peak_rss = g_peak.load(std::memory_order_relaxed);
    if (peak_rss > 0) usage.peak_rss = peak_rss;
    usage.chat = g_chat.load(std::memory_order_relaxed);
    usage.guest = g_guest.load(std::memory_order_relaxed);
    usage.backend = g_backend.load(std::memory_order_relaxed);
    timespec ts{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0)
        usage.cpu_time = std::chrono::duration<double>(static_cast<double>(ts.tv_sec) + ts.tv_nsec / 1e9);
    return usage;
}

}  // namespace koipy::bot
