// Port of bot/src/command/impls/guest.rs: which commands a guest may run, how
// a guest query becomes a task, and the selection state machine behind the
// guest buttons (/api/g/...). Telegram I/O is in src/telegram/guest.cpp.
#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/router.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/task_builder.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"
#include "koipy/value.hpp"

namespace koipy::localization {
class LanguagePack;
}

namespace koipy::bot {

// Task commands without /invite.
std::set<std::string> allowed_guest_commands(const config::KoiConfig& config);

// "@bot /cmd?opts args…": the bot must be mentioned as a whole word, and the
// command must be allowed and not addressed to another bot.
std::optional<TaskInvocation> parse_guest_invocation(std::optional<std::string_view> text,
                                                     const std::vector<std::string>& usernames,
                                                     std::optional<std::int64_t> actor_id,
                                                     std::optional<std::string> reply_text,
                                                     std::optional<TaskDocument> document,
                                                     const std::set<std::string>& allowed_commands);

// Only an explicit boolean true asks for realtime.
bool command_realtime_requested(const Value& options);
bool realtime_requested(const Value& options, const TaskRequest& request);

// "selecting_slave" / "selecting_sort" / "selecting_script" / "ready".
std::string initial_context_state(const TaskRequest& request);
bool can_schedule_execution(std::string_view state);
std::string resolve_actor_display_name(std::optional<std::string_view> first_name,
                                       std::optional<std::string_view> title);
std::string format_guest_task_log(std::int64_t actor_id, std::optional<std::string_view> username,
                                  std::string_view display_name, std::optional<std::int64_t> chat_id,
                                  std::string_view task_id, std::optional<std::string_view> site,
                                  std::optional<std::string_view> command);

// The stage a session state names; finished or cancelled states read as Ready.
GuestStage guest_stage_of(std::string_view state);

struct GuestSession {
    std::string state;
    SelectionCache selection;
};

struct GuestCallbackOutcome {
    enum class Kind { Stay, AdvanceTo, Ready, Cancelled, Alert, Ack };
    Kind kind = Kind::Ack;
    GuestStage stage = GuestStage::Ready;  // Stay, AdvanceTo
    std::string text;                      // Alert
    bool operator==(const GuestCallbackOutcome&) const = default;
};

// The built-in presets a guest's quick buttons pick from.
std::map<std::string, std::vector<std::string>> builtin_rule_item();

GuestCallbackOutcome handle_guest_callback(GuestSession& session, const GuestRoute& route, TaskRequest& request,
                                           const std::vector<std::string>& script_options,
                                           const std::map<std::string, std::vector<std::string>>& rule_item,
                                           const config::KoiConfig& config, bool is_standard_license,
                                           const localization::LanguagePack& lang);

}  // namespace koipy::bot
