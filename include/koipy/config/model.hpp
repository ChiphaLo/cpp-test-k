#pragma once

// Port of the parts of utils/src/config/model.rs that the ported modules use:
// the sort-order constants, `sort_alias`, and `SubConverterCfg`.

#include <optional>
#include <string>
#include <string_view>

#include "koipy/value.hpp"

namespace koipy::config {

inline constexpr std::string_view SORT_ORIGIN = "订阅原序";
inline constexpr std::string_view SORT_HTTP = "HTTP升序";
inline constexpr std::string_view SORT_HTTP_R = "HTTP降序";
inline constexpr std::string_view SORT_AVERAGE_SPEED = "平均速度升序";
inline constexpr std::string_view SORT_AVERAGE_SPEED_R = "平均速度降序";
inline constexpr std::string_view SORT_MAX_SPEED = "最大速度升序";
inline constexpr std::string_view SORT_MAX_SPEED_R = "最大速度降序";
inline constexpr std::string_view SORT_RTT = "RTT升序";
inline constexpr std::string_view SORT_RTT_R = "RTT降序";

/// Maps a sort name or short alias to its canonical sort order.
std::optional<std::string_view> sort_alias(std::string_view raw);

struct SubConverterTemplateCfg {
    std::string backend;
};

struct SubConverterCfg {
    bool enable = false;
    std::string mode = "builtin";
    SubConverterTemplateCfg template_;
    /// Free-form defaults; an empty mapping when unset.
    Value defaults = Value::object();

    /// True when the built-in converter is selected.
    bool islocal() const;

    /// Builds the config from a YAML/JSON value, applying field defaults like
    /// `#[serde(default)]`. Throws std::invalid_argument on a wrong field type.
    static SubConverterCfg from_value(const Value& value);
};

}  // namespace koipy::config
