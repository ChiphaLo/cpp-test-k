// Port of bot/src/telegram/mod.rs: run, handle_update and send_action.
//
// Not ported yet (see README): the pending input channel of the button pages.
// Invitations are in invite.cpp.
// Button presses are in callback.cpp.
// SubmitTask, CheckSlaves and DeferredReplies run on a worker thread; their
// Telegram calls come back to this thread through drain_job_calls, because the
// TDLib client is not shared.

#include "koipy/telegram/runner.hpp"

#include <algorithm>
#include <cmath>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/connections.hpp"
#include "koipy/bot/ops.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/miaospeed/reverse_pool.hpp"
#include "koipy/bot/schemes.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/sub.hpp"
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

// TaskJobOps over the runner's TelegramOps.
class JobOps final : public bot::TaskJobOps {
public:
    explicit JobOps(TelegramOps& ops) : ops_(ops) {}
    std::optional<std::int64_t> message_date(std::int64_t chat_id, std::int32_t msg_id) override {
        return ops_.message_date(chat_id, msg_id);
    }
    void edit_message_text(std::int64_t chat_id, std::int32_t msg_id, const std::string& text,
                           const bot::Keyboard* reply_markup) override {
        ops_.edit_message_text(chat_id, msg_id, text, reply_markup);
    }
    void delete_message(std::int64_t chat_id, std::int32_t msg_id, bool revoke) override {
        ops_.delete_message(chat_id, msg_id, revoke);
    }
    void send_plain_text(std::int64_t chat_id, const std::string& text) override {
        ops_.send_text(chat_id, std::nullopt, text, bot::Format::Plain, nullptr);
    }
    void edit_photo(std::int64_t chat_id, std::int32_t msg_id, const std::vector<std::uint8_t>& data,
                    const std::string& name, const std::string& caption) override {
        ops_.transport().edit_photo(chat_id, msg_id, std::string(data.begin(), data.end()), name,
                                    ops_.parse_plain(caption));
    }
    void send_reply_text(std::int64_t chat_id, const std::string& text, std::int32_t reply_to) override {
        ops_.send_text(chat_id, reply_to > 0 ? std::optional<std::int32_t>(reply_to) : std::nullopt, text,
                       bot::Format::Plain, nullptr);
    }
    void send_document_bytes(std::int64_t chat_id, const std::vector<std::uint8_t>& data, const std::string& name,
                             const std::string& caption) override {
        ops_.transport().send_file(chat_id, std::nullopt, std::nullopt, std::string(data.begin(), data.end()), name,
                                   ops_.parse_plain(caption), true);
    }

private:
    TelegramOps& ops_;
};

