#include "koipy/types/cache.hpp"

#include <algorithm>

namespace koipy::types {

Clock system_clock() {
    return [] {
        static const auto origin = std::chrono::steady_clock::now();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - origin).count();
    };
}

void CheckSlaveCache::record(NetworkMetrics& metric, std::int64_t ttl) {
    std::lock_guard lock(mu_);
    if (ttl <= 0) {
        inner_.clear();
        return;
    }
    record_at(metric, clock_());
}

void CheckSlaveCache::record_at(NetworkMetrics& metric, double now) {
    if (metric.id.empty()) return;
    const auto* previous = inner_.get(metric.id);
    const std::uint32_t prev = previous ? previous->second.consecutive_failures : 0;
    if (metric.counts_as_failure()) {
        metric.consecutive_failures = prev == UINT32_MAX ? prev : prev + 1;  // saturating_add
    } else {
        metric.consecutive_failures = 0;
    }
    inner_.insert(metric.id, {now, metric});
}

void CheckSlaveCache::record(std::vector<NetworkMetrics>& metrics, std::int64_t ttl) {
    std::lock_guard lock(mu_);
    if (ttl <= 0) {
        inner_.clear();
        return;
    }
    const double now = clock_();  // one timestamp per round, like upstream
    for (auto& metric : metrics) record_at(metric, now);
}

NetworkMetricResult CheckSlaveCache::snapshot(std::int64_t ttl) const {
    std::lock_guard lock(mu_);
    const double limit = static_cast<double>(std::clamp<std::int64_t>(ttl, 0, 86400));
    const double now = clock_();
    NetworkMetricResult result;
    for (const auto& [id, entry] : inner_.entries()) {
        if (now - entry.first < limit) result.metrics.push_back(entry.second);
    }
    return result;
}

double* CheckSlaveCache::recorded_at(const std::string& id) {
    std::lock_guard lock(mu_);
    auto* entry = inner_.get_mut(id);
    return entry ? &entry->first : nullptr;
}

}  // namespace koipy::types
