#include "koipy/bot/job.hpp"

#include "koipy/bot/callbacks.hpp"

#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>

#include <filesystem>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/ops.hpp"
#include "koipy/bot/service.hpp"
#include "koipy/bot/speed_controls.hpp"
#include "koipy/bot/submit.hpp"
#include "koipy/bot/error.hpp"
#include "koipy/version.hpp"
#include "koipy/bot/publishing.hpp"
#include "koipy/collector/sub.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/producers.hpp"

namespace koipy::bot {

namespace {

}  // namespace

std::optional<std::string> pre_render_fallback_text(const localization::LanguagePack& lang,
                                                    const TaskRequest& request, const TaskResult& result) {
    if (auto error = result_error_text(lang, result)) return error;
    if (!has_required_result_columns(request, lang, result)) return invalid_result_text(lang);
    return std::nullopt;
}

namespace {
// "scheme://rest" or "scheme：//rest" (full-width colon) -> "scheme://rest"; empty when not a link.
std::string normalize_inline_link(const std::string& url) {
    const std::string full_width = "\xEF\xBC\x9A";  // U+FF1A
    for (const std::string& sep : {std::string(":"), full_width}) {
        const auto pos = url.find(sep);
        if (pos == std::string::npos || pos == 0) continue;
        const std::string rest = url.substr(pos + sep.size());
        if (rest.starts_with("//")) return url.substr(0, pos) + ":" + rest;
    }
    return {};
}
}  // namespace

namespace {

// Upstream load_subscription: `disabled` skips conversion and keeps a separate cache entry.
cleaner::ClashCleaner load_subscription(const config::KoiConfig& config, const std::string& url, bool disabled) {
    if (trim(url).empty()) throw JobError("缺少订阅地址");
    std::string raw;
    if (url.starts_with("http://") || url.starts_with("https://")) {
        const std::string cache_key = disabled ? "nocvt:" + url : url;
        if (auto cached = cached_sub_raw(cache_key, config.bot.cacheTime, now_secs())) {
            log::info("订阅命中缓存（bot.cacheTime） url=" + url);
            raw = std::move(*cached);
        } else {
            collector::SubCollector collector(url, &config, !disabled);
            collector::SubConfigResult fetched;
            try {
                fetched = collector.get_sub_config();
            } catch (const std::exception& e) {
                throw JobError(e.what());
            }
            if (fetched.kind != collector::SubConfigResult::Kind::Data) throw JobError("订阅获取失败");
            raw = utf8_lossy(fetched.data);
            if (config.bot.cacheTime > 0) store_sub_raw(cache_key, raw, now_secs());
        }
    } else {
        // Upstream 32c8e73: a task never reads local files; only an inline proxy link is accepted.
        const std::string link = normalize_inline_link(url);
        if (link.empty()) throw JobError("请提供订阅地址或节点链接");
        if (disabled || !config.subconverter.enable || !config.subconverter.islocal())
            throw JobError("直接使用节点链接需要开启内置订阅转换");
        auto cleaner = parse_subscription(link, config.bot.strictMode, false);
        const auto proxies = cleaner.get_proxies();
        if (!proxies.is_array() || proxies.empty()) throw JobError("无法解析节点链接");
        return cleaner;
    }
    return parse_subscription(raw, config.bot.strictMode, disabled);
}

}  // namespace

cleaner::ClashCleaner load_cleaner(const config::KoiConfig& config, const std::string& url) {
    return load_subscription(config, url, config.runtime.disableSubCvt.value_or(false));
}

cleaner::ClashCleaner load_task_cleaner(const config::KoiConfig& config, const localization::LanguagePack& lang,
                                        const TaskRequest& request) {
    const auto& url = request.task.url;
    if (!url.starts_with("tg://") && !url.starts_with("invite://"))
        return load_subscription(config, url, request.runtime.disableSubCvt);
    if (auto raw = cached_document_subscription(url))
        return parse_subscription(*raw, config.bot.strictMode, request.runtime.disableSubCvt);
    log::warn("内存订阅正文缓存未命中 url=" + url);
    throw JobError(lang.get_or("subget_err", "❌获取订阅失败，出错域名:"));
}

cleaner::ClashCleaner cleaner_from_raw(std::string_view raw) { return parse_subscription(raw, false, false); }

cleaner::ClashCleaner parse_subscription(std::string_view raw, bool strict, bool disabled) {
    cleaner::ClashCleaner cleaner(std::nullopt, strict);
    cleaner.load_inline(raw);
    cleaner.check();
    const auto proxies = cleaner.get_proxies();
    if (disabled || (proxies.is_array() && !proxies.empty())) return cleaner;

    // Converter output puts #! comments before structured documents; the
    // line path does not, so carry pass-info over.
    const auto pass_info = cleaner.pass_info;
    try {
        const auto text = subconvert::convert(raw, "clashmeta", false);
        if (!trim(text).empty()) {
            cleaner::ClashCleaner converted(std::nullopt, strict);
            converted.load_inline(text);
            converted.check();
            converted.pass_info = pass_info;
            return converted;
        }
    } catch (const std::exception&) {
    }
    return cleaner;
}

Value load_proxies(const config::KoiConfig& config, const std::string& url) {
    auto proxies = load_cleaner(config, url).get_proxies();
    return proxies.is_array() ? proxies : Value::array();
}

TaskJobEnv TaskJobEnv::pinned(const TaskRequest& request) const {
    TaskJobEnv out = *this;
    if (request.snapshot && request.snapshot != config) {
        out.config = request.snapshot;
        if (executor_for) out.executor = executor_for(out.config);
    }
    return out;
}

namespace {

void edit_or_warn(MessageOps& ops, std::int64_t chat_id, std::int32_t msg_id, const std::string& text) {
    try {
        ops.edit_message_text(chat_id, msg_id, text, nullptr);
    } catch (const std::exception& e) {
        log::warn(std::string("编辑任务消息失败: ") + e.what());
    }
}

void maybe_save_output(const TaskJobEnv& env, const std::string& name, const std::vector<std::uint8_t>& bytes) {
    if (!env.config->image.save || !env.data_dir) return;
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(*env.data_dir) / "results";
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        log::warn("创建 results 目录失败: " + ec.message());
        return;
    }
    const fs::path path = dir / name;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (out) {
        log::info("Image output: " + path.string());
    } else {
        log::warn("保存渲染结果失败: " + path.string());
    }
}

void post_fallback(const TaskJobEnv& env, std::int64_t chat_id, std::int32_t msg_id, std::string text) {
    env.post([hub = env.hub, chat_id, msg_id, text = std::move(text)](TaskJobOps& ops) {
        submit_fallback(*hub, ops, chat_id, msg_id, text);
    });
}

void post_edit(const TaskJobEnv& env, std::int64_t chat_id, std::int32_t msg_id, std::string text) {
    env.post([chat_id, msg_id, text = std::move(text)](TaskJobOps& ops) { edit_or_warn(ops, chat_id, msg_id, text); });
}

}  // namespace

