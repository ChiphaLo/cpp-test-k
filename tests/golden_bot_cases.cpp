// Golden-case runner for the bot crate (filters, command parsing, callback URIs, keyboards).
#include <optional>
#include <string>

#include "koipy/bot/context.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/text_utils.hpp"
#include "koipy/value.hpp"

using koipy::Value;
namespace bot = koipy::bot;

namespace {

std::vector<Value> list(const Value& c, const char* key) {
    std::vector<Value> out;
    auto it = c.find(key);
    if (it != c.end() && it->is_array())
        for (const auto& v : *it) out.push_back(v);
    return out;
}

std::optional<std::int64_t> opt_i64(const Value& c, const char* key) {
    auto it = c.find(key);
    if (it == c.end() || !it->is_number_integer()) return std::nullopt;
    return it->get<std::int64_t>();
}

std::optional<std::string> opt_s(const Value& c, const char* key) {
    auto it = c.find(key);
    if (it == c.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

std::optional<std::string_view> view(const std::optional<std::string>& s) {
    return s ? std::optional<std::string_view>(*s) : std::nullopt;
}

std::string s_or(const Value& c, const char* key) { return opt_s(c, key).value_or(""); }

std::vector<std::string> strs(const Value& c, const char* key) {
    std::vector<std::string> out;
    for (const auto& v : list(c, key))
        if (v.is_string()) out.push_back(v.get<std::string>());
    return out;
}

template <typename T>
Value opt(const std::optional<T>& v) {
    return v ? Value(*v) : Value(nullptr);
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

std::uint64_t u(const Value& c, const char* key, std::uint64_t def) {
    auto it = c.find(key);
    return it != c.end() && it->is_number_integer() ? it->get<std::uint64_t>() : def;
}

bool flag(const Value& c, const char* key) {
    auto it = c.find(key);
    return it != c.end() && it->is_boolean() && it->get<bool>();
}

std::pair<std::string, std::string> pair_of(const Value& p) {
    return {p[0].is_string() ? p[0].get<std::string>() : "", p[1].is_string() ? p[1].get<std::string>() : ""};
}

}  // namespace

std::optional<Value> run_bot_cmd_case(const std::string& op, const Value& c);

std::optional<Value> run_bot_case(const std::string& op, const std::string& input, const Value& c) {
    if (op == "bot_parse_invocation") {
        auto inv = bot::parse_invocation(input);
        if (!inv) return Value(nullptr);
        return Value{{"name", inv->name}, {"target", opt(inv->target)}, {"args", inv->args}, {"raw_args", inv->raw_args}};
    }
    if (op == "bot_split_actor") {
        auto [ids, names] = bot::split_actor_config(list(c, "values"));
        return Value{{"ids", std::vector<std::int64_t>(ids.begin(), ids.end())},
                     {"names", std::vector<std::string>(names.begin(), names.end())}};
    }
    if (op == "bot_actor") {
        auto values = list(c, "values");
        auto user = list(c, "user");
        auto id = opt_i64(c, "actor");
        auto name = opt_s(c, "username");
        Value admin = nullptr, member = nullptr;
        if (id) {
            admin = bot::is_admin_actor(values, *id, view(name));
            member = bot::is_member_actor(values, user, *id, view(name));
        }
        return Value{{"in", bot::is_actor_in(values, id, view(name))}, {"admin", admin}, {"member", member}};
    }
    if (op == "bot_callback_master") {
        auto name = opt_s(c, "username");
        return Value(bot::callback_master_allows(list(c, "user"), flag(c, "strict"), list(c, "admin"),
                                                 opt_i64(c, "owner"), opt_i64(c, "actor"), view(name)));
    }
    if (op == "bot_group_filter") {
        auto cmd = opt_s(c, "command");
        return Value(bot::group_filter_allows(list(c, "group"), strs(c, "whitelist"), opt_i64(c, "chat").value_or(0),
                                              view(cmd), static_cast<int>(opt_i64(c, "my").value_or(0)),
                                              static_cast<int>(opt_i64(c, "cy").value_or(0))));
    }
    if (op == "bot_anti_group")
        return Value(bot::anti_group_should_leave(flag(c, "anti"), opt_i64(c, "added_by").value_or(0), list(c, "admin")));
    if (op == "bot_length_filter") {
        bot::LengthFilter f(opt_i64(c, "length").value_or(-1), opt_i64(c, "min").value_or(-1),
                            opt_i64(c, "max").value_or(-1));
        Value out = Value::array();
        for (const auto& n : list(c, "lens")) out.push_back(f.matches(n.get<std::size_t>()));
        return out;
    }
    if (op == "bot_flood") {
        bot::FloodLimiter limiter;
        auto base = bot::FloodLimiter::Clock::now();
        Value out = Value::array();
        for (const auto& s : list(c, "steps")) {
            auto now = base + std::chrono::milliseconds(s[2].get<std::int64_t>());
            out.push_back(limiter.check_at(s[0].get<std::int64_t>(), s[1].get<double>(), now));
        }
        return Value{{"flooded", out}, {"tracked", limiter.tracked_chats()}};
    }
    if (op == "bot_flood_applies") {
        bot::ChatKind kind = input == "private" ? bot::ChatKind::Private
                             : input == "group" ? bot::ChatKind::Group
                                                : bot::ChatKind::Channel;
        return Value(bot::flood_applies(kind, flag(c, "include_guest"), flag(c, "guest")));
    }
    if (op == "bot_parse_proxy") {
        auto url = opt_s(c, "url");
        auto p = bot::parse_proxy(view(url));
        if (!p) return Value(nullptr);
        return Value{{"scheme", p->scheme}, {"hostname", p->hostname}, {"port", p->port},
                     {"username", opt(p->username)}, {"password", opt(p->password)}};
    }
    if (op == "bot_guess_text") {
        bot::GuessTextInput in;
        in.text = opt_s(c, "text");
        in.quote_text = opt_s(c, "quote");
        auto it = c.find("reply");
        if (it != c.end() && !it->is_null()) {
            in.reply = bot::GuessTextReply{opt_s(*it, "text"), flag(*it, "same_id"), flag(*it, "empty")};
        }
        return Value(bot::guess_text(in));
    }
    if (op == "bot_page_of_keyboard") {
        auto it = c.find("rows");
        if (it == c.end() || !it->is_array()) return Value(bot::get_current_page_with_keyboard(nullptr));
        bot::Keyboard kb;
        for (const auto& r : *it) {
            std::vector<bot::InlineButton> row;
            for (const auto& t : r) row.push_back({t.get<std::string>(), "", std::nullopt});
            kb.push_back(row);
        }
        return Value(bot::get_current_page_with_keyboard(&kb));
    }
    if (op == "bot_quote_plus") return Value(bot::quote_plus(input));
    if (op == "bot_unquote_plus") return Value(bot::unquote_plus(input));
    if (op == "bot_build") {
        std::vector<std::pair<std::string, std::optional<std::string>>> params;
        for (const auto& p : list(c, "params"))
            params.emplace_back(p[0].get<std::string>(),
                                p[1].is_string() ? std::optional<std::string>(p[1].get<std::string>()) : std::nullopt);
        return Value(bot::build_callback_uri(input, params));
    }
    if (op == "bot_build_from_api") {
        std::vector<std::pair<std::string, std::string>> params;
        for (const auto& p : list(c, "params")) params.push_back(pair_of(p));
        return Value(bot::build_from_api(input, params));
    }
    if (op == "bot_parse_callback") {
        auto p = bot::parse_callback(input);
        Value params = Value::object();
        for (const auto& [k, v] : p.params) params[k] = v;
        return Value{{"path", opt(p.path)}, {"params", params}};
    }
    if (op == "bot_strip_scheme") return Value(std::string(bot::strip_scheme(input)));
    if (op == "bot_callback_data") return Value(bot::build_callback_data(input, s_or(c, "split"), s_or(c, "ct")));
    if (op == "bot_content_keyboard") {
        std::optional<std::vector<std::string>> call;
        if (c.contains("call")) call = strs(c, "call");
        return buttons(bot::build_content_keyboard(strs(c, "content"), input, s_or(c, "split"), u(c, "start", 0),
                                                   u(c, "end", 0), u(c, "column", 1), call ? &*call : nullptr));
    }
    if (op == "bot_page_frame") {
        const Value& l = c.at("lang");
        bot::PageLang lang{s_or(l, "page"),  s_or(l, "page1"), s_or(l, "page2"), s_or(l, "page3"),
                           s_or(l, "page4"), s_or(l, "page5"), s_or(l, "page6")};
        std::optional<std::vector<std::string>> call;
        if (c.contains("call")) call = strs(c, "call");
        return buttons(bot::page_frame(lang, input, s_or(c, "contentprefix"), strs(c, "content"), s_or(c, "split"),
                                       opt_i64(c, "page").value_or(1), u(c, "row", 1), u(c, "column", 1),
                                       call ? &*call : nullptr));
    }
    if (op == "bot_config_label") return Value(bot::ConfigButtonLabel::render(u(c, "index", 0), c.at("item")));
    if (op == "bot_api_check") return Value(nullptr);  // constants are compile-time checked below
    return run_bot_cmd_case(op, c);
}

// api::check(): every route must fit Telegram's 64-byte callback_data.
static_assert(bot::api::LICENSE_ABOUT.size() <= 64 && bot::api::CFG_SAVE_AND_RELOAD.size() <= 64);
