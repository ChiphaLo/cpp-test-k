#pragma once

// Port of bot/src/miaospeed/task_builder.rs: turns a command, its arguments,
// options and the replied-to message into a TaskRequest.

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/value.hpp"

namespace koipy::bot {

struct TaskProfile {
    std::vector<std::string> items;
    std::optional<std::string> sort;
    bool operator==(const TaskProfile&) const = default;
};

TaskProfile get_builtin_task_profile(std::string_view command);

struct TaskRuleResolution {
    std::optional<config::Command> command_cfg;
    std::optional<config::Rule> command_rule;
    std::optional<config::Rule> positional_rule;

    std::vector<const config::Rule*> rules() const;
};

class TaskRuleResolver {
public:
    explicit TaskRuleResolver(const config::KoiConfig& config) : config_(config) {}
    TaskRuleResolution resolve(std::string_view command, std::optional<std::string_view> first_argument) const;

private:
    std::optional<config::Rule> get_rule(std::optional<std::string_view> name) const;
    const config::KoiConfig& config_;
};

/// ValueError (Invalid) or PermissionError (Forbidden); what() is the language-pack text.
struct TaskBuildError : std::runtime_error {
    enum class Kind { Invalid, Forbidden } kind;
    TaskBuildError(Kind k, const std::string& message) : std::runtime_error(message), kind(k) {}
};

struct TaskDocument {
    std::optional<std::string> file_id;
    std::optional<std::string> file_unique_id;
    std::optional<std::string> document_id() const;
};

struct TaskInvocation {
    std::optional<std::int64_t> actor_id;
    std::string command;
    std::vector<std::string> arguments;
    Value options;
    std::string text;
    std::optional<std::string> reply_text;
    std::optional<TaskDocument> document;
};

struct TaskRequestBuildResult {
    TaskRequest request;
    TaskRuleResolution resolution;
    // True when the command, a rule or an option chose the sort order.
    bool sort_selected = false;
    std::vector<std::string> selected_items;
    std::vector<std::string> slave_ids;

    void materialize(const config::KoiConfig& config);
};

class TaskRequestBuilder {
public:
    TaskRequestBuilder(const config::KoiConfig& config, const localization::LanguagePack& language)
        : config_(config), language_(language) {}

    /// Throws TaskBuildError.
    TaskRequestBuildResult build(const TaskInvocation& invocation, std::optional<TaskRequest> request = std::nullopt) const;
    TaskRequestBuildResult build_with(const TaskInvocation& invocation, std::optional<TaskRequest> request,
                                      bool enforce_rule_owner, bool materialize) const;
    TaskRequest build_guest(const TaskInvocation& invocation) const;

private:
    static bool is_explicit_source(std::string_view value);
    bool is_rule_name(std::string_view value) const;
    void initialize_request(TaskRequest& req, const TaskInvocation& invocation, const config::Command* command_cfg) const;
    // Returns true when the profile, a rule or an option chose the sort order.
    bool apply_runtime(TaskRequest& req, const std::vector<const config::Rule*>& rules, const TaskProfile& profile,
                       std::vector<std::string>& arguments, const Value& options) const;
    void resolve_source(TaskRequest& req, const std::string& candidate, const TaskRuleResolution& resolution,
                        const TaskDocument* document) const;
    std::pair<std::vector<std::string>, std::vector<std::string>> resolve_items_and_slaves(
        const std::vector<const config::Rule*>& rules, const TaskProfile& profile, const Value& options) const;
    void check_rule_owner(const config::Rule& rule, std::optional<std::int64_t> actor_id) const;
    std::string lang(std::string_view key, std::string_view fallback) const { return language_.get_or(key, fallback); }

    const config::KoiConfig& config_;
    const localization::LanguagePack& language_;
};

}  // namespace koipy::bot
