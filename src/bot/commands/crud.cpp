// Port of bot/src/command/impls/crud.rs.
#include "koipy/bot/command.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/log.hpp"
#include "koipy/parser/command.hpp"
#include "koipy/parser/yaml_path.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

namespace {

std::string fail_text(const AppState& state, const std::string& cmd, std::chrono::steady_clock::time_point started,
                      const std::string& message) {
    return lang_text(state, "cmd") + cmd + "\n" + lang_text(state, "execution_result") + lang_text(state, "fail") +
           " \n" + lang_text(state, "execution_time") + format_time_cost(started) + " \n" +
           lang_text(state, "message") + message + " \n";
}

std::string_view trim_start_spaces(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    return text;
}

std::string_view lstrip_removeprefix(std::string_view text, std::string_view prefix) {
    std::string_view stripped = trim_start_spaces(text);
    if (stripped.substr(0, prefix.size()) == prefix) stripped.remove_prefix(prefix.size());
    return trim_start_spaces(stripped);
}

}  // namespace

std::string execute_cmd(AppState& state, const std::string& cmd, bool is_reload) {
    auto started = std::chrono::steady_clock::now();
    auto snapshot = state.config();
    Value raw = snapshot->raw_config ? *snapshot->raw_config : Value::object();
    std::optional<parser::YamlPathHandler> handler;
    try {
        handler.emplace(parser::YamlPathHandler::from_value(std::move(raw)));
    } catch (const std::exception& err) {
        return fail_text(state, cmd, started, err.what());
    }

    parser::YamlCommandExecutor executor(*handler);
    parser::CommandResult result = executor.execute(cmd);

    std::string success_str = lang_text(state, result.ok ? "success" : "fail");
    std::string t_str = format_time_cost(started);
    std::string full = lang_text(state, "cmd") + cmd + "\n" + lang_text(state, "execution_result") + success_str +
                       " \n" + lang_text(state, "execution_time") + t_str + " \n" + lang_text(state, "message") +
                       result.message + " \n";
    if (result.ok) {
        Value value = result.value.value_or(Value());
        full += lang_text(state, "type") + parser::value_type_display(parser::detect_type(value)) + " \n" +
                lang_text(state, "value") + pretty_json(value) + " ";
    }

    if (result.ok && is_reload) {
        config::KoiConfig config = *state.config();
        try {
            config.apply_patch(handler->data());
            state.replace_config(std::move(config));
        } catch (const std::exception& err) {
            log::error(std::string("配置 apply_patch 失败 error=") + err.what());
        }
    }
    return full;
}

namespace handlers {

std::vector<Action> get_cfg(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> args = getargs(ctx.text, ' ');
    if (args.size() < 2) return {plain(lang_text(state, "get_help"))};
    return {plain(execute_cmd(state, args[0] + " " + args[1], false))};
}

std::vector<Action> set_cfg(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> args = getargs(ctx.text, ' ');
    if (args.size() < 3) return {plain(lang_text(state, "set_help"))};
    std::string_view value_text =
        lstrip_removeprefix(lstrip_removeprefix(trim_start_spaces(ctx.text), args[0]), args[1]);
    std::string cmd = args[0] + " " + args[1] + " " + std::string(value_text);
    std::string text = execute_cmd(state, cmd, true);
    InlineButton reload_btn =
        InlineButton::localized(lang_text(state, "b_reload_conf"), std::string(api::CFG_RELOAD_PAGE));
    return {keyboard(std::move(text), {{reload_btn}})};
}

std::vector<Action> del_cfg(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> args = getargs(ctx.text, ' ');
    if (args.size() < 2) return {plain(lang_text(state, "get_help"))};
    return {plain(execute_cmd(state, args[0] + " " + args[1], false))};
}

}  // namespace handlers
}  // namespace koipy::bot
