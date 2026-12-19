// Ports of utils/src/export/{color,helper,data,delivery}.rs: colors and cell
// styles, numeric cell parsing, the report table model, and photo/document choice.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/config/model.hpp"
#include "koipy/export/image.hpp"
#include "koipy/value.hpp"

namespace koipy::exporter {

// color::getrgb: strict "#rrggbb"; throws Error::draw("颜色值必须为十六进制").
Rgb getrgb(std::string_view hexcolor);

inline constexpr std::string_view STYLE_KEY = "_cell_styles";

namespace color_resolver {
std::optional<std::string> normalize_color(std::string_view raw);
Value extract_script_style(const Value& payload);
// Returns null when no style applies.
const Value& get_cell_style(const Value& style_map, std::string_view key, std::size_t row,
                            std::optional<std::size_t> slave);
config::Color resolve_background_color(const Value& style_map, std::string_view key, std::size_t row,
                                       const config::Color& fallback, std::optional<std::size_t> slave);
}  // namespace color_resolver

bool color_eq(const config::Color& a, const config::Color& b);

// helper.rs
double atof(std::string_view s);
template <class T>
std::pair<std::size_t, std::size_t> count_continuous_elements(const std::vector<T>& l1, std::size_t index) {
    if (l1.empty()) return {0, 0};
    index = std::min(index, l1.size() - 1);
    const T& target = l1[index];
    std::size_t left = 0, i = index;
    while (i > 0 && l1[i - 1] == target) {
        ++left;
        --i;
    }
    std::size_t right = 0, j = index + 1;
    while (j < l1.size() && l1[j] == target) {
        ++right;
        ++j;
    }
    return {left, right};
}

// data.rs
struct CellValue {
    bool nested = false;
    std::string scalar;
    std::vector<std::string> items;

    static CellValue make_scalar(std::string s) { return {false, std::move(s), {}}; }
    static CellValue make_nested(std::vector<std::string> items) { return {true, {}, std::move(items)}; }

    std::string display() const;
    std::optional<std::string> pick_representative() const;
    std::string pick_compare() const;
    const std::vector<std::string>* as_nested() const { return nested ? &items : nullptr; }
    bool operator==(const CellValue&) const = default;
};

class InfoTable {
public:
    using Entry = std::pair<std::string, std::vector<CellValue>>;
    void insert(const std::string& key, std::vector<CellValue> column);
    const std::vector<CellValue>* get(std::string_view key) const;
    std::vector<CellValue>* get_mut(std::string_view key);
    std::vector<std::string> keys() const;
    const std::vector<Entry>& entries() const { return entries_; }
    std::size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }
    std::optional<std::vector<CellValue>> remove(std::string_view key);
    void insert_after(std::string_view after, const std::string& key, std::vector<CellValue> column);
    bool operator==(const InfoTable&) const = default;

private:
    std::vector<Entry> entries_;
};

// delivery.rs
bool requires_document(std::optional<std::pair<std::uint32_t, std::uint32_t>> size, bool force_document,
                       std::string_view pixel_threshold);

}  // namespace koipy::exporter
