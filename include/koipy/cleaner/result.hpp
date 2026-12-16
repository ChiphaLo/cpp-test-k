#pragma once

// Port of utils/src/cleaner/result.rs: formats, sorts and summarizes the
// result table of one speed-test task before it is drawn or sent.

#include <memory>
#include <string>
#include <string_view>

#include "koipy/localization/pack.hpp"
#include "koipy/value.hpp"

namespace koipy::cleaner {

/// Key for style information associated with result cells.
inline constexpr std::string_view CELL_STYLE_KEY = "_cell_styles";

class ResultCleaner {
public:
    ResultCleaner(std::shared_ptr<const localization::LanguagePack> lang, std::string_view speed_format);

    /// Normalizes protocol names, sorts rows, formats cells, marks Sudoku UDP.
    Value start(Value data, std::string_view sort) const;
    std::string format_size(double size) const;
    void sort(Value& data, std::string_view sort_str) const;
    void padding(Value& data) const;
    void convert_proxy_typename(Value& data) const;
    void calc_used(Value& data) const;
    void koipy_summary(Value& data) const;

private:
    std::string k(std::string_view key, std::string_view fallback) const;
    void sort_by_item(Value& data, const std::string& item, bool reverse) const;

    std::shared_ptr<const localization::LanguagePack> lang_;
    double base_;
    double resize_;
    const char* const* size_units_;
    std::string_view speed_format_;
};

/// Display name for a proxy protocol ("ss" -> "Shadowsocks").
std::string normalize_proxy_type(const Value& value);

/// result.rs `py_str`: Python-like text of a JSON value (numbers in serde_json form).
std::string result_py_str(const Value& value);

}  // namespace koipy::cleaner