// Queued result files. Transport has no topic option, so message_thread_id is not passed on.
class TransportImageSender final : public bot::ImageSender {
public:
    explicit TransportImageSender(TelegramOps& ops) : ops_(ops) {}
    void send(const bot::ImageSendItem& item) override {
        std::optional<FormattedText> caption;
        if (!item.caption.empty()) caption = ops_.parse_plain(item.caption);
        const std::string name = item.image_name.value_or(item.force_document ? "result.json" : "result.png");
        std::optional<std::int32_t> reply_to;
        if (item.reply_to_msg_id != 0) reply_to = item.reply_to_msg_id;
        if (const auto* path = std::get_if<std::string>(&item.image_data)) {
            ops_.transport().send_file(item.chat_id, reply_to, *path, std::string(), name, caption,
                                       item.force_document, item.protect_content);
        } else {
            const auto& bytes = std::get<std::vector<std::uint8_t>>(item.image_data);
            ops_.transport().send_file(item.chat_id, reply_to, std::nullopt, std::string(bytes.begin(), bytes.end()),
                                       name, caption, item.force_document, item.protect_content);
        }
    }

private:
    TelegramOps& ops_;
};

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
      ops_(transport, resolve_parse_mode(*state.config())) {
    // Live result images edit the task message from this thread, like the job calls.
    bot::install_task_executor(state, std::make_shared<bot::ConnectionRegistry>(), hub_,
                               [jobs = jobs_](bot::OpsTask call) {
                                   std::lock_guard lock(jobs->mu);
                                   jobs->calls.push_back(std::move(call));
                               });
}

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
    if (const auto* guest = std::get_if<GuestQuery>(&update)) {
        handle_guest_query(*guest);
        return false;
    }
    const auto& query = std::get<CallbackQuery>(update);
    // Presses come at most every half echoLimit per user (upstream 8bef730).
    if (query.sender_id != 0 && flood_.check_callback(query.sender_id, state_.config()->bot.echoLimit)) {
        try {
            transport_.answer_callback(query.query_id, "", false);
        } catch (const std::exception&) {
        }
        return false;
    }
    handle_callback(query);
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

    // antiGroup: leave when someone other than an admin adds the bot to a group (upstream 8bef730).
    if (config->bot.antiGroup && context.chat_id < 0 && context.sender_id && state_.bot_id() &&
        std::find(message.added_user_ids.begin(), message.added_user_ids.end(), *state_.bot_id()) !=
            message.added_user_ids.end() &&
        bot::anti_group_should_leave(config->bot.antiGroup, *context.sender_id, config->admin) &&
        !bot::is_admin_actor(config->admin, *context.sender_id, context.sender_username)) {
        try {
            transport_.leave_chat(context.chat_id);
        } catch (const std::exception& e) {
            log::warn(std::string("防拉群退群失败: ") + e.what());
        }
        return false;
    }

    if (koipy::trim_start(context.text).starts_with("#koipy_config_update") && context.sender_id &&
        bot::is_admin_actor(config->admin, *context.sender_id, std::nullopt)) {
        handle_config_update(msg);
        return false;
    }

    // A waiting invitee's message is their subscription.
    if (handle_invite_input(msg)) return false;

    // No admin yet: the first private sender becomes the admin and the bot restarts.
    if (context.chat_kind == bot::ChatKind::Private && bot::born_armed(*config)) {
        auto actions = bot::handlers::born(context, state_);
        if (!actions.empty()) return run_actions(msg, std::move(actions));
    }

    // An answer to a question the config editor or a rule dialog asked.
    if (deliver_pending_input(msg)) return false;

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
            if (decision.ignore == bot::IgnoreKind::NotACommand && bot::is_scheme_message(context.text) &&
                bot::is_admin_actor(config->admin, context.sender_id.value_or(-1),
                                    context.sender_username ? std::optional<std::string_view>(*context.sender_username)
                                                            : std::nullopt)) {
                run_actions(msg, bot::parse_scheme(context, state_));
            }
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
                hub_->delete_queue.put(sent.chat_id, sent.message_id, a.delete_after_secs, false);
            } else if constexpr (std::is_same_v<T, bot::action::SubmitTask>) {
                submit_task(message, a);
            } else if constexpr (std::is_same_v<T, bot::action::SubmitPreparedTask>) {
                submit_prepared_task(message, *a.request);
            } else if constexpr (std::is_same_v<T, bot::action::InvitePass>) {
                run_invite_pass(message, a.params);
            } else if constexpr (std::is_same_v<T, bot::action::InviteStart>) {
                std::string owner = sender_display(a.owner_id);
                start_invite(InviteTarget{a.target_chat_id, a.target_message_id, message.ctx.message_id,
                                          a.target_user_id, a.owner_id, std::move(owner), message.topic_id});
            } else if constexpr (std::is_same_v<T, bot::action::SendImage>) {
                transport_.send_chat_action(chat_id, a.force_document);
                std::optional<FormattedText> caption;
                if (a.caption) caption = ops_.parse_plain(*a.caption);
                const bool protect = state_.config()->runtime.protectContent.value_or(false);
                const SentMessage sent = transport_.send_file(chat_id, std::nullopt, std::nullopt, a.data, a.name,
                                                              caption, a.force_document, protect);
                if (a.delete_after_secs) hub_->delete_queue.put(chat_id, sent.message_id, *a.delete_after_secs, false);
            } else if constexpr (std::is_same_v<T, bot::action::SendDocument>) {
                transport_.send_chat_action(chat_id, true);
                std::optional<FormattedText> caption;
                if (a.caption) caption = ops_.parse_plain(*a.caption);
                const SentMessage sent = transport_.send_file(chat_id, std::nullopt, a.source.path, a.source.data,
                                                              a.source.name, caption, true);
                if (a.delete_after_secs) hub_->delete_queue.put(chat_id, sent.message_id, *a.delete_after_secs, false);
            } else if constexpr (std::is_same_v<T, bot::action::CheckSlaves>) {
                start_check(message, std::move(a));
            } else if constexpr (std::is_same_v<T, bot::action::DeferredReplies>) {
                run_deferred(message, std::move(a));
            }
        },
        action);
}

