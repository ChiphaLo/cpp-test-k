// Golden-case runner for the bot's command layer: dispatch decisions and handlers.
#include <map>
#include <optional>
#include <string>

#include "koipy/bot/command.hpp"
#include "koipy/bot/rule_selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/value.hpp"

using koipy::Value;
namespace bot = koipy::bot;

namespace {

struct FixedGate : bot::LicenseGate {
    std::optional<std::string> deny;
    bot::GateVerdict check(const bot::MessageContext&, const koipy::config::KoiConfig&) override {
        return deny ? bot::GateVerdict::Deny(*deny) : bot::GateVerdict::Allow();
    }
};

template <typename T>
Value opt(const std::optional<T>& v) {
    return v ? Value(*v) : Value(nullptr);
}

std::optional<std::int64_t> get_i64(const Value& c, const char* key) {
    auto it = c.find(key);
    if (it == c.end() || !it->is_number_integer()) return std::nullopt;
    return it->get<std::int64_t>();
}

std::optional<std::string> get_s(const Value& c, const char* key) {
    auto it = c.find(key);
    if (it == c.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

bot::MessageContext ctx_from(const Value& c) {
    const Value& x = c.at("ctx");
    bot::MessageContext ctx;
    ctx.chat_id = get_i64(x, "chat_id").value_or(1);
    ctx.sender_id = get_i64(x, "sender_id");
    ctx.sender_username = get_s(x, "username");
    ctx.message_id = static_cast<std::int32_t>(get_i64(x, "message_id").value_or(1));
    ctx.text = get_s(x, "text").value_or("");
    std::string kind = get_s(x, "kind").value_or("private");
    ctx.chat_kind = kind == "group" ? bot::ChatKind::Group : kind == "channel" ? bot::ChatKind::Channel
                                                                               : bot::ChatKind::Private;
    if (auto v = get_i64(x, "reply_to_message_id")) ctx.reply_to_message_id = static_cast<std::int32_t>(*v);
    ctx.reply_to_sender_id = get_i64(x, "reply_to_sender_id");
    ctx.replies_to_bot = x.value("replies_to_bot", false);
    ctx.reply_text = get_s(x, "reply_text");
    return ctx;
}

koipy::config::KoiConfig config_from(const Value& c) {
    return koipy::config::KoiConfig::from_yaml_str(get_s(c, "config").value_or("{}"));
}

const char* format_name(bot::Format f) {
    switch (f) {
        case bot::Format::Plain:
            return "plain";
        case bot::Format::Html:
            return "html";
        case bot::Format::Markdown:
            break;
    }
    return "markdown";
}

Value buttons(const bot::Keyboard& rows) {
    Value out = Value::array();
    for (const auto& row : rows) {
        Value r = Value::array();
        for (const auto& b : row) r.push_back(Value::array({b.text, b.callback_data, opt(b.url)}));
        out.push_back(r);
    }
    return out;
}

// Mirrors normalize_ms in the oracle: elapsed times become "{T}".
std::string normalize_ms(const std::string& text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == 'm' && i + 1 < text.size() && text[i + 1] == 's') {
            std::size_t j = out.size();
            while (j > 0 && (std::isdigit(static_cast<unsigned char>(out[j - 1])) || out[j - 1] == '.' ||
                             out[j - 1] == '<'))
                --j;
            bool digit = false;
            for (std::size_t k = j; k < out.size(); ++k) digit |= std::isdigit(static_cast<unsigned char>(out[k])) != 0;
            if (digit) {
                out.resize(j);
                out += "{T}";
                ++i;
                continue;
            }
        }
        out += text[i];
    }
    return out;
}

Value normalize(const Value& v) {
    if (v.is_string()) return normalize_ms(v.get<std::string>());
    if (v.is_array()) {
        Value out = Value::array();
        for (const auto& x : v) out.push_back(normalize(x));
        return out;
    }
    if (v.is_object()) {
        Value out = Value::object();
        for (auto it = v.begin(); it != v.end(); ++it) out[it.key()] = normalize(it.value());
        return out;
    }
    return v;
}

Value action_json(const bot::Action& action) {
    namespace a = bot::action;
    return std::visit(
        [](const auto& x) -> Value {
            using T = std::decay_t<decltype(x)>;
            if constexpr (std::is_same_v<T, a::Reply>) {
                return {{"type", "reply"}, {"text", x.text}, {"format", format_name(x.format)}};
            } else if constexpr (std::is_same_v<T, a::ReplyRich>) {
                return {{"type", "rich"}, {"markdown", x.markdown}, {"fallback", x.fallback},
                        {"buttons", buttons(x.buttons)}};
            } else if constexpr (std::is_same_v<T, a::ReplyKeyboard>) {
                return {{"type", "keyboard"}, {"text", x.text}, {"format", format_name(x.format)},
                        {"buttons", buttons(x.buttons)}};
            } else if constexpr (std::is_same_v<T, a::ReplyEphemeral>) {
                return {{"type", "ephemeral"}, {"text", x.text}, {"format", format_name(x.format)},
                        {"delete_after_secs", x.delete_after_secs}};
            } else if constexpr (std::is_same_v<T, a::SendDocument>) {
                Value source = x.source.path ? Value{{"path", *x.source.path}}
                                             : Value{{"data", x.source.data}, {"name", x.source.name}};
                return {{"type", "document"}, {"source", source}, {"caption", opt(x.caption)},
                        {"delete_after_secs", opt(x.delete_after_secs)}};
            } else if constexpr (std::is_same_v<T, a::SubmitTask>) {
                return {{"type", "submit"}, {"command", x.command}, {"args", x.args}, {"options", x.options}};
            } else if constexpr (std::is_same_v<T, a::InvitePass>) {
                return {{"type", "invite_pass"}, {"params", x.params}};
            } else if constexpr (std::is_same_v<T, a::Shutdown>) {
                Value text = x.text ? Value::array({x.text->first, format_name(x.text->second)}) : Value(nullptr);
                return {{"type", "shutdown"}, {"text", text}, {"restart", x.restart}};
            } else if constexpr (std::is_same_v<T, a::LeaveChat>) {
                return {{"type", "leave"}, {"chat_id", x.chat_id}};
            } else {
                return {{"type", "other"}};
            }
        },
        action);
}

Value access_json(const bot::Access& access) {
    const char* permission = access.permission == bot::Permission::Tourist ? "tourist"
                             : access.permission == bot::Permission::User  ? "user"
                                                                           : "admin";
    return {{"permission", permission}, {"private_only", access.private_only}, {"licensed", access.requires_license}};
}

Value decision_json(const bot::Decision& d) {
    switch (d.kind) {
        case bot::Decision::Kind::Handle: {
            const auto& inv = *d.invocation;
            return {{"handle",
                     {{"name", inv.name}, {"target", opt(inv.target)}, {"args", inv.args}, {"raw_args", inv.raw_args}}}};
        }
        case bot::Decision::Kind::Ignore: {
            static const std::map<bot::IgnoreKind, const char*> names = {
                {bot::IgnoreKind::NotACommand, "not_a_command"},
                {bot::IgnoreKind::UnknownCommand, "unknown_command"},
                {bot::IgnoreKind::NotAddressed, "not_addressed"},
                {bot::IgnoreKind::AddressedToOther, "addressed_to_other"},
                {bot::IgnoreKind::BypassMode, "bypass_mode"},
                {bot::IgnoreKind::FloodLimited, "flood_limited"},
                {bot::IgnoreKind::NotInPrivateChat, "not_in_private_chat"}};
            bool has_detail =
                d.ignore == bot::IgnoreKind::UnknownCommand || d.ignore == bot::IgnoreKind::AddressedToOther;
            return {{"ignore", names.at(d.ignore)}, {"detail", has_detail ? Value(d.detail) : Value(nullptr)}};
        }
        case bot::Decision::Kind::Deny: {
            const char* reason = d.deny == bot::DenyReason::NotAdmin  ? "not_admin"
                                 : d.deny == bot::DenyReason::NotUser ? "not_user"
                                                                      : "license";
            return {{"deny", reason}, {"reply", d.reply}};
        }
    }
    return nullptr;
}

std::optional<bot::Handler> handler_by_name(const std::string& name) {
    namespace h = bot::handlers;
    static const std::map<std::string, bot::Handler> table = {
        {"start", h::start},         {"help", h::help},         {"id", h::id},
        {"killme", h::killme},       {"restart", h::restart},   {"nightshift", h::nightshift},
        {"leave", h::leave},         {"reload", h::reload},     {"grant", h::grant},
        {"get_cfg", h::get_cfg},     {"set_cfg", h::set_cfg},   {"del_cfg", h::del_cfg},
        {"lang", h::lang},           {"system", h::system},     {"license", h::license},
        {"demo", h::demo},           {"rule_new", h::rule_new}, {"rule_remove", h::rule_remove},
        {"task_stub", h::task_stub}};
    auto it = table.find(name);
    if (it == table.end()) return std::nullopt;
    return it->second;
}

Value config_summary(const koipy::config::KoiConfig& config) {
    Value rules = Value::array();
    for (const auto& r : config.rules) rules.push_back(Value::array({opt(r.name), opt(r.url), opt(r.owner)}));
    return {{"admin", config.admin}, {"user", config.user}, {"invert", config.image.invert},
            {"antiGroup", config.bot.antiGroup}, {"rules", rules}};
}

}  // namespace

