// Port of bot/src/filters/{mod,actor,message,flood,gate}.rs.
#include "koipy/bot/filters.hpp"

#include <algorithm>

#include "koipy/bot/error.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

std::string deny_text(const localization::LanguagePack& pack, std::string_view key, std::string_view fallback) {
    if (const std::string* text = pack.get(key)) return *text;
    return std::string(fallback);
}

namespace {

bool all_ascii_digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
}

std::pair<std::set<std::int64_t>, std::set<std::string>> actor_identity(std::optional<std::int64_t> actor_id,
                                                                        std::optional<std::string_view> username) {
    std::set<std::int64_t> ids;
    std::set<std::string> names;
    if (actor_id) ids.insert(*actor_id);
    if (username) {
        std::string_view name = trim(*username);
        if (!name.empty()) names.insert(unicode_lowercase(name));
    }
    return {ids, names};
}

template <typename T>
bool intersects(const std::set<T>& a, const std::set<T>& b) {
    for (const T& x : a)
        if (b.count(x)) return true;
    return false;
}

bool actor_hits_config(const std::vector<Value>& config, std::optional<std::int64_t> actor_id,
                       std::optional<std::string_view> username) {
    auto [ids, names] = actor_identity(actor_id, username);
    auto [cfg_ids, cfg_names] = split_actor_config(config);
    return intersects(ids, cfg_ids) || intersects(names, cfg_names);
}

}  // namespace

std::pair<std::set<std::int64_t>, std::set<std::string>> split_actor_config(const std::vector<Value>& values) {
    std::set<std::int64_t> ids;
    std::set<std::string> names;
    for (const Value& v : values) {
        if (v.is_number_integer()) {
            if (v.is_number_unsigned()) {
                auto u = v.get<std::uint64_t>();
                if (u <= static_cast<std::uint64_t>(INT64_MAX)) ids.insert(static_cast<std::int64_t>(u));
            } else {
                ids.insert(v.get<std::int64_t>());
            }
        } else if (v.is_boolean()) {
            ids.insert(v.get<bool>() ? 1 : 0);
        } else if (v.is_string()) {
            std::string_view stripped = trim(v.get_ref<const std::string&>());
            if (all_ascii_digits(stripped)) {
                if (auto id = parse_i64(stripped)) ids.insert(*id);
            } else if (!stripped.empty()) {
                names.insert(unicode_lowercase(stripped));
            }
        }
    }
    return {ids, names};
}

bool is_admin_actor(const std::vector<Value>& admin, std::int64_t actor_id, std::optional<std::string_view> username) {
    return actor_hits_config(admin, actor_id, username);
}
bool is_user_actor(const std::vector<Value>& user, std::int64_t actor_id, std::optional<std::string_view> username) {
    return actor_hits_config(user, actor_id, username);
}
bool is_member_actor(const std::vector<Value>& admin, const std::vector<Value>& user, std::int64_t actor_id,
                     std::optional<std::string_view> username) {
    return is_admin_actor(admin, actor_id, username) || is_user_actor(user, actor_id, username);
}
bool is_actor_in(const std::vector<Value>& values, std::optional<std::int64_t> actor_id,
                 std::optional<std::string_view> username) {
    return actor_hits_config(values, actor_id, username);
}

// --- message.rs ---

LengthFilter::LengthFilter(std::int64_t length, std::int64_t min_length, std::int64_t max_length)
    : length_(length), min_length_(min_length), max_length_(max_length) {
    if (length == -1 && min_length != -1 && max_length != -1 && min_length > max_length) {
        throw BotError::init("min_length (" + std::to_string(min_length) + ") cannot be greater than max_length (" +
                             std::to_string(max_length) + ")");
    }
}

bool LengthFilter::matches(std::size_t text_length) const {
    auto len = static_cast<std::int64_t>(text_length);
    if (length_ != -1) return len == length_;
    if (min_length_ != -1 && len < min_length_) return false;
    if (max_length_ != -1 && len > max_length_) return false;
    return true;
}

bool is_self(const MessageContext& ctx, std::int64_t bot_id) { return ctx.sender_id == bot_id; }

bool yaml_list_contains_int(const std::vector<Value>& list, std::int64_t value) {
    for (const Value& v : list) {
        if (!v.is_number_integer()) continue;
        if (v.is_number_unsigned()) {
            if (value >= 0 && v.get<std::uint64_t>() == static_cast<std::uint64_t>(value)) return true;
        } else if (v.get<std::int64_t>() == value) {
            return true;
        }
    }
    return false;
}

bool callback_master_allows(const std::vector<Value>& user_list, bool strict, const std::vector<Value>& admin,
                            std::optional<std::int64_t> owner_id, std::optional<std::int64_t> actor_id,
                            std::optional<std::string_view> username) {
    std::vector<Value> master;
    if (!user_list.empty() && !strict) master.insert(master.end(), user_list.begin(), user_list.end());
    master.insert(master.end(), admin.begin(), admin.end());
    if (owner_id) master.emplace_back(*owner_id);
    return is_actor_in(master, actor_id, username);
}

bool group_filter_allows(const std::vector<Value>& invite_group, const std::vector<std::string>& cmd_whitelist,
                         std::int64_t chat_id, std::optional<std::string_view> command_name, int message_year,
                         int current_year) {
    if (chat_id >= 0 || message_year != current_year) return false;
    if (!yaml_list_contains_int(invite_group, chat_id)) return false;
    if (!command_name) return false;
    return !cmd_whitelist.empty() &&
           std::find(cmd_whitelist.begin(), cmd_whitelist.end(), *command_name) != cmd_whitelist.end();
}

bool anti_group_should_leave(bool anti_group, std::int64_t added_by, const std::vector<Value>& admin) {
    if (!anti_group) return false;
    return !yaml_list_contains_int(admin, added_by);
}

// --- flood.rs ---

bool flood_applies(ChatKind chat_kind, bool include_guest, bool is_guest) {
    return chat_kind == ChatKind::Private || (include_guest && is_guest);
}

bool FloodLimiter::check_at(std::int64_t chat_id, double limit_secs, Clock::time_point now) {
    return limited(last_, chat_id, limit_secs, now);
}

bool FloodLimiter::check_callback_at(std::int64_t actor, double limit_secs, Clock::time_point now) {
    return limited(callbacks_, actor, limit_secs / 2.0, now);
}

bool FloodLimiter::limited(Window& window, std::int64_t id, double limit_secs, Clock::time_point now) {
    if (limit_secs <= 0.0) return false;
    auto& last = window.messages;
    bool flooded = false;
    auto it = last.find(id);
    if (it != last.end()) {
        // Instant::duration_since saturates at zero.
        double delta = now > it->second ? std::chrono::duration<double>(now - it->second).count() : 0.0;
        flooded = 0.0 < delta && delta < limit_secs;
    }
    last[id] = now;
    if (last.size() >= window.sweep_at) {
        const auto limit = std::chrono::duration<double>(limit_secs);
        std::erase_if(last, [&](const auto& entry) { return now - entry.second >= limit; });
        window.sweep_at = std::max<std::size_t>(1024, last.size() * 2);
    }
    return flooded;
}

// --- gate.rs ---

GateVerdict PermissiveGate::check(const MessageContext&, const config::KoiConfig&) {
    if (!warned_) {
        warned_ = true;
        log::warn("license 校验未接入（SEC-02 暂缓），license_filter 一律放行");
    }
    return GateVerdict::Allow();
}

}  // namespace koipy::bot
