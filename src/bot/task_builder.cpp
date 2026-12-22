// Port of bot/src/miaospeed/task_builder.rs.

#include "koipy/bot/task_builder.hpp"

#include <charconv>
#include <set>
#include <variant>

#include "koipy/bot/filters.hpp"
#include "koipy/cleaner/cleaner.hpp"
#include "koipy/serde.hpp"
#include "koipy/strutil.hpp"
#include "koipy/types/items.hpp"

namespace koipy::bot {

namespace {

std::vector<std::string> names(std::span<const std::string_view> list) {
    return {list.begin(), list.end()};
}

const std::optional<std::string>& slave_id_of(const config::ParsedSlave& slave) {
    return std::visit([](const auto& s) -> const std::optional<std::string>& { return s.id; }, slave);
}

// serde_json as_i64, or a trimmed string that parses as i64.
std::optional<std::int64_t> as_int(const Value& v) {
    if (v.is_number_integer()) {
        if (v.is_number_unsigned() && v.get<std::uint64_t>() > static_cast<std::uint64_t>(INT64_MAX)) return std::nullopt;
        return v.get<std::int64_t>();
    }
    if (v.is_string()) {
        std::string_view s = trim(v.get_ref<const std::string&>());
        // Rust's i64 parser takes one leading '+', but not "+-".
        if (s.size() > 1 && s.front() == '+' && s[1] != '-') s.remove_prefix(1);
        std::int64_t n = 0;
        auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
        if (ec == std::errc() && p == s.data() + s.size() && !s.empty()) return n;
    }
    return std::nullopt;
}

void apply_option_field(SlaveRuntimeOption& rt, std::string_view name, const Value& value) {
    if (name == "sort") {
        if (value.is_string()) rt.sort = value.get<std::string>();
    } else if (name == "thread") {
        if (auto n = as_int(value)) rt.speedThreads = n;
    } else if (name == "duration") {
        if (auto n = as_int(value)) rt.duration = n;
    } else if (name == "output") {
        if (value.is_string()) rt.output = value.get<std::string>();
    } else if (name == "realtime") {
        if (value.is_boolean()) rt.realtime = value.get<bool>();
    } else if (name == "nocvt") {
        if (value.is_boolean()) rt.disableSubCvt = value.get<bool>();
    } else if (name == "include") {
        if (value.is_string()) rt.includeFilter = value.get<std::string>();
    } else if (name == "exclude") {
        if (value.is_string()) rt.excludeFilter = value.get<std::string>();
    }
}

}  // namespace

TaskProfile get_builtin_task_profile(std::string_view command) {
    if (command == "analyze" || command == "topo")
        return {names(types::BuiltinItemPresetCatalog::command_names(command)), std::string(config::SORT_ORIGIN)};
    if (command == "speed" || command == "uspeed")
        return {names(types::BuiltinItemPresetCatalog::command_names(command)), std::nullopt};
    return {};
}

std::vector<const config::Rule*> TaskRuleResolution::rules() const {
    std::vector<const config::Rule*> out;
    if (command_rule) out.push_back(&*command_rule);
    if (positional_rule) out.push_back(&*positional_rule);
    return out;
}

TaskRuleResolution TaskRuleResolver::resolve(std::string_view command,
                                             std::optional<std::string_view> first_argument) const {
    TaskRuleResolution r;
    for (const auto& c : config_.bot.commands)
        if (c.name == command) {
            r.command_cfg = c;
            break;
        }
    if (r.command_cfg && r.command_cfg->rule) r.command_rule = get_rule(*r.command_cfg->rule);
    r.positional_rule = get_rule(first_argument);
    return r;
}

std::optional<config::Rule> TaskRuleResolver::get_rule(std::optional<std::string_view> name) const {
    if (!name || name->empty()) return std::nullopt;
    for (const auto& rule : config_.rules)
        if (rule.name && *rule.name == *name) return rule;
    return std::nullopt;
}

std::optional<std::string> TaskDocument::document_id() const {
    if (file_id && !file_id->empty()) return file_id;
    if (file_unique_id && !file_unique_id->empty()) return file_unique_id;
    return std::nullopt;
}

void TaskRequestBuildResult::materialize(const config::KoiConfig& config) {
    request.merge_items(selected_items, config);
    std::vector<config::MiaoSpeedSlave> slaves;
    for (const auto& parsed : config.slaveConfig.parsed_slaves())
        if (const auto* s = miaospeed_slave(parsed)) slaves.push_back(*s);
    request.set_slave(slave_ids, slaves, std::nullopt);
}

TaskRequestBuildResult TaskRequestBuilder::build(const TaskInvocation& invocation,
                                                 std::optional<TaskRequest> request) const {
    return build_with(invocation, std::move(request), true, true);
}

TaskRequest TaskRequestBuilder::build_guest(const TaskInvocation& invocation) const {
    return build(invocation).request;
}

TaskRequestBuildResult TaskRequestBuilder::build_with(const TaskInvocation& invocation,
                                                      std::optional<TaskRequest> request, bool enforce_rule_owner,
                                                      bool do_materialize) const {
    std::vector<std::string> arguments = invocation.arguments;
    const Value options = invocation.options.is_object() ? invocation.options : Value::object();

    const bool keep_filters = invocation.document.has_value() && !arguments.empty() &&
                              !is_rule_name(arguments.front()) && !is_explicit_source(arguments.front());
    std::string candidate;
    if (!keep_filters && !arguments.empty()) {
        candidate = arguments.front();
        arguments.erase(arguments.begin());
    }
    if (candidate.empty() && !invocation.document) candidate = invocation.reply_text.value_or("");

    TaskRuleResolution resolved = TaskRuleResolver(config_).resolve(
        invocation.command, candidate.empty() ? std::nullopt : std::optional<std::string_view>(candidate));

    if (enforce_rule_owner && resolved.positional_rule) check_rule_owner(*resolved.positional_rule, invocation.actor_id);

    const TaskProfile profile = get_builtin_task_profile(invocation.command);
    bool sort_selected = request && request->runtime.sort.has_value();
    TaskRequest req;
    if (request) {
        req = std::move(*request);
    } else {
        // Chat and guest tasks start from the global runtime settings.
        req.runtime.from_runtime(config_.runtime);
    }
    initialize_request(req, invocation, resolved.command_cfg ? &*resolved.command_cfg : nullptr);

    const auto rules = resolved.rules();
    sort_selected |= apply_runtime(req, rules, profile, arguments, options);
    resolve_source(req, candidate, resolved, invocation.document ? &*invocation.document : nullptr);
    auto [selected_items, slave_ids] = resolve_items_and_slaves(rules, profile, options);

    TaskRequestBuildResult result{std::move(req), std::move(resolved), sort_selected, std::move(selected_items),
                                  std::move(slave_ids)};
    if (do_materialize) result.materialize(config_);
    return result;
}

bool TaskRequestBuilder::is_explicit_source(std::string_view value) {
    return value.find("://") != std::string_view::npos || cleaner::parse_url(value, nullptr).has_value();
}

bool TaskRequestBuilder::is_rule_name(std::string_view value) const {
    for (const auto& rule : config_.rules)
        if (rule.name && *rule.name == value) return true;
    return false;
}

void TaskRequestBuilder::initialize_request(TaskRequest& req, const TaskInvocation& invocation,
                                            const config::Command* command_cfg) const {
    req.command = invocation.command;
    req.task.creator = invocation.actor_id;
    req.task.createTime = now_secs();
    if (command_cfg && !command_cfg->title.empty()) req.task.name = command_cfg->title;
    Value params = Value::array();
    params.push_back(invocation.command);
    for (const auto& a : invocation.arguments) params.push_back(a);
    if (!req.task.addons.is_object()) req.task.addons = Value::object();
    req.task.addons["start_params"] = std::move(params);
    req.task.addons["is_invite"] = false;
}

bool TaskRequestBuilder::apply_runtime(TaskRequest& req, const std::vector<const config::Rule*>& rules,
                                       const TaskProfile& profile, std::vector<std::string>& arguments,
                                       const Value& options) const {
    bool sort_selected = profile.sort.has_value();
    if (auto it = options.find("sort"); it != options.end() && it->is_string()) sort_selected = true;
    if (profile.sort) req.runtime.sort = profile.sort;
    for (const auto* rule : rules) {
        if (!rule->runtime || !rule->runtime->is_object()) continue;
        config::RuntimeCfg rt;
        try {
            serde::de(*rule->runtime, rt);
        } catch (const std::exception&) {
            continue;
        }
        if (rt.sort && !rt.sort->empty()) sort_selected = true;
        req.runtime.from_runtime(rt);
    }
    static constexpr std::string_view OPTION_FIELDS[] = {"sort",     "thread", "duration", "output",
                                                         "realtime", "nocvt",  "include",  "exclude"};
    for (auto name : OPTION_FIELDS)
        if (auto it = options.find(std::string(name)); it != options.end()) apply_option_field(req.runtime, name, *it);
    if (!arguments.empty()) {
        req.runtime.includeFilter = arguments.front();
        arguments.erase(arguments.begin());
    }
    if (!arguments.empty()) {
        req.runtime.excludeFilter = arguments.front();
        arguments.erase(arguments.begin());
    }
    return sort_selected;
}

void TaskRequestBuilder::resolve_source(TaskRequest& req, const std::string& candidate,
                                        const TaskRuleResolution& resolution, const TaskDocument* document) const {
    for (const auto* rule : resolution.rules()) {
        if (rule->url && !rule->url->empty()) {
            req.task.url = *rule->url;
            req.task.site = rule->name.value_or("");
        }
    }
    const config::SubConverterCfg* subcvt = req.runtime.disableSubCvt ? nullptr : &config_.subconverter;
    std::optional<std::string> positional_source;
    if (!resolution.positional_rule) positional_source = cleaner::parse_url(candidate, subcvt);

    if (positional_source) {
        req.task.url = *positional_source;
        req.task.site = cleaner::parse_site(candidate);
    } else if (document) {
        auto id = document->document_id();
        if (!id) throw TaskBuildError(TaskBuildError::Kind::Invalid, lang("parse_url_err", "❌无法解析订阅链接"));
        req.task.url = "tg://" + *id;
        req.task.site = cleaner::parse_site(*id);
    }
    if (req.task.url.empty())
        throw TaskBuildError(TaskBuildError::Kind::Invalid, lang("parse_url_err", "❌无法解析订阅链接"));
}

std::pair<std::vector<std::string>, std::vector<std::string>> TaskRequestBuilder::resolve_items_and_slaves(
    const std::vector<const config::Rule*>& rules, const TaskProfile& profile, const Value& options) const {
    std::vector<std::string> selected_items;
    for (const auto* rule : rules)
        if (!rule->script.empty()) selected_items = rule->script;
    if ((profile.sort && !profile.items.empty()) || selected_items.empty()) selected_items = profile.items;

    std::set<std::string> configured_ids;
    for (const auto& parsed : config_.slaveConfig.parsed_slaves())
        if (const auto& id = slave_id_of(parsed)) configured_ids.insert(*id);
    std::vector<std::string> slave_ids;
    for (const auto* rule : rules) {
        std::vector<std::string> resolved;
        for (const auto& sid : rule->slaveid)
            if (configured_ids.count(sid)) resolved.push_back(sid);
        if (!resolved.empty()) slave_ids = std::move(resolved);
    }

    std::vector<std::string> option_ids;
    if (auto it = options.find("slaves"); it != options.end() && it->is_array())
        for (const auto& v : *it)
            if (v.is_string()) option_ids.push_back(v.get<std::string>());
    if (option_ids.empty())
        if (auto it = options.find("slave"); it != options.end() && it->is_string())
            option_ids.push_back(it->get<std::string>());
    if (!option_ids.empty()) slave_ids = std::move(option_ids);
    return {std::move(selected_items), std::move(slave_ids)};
}

void TaskRequestBuilder::check_rule_owner(const config::Rule& rule, std::optional<std::int64_t> actor_id) const {
    const std::int64_t actor = actor_id.value_or(-1);
    if (!is_admin_actor(config_.admin, actor, std::nullopt) && rule.owner != actor)
        throw TaskBuildError(TaskBuildError::Kind::Forbidden, lang("rule3", "❌您不是该规则的拥有者"));
}

}  // namespace koipy::bot
