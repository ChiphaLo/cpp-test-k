// Port of bot/src/command/impls/task.rs: the task commands' entry (task_stub)
// and /re (repeat_task).
#include <memory>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/command.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/bot/task_builder.hpp"
#include "koipy/cleaner/cleaner.hpp"

namespace koipy::bot::handlers {

namespace {

// Placeholder source for /invite: the invitee sends the real subscription in
// invite_pass; this only satisfies the builder's "needs a source" check.
constexpr const char* INVITE_PLACEHOLDER_URL = "https://invite.invalid/pending";

std::optional<std::string_view> username_of(const MessageContext& ctx) {
    if (ctx.sender_username) return std::string_view(*ctx.sender_username);
    return std::nullopt;
}

// Whether a backend is hidden from invitation selections.
bool hidden_slave(const config::KoiConfig& config, const std::string& id) {
    if (!config.slaveConfig.slaves) return false;
    for (const auto& slave : *config.slaveConfig.slaves) {
        if (!slave.is_object()) continue;
        const auto sid = slave.find("id");
        if (sid == slave.end() || !sid->is_string() || sid->get<std::string>() != id) continue;
        const auto hidden = slave.find("hidden");
        if (hidden != slave.end() && hidden->is_boolean() && hidden->get<bool>()) return true;
    }
    return false;
}

// Asks for one backend, or several when the creator is a user.
std::vector<Action> need_slave(const AppState& state, const config::KoiConfig& config,
                               const localization::LanguagePack& language, const MessageContext& ctx,
                               const SelectionCache& entry) {
    if (!config.slaveConfig.slaves || config.slaveConfig.slaves->empty())
        return {plain(lang_text(state, "slave_not_found"))};
    const auto visible = visible_slaves(config);
    if (!is_user_actor(config.user, ctx.sender_id.value_or(-1), username_of(ctx)))
        return {keyboard(lang_text(state, "slave_select"), slave_selector_buttons(language, visible, 1))};
    const std::set<std::string> selected(entry.slaves.begin(), entry.slaves.end());
    return {keyboard(lang_text(state, "slave_multi_select"),
                     slave_multi_selector_buttons(language, visible, selected, 1))};
}

std::string option_str(const Value& options, const char* key) {
    if (options.is_object()) {
        const auto it = options.find(key);
        if (it != options.end() && it->is_string()) return it->get<std::string>();
    }
    return {};
}

}  // namespace

std::vector<Action> task_stub(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> args = getargs(ctx.text, ' ');
    const auto invocation_parsed = parse_invocation(ctx.text);
    const std::string command = invocation_parsed ? invocation_parsed->name : std::string();
    const std::string command_token = args.empty() ? "/" + command : args.front();
    const Value options = cleaner::parse_command_option(command_token);

    // Invitations receive their subscription from the invitee.
    const bool is_invite = command.starts_with("invite");
    if (is_invite) {
        // The builder only takes arguments[0] as the source.
        args.insert(args.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(1, args.size())),
                    INVITE_PLACEHOLDER_URL);
    }

    if (!state.has_task_executor()) return {plain(TASK_NOT_INTEGRATED)};

    const auto config = state.config();
    const auto language = state.language();

    std::optional<std::int64_t> reply_document;
    if (ctx.reply_to_message_id) reply_document = reply_document_id(ctx.chat_id, *ctx.reply_to_message_id);
    TaskInvocation invocation;
    invocation.actor_id = ctx.sender_id;
    invocation.command = command;
    invocation.arguments.assign(args.size() > 1 ? args.begin() + 1 : args.end(), args.end());
    invocation.options = options;
    invocation.text = ctx.text;
    invocation.reply_text = ctx.reply_text;
    if (reply_document) invocation.document = TaskDocument{std::to_string(*reply_document), std::nullopt};

    // 1) build(materialize=False): the skeleton only; items and backends come from the selectors.
    const TaskRequestBuilder builder(*config, *language);
    TaskRequestBuildResult result;
    try {
        result = builder.build_with(invocation, std::nullopt, false, false);
    } catch (const std::exception& e) {
        return {ephemeral(e.what(), 10)};
    }

    // 2) A positional rule must belong to the sender unless they are an admin.
    const std::int64_t actor = ctx.sender_id.value_or(-1);
    if (const auto& rule = result.resolution.positional_rule;
        rule && !is_admin_actor(config->admin, actor, username_of(ctx)) && rule->owner != actor) {
        return {plain(lang_text(state, "rule3"))};
    }

    // 3) Target message = the replied-to message (or this one); the cache key is the command message.
    const std::int64_t target_id = ctx.reply_to_message_id.value_or(ctx.message_id);
    const std::string msg_key = std::to_string(ctx.chat_id) + ":" + std::to_string(ctx.message_id);

    TaskRequest request = std::move(result.request);
    request.snapshot = config;
    request.task.taskID = new_task_id();
    request.task.messageID = target_id;
    request.task.chatID = ctx.chat_id;
    Value params = Value::array();
    for (const auto& a : args) params.push_back(a);
    request.task.addons["start_params"] = std::move(params);

    if (request.task.site.empty()) return {plain(lang_text(state, "parse_task_name"))};

    SelectionCache entry;
    entry.request = std::move(request);
    if (!result.selected_items.empty())
        entry.selected = std::set<std::string>(result.selected_items.begin(), result.selected_items.end());
    if (!result.slave_ids.empty()) {
        entry.slaves = result.slave_ids;
        entry.slave = result.slave_ids.front();
    }
    if (result.sort_selected && entry.request->runtime.sort) entry.sort = entry.request->runtime.sort;

