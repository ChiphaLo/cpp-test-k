// Port of bot/src/command/impls/born.rs: while the config has no admin, the
// first private sender becomes the admin, the config is saved and the bot
// restarts.
#include "koipy/bot/command.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/log.hpp"

namespace koipy::bot {

std::optional<std::int64_t> promotion_target(const std::vector<Value>& admin, std::optional<std::int64_t> sender_id) {
    if (!admin.empty()) return std::nullopt;
    if (sender_id && *sender_id != 0) return sender_id;
    return std::nullopt;
}

bool born_armed(const config::KoiConfig& config) { return config.admin.empty(); }

namespace handlers {

std::vector<Action> born(const MessageContext& ctx, AppState& state) {
    const auto current = state.config();
    const auto admin_id = promotion_target(current->admin, ctx.sender_id);
    if (!admin_id) return {};

    config::KoiConfig next = *current;
    next.admin.push_back(Value(*admin_id));
    try {
        state.commit_config(std::move(next));
    } catch (const std::exception& e) {
        log::error(std::string("born: 管理员落盘失败: ") + e.what());
        return {};
    }

    const std::string username = ctx.sender_username.value_or("None");
    const std::string text = lang_text(state, "born_2") + "\n" + lang_text(state, "uid") + ": " +
                             std::to_string(*admin_id) + "\n" + lang_text(state, "username") + ": " + username;
    log::info("已初始化管理员 admin_id=" + std::to_string(*admin_id));
    return {plain(text), action::Shutdown{std::pair{lang_text(state, "reboot2"), Format::Plain}, true}};
}

}  // namespace handlers

}  // namespace koipy::bot
