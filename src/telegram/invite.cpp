// Port of the Telegram side of bot/src/telegram/invite.rs: the invitation
// message with its deep links, the invitee's /start check and the task that
// runs on the subscription they send.
//
// Upstream waits up to 60 s for the invitee inside a tokio task. Here the
// runner keeps that wait on the session: handle_invite_input finishes the
// invitation when the subscription arrives, and expire_invites (once a second
// from cron_tick) cancels it when the deadline has passed.

#include <algorithm>
#include <exception>

#include "koipy/bot/invite.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/text_utils.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"
#include "koipy/telegram/runner.hpp"

namespace koipy::telegram {

namespace {

std::string lang_or(const bot::AppState& state, std::string_view key, std::string_view fallback) {
    return state.language()->get_or(key, fallback);
}

}  // namespace

std::string BotRunner::sender_display(std::int64_t user_id) {
    try {
        if (auto name = transport_.user_display_name(user_id); name && !name->empty()) return *name;
    } catch (const std::exception& e) {
        log::debug(std::string("读取用户名称失败: ") + e.what());
    }
    return std::to_string(user_id);
}

void BotRunner::start_invite(const InviteTarget& target) {
    bot::cleanup_invite_caches();
    const std::string username = state_.bot_username();
    if (username.empty()) {
        log::warn("邀请：拿不到 bot 用户名，跳过");
        return;
    }
    const auto config = state_.config();
    const auto lang = state_.language();
    const std::string invite_key = bot::generate_random_string(8);
    const auto options = bot::build_invite_options(config->bot.commands, bot::invite_builtin_texts(*lang));
    bot::Keyboard keyboard;
    try {
        keyboard = bot::invite_keyboard(username, invite_key, options, nullptr);
    } catch (const std::exception&) {
        return;
    }
    const std::string body = lang->get_or("invite_1", "🎯您好,") + " **" + target.owner_name + "** " +
                             lang->get_or("invite_2", "为您创建了一个测试任务，请选择测试的类型:");
    // Throws when Telegram refuses the message; the caller logs it.
    const SentMessage sent =
        ops_.send_text(target.target_chat_id, target.target_message_id, body, bot::Format::Plain, &keyboard);

    std::optional<std::string> chat_username;
    try {
        chat_username = transport_.chat_username(target.target_chat_id);
    } catch (const std::exception& e) {
        log::debug(std::string("读取群组用户名失败: ") + e.what());
    }
    auto session = std::make_shared<bot::InviteSession>(std::to_string(target.target_user_id), invite_key);
    session->source_msg = bot::MessageHandle{target.target_chat_id, target.target_message_id};
    session->origin = bot::InviteOrigin{target.target_chat_id,
                                        target.target_message_id,
                                        target.command_message_id,
                                        bot::chat_kind_from_id(target.target_chat_id),
                                        std::move(chat_username),
                                        target.topic_id};
    session->bot_msg = bot::MessageHandle{sent.chat_id, sent.message_id};
    bot::put_invite_session(std::to_string(target.target_user_id), session);
}

void BotRunner::run_invite_pass(const IncomingMessage& message, const std::string& params) {
    const std::int64_t chat_id = message.ctx.chat_id;
    const std::int32_t message_id = message.ctx.message_id;
    bot::cleanup_invite_caches();

    const std::string uid = std::to_string(chat_id);
    std::vector<std::string> subtext;
    for (auto& part : koipy::split(params, "_"))
        if (!part.empty()) subtext.push_back(std::move(part));
    if (subtext.size() < 3) {
        log::warn("邀请深链参数不全 params=" + params);
        return;
    }

    auto config = state_.config();
    const auto lang = state_.language();
    const auto task_types = bot::get_invite_task_types(config->bot.commands, bot::invite_builtin_texts(*lang));
    if (std::find(task_types.begin(), task_types.end(), subtext[1]) == task_types.end()) {
        log::info(lang->get_or("invite_4", "未找到测试类型，取消验证。"));
        return;
    }

    const std::string id_failed = lang->get_or("invite_5", "❌ID验证失败，请不要乱用别人的测试哦！");
    auto session = bot::get_invite_session(uid);
    if (!session) {
        ops_.send_text(chat_id, message_id, id_failed, bot::Format::Plain, nullptr);
        return;
    }
    if (session->invite_key != subtext[0]) {
        log::info("邀请会话密钥不匹配 uid=" + uid);
        ops_.send_text(chat_id, message_id, id_failed, bot::Format::Plain, nullptr);
        return;
    }
    if (!session->bot_msg) {
        log::warn("邀请会话缺少消息句柄");
        bot::pop_invite_session_if_current(uid, session);
        return;
    }
    std::optional<bot::InviteOrigin> origin = session->origin;
    if (!origin && session->source_msg) origin = bot::InviteOrigin::from_handle(*session->source_msg);
    if (!origin) {
        log::warn("邀请会话缺少来源坐标");
        bot::pop_invite_session_if_current(uid, session);
        return;
    }

    bot::InvitePass pass;
    pass.params = params;
    pass.task_type = subtext[1];
    pass.msg_key = std::to_string(origin->chat_id) + ":" + std::to_string(origin->command_message_id);
    pass.entry = bot::selection_cache(pass.msg_key).value_or(bot::SelectionCache{});
    if (pass.entry.request) {
        pass.request = *pass.entry.request;
    } else {
        pass.request.runtime.from_runtime(config->runtime);
        pass.request.snapshot = config;
    }
    config = pass.request.config(state_);
    pass.bot_msg = *session->bot_msg;
    pass.origin = *origin;
    pass.start_message_id = message_id;

    std::string rule_str;
    if (const auto* cmd = bot::find_invite_command(config->bot.commands, subtext[1])) {
        if (!cmd->title.empty()) pass.request.task.name = cmd->title;
        const config::Rule* rule = nullptr;
        if (cmd->rule) {
            for (const auto& r : config->rules)
                if (r.name == *cmd->rule) {
                    rule = &r;
                    break;
                }
        }
        if (rule) {
            rule_str = "\n" + lang->get_or("rule14", "") + "\n" + bot::invite_rule_print(*rule);
            if (rule->script.empty()) {
                ops_.send_text(chat_id, message_id, lang->get_or("invite_17", "") + rule->name.value_or(""),
                               bot::Format::Plain, nullptr);
                return;
            }
            bot::apply_invite_rule(pass.entry, pass.request, *rule, *config);
        }
    }
    // Items picked here are combined with the ones saved by the selector.
    if (pass.entry.selected.empty())
        pass.selected = bot::invite_item_selection(subtext[1], bot::script_names(*config), config->rules);

    const std::string verified = lang->get_or("invite_6", "✅身份验证成功");
    const std::string item_label = lang->get_or("invite_7", "🚗任务项:");
    const std::string prompt = verified + "\n" + item_label + " " + subtext[1] + rule_str + " \n\n" +
                               lang->get_or("invite_8", "**接下来请在") + std::to_string(bot::INVITE_WAITING_SECS) +
                               lang->get_or("invite_9", "s内发送Clash配置格式的订阅链接** <过滤器> \n否则任务取消");
    SentMessage success;
    try {
        success = ops_.send_text(chat_id, message_id, prompt, bot::Format::Plain, nullptr);
    } catch (const std::exception& e) {
        log::warn(std::string("邀请提示发送失败: ") + e.what());
        return;
    }

    pass.deadline = clock_.now_secs() + bot::INVITE_WAITING_SECS;
    const bot::MessageHandle bot_msg = pass.bot_msg;
    session->success_msg = bot::MessageHandle{success.chat_id, success.message_id};
    session->state = "waiting";
    session->pass = std::move(pass);
    bot::put_invite_session(uid, session);

    try {
        ops_.edit_message_text(bot_msg.chat_id, bot_msg.message_id,
                               verified + "\n" + item_label + " " + subtext[1] + rule_str + "\n\n" +
                                   lang->get_or("invite_10", "⏳正在等待上传订阅链接~"),
                               nullptr);
    } catch (const std::exception& e) {
        log::debug(std::string("编辑邀请消息失败: ") + e.what());
    }
}

bool BotRunner::handle_invite_input(const IncomingMessage& message) {
    const auto& ctx = message.ctx;
    if (ctx.chat_kind != bot::ChatKind::Private || !bot::invite_waiting_for(ctx.chat_id)) return false;

    auto reply = [&](const std::string& text) {
        ops_.send_text(ctx.chat_id, ctx.message_id, text, bot::Format::Plain, nullptr);
        return true;
    };
    // Only a file counts as an upload; its name becomes the source name.
    std::optional<bot::InviteDocument> document;
    if (message.document) {
        if (message.document->size && *message.document->size > bot::INVITE_DOCUMENT_LIMIT)
            return reply(lang_or(state_, "file_too_large", "❌ 文件过大，请上传小于10MB的文件"));
        try {
            document = bot::InviteDocument{message.document->name.value_or("subscription.yaml"),
                                           transport_.download(*message.document)};
        } catch (const std::exception& e) {
            log::warn(std::string("邀请订阅文件下载失败: ") + e.what());
            return reply(lang_or(state_, "subget_err", "❌获取订阅失败，出错域名:"));
        }
    }
    auto delivery = bot::deliver_invite_input(*state_.config(), ctx.chat_id, ctx.text, std::move(document));
    switch (delivery.kind) {
        case bot::InviteDeliveryKind::NotInvite:
            return false;
        case bot::InviteDeliveryKind::Reply:
            return reply(lang_or(state_, delivery.reply_key, ""));
        case bot::InviteDeliveryKind::Delivered:
            finish_invite(message, delivery.session, std::move(*delivery.input));
            return true;
    }
    return false;
}

void BotRunner::finish_invite(const IncomingMessage& message, const bot::InviteSessionPtr& session,
                              bot::InviteInput input) {
    const std::int64_t chat_id = message.ctx.chat_id;
    const std::string uid = std::to_string(chat_id);
    const bot::InvitePass pass = *session->pass;
    const std::string invite_key = session->invite_key;
    bot::pop_invite_session_if_current(uid, session);
    bot::cleanup_invite_caches();

    // The invitee gets the confirmation; the task receipt stays in the origin chat.
    const auto lang = state_.language();
    bot::Keyboard back;
    if (auto url = pass.origin.back_url())
        back.push_back({bot::InlineButton::url_button(lang->get_or("invite_16", "🔙返回原对话"), *url)});
    try {
        ops_.send_text(chat_id, pass.start_message_id,
                       lang->get_or("invite_14", "✨提交成功，请返回原对话查看测试结果"), bot::Format::Plain,
                       back.empty() ? nullptr : &back);
    } catch (const std::exception& e) {
        log::debug(std::string("邀请回执发送失败: ") + e.what());
    }
    try {
        transport_.delete_message(pass.bot_msg.chat_id, pass.bot_msg.message_id, true);
    } catch (const std::exception& e) {
        log::debug(std::string("删除邀请消息失败: ") + e.what());
    }

    const auto config = pass.request.config(state_);
    bot::TaskRequest request = bot::build_invite_request(pass, invite_key, input, *config);
    SentMessage receipt;
    try {
        // Transport has no topic option: the reply lands in the target message's topic.
        const bot::Keyboard buttons = bot::submission_keyboard(*lang, request);
        receipt = ops_.send_text(pass.origin.chat_id, pass.origin.message_id, bot::submission_text(*lang, request),
                                 bot::Format::Plain, &buttons);
    } catch (const std::exception& e) {
        log::warn("邀请任务回执发送失败 chat_id=" + std::to_string(pass.origin.chat_id) + " error=" + e.what());
        return;
    }
    spawn_job([receipt, request = std::move(request)](const bot::TaskJobEnv& env) mutable {
        bot::run_selected_task_job(env, receipt.chat_id, receipt.message_id, std::move(request));
    });
}

void BotRunner::expire_invites() {
    for (auto& [uid, session] : bot::expired_invite_passes(clock_.now_secs())) {
        const bot::MessageHandle bot_msg = session->pass->bot_msg;
        bot::pop_invite_session_if_current(uid, session);
        bot::cleanup_invite_caches();
        log::info("邀请等待超时 uid=" + uid);
        try {
            ops_.edit_message_text(bot_msg.chat_id, bot_msg.message_id, lang_or(state_, "invite_13", "❌任务已取消"),
                                   nullptr);
        } catch (const std::exception& e) {
            log::debug(std::string("编辑邀请消息失败: ") + e.what());
        }
    }
}

}  // namespace koipy::telegram
