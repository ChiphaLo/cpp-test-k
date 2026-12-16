#include "koipy/bot/config_selector.hpp"

#include "koipy/localization/pack.hpp"
#include "koipy/parser/command.hpp"
#include "koipy/parser/yaml_path.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot::config_selector {

namespace {

using parser::YamlPathHandler;

std::string t(const localization::LanguagePack& lang, std::string_view key, std::string_view fallback) {
    return lang.get_or(key, fallback);
}

bool valid_path(std::string_view text) {
    try {
        parser::validate_path(text);
        return true;
    } catch (const parser::PathError&) {
        return false;
    }
}

InlineButton close_button(const localization::LanguagePack& lang) {
    return InlineButton::localized(t(lang, "b_close", "❌关闭页面"), std::string(api::KEYBOARD_CLOSE));
}
InlineButton comeback_button(const localization::LanguagePack& lang) {
    return InlineButton::localized(t(lang, "b_comeback", "🔙 返回上一层"), std::string(api::COMEBACK));
}
InlineButton comeback2_button(const localization::LanguagePack& lang) {
    return InlineButton::localized(t(lang, "b_comeback2", "🔙 返回预览"), std::string(api::CFG_PAGE) + "1");
}
InlineButton edit_button(const localization::LanguagePack& lang) {
    return InlineButton::localized(t(lang, "b_edit_conf", "✏️修改配置"), std::string(api::CFG_EDIT));
}
InlineButton del_button(const localization::LanguagePack& lang) {
    return InlineButton::localized(t(lang, "b_del_conf", "🗑️删除配置"), std::string(api::CFG_DEL));
}

Value value_at(const Value& raw, std::string_view path) {
    try {
        const auto handler = YamlPathHandler::from_value(raw);
        return handler.get_value(path);
    } catch (const parser::PathError& e) {
        throw ConfigPageError(e.what());
    }
}

bool is_container(const Value& v) { return v.is_array() || v.is_object(); }

Keyboard list_board(const localization::LanguagePack& lang, const Value& parsed, std::int64_t page_num,
                    bool with_comeback) {
    const auto ct = render_items(parsed);
    std::vector<std::string> call_content;
    call_content.reserve(ct.size());
    for (std::size_t i = 0; i < ct.size(); ++i) call_content.push_back(std::to_string(i));
    Keyboard board = page_frame(PageLang::from_pack(lang), api::CFG_PAGE, api::CFG_CT, ct, SPLIT, page_num, ROW,
                                COLUMN, &call_content);
    std::vector<InlineButton> tail;
    if (with_comeback) tail.push_back(comeback_button(lang));
    tail.push_back(close_button(lang));
    board.push_back(std::move(tail));
    return board;
}

ConfigPage render_value(const localization::LanguagePack& lang, const Value& value, const std::string& path) {
    std::string text = build_path_text(lang, path);
    if (is_container(value)) return ConfigPage{std::move(text), list_board(lang, value, 1, true)};
    const std::string type_text = parser::value_type_display(parser::detect_type(value));
    text += "\n" + t(lang, "type", "类型：") + " `" + type_text + "`\n" + t(lang, "value", "值：") + " `" +
            py_str(value) + "`";
    return ConfigPage{std::move(text),
                      {{edit_button(lang)}, {del_button(lang)}, {comeback_button(lang), close_button(lang)}}};
}

std::string root_path() { return YamlPathHandler::ROOT_PATH; }

}  // namespace

std::optional<std::string> path_extract(const localization::LanguagePack& lang, std::string_view text) {
    if (valid_path(text)) return std::string(text);
    if (text.ends_with('\n')) {
        const auto stripped = text.substr(0, text.size() - 1);
        if (valid_path(stripped)) return std::string(stripped);
    }
    const std::string marker = t(lang, "cfg1", "路径： ");
    if (marker.empty()) return std::nullopt;
    // str::split(marker).nth(1): the text between the first and second marker.
    const auto first = text.find(marker);
    if (first == std::string_view::npos) return std::nullopt;
    std::string_view after = text.substr(first + marker.size());
    const auto second = after.find(marker);
    if (second != std::string_view::npos) after = after.substr(0, second);
    const auto nl = after.find('\n');
    const std::string line(trim(after.substr(0, nl)));
    if (line.empty()) return std::nullopt;
    return line;
}

