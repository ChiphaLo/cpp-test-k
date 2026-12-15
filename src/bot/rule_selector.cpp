#include "koipy/bot/rule_selector.hpp"

#include "koipy/json_writer.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

namespace {

std::string t(const localization::LanguagePack& lang, std::string_view key, std::string_view fallback) {
    const std::string* value = lang.get(key);
    if (value && !value->empty()) return *value;
    return std::string(fallback);
}

InlineButton close_button(const localization::LanguagePack& lang) {
    return InlineButton::localized(t(lang, "b_close", "❌关闭页面"), std::string(api::RULE_CLOSE));
}

std::string yaml_number(const Value& value) {
    if (value.is_number_unsigned()) return std::to_string(value.get<std::uint64_t>());
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    double f = value.get<double>();
    if (std::isnan(f)) return ".nan";
    if (std::isinf(f)) return f < 0 ? "-.inf" : ".inf";
    return ryu_format(f);
}

}  // namespace

std::vector<std::string> visible_rule_names(const std::vector<config::Rule>& rules, std::int64_t owner) {
    std::vector<std::string> out;
    for (const auto& rule : rules)
        if ((owner == ADMIN_CODE || rule.owner.value_or(-1) == owner) && rule.name) out.push_back(*rule.name);
    return out;
}

Keyboard rule_list_board(const localization::LanguagePack& lang, const std::vector<std::string>& names,
                         std::int64_t page) {
    Keyboard board = page_frame(PageLang::from_pack(lang), api::RULE_SETTING_PAGE, api::RULE_SETTING, names, "",
                                page, 5, 1, &names);
    if (names.empty()) board.clear();
    board.push_back({InlineButton::localized(t(lang, "rule16", "➕新建规则"), std::string(api::RULE_NEW)),
                     close_button(lang)});
    return board;
}

Keyboard rule_command_board(const localization::LanguagePack& lang, const std::vector<std::string>& names) {
    return rule_list_board(lang, names, 1);
}

Keyboard rule_detail_board(const localization::LanguagePack& lang, std::string_view name, std::int64_t page) {
    std::string page_text = std::to_string(page);
    std::string n(name);
    return {{InlineButton::localized(t(lang, "b_comeback", "🔙 返回上一层"),
                                     build_from_api(api::RULE_SETTING_PAGE, {{"page", page_text}})),
             InlineButton::localized(t(lang, "b_edit_rule_url", "✏️修改URL"),
                                     build_from_api(api::RULE_SETTING, {{"action", "edit"}, {"name", n}})),
             InlineButton::localized(t(lang, "b_del_rule", "🗑️删除规则"),
                                     build_from_api(api::RULE_SETTING, {{"action", "del"}, {"name", n}}))},
            {close_button(lang)}};
}

std::string yaml_value_debug(const Value& value) {
    switch (value.type()) {
        case Value::value_t::null:
        case Value::value_t::discarded:
        case Value::value_t::binary:
            return "Null";
        case Value::value_t::boolean:
            return std::string("Bool(") + (value.get<bool>() ? "true" : "false") + ")";
        case Value::value_t::number_integer:
        case Value::value_t::number_unsigned:
        case Value::value_t::number_float:
            return "Number(" + yaml_number(value) + ")";
        case Value::value_t::string:
            return "String(" + rust_debug_str(value.get_ref<const std::string&>()) + ")";
        case Value::value_t::array: {
            std::string out = "Sequence [";
            bool first = true;
            for (const auto& item : value) {
                if (!first) out += ", ";
                first = false;
                out += yaml_value_debug(item);
            }
            return out + "]";
        }
        case Value::value_t::object: {
            std::string out = "Mapping {";
            bool first = true;
            for (auto it = value.begin(); it != value.end(); ++it) {
                if (!first) out += ", ";
                first = false;
                out += rust_debug_str(it.key()) + ": " + yaml_value_debug(it.value());
            }
            return out + "}";
        }
    }
    return "Null";
}

std::string format_rule(const config::Rule& rule) {
    auto debug_strings = [](const std::vector<std::string>& items) {
        std::string out = "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i) out += ", ";
            out += rust_debug_str(items[i]);
        }
        return out + "]";
    };
    return "Rule.name: `" + rule.name.value_or("None") + "`\nRule.url: `" + rule.url.value_or("None") +
           "`\nRule.script: `" + debug_strings(rule.script) + "`\nRule.slaveid: `" + debug_strings(rule.slaveid) +
           "`\nRule.runtime: `" + (rule.runtime ? "Some(" + yaml_value_debug(*rule.runtime) + ")" : "None") +
           "`\nRule.owner: `" + (rule.owner ? "Some(" + std::to_string(*rule.owner) + ")" : "None") + "`";
}

std::string rust_str_replace(std::string_view text, std::string_view from, std::string_view to) {
    if (!from.empty()) return replace_all(text, from, to);
    // "".matches positions: before every char and at the end.
    std::string out(to);
    for (char32_t cp : utf8_decode(text)) {
        utf8_append(out, cp);
        out.append(to);
    }
    return out;
}

}  // namespace koipy::bot
