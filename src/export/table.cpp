#include "koipy/export/table.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "koipy/error.hpp"
#include "koipy/localization/color.hpp"
#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"

namespace koipy::exporter {

Rgb getrgb(std::string_view hex) {
    auto fail = [] { return Error::draw("颜色值必须为十六进制"); };
    if (hex.empty() || hex[0] != '#') throw fail();
    auto body = hex.substr(1);
    if (body.size() != 6) throw fail();
    auto digit = [&](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        throw fail();
    };
    Rgb out{};
    for (int i = 0; i < 3; ++i) out[i] = std::uint8_t(digit(body[i * 2]) * 16 + digit(body[i * 2 + 1]));
    return out;
}

namespace color_resolver {
namespace {

std::optional<std::string> parse_csv_rgb(std::string_view text) {
    std::string csv(trim(replace_all(text, "，", ",")));
    if (csv.starts_with('(') && csv.ends_with(')') && csv.size() >= 2)
        csv = std::string(trim(std::string_view(csv).substr(1, csv.size() - 2)));
    if (csv.find(',') == std::string::npos) return std::nullopt;
    for (char32_t cp : utf8_decode(csv))
        if (unicode_is_alphabetic(cp)) return std::nullopt;
    auto parts = split(csv, ",");
    if (parts.size() < 3) return std::nullopt;
    int values[3];
    for (int i = 0; i < 3; ++i) {
        std::string_view part = trim(parts[std::size_t(i)]);
        if (part.empty()) return std::nullopt;
        auto v = rust_parse_f64(part);
        if (!v || !std::isfinite(*v)) return std::nullopt;
        double t = std::trunc(*v);
        if (!(t >= -0.0 && t <= 255.0)) return std::nullopt;
        values[i] = int(t);
    }
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", values[0], values[1], values[2]);
    return std::string(buf);
}

const Value& null_value() {
    static const Value v;
    return v;
}

}  // namespace

std::optional<std::string> normalize_color(std::string_view raw) {
    auto text = trim(raw);
    if (text.empty()) return std::nullopt;
    if (auto csv = parse_csv_rgb(text)) return csv;
    return localization::color::parse(text);
}

Value extract_script_style(const Value& payload) {
    Value out = Value::object();
    if (!payload.is_object()) return out;
    auto it = payload.find("Background");
    if (it == payload.end() || !it->is_string()) return out;
    auto bg = normalize_color(it->get<std::string>());
    if (!bg) return out;
    out["bg"] = *bg;
    return out;
}

const Value& get_cell_style(const Value& style_map, std::string_view key, std::size_t row,
                            std::optional<std::size_t> slave) {
    if (!style_map.is_object()) return null_value();
    auto it = style_map.find(std::string(key));
    if (it == style_map.end() || !it->is_array()) return null_value();
    if (row >= it->size()) return null_value();
    const Value& row_style = (*it)[row];
    if (!slave) return row_style;
    if (row_style.is_array()) return *slave < row_style.size() ? row_style[*slave] : null_value();
    if (*slave == 0 && row_style.is_object()) return row_style;
    return null_value();
}

config::Color resolve_background_color(const Value& style_map, std::string_view key, std::size_t row,
                                       const config::Color& fallback, std::optional<std::size_t> slave) {
    const Value& style = get_cell_style(style_map, key, row, slave);
    if (!style.is_object()) return fallback;
    auto it = style.find("bg");
    if (it == style.end() || !it->is_string()) return fallback;
    auto bg = normalize_color(it->get<std::string>());
    if (!bg) return fallback;
    config::Color c;
    c.value = *bg;
    c.end_color = *bg;
    c.alpha = fallback.alpha;
    return c;
}

}  // namespace color_resolver

bool color_eq(const config::Color& a, const config::Color& b) {
    return a.label == b.label && a.name == b.name && a.value == b.value && a.alpha == b.alpha &&
           a.end_color == b.end_color;
}

double atof(std::string_view s) {
    enum State { Start, Sign, Integer, Dot, Fraction, End };
    static const State table[6][5] = {
        {Start, Sign, Integer, Dot, End},   {End, End, Integer, Dot, End},   {End, End, Integer, Dot, End},
        {End, End, Fraction, End, End},     {End, End, Fraction, End, End},  {End, End, End, End, End},
    };
    State state = Start;
    std::uint64_t integer = 0, fraction = 0, scale = 1;  // i64 wrapping arithmetic
    std::int64_t sign = 1;
    for (char32_t c : utf8_decode(s)) {
        int col;
        if (is_unicode_whitespace(c))
            col = 0;
        else if (c == U'+' || c == U'-')
            col = 1;
        else if (c >= U'0' && c <= U'9')
            col = 2;
        else if (c == U'.')
            col = 3;
        else
            col = 4;
        state = table[state][col];
        if (state == Integer) {
            integer = integer * 10 + std::uint64_t(c - U'0');
        } else if (state == Fraction) {
            fraction = fraction * 10 + std::uint64_t(c - U'0');
            scale *= 10;
        } else if (state == Sign && c == U'-') {
            sign = -1;
        }
    }
    return double(sign) * (double(std::int64_t(integer)) + double(std::int64_t(fraction)) / double(std::int64_t(scale)));
}

std::string CellValue::display() const {
    if (!nested) return scalar;
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out += ", ";
        out += "'" + items[i] + "'";
    }
    return out + "]";
}

