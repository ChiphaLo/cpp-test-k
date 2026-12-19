// Port of bot/src/miaospeed/health.rs: bounded backend health checks that
// retry transient failures in smaller batches.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/config/model.hpp"
#include "koipy/types/ipcheck.hpp"

namespace koipy::bot {

// Status emoji for one probe result.
std::string_view classify_health(const types::NetworkMetrics& m);

// One probe of one backend: TCP sampling on the first attempt (when `tcp`),
// then a ping task.
types::NetworkMetrics probe_backend(const config::MiaoSpeedSlave& slave, types::NetworkMetrics m,
                                    std::uint32_t attempt, const config::HealtCheckCfg& cfg,
                                    std::string_view invoker, std::string_view unsupported, bool tcp);

// Checks every MiaoSpeed backend; results keep the input order. `progress`
// gets a status line every 2 s while probes run.
std::vector<types::NetworkMetrics> health_check(const std::vector<config::ParsedSlave>& slaves,
                                                const config::HealtCheckCfg& cfg, std::string_view invoker,
                                                std::string_view unsupported, bool tcp,
                                                const std::function<void(std::string)>& progress);

}  // namespace koipy::bot
