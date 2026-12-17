// Port of bot/src/command/impls/guest.rs.
#include "koipy/bot/guest.hpp"

#include <stdexcept>

#include "koipy/bot/command.hpp"
#include "koipy/bot/guest_view.hpp"
#include "koipy/cleaner/cleaner.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/types/items.hpp"

namespace koipy::bot {

std::set<std::string> allowed_guest_commands(const config::KoiConfig& config) {
    auto handlers = task_handler_list(config);
    handlers.erase("invite");
    return handlers;
}

std::optional<TaskInvocation> parse_guest_invocation(std::optional<std::string_view> text,
                                                     const std::vector<std::string>& usernames,
                                                     std::optional<std::int64_t> actor_id,
                                                     std::optional<std::string> reply_text,
                                                     std::optional<TaskDocument> document,
                                                     const std::set<std::string>& allowed_commands) {
    auto tokens = cleaner::ArgCleaner::remove_standalone_mentions(text, usernames);
    if (!tokens || tokens->empty()) return std::nullopt;
    const std::string command_token = tokens->front();
    tokens->erase(tokens->begin());
    if (!command_token.starts_with('/')) return std::nullopt;
    std::string_view target(command_token);
    target.remove_prefix(1);
    target = target.substr(0, target.find('?'));
    if (target.find('@') != std::string_view::npos) return std::nullopt;
    if (!allowed_commands.count(std::string(target))) return std::nullopt;

    TaskInvocation invocation;
    invocation.actor_id = actor_id;
    invocation.command = std::string(target);
    invocation.arguments = std::move(*tokens);
    invocation.options = cleaner::parse_command_option(command_token);
    invocation.text = text ? std::string(*text) : std::string();
    invocation.reply_text = std::move(reply_text);
    invocation.document = std::move(document);
    return invocation;
}

bool command_realtime_requested(const Value& options) {
    if (!options.is_object()) return false;
    const auto it = options.find("realtime");
    return it != options.end() && it->is_boolean() && it->get<bool>();
}

bool realtime_requested(const Value& options, const TaskRequest& request) {
    return command_realtime_requested(options) || request.runtime.realtime;
}

std::string initial_context_state(const TaskRequest& request) {
    const GuestStage stage = next_guest_stage(request);
    if (stage == GuestStage::Ready) return "ready";
    return "selecting_" + std::string(guest_stage_str(stage));
}

bool can_schedule_execution(std::string_view state) {
    return state != "preparing" && state != "running" && state != "completed";
}

std::string resolve_actor_display_name(std::optional<std::string_view> first_name,
                                       std::optional<std::string_view> title) {
    if (first_name && !first_name->empty()) return std::string(*first_name);
    if (title && !title->empty()) return std::string(*title);
    return "-";
}

std::string format_guest_task_log(std::int64_t actor_id, std::optional<std::string_view> username,
                                  std::string_view display_name, std::optional<std::int64_t> chat_id,
                                  std::string_view task_id, std::optional<std::string_view> site,
                                  std::optional<std::string_view> command) {
    auto or_dash = [](std::optional<std::string_view> v) {
        return v && !v->empty() ? std::string(*v) : std::string("-");
    };
    return "[guest] task submitted: actor=" + std::to_string(actor_id) + " username=" + or_dash(username) +
           " display_name=" + std::string(display_name) +
           " chat=" + (chat_id ? std::to_string(*chat_id) : std::string("-")) + " task_id=" + std::string(task_id) +
           " site=" + or_dash(site) + " command=" + or_dash(command);
}

GuestStage guest_stage_of(std::string_view state) {
    if (state == "selecting_slave") return GuestStage::Slave;
    if (state == "selecting_sort") return GuestStage::Sort;
    if (state == "selecting_script") return GuestStage::Script;
    return GuestStage::Ready;
}

std::map<std::string, std::vector<std::string>> builtin_rule_item() {
    std::map<std::string, std::vector<std::string>> map;
    for (const char* preset : {"ping", "speed", "uspeed", "topo", "all"}) {
        std::vector<std::string> items;
        for (auto item : types::BuiltinItemPresetCatalog::items(preset)) items.emplace_back(item);
        map[preset] = std::move(items);
    }
    return map;
}

namespace {

// Each step returns whether to advance, or throws the alert text.
struct Alert : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string not_found(const localization::LanguagePack& lang) {
    return lang.get_or("query_not_found", "❌按钮资源已回收~");
}

bool guest_slave(GuestSession& session, const GuestRoute& route, TaskRequest& request,
                 const config::KoiConfig& config, bool is_standard_license, const localization::LanguagePack& lang) {
    switch (route.kind) {
        case GuestRouteKind::SlaveToggle:
            if (!session.selection.guest_toggle_slave_at(route.index)) throw Alert(not_found(lang));
            return false;
        case GuestRouteKind::SlavePage:
            session.selection.slave_page = std::max<std::int64_t>(route.page, 1);
            return false;
        case GuestRouteKind::Ok: {
            const std::string empty_alert =
                lang.get_or("error_4", "❌节点数量为空，请检查你的过滤器或者订阅格式是否正确。");
            SlaveValidation validated;
            try {
                validated = slave_selection_validate(session.selection.slaves, is_standard_license, empty_alert);
            } catch (const std::runtime_error& e) {
                throw Alert(e.what());
            }
            session.selection.slaves = validated.selected;
            std::vector<config::MiaoSpeedSlave> slaves_list;
            for (const auto& parsed : config.slaveConfig.parsed_slaves())
                if (const auto* slave = miaospeed_slave(parsed)) slaves_list.push_back(*slave);
            request.set_slave(validated.selected, slaves_list, std::nullopt);
            return true;
        }
        default:
            return false;
    }
}

bool guest_sort(const GuestRoute& route, TaskRequest& request, const localization::LanguagePack& lang) {
    if (route.kind != GuestRouteKind::Sort) return false;
    for (const auto& option : SORT_OPTIONS) {
        if (option.guest_key == route.text) {
            request.runtime.sort = std::string(option.value);
            return true;
        }
    }
    throw Alert(not_found(lang));
}

bool guest_script(GuestSession& session, const GuestRoute& route, TaskRequest& request,
                  const std::vector<std::string>& script_options,
                  const std::map<std::string, std::vector<std::string>>& rule_item, const config::KoiConfig& config,
                  const localization::LanguagePack& lang) {
    auto& selection = session.selection;
    auto merge = [&] {
        const std::vector<std::string> items(selection.selected.begin(), selection.selected.end());
        request.merge_items(items, config);
    };
    switch (route.kind) {
        case GuestRouteKind::ScriptToggle: {
            if (route.index >= script_options.size()) throw Alert(not_found(lang));
            const std::string& name = script_options[route.index];
            if (!selection.selected.erase(name)) selection.selected.insert(name);
            return false;
        }
        case GuestRouteKind::ScriptPage:
            selection.script_page = std::max<std::int64_t>(route.page, 1);
            return false;
        case GuestRouteKind::Quick: {
            const bool advance = selection.guest_quick_action(route.text, script_options, rule_item);
            if (advance) merge();
            return advance;
        }
        case GuestRouteKind::Ok:
            if (selection.selected.empty())
                throw Alert(lang.get_or("submit2", "❌任务提交失败，尝试检查指令上的参数是否正确"));
            merge();
            return true;
        default:
            return false;
    }
}

}  // namespace

GuestCallbackOutcome handle_guest_callback(GuestSession& session, const GuestRoute& route, TaskRequest& request,
                                           const std::vector<std::string>& script_options,
                                           const std::map<std::string, std::vector<std::string>>& rule_item,
                                           const config::KoiConfig& config, bool is_standard_license,
                                           const localization::LanguagePack& lang) {
    using Kind = GuestCallbackOutcome::Kind;
    if (!session.state.starts_with("selecting_")) return {Kind::Alert, GuestStage::Ready, not_found(lang)};
    if (route.kind == GuestRouteKind::Cancel) {
        session.state = "cancelled";
        return {Kind::Cancelled, GuestStage::Ready, {}};
    }
    const GuestStage stage = guest_stage_of(session.state);
    if (stage == GuestStage::Ready) return {Kind::Alert, GuestStage::Ready, not_found(lang)};

    bool advance = false;
    try {
        switch (stage) {
            case GuestStage::Slave:
                advance = guest_slave(session, route, request, config, is_standard_license, lang);
                break;
            case GuestStage::Sort:
                advance = guest_sort(route, request, lang);
                break;
            case GuestStage::Script:
                advance = guest_script(session, route, request, script_options, rule_item, config, lang);
                break;
            case GuestStage::Ready:
                break;
        }
    } catch (const Alert& alert) {
        return {Kind::Alert, GuestStage::Ready, alert.what()};
    }
    if (!advance) return {Kind::Stay, stage, {}};
    const GuestStage next = next_guest_stage(request);
    if (next == GuestStage::Ready) {
        session.state = "ready";
        return {Kind::Ready, GuestStage::Ready, {}};
    }
    session.state = "selecting_" + std::string(guest_stage_str(next));
    return {Kind::AdvanceTo, next, {}};
}

}  // namespace koipy::bot
