// Port of bot/src/query/config_selector.rs: paged keyboards for browsing and
// editing the bot configuration with "/api/config" buttons.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "koipy/bot/keyboard.hpp"
#include "koipy/value.hpp"

namespace koipy::localization {
class LanguagePack;
}

namespace koipy::bot::config_selector {

inline constexpr std::size_t ROW = 5;
inline constexpr std::size_t COLUMN = 2;
inline constexpr std::string_view SPLIT = "?c=";

struct ConfigPage {
    std::string text;
    Keyboard board;
    bool operator==(const ConfigPage&) const = default;
};

// Errors carry the upstream String message ("Invalid data type", "Invalid index: x", ...).
class ConfigPageError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

std::optional<std::string> path_extract(const localization::LanguagePack& lang, std::string_view text);
std::string build_path_text(const localization::LanguagePack& lang, std::string_view path);
std::vector<std::string> render_items(const Value& parsed);
Keyboard result_board(const localization::LanguagePack& lang);
// Python str() of a YAML value: None/True/False, numbers, bare strings, YAML text otherwise.
std::string py_str(const Value& value);

ConfigPage page(const localization::LanguagePack& lang, const Value& raw, std::string_view message_text,
                std::int64_t page_num);
ConfigPage accept(const localization::LanguagePack& lang, const Value& raw, std::string_view message_text,
                  std::string_view idx);
std::optional<ConfigPage> come_back(const localization::LanguagePack& lang, const Value& raw,
                                    std::string_view message_text);
std::optional<std::string> delete_target(const localization::LanguagePack& lang, std::string_view message_text);

}  // namespace koipy::bot::config_selector
