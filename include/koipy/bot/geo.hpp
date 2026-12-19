// Port of bot/src/backend/geo.rs: the entry and exit tables of a topology
// (GEOIP_INBOUND / GEOIP_OUTBOUND) test, for one backend and across backends.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "koipy/bot/results.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/value.hpp"

namespace koipy::bot::geo {

std::string normalize_proxy_type(const Value& value);
// Masks `mask_level` IPv4 octets, or the last four IPv6 groups; "" when not an address.
std::string ip_mask(std::string_view ip_str, std::size_t mask_level);
// "46", "4", "6" or "" from IPv4Stack / IPv6Stack.
std::string get_stack(const Value& payload);

// Builds {"inbound": {...}, "outbound": {...}} for one backend's raw result slots.
Value cleaning_geo(const std::vector<Value>& res, const SlaveRuntimeOption& runtime, const ResultKeys& keys);

// Flattens several backends' cleaning_geo outputs into one table.
Value cleaning_geo_multi(const std::vector<std::optional<Value>>& geo_results,
                         const std::vector<std::string>& slave_names, const ResultKeys& keys);

}  // namespace koipy::bot::geo
