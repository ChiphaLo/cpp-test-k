// Port of bot/src/query/router.rs.

#include "koipy/bot/router.hpp"

#include <charconv>
#include <limits>

#include "koipy/bot/keyboard.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

namespace {

// Rust's str::parse for integers: one optional sign ('+' always, '-' only if signed), digits, nothing else.
template <typename T>
std::optional<T> rust_parse(std::string_view s) {
    if (s.empty()) return std::nullopt;
    if (s.front() == '+') {
        s.remove_prefix(1);
        if (s.empty() || s.front() == '-' || s.front() == '+') return std::nullopt;
    }
    if constexpr (std::is_unsigned_v<T>) {
        if (!s.empty() && s.front() == '-') return std::nullopt;
    } else {
        if (s.size() > 1 && s.front() == '-' && s[1] == '+') return std::nullopt;
    }
    T v{};
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || p != s.data() + s.size()) return std::nullopt;
    return v;
}

std::int64_t page_of(std::string_view s) { return rust_parse<std::int64_t>(s).value_or(1); }

bool strip(std::string_view data, std::string_view prefix, std::string_view& rest) {
    if (!data.starts_with(prefix)) return false;
    rest = data.substr(prefix.size());
    return true;
}

CallbackRoute simple(RouteKind k) {
    CallbackRoute r;
    r.kind = k;
    return r;
}

GuestRoute parse_guest_action(std::string_view action) {
    GuestRoute g;
    std::string_view rest;
    if (action == "x") g.kind = GuestRouteKind::Cancel;
    else if (action == "ok") g.kind = GuestRouteKind::Ok;
    else if (strip(action, "s:", rest)) {
        g.kind = GuestRouteKind::SlaveToggle;
        g.index = rust_parse<std::size_t>(rest).value_or(std::numeric_limits<std::size_t>::max());
    } else if (strip(action, "p/", rest)) {
        g.kind = GuestRouteKind::SlavePage;
        g.page = page_of(rest);
    } else if (strip(action, "p:", rest)) {
        g.kind = GuestRouteKind::ScriptPage;
        g.page = page_of(rest);
    } else if (strip(action, "i:", rest)) {
        g.kind = GuestRouteKind::ScriptToggle;
        g.index = rust_parse<std::size_t>(rest).value_or(std::numeric_limits<std::size_t>::max());
    } else if (strip(action, "o:", rest)) {
        g.kind = GuestRouteKind::Sort;
        g.text = std::string(rest);
    } else if (strip(action, "q:", rest)) {
        g.kind = GuestRouteKind::Quick;
        g.text = std::string(rest);
    } else {
        g.kind = GuestRouteKind::Ok;
    }
    return g;
}

}  // namespace

std::string_view route_kind_name(RouteKind kind) {
    static constexpr std::string_view names[] = {
        "KeyboardClose", "Cancel", "ScriptToggle", "ScriptPage", "ScriptOk", "ScriptOkPage", "Reverse", "TestAll",
        "OnlySpeed", "OnlyUSpeed", "OnlyTopo", "UdpType", "Hijack", "Alive", "Sort", "SlaveSelect", "SlavePage",
        "SlaveMultiToggle", "SlaveMultiPage", "SlaveMultiOk", "SelectOk", "RuleSettingPage", "RuleSetting", "RuleNew",
        "RuleClose", "CfgPage", "CfgContent", "CfgComeback", "CfgReload", "CfgSaveAndReload", "CfgReloadPage",
        "CfgDel", "CfgEdit", "LangSelect", "LicenseAbout", "DemoImage", "SpeedStop", "SpeedRealtimeToggle", "Guest",
        "Unknown"};
    return names[static_cast<std::size_t>(kind)];
}

std::string_view guest_route_kind_name(GuestRouteKind kind) {
    static constexpr std::string_view names[] = {"SlaveToggle", "SlavePage", "Sort",   "ScriptToggle",
                                                 "ScriptPage",  "Quick",     "Cancel", "Ok"};
    return names[static_cast<std::size_t>(kind)];
}

CallbackRoute route(std::string_view data) { return route_str(utf8_lossy(data)); }