    if (is_invite) {
        if (const auto cached = selection_cache(msg_key); cached && cached->invite)
            return {plain(lang_text(state, "invite_18"))};
        entry.invite = true;
        entry.invite_target_uid = ctx.reply_to_sender_id.value_or(actor);
        entry.request->task.addons["is_invite"] = true;
        if (!is_user_actor(config->user, actor, username_of(ctx))) {
            entry.request->runtime.duration.reset();
            entry.request->runtime.realtime = false;
            if (entry.slave && hidden_slave(*config, *entry.slave)) entry.slave.reset();
        }
    }

    // Invitations defer item selection until the invitee picks a task type.
    TaskFlowStage stage;
    if (is_invite) {
        stage = !entry.slave ? TaskFlowStage::Slave : !entry.sort ? TaskFlowStage::Sort : TaskFlowStage::Submit;
    } else {
        stage = entry.flow_stage();
    }
    if (stage == TaskFlowStage::Submit) {
        if (is_invite) {
            set_selection_cache(msg_key, std::move(entry));
            return {action::InviteStart{ctx.chat_id, static_cast<std::int32_t>(target_id),
                                        ctx.reply_to_sender_id.value_or(actor), actor,
                                        ctx.sender_username.value_or(std::to_string(actor))}};
        }
        return {action::SubmitTask{command, args, options}};
    }
    std::vector<Action> actions;
    switch (stage) {
        case TaskFlowStage::Slave:
            actions = need_slave(state, *config, *language, ctx, entry);
            break;
        case TaskFlowStage::Sort:
            actions = {keyboard(lang_text(state, "sort_select"), sort_selector_buttons(*language))};
            break;
        case TaskFlowStage::Script:
            actions = {keyboard(lang_text(state, "script_select"),
                                script_selector_buttons_initial(*language, script_names(*config), entry.selected, 1))};
            break;
        case TaskFlowStage::Submit:
            break;
    }
    set_selection_cache(msg_key, std::move(entry));
    return actions;
}

std::vector<Action> repeat_task(const MessageContext& ctx, AppState& state) {
    const std::int64_t actor = ctx.sender_id.value_or(-1);
    const auto cached = load_slave_request(actor);
    if (!cached) return {plain(lang_text(state, "error_7"))};

    const auto config = state.config();
    const std::vector<std::string> args = getargs(ctx.text, ' ');
    const Value options = cleaner::parse_command_option(args.empty() ? std::string_view() : std::string_view(args[0]));

    TaskRequest request = cached->clone_new_task();
    request.snapshot = config;

    // include/exclude: positional > option; the replied-to message fills what is still empty.
    std::string maybe_url = args.size() > 1 ? args[1] : std::string();
    std::string include = args.size() > 2 ? args[2] : option_str(options, "include");
    std::string exclude = args.size() > 3 ? args[3] : option_str(options, "exclude");
    if (ctx.reply_text) {
        const auto targs = getargs(*ctx.reply_text, ' ');
        if (targs.size() > 1) maybe_url = targs[1];
        if (include.empty() && targs.size() > 2) include = targs[2];
        if (exclude.empty() && targs.size() > 3) exclude = targs[3];
    }
    if (!include.empty()) request.runtime.includeFilter = include;
    if (!exclude.empty()) request.runtime.excludeFilter = exclude;

    if (options.is_object()) {
        if (const auto it = options.find("sort"); it != options.end() && it->is_string())
            request.runtime.sort = it->get<std::string>();
        std::vector<config::MiaoSpeedSlave> slaves;
        for (const auto& parsed : config->slaveConfig.parsed_slaves())
            if (const auto* ms = miaospeed_slave(parsed)) slaves.push_back(*ms);
        if (const auto it = options.find("slaves"); it != options.end() && it->is_array()) {
            std::vector<std::string> ids;
            for (const auto& id : *it)
                if (id.is_string()) ids.push_back(id.get<std::string>());
            if (!ids.empty()) request.set_slave(ids, slaves, std::nullopt);
        } else if (const auto one = options.find("slave"); one != options.end() && one->is_string()) {
            request.set_slave({one->get<std::string>()}, slaves, std::nullopt);
        }
        if (const auto it = options.find("duration"); it != options.end() && it->is_number_integer())
            request.runtime.duration = it->get<std::int64_t>();
        if (const auto it = options.find("thread"); it != options.end() && it->is_number_integer())
            request.runtime.speedThreads = it->get<std::int64_t>();
        if (const auto it = options.find("output"); it != options.end() && it->is_string())
            request.runtime.output = it->get<std::string>();
        if (const auto it = options.find("realtime"); it != options.end() && it->is_boolean())
            request.runtime.realtime = it->get<bool>();
        if (const auto it = options.find("nocvt"); it != options.end() && it->is_boolean())
            request.runtime.disableSubCvt = it->get<bool>();
    }

    // Source: a URL first, else a rule name (non-admins must own the rule).
    const auto parsed_url =
        cleaner::parse_url(maybe_url, request.runtime.disableSubCvt ? nullptr : &config->subconverter);
    const config::Rule* rule = nullptr;
    for (const auto& r : config->rules)
        if (r.name && *r.name == maybe_url) {
            rule = &r;
            break;
        }
    if (rule) {
        const bool is_owner = rule->owner == actor || is_admin_actor(config->admin, actor, username_of(ctx));
        if (!is_owner) return {};
    }
    if (parsed_url) {
        request.task.site = cleaner::parse_site(maybe_url);
        request.task.url = *parsed_url;
    } else if (rule) {
        request.task.url = rule->url.value_or("");
        request.task.site = rule->name.value_or("");
    }

    request.task.messageID = ctx.message_id;
    request.task.chatID = ctx.chat_id;
    return {action::SubmitPreparedTask{std::make_shared<const TaskRequest>(std::move(request))}};
}

}  // namespace koipy::bot::handlers
