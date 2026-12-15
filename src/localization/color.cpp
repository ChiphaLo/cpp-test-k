#include "koipy/localization/color.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "koipy/strutil.hpp"

namespace koipy::localization::color {

namespace {

struct NamedColor {
    std::string_view name;
    std::uint32_t value;
};

constexpr NamedColor kNamedColors[] = {
    {"aliceblue", 0xF0F8FF},
    {"antiquewhite", 0xFAEBD7},
    {"aqua", 0x00FFFF},
    {"aquamarine", 0x7FFFD4},
    {"azure", 0xF0FFFF},
    {"beige", 0xF5F5DC},
    {"bisque", 0xFFE4C4},
    {"black", 0x000000},
    {"blanchedalmond", 0xFFEBCD},
    {"blue", 0x0000FF},
    {"blueviolet", 0x8A2BE2},
    {"brown", 0xA52A2A},
    {"burlywood", 0xDEB887},
    {"cadetblue", 0x5F9EA0},
    {"chartreuse", 0x7FFF00},
    {"chocolate", 0xD2691E},
    {"coral", 0xFF7F50},
    {"cornflowerblue", 0x6495ED},
    {"cornsilk", 0xFFF8DC},
    {"crimson", 0xDC143C},
    {"cyan", 0x00FFFF},
    {"darkblue", 0x00008B},
    {"darkcyan", 0x008B8B},
    {"darkgoldenrod", 0xB8860B},
    {"darkgray", 0xA9A9A9},
    {"darkgreen", 0x006400},
    {"darkgrey", 0xA9A9A9},
    {"darkkhaki", 0xBDB76B},
    {"darkmagenta", 0x8B008B},
    {"darkolivegreen", 0x556B2F},
    {"darkorange", 0xFF8C00},
    {"darkorchid", 0x9932CC},
    {"darkred", 0x8B0000},
    {"darksalmon", 0xE9967A},
    {"darkseagreen", 0x8FBC8F},
    {"darkslateblue", 0x483D8B},
    {"darkslategray", 0x2F4F4F},
    {"darkslategrey", 0x2F4F4F},
    {"darkturquoise", 0x00CED1},
    {"darkviolet", 0x9400D3},
    {"deeppink", 0xFF1493},
    {"deepskyblue", 0x00BFFF},
    {"dimgray", 0x696969},
    {"dimgrey", 0x696969},
    {"dodgerblue", 0x1E90FF},
    {"firebrick", 0xB22222},
    {"floralwhite", 0xFFFAF0},
    {"forestgreen", 0x228B22},
    {"fuchsia", 0xFF00FF},
    {"gainsboro", 0xDCDCDC},
    {"ghostwhite", 0xF8F8FF},
    {"gold", 0xFFD700},
    {"goldenrod", 0xDAA520},
    {"gray", 0x808080},
    {"green", 0x008000},
    {"greenyellow", 0xADFF2F},
    {"grey", 0x808080},
    {"honeydew", 0xF0FFF0},
    {"hotpink", 0xFF69B4},
    {"indianred", 0xCD5C5C},
    {"indigo", 0x4B0082},
    {"ivory", 0xFFFFF0},
    {"khaki", 0xF0E68C},
    {"lavender", 0xE6E6FA},
    {"lavenderblush", 0xFFF0F5},
    {"lawngreen", 0x7CFC00},
    {"lemonchiffon", 0xFFFACD},
    {"lightblue", 0xADD8E6},
    {"lightcoral", 0xF08080},
    {"lightcyan", 0xE0FFFF},
    {"lightgoldenrodyellow", 0xFAFAD2},
    {"lightgray", 0xD3D3D3},
    {"lightgreen", 0x90EE90},
    {"lightgrey", 0xD3D3D3},
    {"lightpink", 0xFFB6C1},
    {"lightsalmon", 0xFFA07A},
    {"lightseagreen", 0x20B2AA},
    {"lightskyblue", 0x87CEFA},
    {"lightslategray", 0x778899},
    {"lightslategrey", 0x778899},
    {"lightsteelblue", 0xB0C4DE},
    {"lightyellow", 0xFFFFE0},
    {"lime", 0x00FF00},
    {"limegreen", 0x32CD32},
    {"linen", 0xFAF0E6},
    {"magenta", 0xFF00FF},
    {"maroon", 0x800000},
    {"mediumaquamarine", 0x66CDAA},
    {"mediumblue", 0x0000CD},
    {"mediumorchid", 0xBA55D3},
    {"mediumpurple", 0x9370DB},
    {"mediumseagreen", 0x3CB371},
    {"mediumslateblue", 0x7B68EE},
    {"mediumspringgreen", 0x00FA9A},
    {"mediumturquoise", 0x48D1CC},
    {"mediumvioletred", 0xC71585},
    {"midnightblue", 0x191970},
    {"mintcream", 0xF5FFFA},
    {"mistyrose", 0xFFE4E1},
    {"moccasin", 0xFFE4B5},
    {"navajowhite", 0xFFDEAD},
    {"navy", 0x000080},
    {"oldlace", 0xFDF5E6},
    {"olive", 0x808000},
    {"olivedrab", 0x6B8E23},
    {"orange", 0xFFA500},
    {"orangered", 0xFF4500},
    {"orchid", 0xDA70D6},
    {"palegoldenrod", 0xEEE8AA},
    {"palegreen", 0x98FB98},
    {"paleturquoise", 0xAFEEEE},
    {"palevioletred", 0xDB7093},
    {"papayawhip", 0xFFEFD5},
    {"peachpuff", 0xFFDAB9},
    {"peru", 0xCD853F},
    {"pink", 0xFFC0CB},
    {"plum", 0xDDA0DD},
    {"powderblue", 0xB0E0E6},
    {"purple", 0x800080},
    {"rebeccapurple", 0x663399},
    {"red", 0xFF0000},
    {"rosybrown", 0xBC8F8F},
    {"royalblue", 0x4169E1},
    {"saddlebrown", 0x8B4513},
    {"salmon", 0xFA8072},
    {"sandybrown", 0xF4A460},
    {"seagreen", 0x2E8B57},
    {"seashell", 0xFFF5EE},
    {"sienna", 0xA0522D},
    {"silver", 0xC0C0C0},
    {"skyblue", 0x87CEEB},
    {"slateblue", 0x6A5ACD},
    {"slategray", 0x708090},
    {"slategrey", 0x708090},
    {"snow", 0xFFFAFA},
    {"springgreen", 0x00FF7F},
    {"steelblue", 0x4682B4},
    {"tan", 0xD2B48C},
    {"teal", 0x008080},
    {"thistle", 0xD8BFD8},
    {"tomato", 0xFF6347},
    {"turquoise", 0x40E0D0},
    {"violet", 0xEE82EE},
    {"wheat", 0xF5DEB3},
    {"white", 0xFFFFFF},
    {"whitesmoke", 0xF5F5F5},
    {"yellow", 0xFFFF00},
    {"yellowgreen", 0x9ACD32},
};

std::string hex3(unsigned r, unsigned g, unsigned b) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", r & 0xFF, g & 0xFF, b & 0xFF);
    return buf;
}

std::optional<std::string_view> strip_fn(std::string_view value, std::string_view name) {
    if (value.substr(0, name.size()) != name) return std::nullopt;
    value.remove_prefix(name.size());
    if (value.empty() || value.front() != '(') return std::nullopt;
    value.remove_prefix(1);
    if (value.empty() || value.back() != ')') return std::nullopt;
    value.remove_suffix(1);
    return value;
}

std::optional<unsigned> nibble(char32_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return std::nullopt;
}

std::optional<std::string> parse_hex(std::string_view hex) {
    std::u32string chars = utf8_decode(hex);
    if (chars.size() == 3 || chars.size() == 4) {
        auto r = nibble(chars[0]), g = nibble(chars[1]), b = nibble(chars[2]);
        if (!r || !g || !b) return std::nullopt;
        return hex3(*r * 17, *g * 17, *b * 17);
    }
    if (chars.size() == 6 || chars.size() == 8) {
        unsigned out[3];
        for (int i = 0; i < 3; ++i) {
            auto hi = nibble(chars[i * 2]), lo = nibble(chars[i * 2 + 1]);
            if (!hi || !lo) return std::nullopt;
            out[i] = *hi * 16 + *lo;
        }
        return hex3(out[0], out[1], out[2]);
    }
    return std::nullopt;
}

// `(v).round().clamp(0.0, 255.0) as u8` (NaN becomes 0).
unsigned to_channel(double v) {
    double r = std::round(v);
    if (std::isnan(r)) return 0;
    return static_cast<unsigned>(std::clamp(r, 0.0, 255.0));
}

std::vector<std::string_view> split_trim(std::string_view inner) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        auto comma = inner.find(',', start);
        parts.push_back(trim(inner.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start)));
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return parts;
}

