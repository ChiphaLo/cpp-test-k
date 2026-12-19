#pragma once

// Port of bot/src/query/selector.rs: selection state for the interactive
// task flow and the keyboards it shows.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/types/cache.hpp"
#include "koipy/types/ipcheck.hpp"

namespace koipy::bot {

inline constexpr std::string_view BUILTIN_TASK_TYPES[] = {"test", "analyze", "speed", "uspeed",
                                                          "full", "ping",    "udptype"};
inline constexpr std::pair<std::string_view, std::string_view> INVITE_TASK_ALIASES[] = {{"topo", "analyze"}};

enum class GuestStage { Slave, Sort, Script, Ready };
std::string_view guest_stage_str(GuestStage stage);
GuestStage guest_stage_next(bool has_slaves, bool has_sort, bool has_items);

struct SortOption {
    std::string_view guest_key, normal_key, value, text_key;
};

inline constexpr SortOption SORT_OPTIONS[] = {
    {"o", "origin", "订阅原序", "b_origin"},         {"h", "http", "HTTP升序", "b_http"},
    {"rh", "rhttp", "HTTP降序", "b_rhttp"},          {"rtt", "rtt", "RTT升序", "b_rtt"},
    {"rrtt", "rrtt", "RTT降序", "b_rrtt"},           {"as", "aspeed", "平均速度升序", "b_aspeed"},
    {"ras", "arspeed", "平均速度降序", "b_arspeed"}, {"ms", "mspeed", "最大速度升序", "b_mspeed"},
    {"rms", "mrspeed", "最大速度降序", "b_mrspeed"},
};

/// Throws std::logic_error for an unknown key (upstream panics).
std::string_view sort_option_from_guest_key(std::string_view key);
std::optional<std::string_view> sort_option_value(std::string_view normal_key);

std::string normalize_invite_task_name(std::optional<std::string_view> name);

struct InviteOption {
    std::string name;
    std::string text;
    std::optional<std::string> rule;
    bool operator==(const InviteOption&) const = default;
};

using BuiltinTexts = std::vector<std::pair<std::string, std::string>>;
BuiltinTexts invite_builtin_texts(const localization::LanguagePack& lang);
std::vector<InviteOption> build_invite_options(const std::vector<config::Command>& commands,
                                               const BuiltinTexts& builtin_texts);
std::vector<std::string> get_invite_task_types(const std::vector<config::Command>& commands,
                                               const BuiltinTexts& builtin_texts);
const config::Command* find_invite_command(const std::vector<config::Command>& commands, std::string_view task_name);
std::set<std::string> invite_item_selection(std::string_view test_str, const std::vector<std::string>& script_names,
                                            const std::vector<config::Rule>& rules);
/// Throws std::runtime_error when the bot has no username.
Keyboard invite_keyboard(std::string_view username, std::string_view invite_key,
                         const std::vector<InviteOption>& options, const std::vector<std::string>* additional);

enum class TaskFlowStage { Slave, Sort, Script, Submit };

struct SelectionCache {
    std::set<std::string> selected;
    std::set<std::int64_t> locked;
    std::vector<std::string> slaves;
    std::optional<std::string> slave;
    std::optional<std::string> sort;
    std::optional<std::int64_t> page;
    std::vector<std::string> slave_options;
    std::int64_t script_page = 0;
    std::int64_t slave_page = 0;
    std::optional<std::string> suburl;
    bool invite = false;
    std::optional<std::int64_t> invite_target_uid;
    std::optional<TaskRequest> request;

    TaskFlowStage flow_stage() const;
    void toggle_script(const std::string& script_name);
    void lock_page(std::int64_t page) { locked.insert(page); }
    void toggle_slave(const std::string& slave_id);
    /// False when the index is out of range.
    bool guest_toggle_slave_at(std::size_t index);
    bool guest_quick_action(std::string_view quick, const std::vector<std::string>& options,
                            const std::map<std::string, std::vector<std::string>>& rule_item);
};

// Copies the cached sort, test items and backends into the request
// (telegram/callback.rs apply_selection_cache).
void apply_selection_cache(const SelectionCache& cache, TaskRequest& request, const config::KoiConfig& config);

struct SlaveValidation {
    std::vector<std::string> selected;
    std::optional<std::string> license_warning;
};
/// Throws std::runtime_error(empty_alert) for an empty selection.
SlaveValidation slave_selection_validate(const std::vector<std::string>& selected, bool is_standard_license,
                                         std::string_view empty_alert);

struct GuestScriptView {
    std::int64_t page = 1;
    std::int64_t max_page = 1;
    std::vector<std::string> visible;
    std::vector<bool> checked;
};
GuestScriptView guest_script_view(const std::vector<std::string>& options, const std::set<std::string>& selected,
                                  std::int64_t requested_page);
Keyboard guest_script_buttons(const GuestScriptView& view);

struct VisibleSlave {
    std::string id;
    std::string comment;
    bool operator==(const VisibleSlave&) const = default;
};

/// The process-wide backend health cache (bot/src/cache.rs health_cache).
types::CheckSlaveCache& health_cache();

std::vector<std::string> script_names(const config::KoiConfig& config);
std::vector<VisibleSlave> visible_slaves(const config::KoiConfig& config);
std::vector<VisibleSlave> visible_slaves_with(const config::KoiConfig& config, const types::NetworkMetricResult* metric);

Keyboard sort_option_rows(const localization::LanguagePack& pack,
                          const std::function<std::string(const SortOption&)>& callback);
Keyboard sort_selector_buttons(const localization::LanguagePack& pack);
Keyboard slave_selector_buttons(const localization::LanguagePack& pack, const std::vector<VisibleSlave>& visible,
                                std::int64_t page);
Keyboard slave_multi_selector_buttons(const localization::LanguagePack& pack, const std::vector<VisibleSlave>& visible,
                                      const std::set<std::string>& selected, std::int64_t page);
Keyboard script_selector_buttons_initial(const localization::LanguagePack& pack, const std::vector<std::string>& raw,
                                         const std::set<std::string>& selected, std::int64_t page);
Keyboard script_selector_buttons_callback(const localization::LanguagePack& pack, const std::vector<std::string>& raw,
                                          const std::set<std::string>& selected, std::int64_t page,
                                          const std::set<std::int64_t>& locked);
std::string submission_text(const localization::LanguagePack& pack, const TaskRequest& request);
Keyboard submission_keyboard(const localization::LanguagePack& pack, const TaskRequest& request);

}  // namespace koipy::bot
