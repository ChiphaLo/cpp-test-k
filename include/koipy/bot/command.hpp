// Port of bot/src/command/mod.rs: actions, the command registry and dispatch decisions.
#pragma once

#include <cstdint>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "koipy/bot/context.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/config/model.hpp"
#include "koipy/value.hpp"

namespace koipy::bot {

struct TaskRequest;
class TaskExecutor;

class AppState;

enum class Format { Plain, Html, Markdown };

struct DocumentSource {
    std::optional<std::string> path;  // local file, or
    std::string data, name;           // in-memory bytes and file name
    bool operator==(const DocumentSource&) const = default;
};

// What a command asks the Telegram layer to do. Pure data.
namespace action {
struct Reply {
    std::string text;
    Format format = Format::Plain;
    bool operator==(const Reply&) const = default;
};
struct ReplyRich {
    std::string markdown, fallback;
    Keyboard buttons;
    bool operator==(const ReplyRich&) const = default;
};
struct ReplyKeyboard {
    std::string text;
    Format format = Format::Plain;
    Keyboard buttons;
    bool operator==(const ReplyKeyboard&) const = default;
};
struct ReplyEphemeral {
    std::string text;
    Format format = Format::Plain;
    std::uint64_t delete_after_secs = 0;
    bool operator==(const ReplyEphemeral&) const = default;
};
struct SendDocument {
    DocumentSource source;
    std::optional<std::string> caption;
    std::optional<std::uint64_t> delete_after_secs;
    bool operator==(const SendDocument&) const = default;
};
struct SubmitTask {
    std::string command;
    std::vector<std::string> args;
    Value options;
    bool operator==(const SubmitTask&) const = default;
};
// A request already built (/re, the selector pages): sent as is.
struct SubmitPreparedTask {
    std::shared_ptr<const TaskRequest> request;
    bool operator==(const SubmitPreparedTask&) const = default;
};
struct InvitePass {
    std::string params;
    bool operator==(const InvitePass&) const = default;
};
struct InviteStart {
    std::int64_t target_chat_id = 0;
    std::int32_t target_message_id = 0;
    std::int64_t target_user_id = 0;
    std::int64_t owner_id = 0;
    std::string owner_name;
    bool operator==(const InviteStart&) const = default;
};
struct SendImage {
    std::string data, name;
    std::optional<std::string> caption;
    std::optional<std::uint64_t> delete_after_secs;
    bool force_document = false;
    bool operator==(const SendImage&) const = default;
};
struct Shutdown {
    std::optional<std::pair<std::string, Format>> text;
    bool restart = false;
    bool operator==(const Shutdown&) const = default;
};
struct LeaveChat {
    std::int64_t chat_id = 0;
    bool operator==(const LeaveChat&) const = default;
};
// The one /checkslave(s) run allowed at a time; released when the last copy
// of the action holding it is gone.
class CheckSlot {
public:
    // nullptr while another check holds the slot.
    static std::shared_ptr<CheckSlot> try_acquire();
    CheckSlot(const CheckSlot&) = delete;
    CheckSlot& operator=(const CheckSlot&) = delete;
    ~CheckSlot();

private:
    CheckSlot() = default;
};
// Runs a backend health check off the update thread (upstream Action::CheckSlaves).
struct CheckSlaves {
    std::string output;  // text / image / json
    std::string include, exclude;
    std::vector<config::ParsedSlave> slaves;
    std::shared_ptr<CheckSlot> slot;
    bool operator==(const CheckSlaves& other) const;
};
// Blocking work (a subscription fetch) run on a worker thread; each returned
// string is sent as a plain reply. Upstream ran it inside the handler.
struct DeferredReplies {
    std::function<std::vector<std::string>()> work;
    bool operator==(const DeferredReplies& other) const { return !work == !other.work; }
};
}  // namespace action

using Action = std::variant<action::Reply, action::ReplyRich, action::ReplyKeyboard, action::ReplyEphemeral,
                            action::SendDocument, action::SubmitTask, action::SubmitPreparedTask, action::InvitePass, action::InviteStart,
                            action::SendImage, action::Shutdown, action::LeaveChat, action::CheckSlaves,
                            action::DeferredReplies>;

inline Action plain(std::string text) { return action::Reply{std::move(text), Format::Plain}; }
inline Action html(std::string text) { return action::Reply{std::move(text), Format::Html}; }
inline Action rich(std::string markdown, std::string fallback, Keyboard buttons) {
    return action::ReplyRich{std::move(markdown), std::move(fallback), std::move(buttons)};
}
inline Action keyboard(std::string text, Keyboard buttons) {
    return action::ReplyKeyboard{std::move(text), Format::Plain, std::move(buttons)};
}
inline Action ephemeral(std::string text, std::uint64_t secs) {
    return action::ReplyEphemeral{std::move(text), Format::Plain, secs};
}

using Handler = std::vector<Action> (*)(const MessageContext&, AppState&);

enum class Permission { Tourist, User, Admin };

struct Access {
    Permission permission = Permission::Tourist;
    bool private_only = false;
    bool requires_license = false;

    static constexpr Access tourist() { return {Permission::Tourist, false, false}; }
    static constexpr Access user() { return {Permission::User, false, false}; }
    static constexpr Access admin() { return {Permission::Admin, false, false}; }
    constexpr Access with_private_only() const { return {permission, true, requires_license}; }
    constexpr Access licensed() const { return {permission, private_only, true}; }
    bool operator==(const Access&) const = default;
};

class Registry {
public:
    // start/help/id/version.
    static Registry with_builtins();
    // Built-ins plus every ported command.
    static Registry with_all();

