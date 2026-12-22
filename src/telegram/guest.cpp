// Port of bot/src/telegram/guest.rs: guest queries. Someone mentions the bot
// with a task command in a chat the bot is not in; the bot answers with one
// inline message, walks the guest through the selection pages on it, then
// edits it with the progress and the result.
//
// Upstream runs each query on a tokio task. Here the Telegram calls stay on
// the TDLib thread, the session table is only touched there, and the task
// itself runs on a worker that hands its edits back through env.post.
#include <mutex>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/guest_view.hpp"
#include "koipy/bot/invite.hpp"
#include "koipy/bot/ops.hpp"
#include "koipy/bot/progress.hpp"
#include "koipy/bot/publishing.hpp"
#include "koipy/bot/service.hpp"
#include "koipy/bot/submit.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"
#include "koipy/telegram/runner.hpp"
#include "koipy/version.hpp"

namespace koipy::telegram {

namespace {

std::string lang_or(const bot::AppState& state, std::string_view key, std::string_view fallback) {
    return state.language()->get_or(key, fallback);
}

struct InlineProgress {
    std::string text;
    std::optional<bot::Keyboard> markup;
    bool operator==(const InlineProgress&) const = default;
};

// Upstream's watch channel: only the newest progress is edited in, and nothing
// after stop().
class InlineProgressSink : public bot::ProgressSink {
public:
    using Edit = std::function<void(const InlineProgress&)>;  // runs on the TDLib thread; throws on failure

    InlineProgressSink(bot::OpsPoster post, Edit edit) : shared_(std::make_shared<Shared>()) {
        shared_->post = std::move(post);
        shared_->edit = std::move(edit);
    }

    void publish(const std::string& text, std::optional<bot::Keyboard> reply_markup) override {
        if (text.empty()) return;
        std::lock_guard lock(shared_->mu);
        if (shared_->stopped) return;
        shared_->pending = InlineProgress{text, std::move(reply_markup)};
        if (shared_->scheduled) return;
        shared_->scheduled = true;
        shared_->post([shared = shared_](bot::TaskJobOps&) { flush(*shared); });
    }

    void stop() {
        std::lock_guard lock(shared_->mu);
        shared_->stopped = true;
    }

private:
    struct Shared {
        std::mutex mu;
        bot::OpsPoster post;
        Edit edit;
        std::optional<InlineProgress> pending, last;
        bool scheduled = false;
        bool stopped = false;
    };

    static void flush(Shared& shared) {
        std::optional<InlineProgress> progress;
        {
            std::lock_guard lock(shared.mu);
            shared.scheduled = false;
            if (shared.stopped) return;
            progress.swap(shared.pending);
        }
        if (!progress || progress == shared.last) return;
        try {
            shared.edit(*progress);
            shared.last = std::move(progress);
        } catch (const std::exception& e) {
            if (std::string_view(e.what()).find("MESSAGE_NOT_MODIFIED") != std::string_view::npos) {
                shared.last = std::move(progress);
            } else {
                log::warn(std::string("访客进度编辑失败: ") + e.what());
            }
        }
    }

