// Port of the remaining pages of bot/src/telegram/callback.rs: the config
// editor, the rule menu and its dialogs, the language page and the demo image,
// with state.rs pending_input for the questions they ask.
//
// Upstream awaits each answer on a oneshot channel with a timeout. Here the
// question is a PendingInput that handle_message answers and cron_tick expires,
// so the TDLib thread never blocks.
#include <algorithm>

#include "koipy/bot/command.hpp"
#include "koipy/bot/config_selector.hpp"
#include "koipy/bot/demo.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/invite.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/languages.hpp"
#include "koipy/bot/router.hpp"
#include "koipy/bot/rule_selector.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/cleaner/cleaner.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"
#include "koipy/telegram/runner.hpp"

namespace koipy::telegram {

namespace {

std::string lang_or(const bot::AppState& state, std::string_view key, std::string_view fallback) {
    return bot::lang_text_or(state, key, fallback);
}

std::optional<std::string_view> username_view(const std::optional<std::string>& name) {
    if (name) return std::string_view(*name);
    return std::nullopt;
}

// RuleActor::authorized: a member who also started the menu.
bool rule_actor_authorized(const bot::AppState& state, std::int64_t id, const std::optional<std::string>& username,
                           std::optional<std::int64_t> initiator) {
    const auto config = state.config();
    return id > 0 && initiator == id && bot::is_member_actor(config->admin, config->user, id, username_view(username));
}

std::int64_t rule_actor_owner(const bot::AppState& state, std::int64_t id, const std::optional<std::string>& username) {
    return bot::is_admin_actor(state.config()->admin, id, username_view(username)) ? bot::ADMIN_CODE : id;
}

bool is_builtin_rule(const std::string& name) {
    return std::any_of(std::begin(bot::BUILDIN_RULES), std::end(bot::BUILDIN_RULES),
                       [&](const char* builtin) { return name == builtin; });
}

bool rule_exists(const config::KoiConfig& config, const std::string& name) {
    return std::any_of(config.rules.begin(), config.rules.end(), [&](const config::Rule& r) { return r.name == name; });
}

}  // namespace

// --- config editor ---

void BotRunner::handle_cfg_page(const CallbackQuery& query, const bot::CallbackRoute& route) {
    using bot::RouteKind;
    namespace cs = bot::config_selector;
    const auto lang = state_.language();
    const std::string text = transport_.message_text(query.chat_id, query.message_id).value_or("");
    const auto config = state_.config();
    const Value raw = config->raw_config ? *config->raw_config : Value::object();

    auto show = [&](const cs::ConfigPage& page) { edit_callback_message(query, page.text, &page.board); };
    auto show_error = [&](const std::string& err) {
        const std::string head = lang_or(state_, "error", "❌发生错误:") + err;
        if (head == text) return;
        edit_callback_message(query, head + " `" + err + "`", nullptr);
    };
    try {
        switch (route.kind) {
            case RouteKind::CfgPage:
                return show(cs::page(*lang, raw, text, route.page));
            case RouteKind::CfgContent:
                return show(cs::accept(*lang, raw, text, std::to_string(route.index)));
            case RouteKind::CfgComeback:
                if (auto page = cs::come_back(*lang, raw, text)) show(*page);
                return;
            default:
                break;
        }
    } catch (const cs::ConfigPageError& e) {
        return show_error(e.what());
    }

    const auto path = cs::delete_target(*lang, text);
    if (!path) return;
    if (route.kind == RouteKind::CfgDel) {
        const std::string result = bot::execute_cmd(state_, "/del " + *path, true);
        const auto board = cs::result_board(*state_.language());
        edit_callback_message(query, result, &board);
        return;
    }
    // CfgEdit: one question at a time per chat.
    if (pending_inputs_.count(query.chat_id)) return;
    const std::string prompt = lang->get_or("set_value2", "⏳ 请在60秒内输入新的值，按 /cancel 取消");
    const SentMessage sent = ops_.send_text(query.chat_id, std::nullopt, prompt, bot::Format::Plain, nullptr);
    PendingInput input;
    input.kind = PendingInput::Kind::CfgEdit;
    input.actor_id = query.sender_id;
    input.actor_username = query.sender_username;
    input.target = *path;
    input.menu = bot::MessageHandle{query.chat_id, query.message_id};
    input.prompt = bot::MessageHandle{sent.chat_id, sent.message_id};
    input.deadline = clock_.now_secs() + PENDING_INPUT_SECS;
    pending_inputs_[query.chat_id] = std::move(input);
}

// --- language page ---

void BotRunner::handle_lang_select(const CallbackQuery& query, const std::string& code) {
    std::string text = bot::execute_cmd(state_, "/set translation.lang " + code, true);
    const bool reloaded = bot::refresh_language(state_, code);
    text += "\n\n";
    if (reloaded) {
        text += koipy::replace_all(lang_or(state_, "refresh_lang", "语言已切换为 `%1`"), "%1", code);
        const bot::Keyboard buttons{{bot::InlineButton::localized(
            lang_or(state_, "b_reload_conf", "{c:primary}♻️重载配置{}"), std::string(bot::api::CFG_RELOAD_PAGE))}};
        edit_callback_message(query, text, &buttons);
        return;
    }
    text += koipy::replace_all(
        lang_or(state_, "refresh_lang_failed", "语言切换失败，未找到 `%1` 对应的语言包文件"), "%1", code);
    edit_callback_message(query, text, nullptr);
}

// --- demo image ---

void BotRunner::send_demo_image(const CallbackQuery& query) {
    // Acknowledge at once: rendering takes a while (upstream 1dd0ae2).
    try {
        transport_.answer_callback(query.query_id, lang_or(state_, "demo3", "正在生成示例图，请稍候…"), false);
    } catch (const std::exception& e) {
        log::warn(std::string("Failed to acknowledge demo request: ") + e.what());
    }
    const std::string caption = lang_or(state_, "demo5", "示例图");
    spawn_job([chat_id = query.chat_id, reply_to = query.message_id, caption](const bot::TaskJobEnv& env) {
        // Drawing is CPU-bound, so it runs on the worker; the image queue sends it.
        try {
            auto png = bot::render_demo_png(*env.config, env.resources_dir.value_or("resources"));
            const bool protect = env.config->runtime.protectContent.value_or(false);
            env.hub->image_queue->put_image(chat_id, std::move(png), caption, reply_to, std::string("demo.png"), false,
                                           protect, bot::ImageSendPriority::Normal, std::nullopt,
                                           static_cast<std::int64_t>(bot::now_secs()));
        } catch (const std::exception& e) {
            log::warn(std::string("示例图渲染失败: ") + e.what());
        }
    });
}

// --- rule menu ---

void BotRunner::handle_rule_page(const CallbackQuery& query, const bot::CallbackRoute& route) {
    using bot::RouteKind;
    std::optional<std::int64_t> initiator;
    try {
        if (auto reply = transport_.get_reply(query.chat_id, query.message_id)) initiator = reply->sender_id;
    } catch (const std::exception&) {
    }
    if (!rule_actor_authorized(state_, query.sender_id, query.sender_username, initiator)) {
        transport_.answer_callback(query.query_id, lang_or(state_, "rule3", "❌无权操作"), true);
        return;
    }
    transport_.answer_callback(query.query_id, "", false);

    const auto lang = state_.language();
    const std::int64_t owner = rule_actor_owner(state_, query.sender_id, query.sender_username);
    auto reply = [&](const std::string& text) {
        ops_.send_text(query.chat_id, query.message_id, text, bot::Format::Plain, nullptr);
    };
    PendingInput input;
    input.actor_id = query.sender_id;
    input.actor_username = query.sender_username;
    input.menu = bot::MessageHandle{query.chat_id, query.message_id};

    switch (route.kind) {
        case RouteKind::RuleClose:
            transport_.delete_message(query.chat_id, query.message_id, true);
            return;
        case RouteKind::RuleSettingPage: {
            const auto names = bot::visible_rule_names(state_.config()->rules, owner);
            const auto board = bot::rule_list_board(*lang, names, route.page);
            edit_callback_message(query, bot::rule_menu_text(state_, names.empty()), &board);
            return;
        }
        case RouteKind::RuleNew:
            input.kind = PendingInput::Kind::RuleNewName;
            ask_rule_input(std::move(input),
                           lang_or(state_, "rule_new_name_prompt", "请发送规则名称，发送 /cancel 取消"), true);
            return;
        case RouteKind::RuleSetting:
            break;
        default:
            return;
    }

    const std::string name = route.name.value_or("");
    const auto config = state_.config();
    const auto rule = std::find_if(config->rules.begin(), config->rules.end(),
                                   [&](const config::Rule& r) { return !name.empty() && r.name == name; });
    if (rule == config->rules.end()) return reply(lang_or(state_, "rule8", "❌未找到该规则"));
    if (rule->owner.value_or(-1) != owner && owner != bot::ADMIN_CODE)
        return reply(lang_or(state_, "rule3", "❌没有权限操作该规则"));

    const std::string action = route.action.value_or("");
    if (action == "del") {
        auto next = *config;
        std::erase_if(next.rules, [&](const config::Rule& r) { return r.name == name; });
        try {
            state_.commit_config(std::move(next));
            edit_callback_message(query, lang_or(state_, "rule10", "✅已删除规则:") + "`" + name + "`\n", nullptr);
        } catch (const std::exception& e) {
            log::warn(std::string("规则删除保存失败: ") + e.what());
            reply(lang_or(state_, "rule11", "❌删除失败:") + "`" + name + "`");
        }
        return;
    }
    if (action == "edit") {
        input.kind = PendingInput::Kind::RuleEdit;
        input.target = name;
        input.rule_owner = rule->owner;
        ask_rule_input(std::move(input), lang_or(state_, "rule_set_value", "请发送新的URL，发送 /cancel 取消"), true);
        return;
    }
    const std::string text = bot::print_rule(state_, name, owner, bot::chat_kind_from_id(query.chat_id));
    if (text.empty()) return reply(lang_or(state_, "rule8", "❌未找到该规则"));
    const auto board = bot::rule_detail_board(*lang, name, 1);
    edit_callback_message(query, text, &board);
}

bool BotRunner::ask_rule_input(PendingInput input, const std::string& prompt, bool first) {
    const std::int64_t id = input.actor_id;
    auto reply_menu = [&](const std::string& text) {
        ops_.send_text(input.menu.chat_id, input.menu.message_id, text, bot::Format::Plain, nullptr);
    };
    if (!rule_actor_authorized(state_, id, input.actor_username, id)) return false;
    if (pending_inputs_.count(id)) {
        reply_menu(lang_or(state_, "rule_busy", "已有输入请求"));
        return false;
    }
    // The question goes to the actor's private chat.
    SentMessage sent;
    try {
        sent = ops_.send_text(id, std::nullopt, prompt, bot::Format::Plain, nullptr);
    } catch (const std::exception& e) {
        log::debug(std::string("规则对话私聊发送失败: ") + e.what());
        reply_menu(lang_or(state_, "rule_dm_failed", "请先私聊机器人"));
        return false;
    }
    if (first && bot::chat_kind_from_id(input.menu.chat_id) != bot::ChatKind::Private)
        reply_menu(lang_or(state_, "rule_dm_sent", "请查看私聊"));
    input.prompt = bot::MessageHandle{sent.chat_id, sent.message_id};
    input.deadline = clock_.now_secs() + PENDING_INPUT_SECS;
    pending_inputs_[id] = std::move(input);
    return true;
}

// --- answers ---

bool BotRunner::deliver_pending_input(const IncomingMessage& message) {
    const auto& ctx = message.ctx;
    if (!(ctx.chat_id < 0 || ctx.sender_id == ctx.chat_id)) return false;
    const auto it = pending_inputs_.find(ctx.chat_id);
    if (it == pending_inputs_.end()) return false;
    const PendingInput input = std::move(it->second);
    pending_inputs_.erase(it);
    log::debug("消息已投递给等待中的输入通道 chat_id=" + std::to_string(ctx.chat_id));

    if (input.kind != PendingInput::Kind::CfgEdit) {
        answer_rule_input(input, ctx.text);
        return true;
    }
    // The config editor's new value.
    if (koipy::trim(ctx.text) == "/cancel") {
        ops_.delete_message(input.prompt.chat_id, input.prompt.message_id, true);
        return true;
    }
    const std::string text = bot::execute_cmd(state_, "/set " + input.target + " " + ctx.text, true);
    const auto board = bot::config_selector::result_board(*state_.language());
    try {
        ops_.delete_message(input.prompt.chat_id, input.prompt.message_id, true);
        ops_.delete_message(input.menu.chat_id, input.menu.message_id, true);
    } catch (const std::exception&) {
    }
    ops_.send_text(input.menu.chat_id, std::nullopt, text, bot::Format::Plain, &board);
    return true;
}

void BotRunner::answer_rule_input(const PendingInput& input, const std::string& raw) {
    auto reply_prompt = [&](const std::string& text) {
        ops_.send_text(input.prompt.chat_id, input.prompt.message_id, text, bot::Format::Plain, nullptr);
    };
    auto reply_menu = [&](const std::string& text) {
        ops_.send_text(input.menu.chat_id, input.menu.message_id, text, bot::Format::Plain, nullptr);
    };
    if (!rule_actor_authorized(state_, input.actor_id, input.actor_username, input.actor_id))
        return reply_prompt(lang_or(state_, "rule3", "❌无权操作"));
    const std::string value(koipy::trim(raw));
    if (value == "/cancel" || value.empty()) return reply_prompt(lang_or(state_, "rule_cancelled", "已取消"));

    switch (input.kind) {
        case PendingInput::Kind::RuleNewName: {
            if (is_builtin_rule(value)) return reply_menu(lang_or(state_, "rule15", "❌不能使用内置规则名"));
            if (rule_exists(*state_.config(), value)) return reply_menu(lang_or(state_, "rule_name_exists", "❌规则名称已存在"));
            PendingInput next = input;
            next.kind = PendingInput::Kind::RuleNewUrl;
            next.target = value;
            ask_rule_input(std::move(next), lang_or(state_, "rule_new_url_prompt", "请发送规则的URL，发送 /cancel 取消"),
                           false);
            return;
        }
        case PendingInput::Kind::RuleNewUrl: {
            const auto url = cleaner::parse_url(value, nullptr);
            if (!url) return reply_menu(lang_or(state_, "rule_invalid_url", "❌无效的 URL"));
            auto next = *state_.config();
            if (rule_exists(next, input.target)) return reply_menu(lang_or(state_, "rule_name_exists", "规则名称已存在"));
            config::Rule rule;
            rule.name = input.target;
            rule.url = *url;
            rule.owner = input.actor_id;
            next.rules.push_back(std::move(rule));
            try {
                state_.commit_config(std::move(next));
                reply_menu(lang_or(state_, "rule4", "✅规则已保存:") + input.target);
            } catch (const std::exception& e) {
                log::warn(std::string("规则新建保存失败: ") + e.what());
                reply_menu(lang_or(state_, "rule6", "❌保存失败:") + input.target);
            }
            return;
        }
        case PendingInput::Kind::RuleEdit: {
            const auto url = cleaner::parse_url(value, nullptr);
            if (!url) return reply_menu(lang_or(state_, "rule_invalid_url", "❌无效的 URL"));
            auto next = *state_.config();
            const std::int64_t owner = rule_actor_owner(state_, input.actor_id, input.actor_username);
            const auto current = std::find_if(next.rules.begin(), next.rules.end(), [&](const config::Rule& r) {
                return r.name == input.target && r.owner == input.rule_owner &&
                       (owner == bot::ADMIN_CODE || r.owner == owner);
            });
            if (current == next.rules.end()) return reply_menu(lang_or(state_, "rule3", "❌无权操作"));
            current->url = *url;
            try {
                state_.commit_config(std::move(next));
                const std::string text =
                    bot::print_rule(state_, input.target, owner, bot::chat_kind_from_id(input.menu.chat_id));
                const auto board = bot::rule_detail_board(*state_.language(), input.target, 1);
                ops_.edit_message_text(input.menu.chat_id, input.menu.message_id, text, &board);
            } catch (const std::exception& e) {
                log::warn(std::string("规则编辑保存失败: ") + e.what());
                reply_menu(lang_or(state_, "rule6", "❌保存失败:") + input.target);
            }
            return;
        }
        case PendingInput::Kind::CfgEdit:
            return;
    }
}

void BotRunner::expire_pending_inputs() {
    const std::int64_t now = clock_.now_secs();
    for (auto it = pending_inputs_.begin(); it != pending_inputs_.end();) {
        if (it->second.deadline > now) {
            ++it;
            continue;
        }
        const PendingInput input = std::move(it->second);
        it = pending_inputs_.erase(it);
        try {
            if (input.kind == PendingInput::Kind::CfgEdit) {
                ops_.edit_message_text(input.menu.chat_id, input.menu.message_id,
                                       lang_or(state_, "timeout1", "🗑️操作超时，接收器资源已丢弃"), nullptr);
            } else {
                ops_.send_text(input.prompt.chat_id, input.prompt.message_id, lang_or(state_, "timeout1", "操作超时"),
                               bot::Format::Plain, nullptr);
            }
        } catch (const std::exception& e) {
            log::debug(std::string("输入超时提示发送失败: ") + e.what());
        }
    }
}

}  // namespace koipy::telegram
