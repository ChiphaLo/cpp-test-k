// Port of bot/src/miaospeed/job.rs, the parts that run without Telegram:
// loading a task's nodes from its subscription and deciding whether a result
// can be drawn or falls back to text. run_task_job's Telegram wiring is not
// ported yet.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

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
Value load_proxies(const config::KoiConfig& config, const std::string& url);

}  // namespace koipy::bot
