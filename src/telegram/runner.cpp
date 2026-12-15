// Port of bot/src/telegram/mod.rs: run, handle_update and send_action.
//
// Not ported yet (see README): invite input, born (first admin), pending
// input channels, scheme messages, callbacks other than acknowledging them,
// and the task pipeline behind SubmitTask.

#include "koipy/telegram/runner.hpp"

#include <type_traits>
#include <utility>
#include <variant>

#include "koipy/error.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::telegram {

namespace {

bool starts_with_slash(std::string_view text) {
    const auto trimmed = koipy::trim_start(text);
    return !trimmed.empty() && trimmed.front() == '/';
}

bool eq_ignore_ascii_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
}

}  // namespace

bool is_task_command(const std::string& name, const config::KoiConfig& config) {
    return bot::task_handler_list(config).count(name) > 0;
}

bool needs_reply_text(const std::string& name, const config::KoiConfig& config) {
    return is_task_command(name, config) || name == "re";
}

BotRunner::BotRunner(Transport& transport, bot::AppState& state, bot::Registry registry, bot::LicenseGate& gate,
                     const bot::Clock& clock)
    : transport_(transport),
      state_(state),
      registry_(std::move(registry)),
      gate_(gate),
      clock_(clock),
      ops_(transport, resolve_parse_mode(*state.config())) {}

void BotRunner::start() {
    const BotIdentity me = transport_.me();
    const std::string username = me.username.value_or(me.full_name);
    log::info("登录成功 bot_id=" + std::to_string(me.id) + " username=" + username);
    std::vector<std::string> names;
    if (me.username) names.push_back(*me.username);
    for (const auto& alias : me.active_usernames) {
        bool known = false;
        for (const auto& name : names) known = known || eq_ignore_ascii_case(name, alias);
        if (!known) names.push_back(alias);
    }
    state_.set_bot_username(names.empty() ? std::string() : names.front());
    state_.set_bot_usernames(names);
    state_.set_bot_id(me.id);
    bot_usernames_ = std::move(names);
}

bool BotRunner::handle_update(const Update& update) {
    if (const auto* message = std::get_if<IncomingMessage>(&update)) return handle_message(*message);
    handle_callback(std::get<CallbackQuery>(update));
    return false;
}

bool BotRunner::handle_message(const IncomingMessage& message) {
    if (message.outgoing) return false;
    IncomingMessage msg = message;
    bot::MessageContext& context = msg.ctx;
    const auto config = state_.config();

    if (context.reply_to_message_id && starts_with_slash(context.text)) {
        std::optional<ReplyInfo> reply;
        try {
            reply = transport_.get_reply(context.chat_id, *context.reply_to_message_id);
        } catch (const std::exception& e) {
            log::debug(std::string("读取被回复消息失败: ") + e.what());
        }
        if (reply) {
            context.reply_to_sender_id = reply->sender_id;
            context.replies_to_bot = context.reply_to_sender_id.has_value() && context.reply_to_sender_id == state_.bot_id();
            if (!reply->text.empty()) context.reply_text = reply->text;
        }
    }

    ops_.set_parse_mode(resolve_parse_mode(*config));

    if (koipy::trim_start(context.text).starts_with("#koipy_config_update") && context.sender_id &&
        bot::is_admin_actor(config->admin, *context.sender_id, std::nullopt)) {
        handle_config_update(msg);
        return false;
    }

    const auto language = state_.language();
    const bot::DispatchEnv env{bot_usernames_, *config, *language, gate_};
    bot::Decision decision = bot::decide(context, env, registry_, flood_);
    switch (decision.kind) {
        case bot::Decision::Kind::Handle: {
            const auto& invocation = *decision.invocation;
            log::debug("命中指令 command=" + invocation.name + " chat_id=" + std::to_string(context.chat_id));
            if (needs_reply_text(invocation.name, *config) && invocation.args.empty() &&
                context.reply_to_message_id && !context.reply_text) {
                try {
                    if (auto reply = transport_.get_reply(context.chat_id, *context.reply_to_message_id);
                        reply && !reply->text.empty()) {
                        context.reply_text = reply->text;
                    }
                } catch (const std::exception& e) {
                    log::debug(std::string("读取被回复消息失败: ") + e.what());
                }
            }
            return run_actions(msg, decision.handler(context, state_));
        }
        case bot::Decision::Kind::Deny:
            log::debug("过滤器拒绝 chat_id=" + std::to_string(context.chat_id));
            send_action(msg, bot::ephemeral(decision.reply, 10));
            return false;
        case bot::Decision::Kind::Ignore:
            return false;
    }
    return false;
}