CallbackRoute route_str(std::string_view raw) {
    const std::string_view data = strip_scheme(raw);
    using R = RouteKind;
    static const std::pair<std::string_view, R> exact[] = {
        {api::KEYBOARD_CLOSE, R::KeyboardClose},  {api::CANCEL, R::Cancel},
        {api::SCRIPT_OK, R::ScriptOk},            {api::OKPAGE, R::ScriptOkPage},
        {api::REVERSE, R::Reverse},               {api::ALL, R::TestAll},
        {api::ONLYSPEED, R::OnlySpeed},           {api::ONLYUSPEED, R::OnlyUSpeed},
        {api::ONLYTOPO, R::OnlyTopo},             {api::UDPTYPE, R::UdpType},
        {api::HIJACK, R::Hijack},                 {api::ALIVE, R::Alive},
        {api::SELECT_OK, R::SelectOk},            {api::RULE_CLOSE, R::RuleClose},
        {api::RULE_NEW, R::RuleNew},              {api::SLAVE_MULTI_OK, R::SlaveMultiOk},
        {api::CFG_RELOAD, R::CfgReload},          {api::CFG_SAVE_AND_RELOAD, R::CfgSaveAndReload},
        {api::CFG_RELOAD_PAGE, R::CfgReloadPage}, {api::CFG_DEL, R::CfgDel},
        {api::CFG_EDIT, R::CfgEdit},              {api::COMEBACK, R::CfgComeback},
        {api::LICENSE_ABOUT, R::LicenseAbout},    {api::DEMO_IMAGE, R::DemoImage},
        {api::SPEED_STOP, R::SpeedStop},          {api::SPEED_REALTIME, R::SpeedRealtimeToggle},
        {api::SPEED_REALTIME2, R::SpeedRealtimeToggle},
    };
    for (const auto& [k, v] : exact)
        if (data == k) return simple(v);

    std::string_view rest;
    CallbackRoute r;
    if (strip(data, api::GUEST, rest)) {
        r.kind = R::Guest;
        r.guest = parse_guest_action(rest);
        return r;
    }
    if (strip(data, api::SCRIPT_PAGE, rest)) {
        r.kind = R::ScriptPage;
        r.page = page_of(rest);
        return r;
    }
    if (strip(data, api::SCRIPT, rest)) {
        r.kind = R::ScriptToggle;
        r.text = std::string(rest);
        return r;
    }
    if (strip(data, api::SORT, rest)) {
        r.kind = R::Sort;
        r.text = std::string(rest);
        return r;
    }
    if (strip(data, api::SLAVE_PAGE, rest)) {
        r.kind = R::SlavePage;
        r.page = page_of(rest);
        return r;
    }
    if (strip(data, api::SLAVE_MULTI_PAGE, rest)) {
        r.kind = R::SlaveMultiPage;
        r.page = page_of(rest);
        return r;
    }
    if (strip(data, api::CFG_PAGE, rest)) {
        r.kind = R::CfgPage;
        r.page = page_of(rest);
        return r;
    }
    if (strip(data, api::LANG_SELECT, rest)) {
        r.kind = R::LangSelect;
        r.text = std::string(rest);
        return r;
    }
    if (strip(data, api::RULE_SETTING_PAGE, rest)) {
        r.kind = R::RuleSettingPage;
        r.page = page_of(rest);
        return r;
    }
    if (data.starts_with(api::RULE_SETTING)) {
        auto parsed = parse_callback(data);
        r.kind = R::RuleSetting;
        for (const char* key : {"name", "value", "raw"})
            if (auto it = parsed.params.find(key); it != parsed.params.end()) {
                r.name = it->second;
                break;
            }
        if (auto it = parsed.params.find("action"); it != parsed.params.end()) r.action = it->second;
        return r;
    }

    auto parsed = parse_callback(data);
    if (parsed.path) {
        auto c = parsed.params.find("c");
        if (c != parsed.params.end()) {
            if (*parsed.path == api::SLAVE_CONTENT) {
                r.kind = R::SlaveSelect;
                r.text = c->second;
                return r;
            }
            if (*parsed.path == api::SLAVE_MULTI_CONTENT) {
                r.kind = R::SlaveMultiToggle;
                r.text = c->second;
                return r;
            }
            if (*parsed.path == api::CFG_CT) {
                r.kind = R::CfgContent;
                r.index = rust_parse<std::size_t>(c->second).value_or(0);
                return r;
            }
        }
    }
    r.kind = R::Unknown;
    r.text = std::string(data);
    return r;
}

}  // namespace koipy::bot
