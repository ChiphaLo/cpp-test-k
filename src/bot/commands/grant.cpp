// Port of bot/src/command/impls/grant.rs.
#include <algorithm>

#include "koipy/bot/command.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot::handlers {

std::vector<Action> grant(const MessageContext& ctx, AppState& state) {
    bool reverse = invoked_name(ctx) != "grant";

    std::vector<std::int64_t> grant_target;
    if (ctx.reply_to_sender_id) {
        grant_target.push_back(*ctx.reply_to_sender_id);
    } else {
        std::vector<std::string> args = getargs(ctx.text, ' ');
        if (args.size() < 2) return {plain(lang_text(state, "usage_grant"))};
        // collect::<Option<Vec<_>>>().unwrap_or_default(): one bad id empties the list.
        for (std::size_t i = 1; i < args.size(); ++i) {
            auto id = parse_i64(trim(args[i]));
            if (!id) {
                grant_target.clear();
                break;
            }
            grant_target.push_back(*id);
        }
    }
    if (grant_target.empty()) return {plain(lang_text(state, "error_3"))};

    std::vector<std::int64_t> users;
    for (const Value& v : state.config()->user)
        if (auto id = value_as_i64(v)) users.push_back(*id);
    for (std::int64_t target : grant_target) {
        if (reverse) {
            users.erase(std::remove(users.begin(), users.end(), target), users.end());
        } else if (std::find(users.begin(), users.end(), target) == users.end()) {
            users.push_back(target);
        }
    }

    config::KoiConfig config = *state.config();
    config.user.clear();
    for (std::int64_t id : users) config.user.emplace_back(id);
    try {
        state.commit_config(std::move(config));
    } catch (const std::exception& err) {
        log::error(std::string("授权保存失败 error=") + err.what());
        std::string text = lang_text(state, "error");
        while (!text.empty() && text.back() == ':') text.pop_back();
        return {plain(text)};
    }
    return {plain(lang_text(state, reverse ? "grant_2" : "grant_1") + debug_i64_list(grant_target))};
}

}  // namespace koipy::bot::handlers
