#include "koipy/bot/speed_controls.hpp"

#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "koipy/bot/connections.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::bot {

namespace {

constexpr std::string_view CANCELLING = "⏳测速任务正在取消......";
// stop() with a delay waits this many seconds before trying again.
constexpr std::uint64_t STOP_RETRY_DELAY = 10;

std::mutex& realtime_mu() {
    static std::mutex mu;
    return mu;
}

std::map<std::pair<std::int64_t, std::int64_t>, bool>& realtime_states() {
    static std::map<std::pair<std::int64_t, std::int64_t>, bool> states;
    return states;
}

std::string chat_key(std::int64_t chat_id, std::int64_t message_id) {
    return std::to_string(chat_id) + ":" + std::to_string(message_id);
}

}  // namespace

std::string PackProgressLang::get(std::string_view key) const { return pack_.get_or(key, ""); }

Keyboard conntest_ikm(const ProgressLang& lang) {
    return {{InlineButton::localized(lang.get("realtime"), std::string(api::SPEED_REALTIME))},
            {InlineButton::localized(lang.get("task_stop_1"), std::string(api::SPEED_STOP))}};
}

Keyboard conntest_ikm2(const ProgressLang& lang) {
    return {{InlineButton::localized(lang.get("realtime2"), std::string(api::SPEED_REALTIME2))},
            {InlineButton::localized(lang.get("task_stop_1"), std::string(api::SPEED_STOP))}};
}

Keyboard stop_ikm(const ProgressLang& lang) {
    return {{InlineButton::localized(lang.get("task_stop_1"), std::string(api::SPEED_STOP))}};
}

RealtimeKeyboard realtime_toggle_target(std::string_view first_button_data) {
    return strip_scheme(first_button_data) == api::SPEED_REALTIME ? RealtimeKeyboard::Realtime
                                                                  : RealtimeKeyboard::Normal;
}

void set_realtime_enabled(std::int64_t chat_id, std::int64_t message_id, bool enabled) {
    std::lock_guard lock(realtime_mu());
    realtime_states()[{chat_id, message_id}] = enabled;
}

bool realtime_enabled(std::int64_t chat_id, std::int64_t message_id) { return realtime_enabled_or(chat_id, message_id, false); }

bool realtime_enabled_or(std::int64_t chat_id, std::int64_t message_id, bool fallback) {
    std::lock_guard lock(realtime_mu());
    const auto& states = realtime_states();
    const auto it = states.find({chat_id, message_id});
    return it != states.end() ? it->second : fallback;
}

void clear_realtime_state(std::int64_t chat_id, std::int64_t message_id) {
    std::lock_guard lock(realtime_mu());
    realtime_states().erase({chat_id, message_id});
}

Keyboard realtime_keyboard(RealtimeKeyboard mode, const ProgressLang& lang) {
    return mode == RealtimeKeyboard::Realtime ? conntest_ikm2(lang) : conntest_ikm(lang);
}

std::string resolve_chat_conn_key(std::int64_t chat_id, std::int64_t message_id,
                                  const std::optional<std::string>& resolved_task_id) {
    return resolved_task_id ? *resolved_task_id : chat_key(chat_id, message_id);
}

std::optional<std::string> resolve_inline_conn_key(const std::optional<std::string>& resolved_task_id) {
    return resolved_task_id;
}

std::string connection_key(const std::optional<std::string>& task_id, std::int64_t chat_id, std::int64_t message_id) {
    if (task_id && !task_id->empty()) return *task_id;
    return chat_key(chat_id, message_id);
}

StopOutcome stop_task(const std::string& conn_key, const localization::LanguagePack& lang) {
    auto& registry = ConnectionRegistry::global();
    if (registry.contains(conn_key)) return StopOutcome{registry.stop(conn_key, 0), true, false};
    std::string status = registry.stop(conn_key, STOP_RETRY_DELAY);
    if (status.empty()) status = lang.get_or("ws_conn_err8", CANCELLING);
    return StopOutcome{std::move(status), false, true};
}

StopOutcome stop_task_for_message(std::int64_t chat_id, std::int64_t message_id,
                                  const std::optional<std::string>& resolved_task_id,
                                  const localization::LanguagePack& lang) {
    auto& registry = ConnectionRegistry::global();
    std::vector<std::string> keys;
    if (resolved_task_id && !resolved_task_id->empty()) keys.push_back(*resolved_task_id);
    const std::string fallback = chat_key(chat_id, message_id);
    if (keys.empty() || keys.front() != fallback) keys.push_back(fallback);

    for (const auto& key : keys) {
        if (registry.contains(key)) return StopOutcome{registry.stop(key, 0), true, false};
    }
    // Nothing tracked yet: try every candidate again after the delay.
    for (const auto& key : keys) registry.stop(key, STOP_RETRY_DELAY);
    return StopOutcome{lang.get_or("ws_conn_err8", CANCELLING), false, true};
}

}  // namespace koipy::bot
