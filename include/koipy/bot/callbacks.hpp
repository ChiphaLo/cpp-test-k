// Port of bot/src/callbacks.rs: the onMessage / onPreSend / onResult HTTP
// hooks around a speed-test task.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "koipy/bot/context.hpp"
#include "koipy/bot/job.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/value.hpp"

namespace koipy::bot {

namespace hook_reply {
struct Text {
    std::string text;
    bool operator==(const Text&) const = default;
};
struct Image {
    std::vector<std::uint8_t> data;
    std::string name;
    bool operator==(const Image&) const = default;
};
struct Document {
    std::vector<std::uint8_t> data;
    std::string name;
    bool operator==(const Document&) const = default;
};
}  // namespace hook_reply
// monostate: nothing to send back.
using HookReply = std::variant<std::monostate, hook_reply::Text, hook_reply::Image, hook_reply::Document>;

struct HookOutcome {
    bool ok = true;  // false: the caller stops the task
    HookReply reply;
    std::optional<Value> patch;  // a non-empty JSON object from the hook

    static HookOutcome pass() { return {}; }
    static HookOutcome blocked(HookReply reply) { return {false, std::move(reply), std::nullopt}; }
    bool operator==(const HookOutcome&) const = default;
};

struct HookUrls {
    std::string on_message, on_pre_send, on_result;  // empty: not configured

    static HookUrls from_config(const config::KoiConfig& config);
    bool any() const { return !on_message.empty() || !on_pre_send.empty() || !on_result.empty(); }
    bool operator==(const HookUrls&) const = default;
};

// The trimmed URL when it is http(s).
std::optional<std::string> parse_hook_url(std::string_view raw);
Value message_json(const MessageContext& ctx);
// The config with every '_' in its keys turned into '-'.
Value config_json(const config::KoiConfig& config);
Value request_json(const TaskRequest& request);
Value build_payload(const MessageContext& ctx, const config::KoiConfig& config, const TaskRequest* request,
                    const Value* result, const std::map<std::string, Value>* addons);
HookOutcome interpret_response(long status, std::string_view content_type,
                               std::optional<std::string_view> content_disposition, std::string_view body,
                               std::string_view url, const localization::LanguagePack& lang);
// POSTs the payload (60 s timeout, network.userAgent and httpProxy applied).
HookOutcome post_callback(const config::KoiConfig& config, const std::string& url, const Value& payload,
                          const localization::LanguagePack& lang);
void merge_result_patch(TaskResult& result, const Value& patch);
// onPreSend may only override these runtime fields.
void apply_request_patch(TaskRequest& request, const Value& patch);

class HookRunner {
public:
    using Poster = std::function<HookOutcome(const std::string& url, const Value& payload)>;

    // nullopt when no hook URL is configured. `poster` replaces the HTTP call (tests).
    static std::optional<HookRunner> create(std::shared_ptr<const config::KoiConfig> config,
                                            std::shared_ptr<const localization::LanguagePack> lang,
                                            Poster poster = {});

    // Each returns whether the task may go on. Replies go through env.post / env.hub.
    bool on_message(const TaskJobEnv& env, const MessageContext& ctx, const TaskRequest& request,
                    std::int64_t chat_id, std::int32_t bot_msg_id) const;
    bool on_pre_send(const TaskJobEnv& env, const MessageContext& ctx, TaskRequest& request, std::int64_t chat_id,
                     std::int32_t bot_msg_id) const;
    bool on_result(const TaskJobEnv& env, const MessageContext& ctx, const TaskRequest& request, TaskResult& result,
                   std::int64_t chat_id, std::int32_t bot_msg_id) const;

    const HookUrls& urls() const { return urls_; }

private:
    HookRunner(HookUrls urls, std::shared_ptr<const config::KoiConfig> config,
               std::shared_ptr<const localization::LanguagePack> lang, Poster poster)
        : urls_(std::move(urls)), config_(std::move(config)), lang_(std::move(lang)), poster_(std::move(poster)) {}
    bool finish(const TaskJobEnv& env, std::int64_t chat_id, std::int32_t bot_msg_id, HookOutcome out) const;

    HookUrls urls_;
    std::shared_ptr<const config::KoiConfig> config_;
    std::shared_ptr<const localization::LanguagePack> lang_;
    Poster poster_;
};

}  // namespace koipy::bot
