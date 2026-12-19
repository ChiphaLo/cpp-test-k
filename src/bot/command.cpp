// Port of bot/src/command/{mod,builtin}.rs and the shared helpers in impls/mod.rs.
#include "koipy/bot/command.hpp"

#include <algorithm>
#include <cstdio>

#include "koipy/bot/state.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"
#include "koipy/version.hpp"

namespace koipy::bot {

// --- Registry ---

void Registry::register_command(std::string name, Handler handler, Access access) {
    entries_[std::move(name)] = {handler, access};
}

std::optional<Handler> Registry::get(const std::string& name) const {
    auto it = entries_.find(name);
    if (it == entries_.end()) return std::nullopt;
    return it->second.first;
}

std::optional<Access> Registry::access(const std::string& name) const {
    auto it = entries_.find(name);
    if (it == entries_.end()) return std::nullopt;
    return it->second.second;
}

bool Registry::is_task_handler(const std::string& name) const {
    auto h = get(name);
    return h && *h == &handlers::task_stub;
}

std::vector<std::string> Registry::names() const {
    std::vector<std::string> out;
    for (const auto& [name, entry] : entries_) out.push_back(name);
    return out;
}

Registry Registry::with_builtins() {
    Registry r;
    r.register_command("start", handlers::start, Access::tourist().with_private_only());
    r.register_command("help", handlers::help, Access::tourist());
    r.register_command("id", handlers::id, Access::tourist());
    r.register_command("version", handlers::version, Access::tourist());
    return r;
}

Registry Registry::with_all() {
    Registry r = with_builtins();
    using namespace handlers;
    // Admin
    r.register_command("killme", killme, Access::admin());
    r.register_command("kill", killme, Access::admin());
    r.register_command("restart", restart, Access::admin());
    r.register_command("reboot", restart, Access::admin());
    r.register_command("system", handlers::system, Access::admin());
    r.register_command("nightshift", nightshift, Access::admin());
    r.register_command("setantigroup", leave, Access::admin());
    r.register_command("leave", leave, Access::admin());
    r.register_command("reload", reload, Access::admin());
    r.register_command("grant", grant, Access::admin());
    r.register_command("ungrant", grant, Access::admin());
    r.register_command("log", handlers::log, Access::admin());
    r.register_command("logs", handlers::log, Access::admin());
    r.register_command("panel", panel, Access::admin());
    r.register_command("get", get_cfg, Access::admin());
    r.register_command("set", set_cfg, Access::admin());
    r.register_command("del", del_cfg, Access::admin());
    r.register_command("lang", lang, Access::admin());
    // User
    r.register_command("re", repeat_task, Access::user());
    r.register_command("license", license, Access::user());
    r.register_command("checkslave", checkslaves, Access::user());
    r.register_command("checkslaves", checkslaves, Access::user());
    r.register_command("rule", rule_new, Access::user());
    r.register_command("new", rule_new, Access::user());
    r.register_command("remove", rule_remove, Access::user());
    r.register_command("demo", demo, Access::user());
    // Tourist
    r.register_command("subinfo", subinfo, Access::tourist());
    r.register_command("traffic", subinfo, Access::tourist());
    r.register_command("流量查询", subinfo, Access::tourist());
    r.register_command("about", about, Access::tourist());
    return r;
}

// --- impls/mod.rs ---

std::set<std::string> task_handler_list(const config::KoiConfig& config) {
    std::set<std::string> handlers(std::begin(TASK_HANDLERS), std::end(TASK_HANDLERS));
    static const std::vector<std::vector<std::string>> alias_groups = {{"analyze", "topo"}};
    for (const auto& command : config.bot.commands) {
        if (command.name.empty()) continue;
        std::string name = command.name.front() == '/' ? command.name.substr(1) : command.name;
        const std::vector<std::string>* group = nullptr;
        for (const auto& g : alias_groups)
            if (std::find(g.begin(), g.end(), name) != g.end()) group = &g;
        if (!command.enable) {
            if (group) {
                for (const auto& member : *group) handlers.erase(member);
            } else {
                handlers.erase(name);
            }
        } else if (command.rule && !command.rule->empty()) {
            handlers.insert(name);
        }
    }
    return handlers;
}

bool is_enabled_custom_command(const config::KoiConfig& config, const std::string& name) {
    for (const auto& c : config.bot.commands) {
        if (!c.enable) continue;
        std::string n = !c.name.empty() && c.name.front() == '/' ? c.name.substr(1) : c.name;
        if (!n.empty() && n == name) return true;
    }
    return false;
}

std::string lang_text(const AppState& state, std::string_view key) { return state.language()->get_or(key, ""); }

std::string lang_text_or(const AppState& state, std::string_view key, std::string_view fallback) {
    return state.language()->get_or(key, fallback);
}

std::vector<std::string> getargs(std::string_view text, char sep) {
    std::vector<std::string> out;
    for (std::string& part : split(trim(text), std::string_view(&sep, 1)))
        if (!part.empty()) out.push_back(std::move(part));
    return out;
}

std::string invoked_name(const MessageContext& ctx) {
    std::string_view rest = trim_start(ctx.text);
    if (rest.empty() || rest.front() != '/') return {};
    rest.remove_prefix(1);
    std::size_t end = rest.size();
    std::u32string cps = utf8_decode(rest);
    std::size_t byte = 0;
    for (char32_t cp : cps) {
        if (is_unicode_whitespace(cp)) {
            end = byte;
            break;
        }
        std::string tmp;
        utf8_append(tmp, cp);
        byte += tmp.size();
    }
    std::string_view head = rest.substr(0, end);
    return std::string(head.substr(0, head.find('@')));
}

std::optional<std::int64_t> value_as_i64(const Value& value) {
    if (value.is_number_integer()) {
        if (value.is_number_unsigned()) {
            auto u = value.get<std::uint64_t>();
            if (u > static_cast<std::uint64_t>(INT64_MAX)) return std::nullopt;
            return static_cast<std::int64_t>(u);
        }
        return value.get<std::int64_t>();
    }
    if (value.is_string()) return parse_i64(trim(value.get_ref<const std::string&>()));
    return std::nullopt;
}

std::string pretty_json(const Value& value) { return to_json_string_indent(value, 4); }

std::string format_time_cost(std::chrono::steady_clock::time_point started) {
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    if (ms < 1.0) return "<1ms";
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.2fms", ms);
    return buf;
}

std::string debug_i64_list(const std::vector<std::int64_t>& values) {
    std::string out = "[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out += ", ";
        out += std::to_string(values[i]);
    }
    return out + "]";
}