bool BotRunner::run_actions(const IncomingMessage& message, std::vector<bot::Action> actions) {
    bool shutdown = false;
    for (auto& action : actions) {
        if (auto* stop = std::get_if<bot::action::Shutdown>(&action)) {
            if (stop->text) {
                ops_.send_text(message.ctx.chat_id, message.ctx.message_id, stop->text->first, stop->text->second,
                               nullptr);
            }
            last_shutdown_ = *stop;
            shutdown = true;
            continue;
        }
        send_action(message, std::move(action));
    }
    return shutdown;
}

void BotRunner::send_action(const IncomingMessage& message, bot::Action action) {
    const std::int64_t chat_id = message.ctx.chat_id;
    const std::int32_t reply_to = message.ctx.message_id;
    std::visit(
        [&](auto& a) {
            using T = std::decay_t<decltype(a)>;
            if constexpr (std::is_same_v<T, bot::action::Shutdown>) {
                // Handled by run_actions.
            } else if constexpr (std::is_same_v<T, bot::action::LeaveChat>) {
                transport_.leave_chat(a.chat_id);
            } else if constexpr (std::is_same_v<T, bot::action::Reply>) {
                ops_.send_text(chat_id, reply_to, a.text, a.format, nullptr);
            } else if constexpr (std::is_same_v<T, bot::action::ReplyRich>) {
                // Upstream sends a Telegram "rich message" and falls back to plain text
                // when the server refuses it. TDLib has no rich-message call, so the
                // fallback text is always used; the buttons are kept.
                transport_.send_text(chat_id, reply_to, FormattedText{a.fallback, {}},
                                     a.buttons.empty() ? nullptr : &a.buttons);
            } else if constexpr (std::is_same_v<T, bot::action::ReplyKeyboard>) {
                ops_.send_text(chat_id, reply_to, a.text, a.format, &a.buttons);
            } else if constexpr (std::is_same_v<T, bot::action::ReplyEphemeral>) {
                const SentMessage sent = ops_.send_text(chat_id, reply_to, a.text, a.format, nullptr);
                delete_queue_.put(sent.chat_id, sent.message_id, a.delete_after_secs, false);
            } else if constexpr (std::is_same_v<T, bot::action::SubmitTask>) {
                ops_.send_text(chat_id, reply_to, "❌任务执行链路尚未接入", bot::Format::Plain, nullptr);
            } else if constexpr (std::is_same_v<T, bot::action::InvitePass> ||
                                 std::is_same_v<T, bot::action::InviteStart>) {
                log::warn("邀请测试尚未移植，已忽略该动作");
            } else if constexpr (std::is_same_v<T, bot::action::SendImage>) {
                transport_.send_chat_action(chat_id, a.force_document);
                std::optional<FormattedText> caption;
                if (a.caption) caption = ops_.parse_plain(*a.caption);
                const SentMessage sent =
                    transport_.send_file(chat_id, std::nullopt, std::nullopt, a.data, a.name, caption, a.force_document);
                if (a.delete_after_secs) delete_queue_.put(chat_id, sent.message_id, *a.delete_after_secs, false);
            } else if constexpr (std::is_same_v<T, bot::action::SendDocument>) {
                transport_.send_chat_action(chat_id, true);
                std::optional<FormattedText> caption;
                if (a.caption) caption = ops_.parse_plain(*a.caption);
                const SentMessage sent = transport_.send_file(chat_id, std::nullopt, a.source.path, a.source.data,
                                                              a.source.name, caption, true);
                if (a.delete_after_secs) delete_queue_.put(chat_id, sent.message_id, *a.delete_after_secs, false);
            }
        },
        action);
}