void BotRunner::start_check(const IncomingMessage& message, bot::action::CheckSlaves job) {
    const std::int64_t chat_id = message.ctx.chat_id;
    const std::int32_t reply_to = message.ctx.message_id;
    const std::string notice = state_.language()->get_or("ws_info9", "");
    const SentMessage sent = ops_.send_text(chat_id, reply_to, notice, bot::Format::Plain, nullptr);
    // `this` is used only inside drain_job_calls, which runs on the live runner.
    spawn_job([this, sent, reply_to, job = std::move(job)](const bot::TaskJobEnv& env) mutable {
        auto actions = bot::run_check_with_progress(env, job, [&](std::string text) {
            env.hub->edit_queue.put(sent.chat_id, sent.message_id, std::move(text), 0, std::nullopt);
        });
        env.hub->edit_queue.finish_message(sent.chat_id, sent.message_id);
        job.slot.reset();  // the next check may start once the probes are done
        env.post([this, sent, reply_to, actions = std::move(actions)](bot::TaskJobOps&) mutable {
            deliver_check_result(sent.chat_id, sent.message_id, reply_to, std::move(actions));
        });
    });
}

void BotRunner::deliver_check_result(std::int64_t chat_id, std::int32_t bot_msg_id, std::int32_t reply_to,
                                     std::vector<bot::Action> actions) {
    const bool protect = state_.config()->runtime.protectContent.value_or(false);
    for (auto& action : actions) {
        try {
            if (auto* image = std::get_if<bot::action::SendImage>(&action)) {
                std::optional<FormattedText> caption;
                if (image->caption) caption = ops_.parse_plain(*image->caption);
                const SentMessage sent = transport_.send_file(chat_id, reply_to, std::nullopt, image->data, image->name,
                                                              caption, image->force_document, protect);
                if (image->delete_after_secs)
                    hub_->delete_queue.put(chat_id, sent.message_id, *image->delete_after_secs, false);
                ops_.delete_message(chat_id, bot_msg_id, false);
            } else if (auto* doc = std::get_if<bot::action::SendDocument>(&action)) {
                transport_.send_chat_action(chat_id, true);
                std::optional<FormattedText> caption;
                if (doc->caption) caption = ops_.parse_plain(*doc->caption);
                const SentMessage sent = transport_.send_file(chat_id, std::nullopt, doc->source.path, doc->source.data,
                                                              doc->source.name, caption, true, protect);
                if (doc->delete_after_secs)
                    hub_->delete_queue.put(chat_id, sent.message_id, *doc->delete_after_secs, false);
                ops_.delete_message(chat_id, bot_msg_id, true);
            } else if (auto* reply = std::get_if<bot::action::Reply>(&action)) {
                ops_.edit_message_text(chat_id, bot_msg_id, reply->text, nullptr);
            } else {
                log::warn("体检任务的非预期动作，已忽略");
            }
        } catch (const std::exception& e) {
            log::error(std::string("体检结果发送失败: ") + e.what());
        }
    }
}