std::optional<Value> run_rest_case(const std::string& op, const Value& c);

std::optional<Value> run_bot_cmd_case(const std::string& op, const Value& c) {
    if (op == "bot_decide") {
        auto config = config_from(c);
        auto language = bot::builtin_language();
        std::vector<std::string> usernames;
        for (const auto& v : c.value("bot_usernames", Value::array())) usernames.push_back(v.get<std::string>());
        FixedGate gate;
        gate.deny = get_s(c, "gate_deny");
        bot::DispatchEnv env{usernames, config, language, gate};
        bot::Registry registry = bot::Registry::with_all();
        bot::FloodLimiter flood;
        bot::MessageContext ctx = ctx_from(c);
        Value out = Value::array();
        auto repeat = c.value("repeat", 1);
        for (int i = 0; i < repeat; ++i) out.push_back(decision_json(bot::decide(ctx, env, registry, flood)));
        return out;
    }
    if (op == "bot_registry") {
        bot::Registry registry = bot::Registry::with_all();
        Value out = Value::array();
        for (const auto& n : c.at("names")) {
            auto access = registry.access(n.get<std::string>());
            out.push_back(access ? access_json(*access) : Value(nullptr));
        }
        return out;
    }
    if (op == "bot_task_handlers") {
        Value out = Value::array();
        for (const auto& name : bot::task_handler_list(config_from(c))) out.push_back(name);
        return out;
    }
    if (op == "bot_yaml_debug") return Value(bot::yaml_value_debug(koipy::load_yaml(get_s(c, "input").value_or(""))));
    if (op == "bot_handler") {
        bot::AppState state(config_from(c), bot::builtin_language());
        if (auto dir = get_s(c, "resources_dir")) state.set_resources_dir(*dir);
        std::string name = get_s(c, "handler").value_or("");
        auto handler = handler_by_name(name);
        if (!handler) throw std::runtime_error("unknown handler " + name);
        Value actions = Value::array();
        for (const auto& action : (*handler)(ctx_from(c), state)) actions.push_back(action_json(action));
        return Value{{"actions", normalize(actions)}, {"after", config_summary(*state.config())}};
    }
    return run_rest_case(op, c);
}