// --- decide ---

namespace {

Decision ignore(IgnoreKind kind, std::string detail = {}) {
    Decision d;
    d.kind = Decision::Kind::Ignore;
    d.ignore = kind;
    d.detail = std::move(detail);
    return d;
}

Decision deny(DenyReason reason, std::string reply) {
    Decision d;
    d.kind = Decision::Kind::Deny;
    d.deny = reason;
    d.reply = std::move(reply);
    return d;
}

bool invite_group_allows(const std::vector<Value>& values, std::int64_t chat_id) {
    return split_actor_config(values).first.count(chat_id) > 0;
}

}  // namespace

Decision decide(const MessageContext& ctx, const DispatchEnv& env, const Registry& registry, FloodLimiter& flood) {
    if (flood_applies(ctx.chat_kind, false, false) && flood.check(ctx.chat_id, env.config.bot.echoLimit)) {
        log::warn("⚠️ TPS limit found: 私聊消息触发限流，已丢弃 chat_id=" + std::to_string(ctx.chat_id));
        return ignore(IgnoreKind::FloodLimited);
    }
    auto invocation = parse_invocation(ctx.text);
    if (!invocation) return ignore(IgnoreKind::NotACommand);

    if (invocation->target) {
        const std::string& target = *invocation->target;
        bool ours = !target.empty() && std::any_of(env.bot_usernames.begin(), env.bot_usernames.end(),
                                                   [&](const std::string& n) { return ascii_lower(n) == target; });
        if (!ours) return ignore(IgnoreKind::AddressedToOther, target);
    }
    if (is_group_like(ctx.chat_kind) && !invocation->target && !ctx.replies_to_bot)
        return ignore(IgnoreKind::NotAddressed);
    if (env.config.bot.bypassMode && !is_enabled_custom_command(env.config, invocation->name))
        return ignore(IgnoreKind::BypassMode);

    Access access;
    Handler handler = nullptr;
    auto reg_access = registry.access(invocation->name);
    auto reg_handler = registry.get(invocation->name);
    if (reg_access && reg_handler) {
        access = *reg_access;
        handler = *reg_handler;
    } else if (task_handler_list(env.config).count(invocation->name)) {
        access = Access::user().licensed();
        handler = &handlers::task_stub;
    } else {
        return ignore(IgnoreKind::UnknownCommand, invocation->name);
    }

    if (access.private_only && ctx.chat_kind != ChatKind::Private) return ignore(IgnoreKind::NotInPrivateChat);
    if (access.requires_license) {
        GateVerdict verdict = env.license_gate.check(ctx, env.config);
        if (!verdict.allow) return deny(DenyReason::License, verdict.reason);
    }

    std::int64_t actor_id = ctx.sender_id.value_or(-1);
    std::optional<std::string_view> username;
    if (ctx.sender_username) username = *ctx.sender_username;
    switch (access.permission) {
        case Permission::Tourist:
            break;
        case Permission::Admin:
            if (!is_admin_actor(env.config.admin, actor_id, username))
                return deny(DenyReason::NotAdmin, deny_text(env.language, "is_not_admin", IS_NOT_ADMIN_FALLBACK));
            break;
        case Permission::User: {
            bool invite_group_allow = invocation->name == "invite" && is_group_like(ctx.chat_kind) &&
                                      invite_group_allows(env.config.bot.inviteGroup, ctx.chat_id);
            if (!invite_group_allow && !is_member_actor(env.config.admin, env.config.user, actor_id, username))
                return deny(DenyReason::NotUser, deny_text(env.language, "is_not_user", IS_NOT_USER_FALLBACK));
            break;
        }
    }
    Decision d;
    d.kind = Decision::Kind::Handle;
    d.invocation = std::move(invocation);
    d.handler = handler;
    return d;
}