void submit_fallback(CronHub& hub, TaskJobOps& ops, std::int64_t chat_id, std::int32_t msg_id,
                     const std::string& text) {
    auto& queue = hub.edit_queue;
    if (queue.must_wait(chat_id, msg_id)) {
        if (queue.put_terminal(chat_id, msg_id, text)) return;
    } else {
        try {
            ops.edit_message_text(chat_id, msg_id, text, nullptr);
            return;
        } catch (const BotError& e) {
            if (e.kind() == BotError::Kind::TelegramWait) {
                queue.retry_at(chat_id, msg_id, e.wait_kind(), e.wait_seconds());
                if (queue.put_terminal(chat_id, msg_id, text)) return;
            } else {
                log::warn(std::string("Task result edit failed: ") + e.what());
            }
        } catch (const std::exception& e) {
            log::warn(std::string("Task result edit failed: ") + e.what());
        }
    }
    log::warn("编辑任务消息失败，改为补发结果文本");
    try {
        ops.send_plain_text(chat_id, text);
    } catch (const std::exception& e) {
        log::warn(std::string("补发任务结果文本失败: ") + e.what());
    }
}

void delete_task_messages(MessageOps& ops, std::int64_t chat_id, std::int32_t bot_msg_id,
                          std::optional<std::int64_t> user_msg_id) {
    clear_realtime_state(chat_id, bot_msg_id);
    try {
        ops.delete_message(chat_id, bot_msg_id, true);
    } catch (const std::exception&) {
    }
    // Bot API ids: users are positive, groups and channels negative.
    if (chat_id < 0 && user_msg_id) {
        try {
            ops.delete_message(chat_id, static_cast<std::int32_t>(*user_msg_id), true);
        } catch (const std::exception&) {
        }
    }
}

