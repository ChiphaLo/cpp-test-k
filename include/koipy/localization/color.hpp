// Port of utils/src/localization/color.rs: color expressions to "#rrggbb".
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace koipy::localization::color {

// Parses "ff0000", "#f00", "#rrggbbaa", rgb()/rgba(), hsl()/hsla() and CSS
// color names (ASCII case-insensitive). Returns "#rrggbb" in lowercase.
std::optional<std::string> parse(std::string_view raw);
// Looks up a CSS color name.
std::optional<std::string> named(std::string_view name);

}  // namespace koipy::localization::color