    void register_command(std::string name, Handler handler, Access access);
    std::optional<Handler> get(const std::string& name) const;
    std::optional<Access> access(const std::string& name) const;
    bool is_task_handler(const std::string& name) const;
    std::vector<std::string> names() const;
    std::size_t len() const { return entries_.size(); }
    bool is_empty() const { return entries_.empty(); }

private:
    std::map<std::string, std::pair<Handler, Access>> entries_;
};

enum class IgnoreKind { NotACommand, UnknownCommand, NotAddressed, AddressedToOther, BypassMode, FloodLimited,
                        NotInPrivateChat };
enum class DenyReason { NotAdmin, NotUser, License };

struct Decision {
    enum class Kind { Handle, Ignore, Deny };
    Kind kind = Kind::Ignore;
    // Handle
    std::optional<Invocation> invocation;
    Handler handler = nullptr;
    // Ignore (detail: the unknown command or the other bot's name)
    IgnoreKind ignore = IgnoreKind::NotACommand;
    std::string detail;
    // Deny
    DenyReason deny = DenyReason::NotAdmin;
    std::string reply;

    std::optional<std::string> handled_name() const {
        return kind == Kind::Handle && invocation ? std::optional<std::string>(invocation->name) : std::nullopt;
    }
};

struct DispatchEnv {
    const std::vector<std::string>& bot_usernames;
    const config::KoiConfig& config;
    const localization::LanguagePack& language;
    LicenseGate& license_gate;
};

Decision decide(const MessageContext& ctx, const DispatchEnv& env, const Registry& registry, FloodLimiter& flood);

// impls/mod.rs
// Reply used when no task executor is registered.
inline constexpr const char* TASK_NOT_INTEGRATED = "❌任务执行链路尚未接入，请稍后再试";
inline constexpr const char* TASK_HANDLERS[] = {"test", "analyze", "topo", "speed", "invite", "uspeed"};
std::set<std::string> task_handler_list(const config::KoiConfig& config);
bool is_enabled_custom_command(const config::KoiConfig& config, const std::string& name);

// Shared helpers used by command handlers.
std::string lang_text(const AppState& state, std::string_view key);
std::string lang_text_or(const AppState& state, std::string_view key, std::string_view fallback);
std::vector<std::string> getargs(std::string_view text, char sep);
std::string invoked_name(const MessageContext& ctx);
std::optional<std::int64_t> value_as_i64(const Value& value);
// serde_json pretty printing with a four-space indent and raw Unicode.
std::string pretty_json(const Value& value);
std::string format_time_cost(std::chrono::steady_clock::time_point started);
// Rust {:?} of a Vec<i64>: "[1, 2]".
std::string debug_i64_list(const std::vector<std::int64_t>& values);

// Handlers (one per upstream function).
namespace handlers {
std::vector<Action> start(const MessageContext&, AppState&);
std::vector<Action> help(const MessageContext&, AppState&);
std::vector<Action> id(const MessageContext&, AppState&);
std::vector<Action> version(const MessageContext&, AppState&);
std::vector<Action> task_stub(const MessageContext&, AppState&);
std::vector<Action> repeat_task(const MessageContext&, AppState&);
std::vector<Action> killme(const MessageContext&, AppState&);
std::vector<Action> restart(const MessageContext&, AppState&);
std::vector<Action> nightshift(const MessageContext&, AppState&);
std::vector<Action> leave(const MessageContext&, AppState&);
std::vector<Action> reload(const MessageContext&, AppState&);
// The reload prompt with the save-and-reload and discard buttons in one row.
std::pair<std::string, Keyboard> reload_page(const AppState& state);
std::vector<Action> grant(const MessageContext&, AppState&);
std::vector<Action> get_cfg(const MessageContext&, AppState&);
std::vector<Action> set_cfg(const MessageContext&, AppState&);
std::vector<Action> del_cfg(const MessageContext&, AppState&);
std::vector<Action> lang(const MessageContext&, AppState&);
std::vector<Action> system(const MessageContext&, AppState&);
std::vector<Action> panel(const MessageContext&, AppState&);
std::vector<Action> license(const MessageContext&, AppState&);
std::vector<Action> about(const MessageContext&, AppState&);
std::vector<Action> log(const MessageContext&, AppState&);
std::vector<Action> rule_new(const MessageContext&, AppState&);
std::vector<Action> rule_remove(const MessageContext&, AppState&);
std::vector<Action> demo(const MessageContext&, AppState&);
std::vector<Action> subinfo(const MessageContext&, AppState&);
std::vector<Action> checkslaves(const MessageContext&, AppState&);
// Not a registered command: the first private message while no admin is set.
std::vector<Action> born(const MessageContext&, AppState&);
}  // namespace handlers

// impls/born.rs
std::optional<std::int64_t> promotion_target(const std::vector<Value>& admin, std::optional<std::int64_t> sender_id);
bool born_armed(const config::KoiConfig& config);

// impls/crud.rs: runs one /get /set /del command on the raw config.
std::string execute_cmd(AppState& state, const std::string& cmd, bool is_reload);
// impls/info.rs
std::string botinfo(const AppState& state);
bool is_license_code(std::string_view text);
// impls/rule.rs: the rule details for /rule <name>, or rule3 when not the owner.
std::string print_rule(const AppState& state, const std::string& rulename, std::int64_t owner, ChatKind chat_kind);
// The rule menu's heading (no rules yet, or the list).
std::string rule_menu_text(const AppState& state, bool empty);

}  // namespace koipy::bot