// --- builtin.rs ---

namespace {

constexpr const char* HELP_TOURIST_FALLBACK = R"(
**>/help [游客]获取帮助菜单
>/version [游客]输出版本信息(__VERSION__)
>/id [游客]获取你的用户UID信息
>/subinfo [游客受限]查询订阅流量
>/about [游客]关于此bot||
)";
constexpr const char* HELP_USER_FALLBACK = R"(🚗测试指令
**>/test <目标> [用户]发起测试任务
>/topo <目标> [用户]节点出入口分析
>/speed <目标> [用户]下行速度测试
>/uspeed <目标> [用户]上行速度测试
>/invite [用户]邀请一个目标进行测试
>/re [用户]快速重测||

🍿其他指令
**>/checkslave [用户]检查后端在线情况
>/rule [用户]添加规则
>/remove [用户]删除规则
>/demo [用户]展示一些样例
>/license [用户]展示许可证信息
)";
constexpr const char* HELP_ADMIN_FALLBACK = R"(>/reboot [管理]重启整个程序
>/reload [管理]热重载配置文件
>/grant [管理]授权一个目标
>/log [管理]查看日志
>/leave [管理]让bot离开群组
>/nightshift [管理]开启/关闭夜间模式
>/setantigroup [管理]设置防拉群模式
>/panel [管理]打开控制面板
>/get [管理]获取配置文件的某个值
>/set [管理]临时覆写配置文件的某个值
>/lang [管理]切换语言/switch language
>killme [管理]杀死bot的自身进程||
)";

std::string section(const AppState& state, std::string_view key, std::string_view fallback) {
    std::string localized = replace_all(state.language()->get_or(key, ""), "__VERSION__", koipy::VERSION);
    if (localized.empty()) return replace_all(fallback, "__VERSION__", koipy::VERSION);
    return localized;
}

}  // namespace

namespace handlers {

std::vector<Action> start(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> words = split_whitespace(ctx.text);
    if (words.size() <= 1) return {plain(lang_text_or(state, "invite_3", "输入 /help 查看使用说明"))};
    words.erase(words.begin());
    return {action::InvitePass{join(words, " ")}};
}

std::vector<Action> help(const MessageContext& ctx, AppState& state) {
    std::string title = lang_text_or(state, "help_title", "节点测试BOT，可用指令如下：");
    std::string tail = lang_text_or(state, "help_tail", "");
    std::string tourist = section(state, "help_tourist", HELP_TOURIST_FALLBACK);
    std::string user = section(state, "help_user", HELP_USER_FALLBACK);
    std::string admin = section(state, "help_admin", HELP_ADMIN_FALLBACK);
    auto config = state.config();
    std::int64_t actor_id = ctx.sender_id.value_or(-1);
    std::optional<std::string_view> username;
    if (ctx.sender_username) username = *ctx.sender_username;
    std::string body;
    if (is_admin_actor(config->admin, actor_id, username))
        body = title + "\n" + tourist + "\n" + user + "\n" + admin + "\n" + tail;
    else if (is_member_actor(config->admin, config->user, actor_id, username))
        body = title + "\n" + tourist + "\n" + user + "\n" + tail;
    else
        body = title + "\n" + tourist + "\n" + tail;
    return {ephemeral(body, 10)};
}

std::vector<Action> id(const MessageContext& ctx, AppState& state) {
    std::string uid_label = lang_text_or(state, "born_3", "您的UID为");
    std::string chat_label = lang_text_or(state, "born_5", "群组ID: ");
    return {plain(uid_label + " `" + std::to_string(ctx.sender_id.value_or(0)) + "`\n" + chat_label + "`" +
                  std::to_string(ctx.chat_id) + "`")};
}

std::vector<Action> version(const MessageContext&, AppState& state) { return {ephemeral(botinfo(state), 10)}; }

}  // namespace handlers
}  // namespace koipy::bot
