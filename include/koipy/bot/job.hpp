// Port of bot/src/miaospeed/job.rs: loading a task's nodes, running it and
// publishing the result. Images and videos are drawn by publishing.hpp and
// realtime.hpp, and a failed render falls back to text. The HTTP callback
// hooks are in callbacks.hpp.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/context.hpp"
#include "koipy/bot/cron.hpp"
#include "koipy/bot/executor.hpp"
#include "koipy/bot/queue.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/cleaner/clash.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::bot {

// Upstream returns Result<_, String>; this carries that text.
struct JobError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

enum class PublishOutcome { MediaQueued, TextFallback };
inline bool should_delete_task_messages(PublishOutcome outcome) { return outcome == PublishOutcome::MediaQueued; }

// The error or "invalid result" text that replaces image rendering, if any.
std::optional<std::string> pre_render_fallback_text(const localization::LanguagePack& lang,
                                                    const TaskRequest& request, const TaskResult& result);

// http(s) subscriptions (through bot.cacheTime), local files or node text →
// an unfiltered cleaner. Throws JobError.
cleaner::ClashCleaner load_cleaner(const config::KoiConfig& config, const std::string& url);
// tg:// and invite:// read the pre-downloaded body; others go to load_cleaner.
cleaner::ClashCleaner load_task_cleaner(const config::KoiConfig& config, const localization::LanguagePack& lang,
                                        const TaskRequest& request);
cleaner::ClashCleaner cleaner_from_raw(std::string_view raw);
// strict keeps only supported proxy types; disabled skips converting non-Clash text.
cleaner::ClashCleaner parse_subscription(std::string_view raw, bool strict, bool disabled);
Value load_proxies(const config::KoiConfig& config, const std::string& url);

// Telegram calls are made on the thread that owns the client: a job hands them
// over as closures through `post`.
class TaskJobOps : public MessageOps {
public:
    // Throws on failure.
    virtual void send_plain_text(std::int64_t chat_id, const std::string& text) = 0;
    // Replaces the message with a photo captioned in the configured parse mode. Throws on failure.
    virtual void edit_photo(std::int64_t chat_id, std::int32_t msg_id, const std::vector<std::uint8_t>& data,
                            const std::string& name, const std::string& caption) = 0;
    // A reply in the configured parse mode (callback hooks). Defaults to send_plain_text.
    virtual void send_reply_text(std::int64_t chat_id, const std::string& text, std::int32_t reply_to) {
        (void)reply_to;
        send_plain_text(chat_id, text);
    }
    // A file from memory (callback hooks). Throws on failure.
    virtual void send_document_bytes(std::int64_t chat_id, const std::vector<std::uint8_t>& data,
                                     const std::string& name, const std::string& caption) {
        (void)chat_id, (void)data, (void)name, (void)caption;
        throw std::runtime_error("send_document_bytes is not supported here");
    }
};
using OpsTask = std::function<void(TaskJobOps&)>;
using OpsPoster = std::function<void(OpsTask)>;

struct TaskJobEnv {
    std::shared_ptr<const config::KoiConfig> config;
    std::shared_ptr<const localization::LanguagePack> lang;
    std::shared_ptr<const TaskExecutor> executor;  // null: "任务执行链路尚未接入"
    // Builds an executor for a task's pinned configuration; unset keeps `executor`.
    std::function<std::shared_ptr<const TaskExecutor>(std::shared_ptr<const config::KoiConfig>)> executor_for;
    std::shared_ptr<CronHub> hub;
    std::string invoker;
    std::optional<std::string> data_dir;
    std::optional<std::string> resources_dir;  // drawing assets; "resources" when unset
    OpsPoster post;

    // A copy that uses the configuration the request was created with.
    TaskJobEnv pinned(const TaskRequest& request) const;
};

// Edits the task message, or queues the edit when Telegram asked to wait,
// and sends the text as a new message when neither works.
void submit_fallback(CronHub& hub, TaskJobOps& ops, std::int64_t chat_id, std::int32_t msg_id,
                     const std::string& text);
// Deletes the receipt and, outside private chats, the command message.
void delete_task_messages(MessageOps& ops, std::int64_t chat_id, std::int32_t bot_msg_id,
                          std::optional<std::int64_t> user_msg_id);
PublishOutcome publish_result(const TaskJobEnv& env, const TaskRequest& request, const TaskResult& result,
                              std::int64_t chat_id, std::int32_t bot_msg_id);
// Blocks until the task is done; run it on a worker thread.
void run_task_job(const TaskJobEnv& env, const MessageContext& ctx, std::int64_t chat_id, std::int32_t bot_msg_id,
                  TaskPlan plan);
// A request already built (/re, the selector pages); `is_invite` comes from its addons.
void run_selected_task_job(const TaskJobEnv& env, std::int64_t chat_id, std::int32_t bot_msg_id,
                           TaskRequest request);

}  // namespace koipy::bot