std::optional<unsigned> parse_channel(std::string_view text) {
    if (!text.empty() && text.back() == '%') {
        auto v = rust_parse_f64(trim(text.substr(0, text.size() - 1)));
        if (!v) return std::nullopt;
        return to_channel(*v / 100.0 * 255.0);
    }
    auto v = rust_parse_f64(text);
    if (!v) return std::nullopt;
    return to_channel(*v);
}

std::optional<std::string> parse_rgb_tuple(std::string_view inner) {
    auto parts = split_trim(inner);
    if (parts.size() < 3) return std::nullopt;
    unsigned out[3];
    for (int i = 0; i < 3; ++i) {
        auto ch = parse_channel(parts[i]);
        if (!ch) return std::nullopt;
        out[i] = *ch;
    }
    return hex3(out[0], out[1], out[2]);
}

// str::trim_end_matches with a literal pattern.
std::string_view trim_end_matches(std::string_view text, std::string_view pattern) {
    while (text.size() >= pattern.size() && text.substr(text.size() - pattern.size()) == pattern) {
        text.remove_suffix(pattern.size());
    }
    return text;
}

double rem_euclid(double a, double b) {
    double r = std::fmod(a, b);
    return r < 0.0 ? r + std::fabs(b) : r;
}

std::optional<std::string> parse_hsl_tuple(std::string_view inner) {
    auto parts = split_trim(inner);
    if (parts.size() < 3) return std::nullopt;
    auto h = rust_parse_f64(trim(trim_end_matches(trim(parts[0]), "deg")));
    auto s = rust_parse_f64(trim(trim_end_matches(trim(parts[1]), "%")));
    auto l = rust_parse_f64(trim(trim_end_matches(trim(parts[2]), "%")));
    if (!h || !s || !l) return std::nullopt;
    // f64::clamp keeps NaN.
    auto clamp01 = [](double v) { return std::isnan(v) ? v : std::clamp(v, 0.0, 1.0); };
    double sat = clamp01(*s / 100.0);
    double light = clamp01(*l / 100.0);
    double hue = rem_euclid(*h, 360.0) / 360.0;
    double m2 = light <= 0.5 ? light * (1.0 + sat) : light + sat - light * sat;
    double m1 = 2.0 * light - m2;
    auto channel = [&](double x) {
        if (x < 0.0) x += 1.0;
        if (x > 1.0) x -= 1.0;
        double v;
        if (x * 6.0 < 1.0) {
            v = m1 + (m2 - m1) * x * 6.0;
        } else if (x * 2.0 < 1.0) {
            v = m2;
        } else if (x * 3.0 < 2.0) {
            v = m1 + (m2 - m1) * (2.0 / 3.0 - x) * 6.0;
        } else {
            v = m1;
        }
        return to_channel(v * 255.0);
    };
    return hex3(channel(hue + 1.0 / 3.0), channel(hue), channel(hue - 1.0 / 3.0));
}

}  // namespace

std::optional<std::string> parse(std::string_view raw) {
    std::string_view value = trim(raw);
    if (value.empty()) return std::nullopt;
    if (value.size() == 6 && std::all_of(value.begin(), value.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); })) {
        return "#" + ascii_lower(value);
    }
    if (value.front() == '#') return parse_hex(value.substr(1));
    std::string lower = ascii_lower(value);
    if (auto inner = strip_fn(lower, "rgb")) return parse_rgb_tuple(*inner);
    if (auto inner = strip_fn(lower, "rgba")) return parse_rgb_tuple(*inner);
    if (auto inner = strip_fn(lower, "hsl")) return parse_hsl_tuple(*inner);
    if (auto inner = strip_fn(lower, "hsla")) return parse_hsl_tuple(*inner);
    return named(lower);
}

std::optional<std::string> named(std::string_view name) {
    std::string lower = ascii_lower(name);
    for (const auto& entry : kNamedColors) {
        if (entry.name == lower) return hex3(entry.value >> 16, (entry.value >> 8) & 0xFF, entry.value & 0xFF);
    }
    return std::nullopt;
}

}  // namespace koipy::localization::color
