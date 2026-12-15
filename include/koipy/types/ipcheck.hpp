// Port of utils/src/types/ipcheck.rs: backend health measurements.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/serde.hpp"
#include "koipy/value.hpp"

namespace koipy::types {

// Reachability classification for a network endpoint.
struct NetworkStatus {
    static constexpr std::string_view ALIVE = "🟩";
    static constexpr std::string_view ALIVE2 = "🟨";
    static constexpr std::string_view ALIVE3 = "🟧";
    static constexpr std::string_view SLOW = "🧊";
    static constexpr std::string_view DEAD = "❌";
    // Indicates an invalid measurement (upstream spelling).
    static constexpr std::string_view INVAILD = "🔴";
};

// Measurements collected for one endpoint. A default-constructed value equals
// `na()`, like upstream's `Default` impl.
struct NetworkMetrics {
    static constexpr const char* serde_name = "NetworkMetrics";

    std::string id;
    std::string name;
    std::string status = std::string(NetworkStatus::DEAD);
    std::string timestamp;
    std::string version;
    double min_rtt = -1.0;
    double avg_rtt = -1.0;
    double max_rtt = -1.0;
    double url_test = -1.0;
    double median_rtt = -1.0;
    std::string error;
    std::string first_error;
    std::uint32_t retries = 0;
    std::uint32_t consecutive_failures = 0;
    double connect_ms = 0.0;
    double total_ms = 0.0;
    double packet_loss = -1.0;
    double jitter = -1.0;
    std::int64_t successful_samples = 0;
    std::int64_t failed_samples = 0;
    double std_dev_rtt = -1.0;
    double percentile_95_rtt = -1.0;
    std::optional<std::string> unsupported;

    bool operator==(const NetworkMetrics&) const = default;

    static NetworkMetrics na() { return NetworkMetrics{}; }

    bool available() const;
    bool counts_as_failure() const;
    static std::string format_ms(double ms);
    NetworkMetrics& mark_unsupported(std::string_view text);
    bool is_present() const;

    template <class V>
    void serde_fields(V& v) {
        v("id", id);
        v("name", name);
        v("status", status);
        v("timestamp", timestamp);
        v("version", version);
        v("min_rtt", min_rtt);
        v("avg_rtt", avg_rtt);
        v("max_rtt", max_rtt);
        v("url_test", url_test);
        v("median_rtt", median_rtt);
        v("error", error);
        v("first_error", first_error);
        v("retries", retries);
        v("consecutive_failures", consecutive_failures);
        v("connect_ms", connect_ms);
        v("total_ms", total_ms);
        v("packet_loss", packet_loss);
        v("jitter", jitter);
        v("successful_samples", successful_samples);
        v("failed_samples", failed_samples);
        v("std_dev_rtt", std_dev_rtt);
        v("percentile_95_rtt", percentile_95_rtt);
        v("unsupported", unsupported);
    }
};

// Collection of endpoint health measurements.
struct NetworkMetricResult {
    static constexpr const char* serde_name = "NetworkMetricResult";

    std::vector<NetworkMetrics> metrics;
    std::vector<Value> slaves;

    bool operator==(const NetworkMetricResult&) const = default;

    // Usable only when it has both metrics and slaves.
    bool is_truthy() const { return !metrics.empty() && !slaves.empty(); }
    // Compact JSON, like `to_compact_json(serde_yaml::to_value(self))`.
    std::string to_json() const;

    template <class V>
    void serde_fields(V& v) {
        v("metrics", metrics);
        v("slaves", slaves);
    }
};

}  // namespace koipy::types