PublishOutcome publish_result(const TaskJobEnv& env, const TaskRequest& request, const TaskResult& result,
                              std::int64_t chat_id, std::int32_t bot_msg_id) {
    const auto& config = *env.config;
    const auto& lang = *env.lang;
    const std::filesystem::path resources = env.resources_dir.value_or("resources");
    const auto output = effective_output(request);

    if (output != OUTPUT_JSON) {
        if (auto text = pre_render_fallback_text(lang, request, result)) {
            post_fallback(env, chat_id, bot_msg_id, std::move(*text));
            return PublishOutcome::TextFallback;
        }
    }

    std::vector<std::uint8_t> bytes;
    std::string name, caption;
    bool force_document = true;
    try {
        if (output == OUTPUT_JSON) {
            name = result_json_filename(request);
            const auto json = render_result_json(result);
            bytes.assign(json.begin(), json.end());
            caption = result_delivery_caption(lang, config, request, result, false);
        } else if (output == OUTPUT_VIDEO) {
            auto video = render_result_video(request, result, config, lang, resources, VERSION);
            bytes = std::move(video.bytes);
            name = result_media_filename(request, "mp4");
            force_document = video.force_document;
            caption = result_delivery_caption(lang, config, request, result, true);
        } else {
            auto image =
                render_result_image_with_perf(request, result, config, lang, resources, VERSION, RenderSource::Task);
            bytes = std::move(image.bytes);
            name = result_media_filename(request, "png");
            force_document = image.force_document;
            caption = result_delivery_caption(lang, config, request, result, true);
        }
    } catch (const RenderError& e) {
        log::warn(std::string("结果渲染失败，退化为文本 error=") + e.what());
        post_fallback(env, chat_id, bot_msg_id, render_result_fallback_text(lang, e.what(), result));
        return PublishOutcome::TextFallback;
    }

    maybe_save_output(env, name, bytes);
    ImageSendItem item;
    item.chat_id = chat_id;
    item.caption = std::move(caption);
    // Reply to the command because the receipt is deleted before delivery.
    item.reply_to_msg_id = request.task.messageID ? static_cast<std::int32_t>(*request.task.messageID) : bot_msg_id;
    item.image_name = name;
    item.image_data = std::move(bytes);
    item.force_document = force_document;
    item.protect_content = request.runtime.protectContent.value_or(config.runtime.protectContent.value_or(false));
    item.priority = ImageSendPriority::High;
    if (const auto it = request.task.addons.find("topic_id"); it != request.task.addons.end() && it->is_number_integer())
        item.message_thread_id = static_cast<std::int32_t>(it->get<std::int64_t>());
    item.timestamp = static_cast<std::int64_t>(now_secs());
    env.hub->image_queue->put_nowait(std::move(item));
    return PublishOutcome::MediaQueued;
}