    std::shared_ptr<Shared> shared_;
};

}  // namespace

void BotRunner::edit_inline(const std::string& inline_message_id, const std::string& text,
                            const bot::Keyboard* buttons) {
    transport_.edit_inline_text(inline_message_id, ops_.parse_plain(text), buttons);
}

void BotRunner::store_guest_session(GuestTask task) {
    if (guest_sessions_.size() >= GUEST_SESSION_LIMIT) guest_sessions_.clear();
    const std::string key = task.inline_message_id;
    guest_sessions_[key] = std::move(task);
}

void BotRunner::handle_guest_query(const GuestQuery& query) {
    const bot::MessageContext& ctx = query.message.ctx;
    const auto config = state_.config();
    const auto lang = state_.language();

    // The replied message: from the query's own references, else asked for.
    std::optional<IncomingMessage> reply_message;
    std::optional<std::string> reply_text;
    if (ctx.reply_to_message_id) {
        for (const auto& ref : query.references)
            if (ref.ctx.message_id == *ctx.reply_to_message_id) reply_message = ref;
        if (reply_message) {
            if (!reply_message->ctx.text.empty()) reply_text = reply_message->ctx.text;
        } else {
            try {
                if (auto reply = transport_.get_reply(ctx.chat_id, ctx.message_id); reply && !reply->text.empty())
                    reply_text = reply->text;
            } catch (const std::exception& e) {
                log::warn(std::string("访客回复消息取回失败: ") + e.what());
            }
        }
    }
    std::optional<bot::TaskDocument> document;
    if (reply_message && reply_message->document)
        document = bot::TaskDocument{reply_message->document->file_id, std::nullopt};

    auto invocation = bot::parse_guest_invocation(ctx.text, state_.bot_usernames(), ctx.sender_id, reply_text,
                                                  document, bot::allowed_guest_commands(*config));
    if (!invocation) return;

    auto answer_only = [&](const std::string& text) {
        try {
            transport_.answer_guest_query(query.query_id, "koipy", ops_.parse_plain(text), nullptr);
        } catch (const std::exception& e) {
            log::warn(std::string("访客查询应答失败: ") + e.what());
        }
    };
    bot::TaskRequest request;
    try {
        request = bot::TaskRequestBuilder(*config, *lang).build_guest(*invocation);
    } catch (const std::exception& e) {
        return answer_only(e.what());
    }
    if (bot::realtime_requested(invocation->options, request))
        return answer_only(lang->get_or("realtime_guest", "❌内联模式不支持实时渲染"));

    request.snapshot = config;
    request.task.taskID = "guest-" + std::to_string(query.query_id);
    bot::SelectionCache selection;
    auto [stage, view] = bot::guest_initial_view(request, selection, *config, *lang);
    std::string inline_id;
    try {
        inline_id = transport_.answer_guest_query(query.query_id, lang->get_or("test", "测试"),
                                                  ops_.parse_plain(view.text), view.buttons ? &*view.buttons : nullptr);
    } catch (const std::exception& e) {
        log::warn(std::string("访客查询应答失败: ") + e.what());
        return;
    }

    GuestTask task;
    task.inline_message_id = inline_id;
    task.task_id = request.task.taskID;
    task.session.state = stage == bot::GuestStage::Ready ? std::string("ready")
                                                         : "selecting_" + std::string(bot::guest_stage_str(stage));
    task.session.selection = std::move(selection);
    task.session.selection.request = request;
    task.request = std::move(request);
    task.started = stage == bot::GuestStage::Ready;
    task.reply_message = std::move(reply_message);
    store_guest_session(std::move(task));
    if (stage == bot::GuestStage::Ready) start_guest_execution(inline_id);
}

void BotRunner::handle_guest_button(const CallbackQuery& query, const bot::GuestRoute& route) {
    if (!query.inline_message_id) return;  // only inline messages carry guest buttons
    const std::string inline_id = *query.inline_message_id;
    const auto it = guest_sessions_.find(inline_id);
    if (it == guest_sessions_.end()) {
        transport_.answer_callback(query.query_id, lang_or(state_, "query_not_found", "❌按钮资源已回收~"), true);
        return;
    }
    GuestTask& task = it->second;
    const auto config = task.request.config(state_);
    if (config->bot.strictMode &&
        !bot::callback_master_allows(config->user, true, config->admin, task.request.task.creator, query.sender_id,
                                     query.sender_username)) {
        transport_.answer_callback(query.query_id, std::string(bot::CALLBACK_DENY_TEXT), true);
        return;
    }
    const auto lang = state_.language();
    const auto outcome = bot::handle_guest_callback(task.session, route, task.request, bot::script_names(*config),
                                                    bot::builtin_rule_item(), *config, true, *lang);
    using Kind = bot::GuestCallbackOutcome::Kind;
    auto ack = [&] { transport_.answer_callback(query.query_id, "", false); };
    auto try_edit = [&](const std::string& text, const bot::Keyboard* buttons) {
        try {
            edit_inline(inline_id, text, buttons);
        } catch (const std::exception& e) {
            log::warn(std::string("编辑访客内联消息失败: ") + e.what());
        }
    };
    switch (outcome.kind) {
        case Kind::Alert:
            transport_.answer_callback(query.query_id, outcome.text, true);
            return;
        case Kind::Ack:
            return ack();
        case Kind::Cancelled:
            try_edit(lang->get_or("b_cancel2", "已取消"), nullptr);
            ack();
            guest_sessions_.erase(inline_id);
            return;
        case Kind::Stay:
        case Kind::AdvanceTo: {
            bot::SelectionCache selection = task.session.selection;
            const auto view = bot::guest_stage_view(bot::guest_stage_of(task.session.state), task.request, selection,
                                                    *config, *lang);
            try_edit(view.text, view.buttons ? &*view.buttons : nullptr);
            return ack();
        }
        case Kind::Ready: {
            if (task.started) return ack();
            task.started = true;
            try_edit(lang->get_or("submit", "") + lang->get_or("task_name", "") + task.request.task.site, nullptr);
            ack();
            return start_guest_execution(inline_id);
        }
    }
}

void BotRunner::start_guest_execution(const std::string& inline_id) {
    const auto it = guest_sessions_.find(inline_id);
    if (it == guest_sessions_.end()) return;
    auto try_edit = [&](const std::string& text) {
        try {
            edit_inline(inline_id, text, nullptr);
        } catch (const std::exception& e) {
            log::warn(std::string("编辑访客内联消息失败: ") + e.what());
        }
    };
    if (!state_.has_task_executor()) return try_edit("❌任务执行链路尚未接入");
    bot::TaskRequest request = it->second.request;
    const auto lang = state_.language();

    // A replied file is the subscription: fetch it on this thread, where the client lives.
    if (request.task.url.starts_with("tg://")) {
        const auto& reply = it->second.reply_message;
        std::string error;
        if (!reply || !reply->document) {
            error = lang->get_or("parse_url_err", "❌无法从消息的参数中获取到订阅");
        } else if (reply->document->size.value_or(0) > bot::INVITE_DOCUMENT_LIMIT) {
            error = lang->get_or("file_too_large", "❌ 文件过大，请上传小于10MB的文件");
        } else {
            std::string bytes;
            try {
                bytes = transport_.download(*reply->document);
            } catch (const std::exception& e) {
                log::warn(std::string("访客订阅文件下载失败: ") + e.what());
            }
            if (bytes.empty())
                error = lang->get_or("subget_err", "❌获取订阅失败，出错域名:");
            else
                bot::store_sub_raw(request.task.url, koipy::utf8_lossy(bytes), bot::now_secs());
        }
        if (!error.empty()) {
            try_edit("❌订阅获取失败：" + error);
            guest_sessions_.erase(inline_id);
            return;
        }
    }

    spawn_job([this, inline_id, request = std::move(request)](const bot::TaskJobEnv& base_env) mutable {
        // The guest task keeps the configuration it was created with.
        const bot::TaskJobEnv env = base_env.pinned(request);
        bot::ActiveWorkGuard active(bot::ActiveWork::Guest);
        // Edits go back to the TDLib thread; the session goes when the job ends.
        auto edit = [&env, this, inline_id](std::string text) {
            env.post([this, inline_id, text = std::move(text)](bot::TaskJobOps&) {
                edit_inline(inline_id, text, nullptr);
            });
        };
        struct DropSession {
            const bot::TaskJobEnv& env;
            BotRunner* runner;
            std::string id;
            ~DropSession() {
                env.post([runner = runner, id = id](bot::TaskJobOps&) { runner->guest_sessions_.erase(id); });
            }
        } drop{env, this, inline_id};

        const auto& config = *env.config;
        const auto& lang = *env.lang;
        std::optional<cleaner::ClashCleaner> cleaner;
        try {
            cleaner.emplace(bot::load_task_cleaner(config, lang, request));
        } catch (const std::exception& e) {
            return edit(std::string("❌订阅获取失败：") + e.what());
        }
        const bot::TaskSubmissionService submission(config, lang);
        if (auto err = submission.prepare_for_execution(request, *cleaner, false)) return edit(*err);

        auto sink = std::make_shared<InlineProgressSink>(env.post, [this, inline_id](const InlineProgress& p) {
            edit_inline(inline_id, p.text, p.markup ? &*p.markup : nullptr);
        });
        std::optional<bot::TaskResult> result;
        std::string error;
        try {
            result = env.executor->execute_with_sink(request, VERSION, env.invoker, sink);
        } catch (const std::exception& e) {
            error = e.what();
        }
        sink->stop();
        if (!result) return edit(lang.get_or("error", "❌发生错误:") + " " + error);

        if (auto text = bot::result_error_text(lang, *result)) return edit(*text);
        const std::string fallback = bot::guest_compact_text(lang, request, *result);
        // Inline edits cannot set noforwards, so protected images use the text report.
        if (bot::effective_output(request) == bot::OUTPUT_IMAGE && request.runtime.protectContent != true) {
            try {
                const auto image = bot::render_result_image_with_perf(request, *result, config, lang,
                                                                      env.resources_dir.value_or("resources"),
                                                                      VERSION, bot::RenderSource::Guest);
                const auto elapsed = static_cast<std::int64_t>(result->timeUsed);
                const auto total = static_cast<std::int64_t>(bot::now_secs() - request.task.createTime);
                const auto trace = bot::result_trace_caption(config, request);
                std::string caption = bot::image_delivery_caption(
                    lang, elapsed, total, trace ? std::optional<std::string_view>(*trace) : std::nullopt);
                std::string bytes(image.bytes.begin(), image.bytes.end());
                env.post([this, inline_id, bytes = std::move(bytes), caption = std::move(caption),
                          as_document = image.force_document, fallback](bot::TaskJobOps&) {
                    try {
                        transport_.edit_inline_media(inline_id, bytes, "koipy-result.png", ops_.parse_plain(caption),
                                                     as_document);
                    } catch (const std::exception& e) {
                        log::warn(std::string("访客结果图发布失败，退化文本: ") + e.what());
                        edit_inline(inline_id, fallback, nullptr);
                    }
                });
                return;
            } catch (const std::exception& e) {
                log::warn(std::string("访客结果图渲染失败，退化文本: ") + e.what());
            }
        }
        edit(fallback);
    });
}

}  // namespace koipy::telegram
