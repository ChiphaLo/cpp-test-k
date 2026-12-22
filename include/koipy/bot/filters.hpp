// Port of bot/src/filters (actor lists, message filters, flood limiter, license gate).
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "koipy/bot/context.hpp"
#include "koipy/value.hpp"

namespace koipy::localization {
class LanguagePack;
}
namespace koipy::config {
struct KoiConfig;
}

namespace koipy::bot {

inline constexpr std::string_view IS_NOT_ADMIN_FALLBACK = "❌您不是bot的管理员，无法操作~";
inline constexpr std::string_view IS_NOT_USER_FALLBACK = "❌您没有用户权限，无法使用~";
inline constexpr std::string_view LICENSE_LIMIT1_FALLBACK =
    "❌ 您的激活码不适用于公开测试，考虑赞助开发者以解锁此功能。";
inline constexpr std::string_view CALLBACK_DENY_TEXT = "不要乱动别人的操作哟👻";

// Localized denial text, or the fallback when the key is missing.
std::string deny_text(const localization::LanguagePack& pack, std::string_view key, std::string_view fallback);

// --- actor.rs ---

// Numeric ids (ints, bools, digit-only strings) and lowercased names.
std::pair<std::set<std::int64_t>, std::set<std::string>> split_actor_config(const std::vector<Value>& values);
bool is_admin_actor(const std::vector<Value>& admin, std::int64_t actor_id, std::optional<std::string_view> username);
bool is_user_actor(const std::vector<Value>& user, std::int64_t actor_id, std::optional<std::string_view> username);
bool is_member_actor(const std::vector<Value>& admin, const std::vector<Value>& user, std::int64_t actor_id,
                     std::optional<std::string_view> username);
bool is_actor_in(const std::vector<Value>& values, std::optional<std::int64_t> actor_id,
                 std::optional<std::string_view> username);

// --- message.rs ---

class LengthFilter {
public:
    // Throws koipy::Error (Init) when the range is inverted and no exact length is set.
    LengthFilter(std::int64_t length, std::int64_t min_length, std::int64_t max_length);
    bool matches(std::size_t text_length) const;

private:
    std::int64_t length_;
    std::int64_t min_length_;
    std::int64_t max_length_;
};

bool is_self(const MessageContext& ctx, std::int64_t bot_id);
bool callback_master_allows(const std::vector<Value>& user_list, bool strict, const std::vector<Value>& admin,
                            std::optional<std::int64_t> owner_id, std::optional<std::int64_t> actor_id,
                            std::optional<std::string_view> username);
bool group_filter_allows(const std::vector<Value>& invite_group, const std::vector<std::string>& cmd_whitelist,
                         std::int64_t chat_id, std::optional<std::string_view> command_name, int message_year,
                         int current_year);
bool anti_group_should_leave(bool anti_group, std::int64_t added_by, const std::vector<Value>& admin);

// serde_yaml Value equality between a list entry and an integer (floats never match).
bool yaml_list_contains_int(const std::vector<Value>& list, std::int64_t value);

// --- flood.rs ---

bool flood_applies(ChatKind chat_kind, bool include_guest, bool is_guest);

class FloodLimiter {
public:
    using Clock = std::chrono::steady_clock;
    bool check(std::int64_t chat_id, double limit_secs) { return check_at(chat_id, limit_secs, Clock::now()); }
    bool check_at(std::int64_t chat_id, double limit_secs, Clock::time_point now);
    // Button presses per actor, at half the message interval, tracked apart from messages.
    bool check_callback(std::int64_t actor, double limit_secs) {
        return check_callback_at(actor, limit_secs, Clock::now());
    }
    bool check_callback_at(std::int64_t actor, double limit_secs, Clock::time_point now);
    std::size_t tracked_chats() const { return last_.messages.size(); }

private:
    struct Window {
        std::unordered_map<std::int64_t, Clock::time_point> messages;
        // Entries last seen at least limit_secs ago can no longer be flooded and are
        // swept once the map doubles, so it stays near the number of recent senders.
        // (Upstream keeps every one it has seen.)
        std::size_t sweep_at = 1024;
    };
    static bool limited(Window& window, std::int64_t id, double limit_secs, Clock::time_point now);
    Window last_;
    Window callbacks_;
};

// --- gate.rs ---

struct GateVerdict {
    bool allow = true;
    std::string reason;  // set when denied
    static GateVerdict Allow() { return {}; }
    static GateVerdict Deny(std::string why) { return {false, std::move(why)}; }
    bool operator==(const GateVerdict&) const = default;
};

class LicenseGate {
public:
    virtual ~LicenseGate() = default;
    virtual GateVerdict check(const MessageContext& ctx, const config::KoiConfig& config) = 0;
};

// Upstream does not implement license checks yet: every command is allowed (warns once).
class PermissiveGate : public LicenseGate {
public:
    GateVerdict check(const MessageContext& ctx, const config::KoiConfig& config) override;

private:
    bool warned_ = false;
};

}  // namespace koipy::bot
