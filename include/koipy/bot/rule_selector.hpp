// Port of bot/src/query/rule_selector.rs and the formatting in command/impls/rule.rs.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "koipy/bot/keyboard.hpp"
#include "koipy/config/model.hpp"

namespace koipy::bot {

inline constexpr std::int64_t ADMIN_CODE = 0;
inline constexpr const char* BUILDIN_RULES[] = {"analyze", "full", "test", "speed", "ping", "re"};

std::vector<std::string> visible_rule_names(const std::vector<config::Rule>& rules, std::int64_t owner);
Keyboard rule_list_board(const localization::LanguagePack& lang, const std::vector<std::string>& names,
                         std::int64_t page);
Keyboard rule_command_board(const localization::LanguagePack& lang, const std::vector<std::string>& names);
Keyboard rule_detail_board(const localization::LanguagePack& lang, std::string_view name, std::int64_t page);

// serde_yaml::Value's Debug output ("Mapping {\"a\": Number(1)}").
std::string yaml_value_debug(const Value& value);
// The "Rule.name: `...`" block shown by /rule <name>.
std::string format_rule(const config::Rule& rule);
// Rust str::replace, including the empty-pattern case.
std::string rust_str_replace(std::string_view text, std::string_view from, std::string_view to);

}  // namespace koipy::bot
