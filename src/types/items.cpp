#include "koipy/types/items.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "koipy/log.hpp"
#include "koipy/resolve.hpp"
#include "koipy/strutil.hpp"

namespace koipy::types {
namespace {

template <std::size_t N>
bool in(const std::string_view (&list)[N], std::string_view name) {
    return std::find(std::begin(list), std::end(list), name) != std::end(list);
}

constexpr std::string_view PRESET_PING[] = {"TEST_PING_RTT", "TEST_PING_CONN", "TEST_PING_MAX_RTT", "TEST_PING_SD_RTT",
                                            "TEST_PING_PACKET_LOSS"};
constexpr std::string_view PRESET_SPEED[] = {"TEST_PING_RTT",    "TEST_PING_CONN", "SPEED_AVERAGE",        "SPEED_MAX",
                                             "SPEED_PER_SECOND", "UDP_TYPE",       "TEST_HIJACK_DETECTION"};
constexpr std::string_view PRESET_USPEED[] = {"TEST_PING_RTT", "TEST_PING_CONN",    "USPEED_AVERAGE",
                                              "USPEED_MAX",    "USPEED_PER_SECOND", "UDP_TYPE"};
constexpr std::string_view PRESET_ALL[] = {"TEST_PING_RTT", "TEST_PING_CONN",   "TEST_PING_SD_RTT", "TEST_PING_MAX_RTT",
                                           "SPEED_AVERAGE", "SPEED_MAX",        "SPEED_PER_SECOND", "UDP_TYPE"};
constexpr std::string_view COMMAND_SPEED[] = {"TEST_PING_RTT", "TEST_PING_CONN",   "SPEED_AVERAGE",
                                              "SPEED_MAX",     "SPEED_PER_SECOND", "UDP_TYPE"};

}  // namespace

bool is_uspeed_item(std::string_view name) { return in(USPEED_ITEMS, name); }
bool is_speed_item(std::string_view name) { return in(SPEED_ITEMS, name); }
bool is_geo_item(std::string_view name) { return in(GEO_ITEMS, name); }
bool is_ping_item(std::string_view name) { return in(PING_ITEMS, name); }
bool is_builtin_item(std::string_view name) { return in(BUILTIN_ITEMS, name); }

std::optional<config::Script> builtin_script_for(std::string_view name) {
    static const std::pair<std::string_view, std::int64_t> RANKS[] = {
        {"SPEED_AVERAGE", -97},         {"SPEED_MAX", -96},           {"SPEED_PER_SECOND", -95},
        {"USPEED_AVERAGE", -94},        {"USPEED_MAX", -93},          {"USPEED_PER_SECOND", -92},
        {"TEST_PING_CONN", -99},        {"TEST_PING_RTT", -100},      {"TEST_PING_MAX_RTT", -100},
        {"TEST_PING_MAX_CONN", -100},   {"TEST_PING_SD_RTT", -98},    {"TEST_PING_SD_CONN", -98},
        {"TEST_PING_TOTAL_RTT", -100},  {"TEST_PING_TOTAL_CONN", -100}, {"TEST_HTTP_CODE", -100},
        {"TEST_PING_PACKET_LOSS", 0},   {"UDP_TYPE", 100},            {"TEST_HIJACK_DETECTION", 1},
    };
    for (const auto& [item, rank] : RANKS) {
        if (item == name) {
            config::Script script;
            script.type = std::string(config::SCRIPT_TYPE_GOFUNC);
            script.name = std::string(item);
            script.rank = rank;
            return script;
        }
    }
    return std::nullopt;
}

std::string default_geo_script() { return resolve_geoip_script(config::DEFAULT_GEOIP_PATH); }

std::string resolve_path_or_content(std::string_view path_or_content) {
    if (path_or_content.empty()) return "";
    std::error_code ec;
    const std::filesystem::path path{std::string(path_or_content)};
    if (std::filesystem::is_regular_file(path, ec)) {
        std::ifstream in(path, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        // read_to_string(..).unwrap_or_default(): invalid UTF-8 reads as "".
        if (!in.bad() && is_valid_utf8(content)) return content;
        return "";
    }
    return std::string(path_or_content);
}

ItemType ItemType::from_name(std::string_view name) { return ItemType{std::string(name), builtin_script_for(name)}; }

ItemType ItemType::from_script(const config::Script& script) {
    ItemType item = script_item();
    config::Script copy = script;
    if (copy.type == config::SCRIPT_TYPE_GOFUNC) {
        bool matched;
        if (copy.name == "GEOIP_INBOUND" || copy.name == "GEOIP_OUTBOUND") {
            // gofunc 的 GEOIP 是内置实现，强制使用内置 geoip 脚本。
            copy.content = default_geo_script();
            matched = true;
        } else {
            matched = builtin_script_for(copy.name).has_value();
        }
        if (matched) {
            item.name = copy.name;
        } else {
            log::warn("Can not match the script item:  " + copy.name);
        }
    } else if (copy.type == config::SCRIPT_TYPE_GOJAJS) {
        copy.content = resolve_path_or_content(copy.content);
    } else {
        log::warn("Can not match the script type:  " + copy.type);
    }
    item.script = std::move(copy);
    if (is_geo_item(item.script->name)) item.name = item.script->name;
    return item;
}

ItemType ItemType::from_str(std::string_view itemstr, const config::KoiConfig& koicfg) {
    for (const auto& script : koicfg.scripts()) {
        if (script.name == itemstr) {
            config::Script resolved = script;
            resolved.content = resolve_path_or_content(script.content);
            return from_script(resolved);
        }
    }
    return script_item();
}

std::span<const std::string_view> BuiltinItemPresetCatalog::items(std::string_view preset) {
    if (preset == "ping") return PRESET_PING;
    if (preset == "speed") return PRESET_SPEED;
    if (preset == "uspeed") return PRESET_USPEED;
    if (preset == "topo") return GEO_ITEMS;
    if (preset == "all") return PRESET_ALL;
    return {};
}

std::span<const std::string_view> BuiltinItemPresetCatalog::command_names(std::string_view command) {
    if (command == "analyze" || command == "topo") return GEO_ITEMS;
    if (command == "speed") return COMMAND_SPEED;
    if (command == "uspeed") return PRESET_USPEED;
    return {};
}

std::optional<ItemType> merge_item_by_name(std::string_view item_str) {
    if (builtin_script_for(item_str)) return ItemType::from_name(item_str);
    if (item_str == "GEOIP_INBOUND" || item_str == "GEOIP_OUTBOUND") {
        config::Script script;
        script.type = std::string(config::SCRIPT_TYPE_GOJAJS);
        script.name = std::string(item_str);
        script.rank = 1;
        script.content = default_geo_script();
        script.content = resolve_path_or_content(script.content);
        return ItemType{std::string(item_str), std::move(script)};
    }
    if (item_str == "TEST_SCRIPT") return ItemType::script_item();
    return std::nullopt;
}

std::optional<ItemType> script_item_from_scripts(std::string_view item_str,
                                                 const std::vector<config::Script>& scripts) {
    for (const auto& s : scripts) {
        if (s.name == item_str) return ItemType::from_script(s);
    }
    return std::nullopt;
}

void sort_items_by_rank(std::vector<ItemType>& items) {
    std::stable_sort(items.begin(), items.end(), [](const ItemType& a, const ItemType& b) {
        const auto ra = a.script ? a.script->rank : 0;
        const auto rb = b.script ? b.script->rank : 0;
        return ra < rb;
    });
}

std::vector<std::string> script_names(const config::ScriptCfg& config) {
    std::vector<std::string> names;
    for (const auto& s : config.scripts) names.push_back(s.name);
    return names;
}

}  // namespace koipy::types