std::string build_path_text(const localization::LanguagePack& lang, std::string_view path) {
    const std::string p(path);
    return t(lang, "cfg2", "") + t(lang, "cfg1", "路径： ") + p + "\n" + t(lang, "get_value", "获取该配置的指令：") +
           "`/get " + p + "`\n" + t(lang, "set_value", "设置该配置的指令：") + "`/set " + p + " <value>`";
}

std::vector<std::string> render_items(const Value& parsed) {
    std::vector<std::string> out;
    if (parsed.is_array()) {
        std::size_t i = 0;
        for (const auto& item : parsed) out.push_back(ConfigButtonLabel::render(i++, item));
    } else if (parsed.is_object()) {
        std::size_t i = 0;
        for (auto it = parsed.begin(); it != parsed.end(); ++it) out.push_back(ConfigButtonLabel::render(i++, Value(it.key())));
    }
    return out;
}

Keyboard result_board(const localization::LanguagePack& lang) {
    return {{comeback2_button(lang),
             InlineButton::localized(t(lang, "b_reload_conf", "🔄重载配置"), std::string(api::CFG_RELOAD_PAGE))}};
}

std::string py_str(const Value& value) {
    if (value.is_null()) return "None";
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    if (value.is_number()) return number_to_string(value);
    if (value.is_string()) return value.get<std::string>();
    std::string text = to_yaml_string(value);
    while (!text.empty() && (text.back() == '\n' || text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        text.pop_back();
    return text;
}

ConfigPage page(const localization::LanguagePack& lang, const Value& raw, std::string_view message_text,
                std::int64_t page_num) {
    const std::string panel = t(lang, "panel", "");
    std::string path;
    if (page_num == 1 && !panel.empty() && message_text.find(panel) != std::string_view::npos) {
        path = root_path();
    } else {
        path = path_extract(lang, message_text).value_or(root_path());
    }
    const Value parsed = value_at(raw, path);
    if (!is_container(parsed)) throw ConfigPageError("Invalid data type");
    return ConfigPage{build_path_text(lang, path), list_board(lang, parsed, page_num, false)};
}

ConfigPage accept(const localization::LanguagePack& lang, const Value& raw, std::string_view message_text,
                  std::string_view idx) {
    const std::string path = path_extract(lang, message_text).value_or(root_path());
    const Value parsed = value_at(raw, path);
    if (parsed.is_array()) {
        const auto index = parse_u64(idx);
        if (!index) throw ConfigPageError("Invalid index: " + std::string(idx));
        if (*index >= parsed.size()) throw ConfigPageError("Index out of range: " + std::string(idx));
        return render_value(lang, parsed.at(*index), path + "[" + std::to_string(*index) + "]");
    }
    if (parsed.is_object()) {
        std::size_t i = 0;
        for (auto it = parsed.begin(); it != parsed.end(); ++it, ++i) {
            if (std::to_string(i) != idx) continue;
            const std::string_view base = std::string_view(path).ends_with('.')
                                              ? std::string_view(path).substr(0, path.size() - 1)
                                              : std::string_view(path);
            return render_value(lang, it.value(), std::string(base) + "." + py_str(Value(it.key())));
        }
        // No such index (for example the "back" pseudo index): render the whole level.
        return render_value(lang, parsed, path);
    }
    throw ConfigPageError("Invalid data type");
}

std::optional<ConfigPage> come_back(const localization::LanguagePack& lang, const Value& raw,
                                    std::string_view message_text) {
    const auto path = path_extract(lang, message_text);
    if (!path || *path == YamlPathHandler::ROOT_PATH) return std::nullopt;
    value_at(raw, *path);
    const auto dot = path->rfind('.');
    std::string parent = dot == std::string::npos ? std::string() : path->substr(0, dot);
    if (parent == "$") parent = root_path();
    const Value value = value_at(raw, parent);
    return render_value(lang, value, parent);
}

std::optional<std::string> delete_target(const localization::LanguagePack& lang, std::string_view message_text) {
    return path_extract(lang, message_text);
}

}  // namespace koipy::bot::config_selector