std::optional<std::string> CellValue::pick_representative() const {
    if (!nested) {
        auto t = trim(scalar);
        if (t.empty()) return std::nullopt;
        return std::string(t);
    }
    for (const auto& v : items) {
        auto t = trim(v);
        if (t != "" && t != "-" && t != "N/A") return std::string(t);
    }
    for (const auto& v : items) {
        auto t = trim(v);
        if (!t.empty()) return std::string(t);
    }
    return std::nullopt;
}

std::string CellValue::pick_compare() const {
    std::string t = pick_representative().value_or("-");
    if (t.empty() || t == "-" || t == "N/A") return "-";
    return t;
}

void InfoTable::insert(const std::string& key, std::vector<CellValue> column) {
    for (auto& e : entries_)
        if (e.first == key) {
            e.second = std::move(column);
            return;
        }
    entries_.emplace_back(key, std::move(column));
}

const std::vector<CellValue>* InfoTable::get(std::string_view key) const {
    for (const auto& e : entries_)
        if (e.first == key) return &e.second;
    return nullptr;
}

std::vector<CellValue>* InfoTable::get_mut(std::string_view key) {
    for (auto& e : entries_)
        if (e.first == key) return &e.second;
    return nullptr;
}

std::vector<std::string> InfoTable::keys() const {
    std::vector<std::string> out;
    for (const auto& e : entries_) out.push_back(e.first);
    return out;
}

std::optional<std::vector<CellValue>> InfoTable::remove(std::string_view key) {
    for (auto it = entries_.begin(); it != entries_.end(); ++it)
        if (it->first == key) {
            auto v = std::move(it->second);
            entries_.erase(it);
            return v;
        }
    return std::nullopt;
}

void InfoTable::insert_after(std::string_view after, const std::string& key, std::vector<CellValue> column) {
    std::size_t pos = entries_.size();
    for (std::size_t i = 0; i < entries_.size(); ++i)
        if (entries_[i].first == after) {
            pos = i + 1;
            break;
        }
    entries_.insert(entries_.begin() + std::ptrdiff_t(pos), Entry{key, std::move(column)});
}

bool requires_document(std::optional<std::pair<std::uint32_t, std::uint32_t>> size, bool force_document,
                       std::string_view pixel_threshold) {
    if (force_document) return true;
    if (!size) return true;
    auto [w, h] = *size;
    if (w == 0 || h == 0) return true;
    auto px = config::Pixel::from_threshold(pixel_threshold);
    auto pw = std::uint64_t(std::max<std::int64_t>(px.width, 0));
    auto ph = std::uint64_t(std::max<std::int64_t>(px.height, 0));
    return std::uint64_t(w) >= pw || std::uint64_t(h) >= ph;
}

}  // namespace koipy::exporter