void BotRunner::run_deferred(const IncomingMessage& message, bot::action::DeferredReplies deferred) {
    if (!deferred.work) return;
    spawn_job([this, message, work = std::move(deferred.work)](const bot::TaskJobEnv& env) {
        auto replies = work();
        env.post([this, message, replies = std::move(replies)](bot::TaskJobOps&) {
            for (const auto& text : replies) send_action(message, bot::plain(text));
        });
    });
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

void BotRunner::submit_task(const IncomingMessage& message, const bot::action::SubmitTask& task) {
    const std::int64_t chat_id = message.ctx.chat_id;
    const std::int32_t reply_to = message.ctx.message_id;
    const auto executor = state_.task_executor();
    if (!executor) {
        ops_.send_text(chat_id, reply_to, "❌任务执行链路尚未接入", bot::Format::Plain, nullptr);
        return;
    }
    // Build the task first so the receipt carries the right progress controls.
    bot::TaskPlan plan;
    try {
        plan = executor->plan(message.ctx, state_, task.command, task.args, task.options);
    } catch (const std::exception& e) {
        ops_.send_text(chat_id, reply_to, e.what(), bot::Format::Plain, nullptr);
        return;
    }
    const SentMessage sent = send_task_receipt(plan.request, chat_id, reply_to);

    spawn_job([ctx = message.ctx, sent, plan = std::move(plan)](const bot::TaskJobEnv& env) mutable {
        bot::run_task_job(env, ctx, sent.chat_id, sent.message_id, std::move(plan));
    });
}

SentMessage BotRunner::send_task_receipt(const bot::TaskRequest& request, std::int64_t chat_id,
                                         std::int32_t reply_to) {
    const auto lang = state_.language();
    const std::string text = bot::submission_text(*lang, request);
    const bot::Keyboard buttons = bot::submission_keyboard(*lang, request);
    // The task's own protectContent wins over the configuration it was created with.
    const bool protect =
        request.runtime.protectContent.value_or(request.config(state_)->runtime.protectContent.value_or(false));
    return ops_.send_text(chat_id, reply_to, text, bot::Format::Plain, &buttons, protect);
}

void BotRunner::submit_prepared_task(const IncomingMessage& message, const bot::TaskRequest& request) {
    const SentMessage sent = send_task_receipt(request, message.ctx.chat_id, message.ctx.message_id);
    spawn_job([sent, request](const bot::TaskJobEnv& env) mutable {
        bot::run_selected_task_job(env, sent.chat_id, sent.message_id, std::move(request));
    });
}

void BotRunner::spawn_job(std::function<void(const bot::TaskJobEnv&)> job) {
    bot::TaskJobEnv env;
    env.config = state_.config();
    env.lang = state_.language();
    env.executor = state_.task_executor_for(env.config);
    env.executor_for = [&state = state_](std::shared_ptr<const config::KoiConfig> config) {
        return state.task_executor_for(std::move(config));
    };
    env.hub = hub_;
    env.invoker = state_.default_invoker();
    env.data_dir = state_.data_dir();
    env.resources_dir = state_.resources_dir();
    env.post = [jobs = jobs_](bot::OpsTask call) {
        std::lock_guard lock(jobs->mu);
        jobs->calls.push_back(std::move(call));
    };
    jobs_->active.fetch_add(1);
    std::thread([env = std::move(env), jobs = jobs_, job = std::move(job)]() {
        try {
            job(env);
        } catch (const std::exception& e) {
            log::error(std::string("任务线程异常退出: ") + e.what());
        }
        jobs->active.fetch_sub(1);
    }).detach();
}

bool BotRunner::wait_jobs(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (jobs_->active.load() > 0) {
        drain_job_calls();
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    drain_job_calls();
    return true;
}

void BotRunner::drain_job_calls() {
    std::deque<bot::OpsTask> calls;
    {
        std::lock_guard lock(jobs_->mu);
        calls.swap(jobs_->calls);
    }
    JobOps ops(ops_);
    for (auto& call : calls) {
        try {
            call(ops);
        } catch (const std::exception& e) {
            log::warn(std::string("任务消息操作失败: ") + e.what());
        }
    }
}

void BotRunner::cron_tick() {
    bot::tick(*hub_, ops_, clock_);
    TransportImageSender sender(ops_);
    bot::cron_image_send(sender, *hub_->image_queue, clock_);
    expire_invites();
    expire_pending_inputs();
    drain_job_calls();
}

void sync_bot_commands(Transport& transport, const config::KoiConfig& config, const localization::LanguagePack& lang) {
    if (config.bot.bypassMode) log::debug(lang.get_or("bypass", ""));
    std::vector<bot::TgBotCommand> existing;
    if (!config.bot.autoResetCommands) {
        try {
            existing = transport.get_commands();
        } catch (const std::exception& e) {
            log::warn(std::string("读取 TG 已有 bot 命令失败，按空列表处理 error=") + e.what());
        }
    }
    auto planned = bot::plan_bot_commands(config, std::move(existing));
    if (!planned) return;
    log::info(lang.get_or("setcmd", ""));
    try {
        transport.set_commands(*planned);
    } catch (const std::exception& e) {
        log::warn(std::string("设置 bot 命令失败 error=") + e.what());
        return;
    }
    std::string listed;
    for (const auto& c : *planned) listed += (listed.empty() ? "" : ", ") + ("/" + c.command + " " + c.description);
    log::debug(lang.get_or("setcmd2", "") + "[" + listed + "]");
}

void log_latency(Transport& transport) {
    try {
        const double seconds = transport.ping();
        log::info("Ping Pong time used: " + std::to_string(static_cast<long long>(std::llround(seconds * 1000.0))) + "ms");
    } catch (const std::exception& e) {
        log::warn(std::string("Ping 失败 error=") + e.what());
    }
}

std::string runtime_usage_report(const bot::CronHub& hub) {
    const auto usage = bot::ProcessUsage::sample();
    const auto [edit_pending, edit_dropped] = hub.edit_queue.stats();
    const auto [delete_pending, delete_dropped] = hub.delete_queue.stats();
    auto opt = [](const auto& v) { return v ? std::to_string(*v) : std::string("None"); };
    return "Bot runtime usage edit_in_flight=" + std::to_string(hub.edit_queue.in_flight_count()) +
           " active_tests=" + std::to_string(usage.chat + usage.guest) + " chat=" + std::to_string(usage.chat) +
           " guest=" + std::to_string(usage.guest) + " backend_runs=" + std::to_string(usage.backend) +
           " rss_bytes=" + opt(usage.rss) + " peak_rss_bytes=" + opt(usage.peak_rss) + " cpu_time_seconds=" +
           (usage.cpu_time ? std::to_string(usage.cpu_time->count()) : std::string("None")) +
           " edit_pending=" + std::to_string(edit_pending) + " edit_dropped=" + std::to_string(edit_dropped) +
           " delete_pending=" + std::to_string(delete_pending) + " delete_dropped=" + std::to_string(delete_dropped) +
           " reverse_buffered_bytes=" + std::to_string(miaospeed::reverse_buffered_bytes());
}

void BotRunner::start_background() {
    const auto config = state_.config();
    const auto lang = state_.language();
    sync_bot_commands(transport_, *config, *lang);
    log_latency(transport_);
    background_->create("init-sub-blacklist", [config, lang](std::stop_token) { bot::init_sub_blacklist(*config, *lang); });
    background_->create("runtime-maintenance", [this, hub = hub_](std::stop_token stop) {
        using namespace std::chrono;
        auto next_cleanup = steady_clock::now();
        auto next_report = next_cleanup;
        while (!stop.stop_requested()) {
            const auto now = steady_clock::now();
            if (now >= next_cleanup) {
                bot::cleanup_subscription_cache(state_.config()->bot.cacheTime, bot::now_secs());
                next_cleanup = now + seconds(30);
            }
            if (now >= next_report) {
                if (log::level() <= log::Level::Debug) log::debug(runtime_usage_report(*hub));
                next_report = now + seconds(60);
            }
            const auto wait = duration<double>(std::min(next_cleanup, next_report) - steady_clock::now()).count();
            if (bot::sleep_or_stop(stop, std::max(wait, 0.001))) return;
        }
    });
}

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
        drain_job_calls();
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