namespace {

void run_request_job(const TaskJobEnv& base_env, const MessageContext& ctx, std::int64_t chat_id,
                     std::int32_t bot_msg_id, TaskRequest request, bool is_invite) {
    // Reloads after the task was created do not change its settings.
    const TaskJobEnv env = base_env.pinned(request);
    if (!env.executor) {
        post_edit(env, chat_id, bot_msg_id, "❌任务执行链路尚未接入");
        return;
    }
    ActiveWorkGuard active(ActiveWork::Chat);
    request.task.botMsgID = bot_msg_id;
    request.task.botMsgChatID = chat_id;
    auto session = register_task_session(request.task.taskID, chat_id, bot_msg_id);

    const auto& config = *env.config;
    const auto& lang = *env.lang;

    std::optional<cleaner::ClashCleaner> cleaner;
    try {
        cleaner.emplace(load_task_cleaner(config, lang, request));
    } catch (const std::exception& e) {
        post_edit(env, chat_id, bot_msg_id, std::string("❌订阅获取失败：") + e.what());
        return;
    }
    // Apply node filters and limits before resolving DNS and the task name.
    const TaskSubmissionService submission(config, lang);
    if (auto err = submission.prepare_for_execution(request, *cleaner, is_invite)) {
        post_edit(env, chat_id, bot_msg_id, *err);
        return;
    }
    const auto hooks = HookRunner::create(env.config, env.lang);
    if (hooks) {
        if (!hooks->on_message(env, ctx, request, chat_id, bot_msg_id)) return;
        if (!hooks->on_pre_send(env, ctx, request, chat_id, bot_msg_id)) return;
    }

    if (request.task.creator) store_slave_request(*request.task.creator, request);
    std::optional<TaskResult> result;
    std::string error;
    try {
        result = env.executor->execute(request, VERSION, env.invoker);
    } catch (const std::exception& e) {
        error = e.what();
    }
    if (!env.hub->edit_queue.finish_message(chat_id, bot_msg_id)) return;
    if (!result) {
        log::warn("任务执行失败: " + error);
        post_fallback(env, chat_id, bot_msg_id, "❌任务执行失败：" + error);
        return;
    }
    if (hooks) hooks->on_result(env, ctx, request, *result, chat_id, bot_msg_id);

    const auto outcome = publish_result(env, request, *result, chat_id, bot_msg_id);
    if (should_delete_task_messages(outcome)) {
        env.post([chat_id, bot_msg_id, user_msg = request.task.messageID](TaskJobOps& ops) {
            delete_task_messages(ops, chat_id, bot_msg_id, user_msg);
        });
    } else {
        clear_realtime_state(chat_id, bot_msg_id);
    }
}

}  // namespace

void run_task_job(const TaskJobEnv& env, const MessageContext& ctx, std::int64_t chat_id, std::int32_t bot_msg_id,
                  TaskPlan plan) {
    run_request_job(env, ctx, chat_id, bot_msg_id, std::move(plan.request), false);
}

void run_selected_task_job(const TaskJobEnv& env, std::int64_t chat_id, std::int32_t bot_msg_id,
                           TaskRequest request) {
    const auto it = request.task.addons.find("is_invite");
    const bool is_invite = it != request.task.addons.end() && it->is_boolean() && it->get<bool>();
    // The context the hooks see for a task started from buttons (telegram/mod.rs).
    MessageContext hook_ctx;
    hook_ctx.chat_id = chat_id;
    hook_ctx.message_id = static_cast<std::int32_t>(request.task.messageID.value_or(bot_msg_id));
    hook_ctx.sender_id = request.task.creator;
    hook_ctx.chat_kind = chat_id > 0 ? ChatKind::Private : ChatKind::Group;
    run_request_job(env, hook_ctx, chat_id, bot_msg_id, std::move(request), is_invite);
}

}  // namespace koipy::bot
