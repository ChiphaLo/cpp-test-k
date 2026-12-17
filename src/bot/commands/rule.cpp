// Port of bot/src/command/impls/rule.rs.
#include <algorithm>

#include "koipy/bot/command.hpp"
#include "koipy/bot/rule_selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/bot/text_utils.hpp"
#include "koipy/cleaner/cleaner.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

std::string rule_menu_text(const AppState& state, bool empty) {
    if (empty) return lang_text(state, "rule8") + "\n" + lang_text(state, "help_rule");
    return lang_text(state, "rule7");
}

namespace {

std::int64_t owner_of(const MessageContext& ctx, const config::KoiConfig& config) {
    std::int64_t sender_id = ctx.sender_id.value_or(-1);
    std::optional<std::string_view> username;
    if (ctx.sender_username) username = *ctx.sender_username;
    return is_admin_actor(config.admin, sender_id, username) ? ADMIN_CODE : sender_id;
}

std::string backtick_list(const std::vector<std::string>& names) {
    if (names.empty()) return "``";
    return "`" + join(names, "` `") + "`";
}

std::vector<config::Rule>::iterator find_rule(std::vector<config::Rule>& rules, const std::string& name) {
    return std::find_if(rules.begin(), rules.end(), [&](const config::Rule& r) { return r.name == name; });
}

}  // namespace

std::string print_rule(const AppState& state, const std::string& rulename, std::int64_t owner, ChatKind chat_kind) {
    auto config = state.config();
    auto it = std::find_if(config->rules.begin(), config->rules.end(),
                           [&](const config::Rule& r) { return r.name == rulename; });
    if (it == config->rules.end()) return {};
    if (it->owner.value_or(-1) != owner && owner != ADMIN_CODE) return lang_text(state, "rule3");
    std::string text = format_rule(*it);
    if (chat_kind != ChatKind::Private && it->url) text = rust_str_replace(text, *it->url, lang_text(state, "rule13"));
    return text;
}

namespace handlers {

std::vector<Action> rule_new(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> args = getargs(ctx.text, ' ');
    std::int64_t sender_id = ctx.sender_id.value_or(-1);
    std::int64_t owner = owner_of(ctx, *state.config());

    if (args.size() < 2) {
        std::vector<std::string> names = visible_rule_names(state.config()->rules, owner);
        std::string text = rule_menu_text(state, names.empty());
        return {keyboard(std::move(text), rule_command_board(*state.language(), names))};
    }

    const std::string& maybe_url = args[1];
    std::optional<std::string> url = cleaner::parse_url(maybe_url);
    if (!url) {
        std::string ruleinfo = print_rule(state, maybe_url, owner, ctx.chat_kind);
        if (ruleinfo.empty()) return {plain(lang_text(state, "rule8"))};
        return {plain(std::move(ruleinfo))};
    }
    std::string rulename = args.size() > 2 ? args[2] : generate_random_string(7);
    for (const char* builtin : BUILDIN_RULES)
        if (rulename == builtin) return {plain(lang_text(state, "rule15"))};

    config::KoiConfig config = *state.config();
    std::string text;
    auto it = find_rule(config.rules, rulename);
    if (it != config.rules.end()) {
        // Only the rule creator may overwrite an existing rule.
        if (it->owner != sender_id) return {plain(lang_text(state, "rule9"))};
        it->url = *url;
        text = lang_text(state, "rule5") + rulename;
    } else {
        config::Rule rule;
        rule.name = rulename;
        rule.url = *url;
        rule.owner = sender_id;
        config.rules.push_back(std::move(rule));
        text = lang_text(state, "rule4") + rulename;
    }
    try {
        state.commit_config(std::move(config));
    } catch (const std::exception& err) {
        log::error(std::string("规则保存失败 error=") + err.what());
        return {plain(lang_text(state, "rule6") + rulename)};
    }
    return {plain(std::move(text))};
}

std::vector<Action> rule_remove(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> args = getargs(ctx.text, ' ');
    if (args.size() < 2) return {plain(lang_text(state, "rule12"))};
    std::int64_t owner = owner_of(ctx, *state.config());
    std::vector<std::string> await_remove(args.begin() + 1, args.end());

    config::KoiConfig config = *state.config();
    std::vector<std::string> ok_list, fail_list;
    for (const std::string& name : await_remove) {
        auto it = find_rule(config.rules, name);
        bool removable = it != config.rules.end() && (owner == it->owner.value_or(-1) || owner == ADMIN_CODE);
        if (removable) {
            config.rules.erase(it);
            ok_list.push_back(name);
        } else {
            fail_list.push_back(name);
        }
    }
    bool saved = true;
    try {
        state.commit_config(std::move(config));
    } catch (const std::exception&) {
        saved = false;
    }
    std::string text1 = saved ? lang_text(state, "rule10") + backtick_list(ok_list) : std::string();
    std::string text2 = lang_text(state, "rule11") + backtick_list(saved ? fail_list : await_remove);
    return {plain(text1 + "\n\n" + text2)};
}

}  // namespace handlers
}  // namespace koipy::bot
