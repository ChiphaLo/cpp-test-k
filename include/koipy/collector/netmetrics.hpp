// Port of utils/src/collector/netmetrics.rs: TCP connect sampling of an
// endpoint and the statistics over the samples.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/types/ipcheck.hpp"

namespace koipy::collector {

// Stop after this many failed samples in a row.
inline constexpr std::size_t MAX_CONSECUTIVE_FAILURES = 2;

// Classifies average latency; zero and below count as invalid.
std::string_view classify_status(double avg_rtt);

types::NetworkMetrics finalize_metrics(const std::vector<double>& rtts, std::size_t failed_attempts,
                                       std::size_t num_samples, std::optional<std::string_view> sid,
                                       std::string_view name, std::string_view timestamp);

// Local time as %Y-%m-%dT%H:%M:%S.
std::string local_timestamp();

// Opens and closes `num_samples` TCP connections, `interval` apart.
types::NetworkMetrics sample_endpoint(const std::string& host, std::uint16_t port, std::size_t num_samples,
                                      std::chrono::milliseconds timeout, std::optional<std::string_view> sid,
                                      std::optional<std::string_view> name, std::chrono::milliseconds interval,
                                      std::size_t max_failures);

types::NetworkMetrics measure_network_metrics(const std::string& host, std::uint16_t port, std::size_t num_samples,
                                              double timeout_secs, std::optional<std::string_view> sid,
                                              std::optional<std::string_view> name);

}  // namespace koipy::collector
