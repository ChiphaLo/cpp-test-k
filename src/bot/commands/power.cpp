// Port of bot/src/command/impls/power.rs.
#include "koipy/bot/command.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot::handlers {

std::vector<Action> killme(const MessageContext&, AppState& state) {
    return {action::Shutdown{std::make_pair(lang_text(state, "bye"), Format::Plain), false}};
}

std::vector<Action> restart(const MessageContext&, AppState& state) {
    return {action::Shutdown{std::make_pair(lang_text(state, "reboot2"), Format::Plain), true}};
}

std::vector<Action> nightshift(const MessageContext&, AppState& state) {
    config::KoiConfig config = *state.config();
    config.image.invert = !config.image.invert;
    bool enabled = config.image.invert;
    state.replace_config(std::move(config));
    return {plain(lang_text(state, "nightshift") + lang_text(state, enabled ? "enabled" : "disabled"))};
}

namespace {

std::vector<Action> leave_chat(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> args = getargs(ctx.text, ' ');
    if (args.size() > 1) {
        if (auto chat_id = parse_i64(args[1])) return {action::LeaveChat{*chat_id}};
        return {plain(lang_text(state, "error") + args[1])};
    }
    if (!is_group_like(ctx.chat_kind)) return {plain(lang_text(state, "leave4"))};
    return {action::LeaveChat{ctx.chat_id}};
}

std::vector<Action> set_anti_group(AppState& state) {
    config::KoiConfig config = *state.config();
    config.bot.antiGroup = !config.bot.antiGroup;
    bool now_on = config.bot.antiGroup;
    try {
        state.commit_config(std::move(config));
    } catch (const std::exception& err) {
        log::error(std::string("防拉群开关保存失败 error=") + err.what());
        return {plain(lang_text(state, "error") + err.what())};
    }
    return {plain(lang_text(state, now_on ? "leave2" : "leave1"))};
}

}  // namespace

std::vector<Action> leave(const MessageContext& ctx, AppState& state) {
    if (invoked_name(ctx) == "leave") return leave_chat(ctx, state);
    return set_anti_group(state);
}

std::vector<Action> reload(const MessageContext&, AppState& state) {
    auto [text, buttons] = reload_page(state);
    return {keyboard(std::move(text), std::move(buttons))};
}

std::pair<std::string, Keyboard> reload_page(const AppState& state) {
    std::string text = lang_text(state, "reload1") + lang_text(state, "reload4") + lang_text(state, "reload2") + "\n" +
                       lang_text(state, "reload5") + lang_text(state, "reload3");
    Keyboard buttons{{InlineButton::localized(lang_text_or(state, "reload4_button", "{c:primary}‣ 选项1 {}"),
                                              std::string(api::CFG_SAVE_AND_RELOAD)),
                      InlineButton::localized(lang_text_or(state, "reload5_button", "{c:primary}‣ 选项2 {}"),
                                              std::string(api::CFG_RELOAD))}};
    return {std::move(text), std::move(buttons)};
}

}  // namespace koipy::bot::handlers