void BotRunner::handle_config_update(const IncomingMessage& message) {
    const auto lang = state_.language();
    auto text = [&](std::string_view key, std::string_view fallback) { return lang->get_or(key, fallback); };
    std::optional<SentMessage> status;
    try {
        status = transport_.send_text(message.ctx.chat_id, message.ctx.message_id,
                                      FormattedText{text("reload6", "正在校验配置…"), {}}, nullptr);
    } catch (const std::exception& e) {
        log::warn(std::string("发送配置校验提示失败: ") + e.what());
    }

    std::optional<std::string> error;
    std::optional<std::string> bytes;
    if (message.document) {
        try {
            bytes = transport_.download(*message.document);
        } catch (const std::exception& e) {
            log::warn(std::string("下载上传的配置失败: ") + e.what());
        }
    }
    if (!bytes) {
        error = "无法读取上传的配置文件";
    } else if (!koipy::is_valid_utf8(*bytes)) {
        error = "invalid utf-8 sequence";
    } else {
        try {
            state_.replace_config(config::KoiConfig::from_yaml_str_named(*bytes, "上传的配置"));
        } catch (const std::exception& e) {
            error = e.what();
        }
    }

    if (!status) return;
    const bool ok = !error.has_value();
    const std::string body = ok ? text("reload_ok2", "配置校验通过") + "\n" : text("fail", "❌失败") + ":\n" + *error;
    bot::Keyboard board;
    if (ok) board = {{bot::InlineButton::localized(text("b_reload_conf", "🔄重载配置"), std::string(bot::api::CFG_RELOAD_PAGE))}};
    try {
        transport_.edit_text(status->chat_id, status->message_id, FormattedText{body, {}}, ok ? &board : nullptr);
    } catch (const std::exception& e) {
        log::warn(std::string("编辑配置校验结果失败: ") + e.what());
    }
}

void BotRunner::handle_callback(const CallbackQuery& query) {
    // The callback pages are not ported yet: acknowledge so the client stops spinning.
    log::debug("回调尚未移植 data=" + query.data);
    transport_.answer_callback(query.query_id, "", false);
}

void BotRunner::cron_tick() { bot::cron_delete_message(delete_queue_, ops_, clock_); }

RunOutcome BotRunner::run(const std::atomic<bool>& stop) {
    using namespace std::chrono;
    auto next_cron = steady_clock::now();
    while (!stop.load()) {
        const auto now = steady_clock::now();
        if (now >= next_cron) {
            try {
                cron_tick();
            } catch (const std::exception& e) {
                log::error(std::string("定时队列处理失败: ") + e.what());
            }
            next_cron = now + seconds(1);
        }
        const auto wait = duration_cast<milliseconds>(next_cron - steady_clock::now());
        std::optional<Update> update;
        try {
            update = transport_.poll(std::max(wait, milliseconds(1)));
        } catch (const std::exception& e) {
            log::warn(std::string("更新流读取失败，继续等待下一条: ") + e.what());
            continue;
        }
        if (!update) continue;
        try {
            if (handle_update(*update)) {
                log::info("收到进程退出指令，正在停止更新循环");
                return RunOutcome{true, last_shutdown_ && last_shutdown_->restart};
            }
        } catch (const std::exception& e) {
            log::error(std::string("处理更新失败: ") + e.what());
        }
    }
    log::info("收到退出信号，正在停止更新循环");
    return RunOutcome{};
}

}  // namespace koipy::telegram
