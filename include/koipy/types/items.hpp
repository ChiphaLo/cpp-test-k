// Port of utils/src/types/items.rs: built-in test items and script items.
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/config/model.hpp"

namespace koipy::types {

inline constexpr std::string_view USPEED_ITEMS[] = {"USPEED_AVERAGE", "USPEED_MAX", "USPEED_PER_SECOND"};
inline constexpr std::string_view SPEED_ITEMS[] = {"SPEED_AVERAGE",  "SPEED_MAX",  "SPEED_PER_SECOND",
                                                   "USPEED_AVERAGE", "USPEED_MAX", "USPEED_PER_SECOND"};
inline constexpr std::string_view GEO_ITEMS[] = {"GEOIP_INBOUND", "GEOIP_OUTBOUND"};
inline constexpr std::string_view PING_ITEMS[] = {
    "TEST_PING_CONN",      "TEST_PING_RTT",        "TEST_PING_MAX_RTT",     "TEST_PING_SD_RTT",
    "TEST_PING_SD_CONN",   "TEST_PING_TOTAL_RTT",  "TEST_PING_TOTAL_CONN",  "TEST_PING_PACKET_LOSS",
    "TEST_HTTP_CODE",      "UDP_TYPE",             "TEST_HIJACK_DETECTION", "TEST_PING_MAX_CONN"};
// Catalog of built-in test items.
inline constexpr std::string_view BUILTIN_ITEMS[] = {
    "SPEED_AVERAGE",        "SPEED_MAX",          "SPEED_PER_SECOND",    "USPEED_AVERAGE",
    "USPEED_MAX",           "USPEED_PER_SECOND",  "TEST_PING_CONN",      "TEST_PING_RTT",
    "TEST_PING_MAX_RTT",    "TEST_PING_SD_RTT",   "TEST_PING_SD_CONN",   "TEST_PING_TOTAL_RTT",
    "TEST_PING_TOTAL_CONN", "TEST_PING_PACKET_LOSS", "TEST_HTTP_CODE",   "UDP_TYPE",
    "TEST_HIJACK_DETECTION", "TEST_PING_MAX_CONN"};

bool is_uspeed_item(std::string_view name);
bool is_speed_item(std::string_view name);
bool is_geo_item(std::string_view name);
bool is_ping_item(std::string_view name);
bool is_builtin_item(std::string_view name);

// The gofunc script (with its sort rank) for a built-in item.
std::optional<config::Script> builtin_script_for(std::string_view name);

// The default geographic lookup script (decoded from DEFAULT_GEOIP_PATH).
std::string default_geo_script();

// A file's contents when the argument names a regular file, else the text itself.
std::string resolve_path_or_content(std::string_view path_or_content);

// Test item available for task selection.
struct ItemType {
    std::string name = "BASE";
    std::optional<config::Script> script;

    bool operator==(const ItemType&) const = default;

    static ItemType base() { return ItemType{}; }
    static ItemType script_item() { return ItemType{"TEST_SCRIPT", std::nullopt}; }
    static ItemType from_name(std::string_view name);
    static ItemType from_script(const config::Script& script);
    static ItemType from_str(std::string_view itemstr, const config::KoiConfig& koicfg);
};

// Presets for the built-in task commands.
struct BuiltinItemPresetCatalog {
    static std::span<const std::string_view> items(std::string_view preset);
    static std::span<const std::string_view> command_names(std::string_view command);
};

std::optional<ItemType> merge_item_by_name(std::string_view item_str);
std::optional<ItemType> script_item_from_scripts(std::string_view item_str, const std::vector<config::Script>& scripts);
// Stable sort by script rank (no script counts as rank 0).
void sort_items_by_rank(std::vector<ItemType>& items);
std::vector<std::string> script_names(const config::ScriptCfg& config);

}  // namespace koipy::types
