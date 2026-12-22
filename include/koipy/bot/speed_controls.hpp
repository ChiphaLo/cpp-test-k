// Ports of bot/src/miaospeed/ui.rs (controls under a running test),
// bot/src/query/realtime.rs (live rendering switch per task message) and
// bot/src/query/stopspeed.rs (stopping a test from a button).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "koipy/bot/keyboard.hpp"

namespace koipy::localization {
class LanguagePack;
}

namespace koipy::bot {

// Labels for progress messages (miaospeed/progress.rs ProgressLang).
class ProgressLang {
public:
    virtual ~ProgressLang() = default;
    virtual std::string get(std::string_view key) const = 0;
};

// A LanguagePack seen as ProgressLang: a missing key is the empty string.
class PackProgressLang final : public ProgressLang {
public:
    explicit PackProgressLang(const localization::LanguagePack& pack) : pack_(pack) {}
    std::string get(std::string_view key) const override;

private:
    const localization::LanguagePack& pack_;
};

// --- ui.rs ---

// Node limit for realtime rendering.
inline constexpr std::size_t REALTIME_LIMIT = 40;

// Live rendering off: "realtime" and "stop" buttons.
Keyboard conntest_ikm(const ProgressLang& lang);
// Live rendering on: "realtime2" and "stop" buttons.
Keyboard conntest_ikm2(const ProgressLang& lang);
// Only the stop button.
Keyboard stop_ikm(const ProgressLang& lang);

// --- realtime.rs ---

enum class RealtimeKeyboard { Normal, Realtime };

// The keyboard to show after the first button (with this callback) is pressed.
RealtimeKeyboard realtime_toggle_target(std::string_view first_button_data);
void set_realtime_enabled(std::int64_t chat_id, std::int64_t message_id, bool enabled);
// Off unless set.
bool realtime_enabled(std::int64_t chat_id, std::int64_t message_id);
// The toggle state, or `fallback` while nobody has pressed the button.
bool realtime_enabled_or(std::int64_t chat_id, std::int64_t message_id, bool fallback);
void clear_realtime_state(std::int64_t chat_id, std::int64_t message_id);
Keyboard realtime_keyboard(RealtimeKeyboard mode, const ProgressLang& lang);

// --- stopspeed.rs ---

std::string resolve_chat_conn_key(std::int64_t chat_id, std::int64_t message_id,
                                  const std::optional<std::string>& resolved_task_id);
std::optional<std::string> resolve_inline_conn_key(const std::optional<std::string>& resolved_task_id);
// An empty task id falls back to "chat:message", like the original's truthiness test.
std::string connection_key(const std::optional<std::string>& task_id, std::int64_t chat_id, std::int64_t message_id);

struct StopOutcome {
    std::string status;
    bool cancelled = false;  // a tracked connection was found and cancelled
    bool scheduled = false;  // a delayed cancel was scheduled instead
    bool operator==(const StopOutcome&) const = default;
};

// Both use ConnectionRegistry::global().
StopOutcome stop_task(const std::string& conn_key, const localization::LanguagePack& lang);
StopOutcome stop_task_for_message(std::int64_t chat_id, std::int64_t message_id,
                                  const std::optional<std::string>& resolved_task_id,
                                  const localization::LanguagePack& lang);

}  // namespace koipy::bot
