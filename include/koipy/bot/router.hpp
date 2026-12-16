#pragma once

// Port of bot/src/query/router.rs: maps callback data to a route.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace koipy::bot {

enum class GuestRouteKind { SlaveToggle, SlavePage, Sort, ScriptToggle, ScriptPage, Quick, Cancel, Ok };

struct GuestRoute {
    GuestRouteKind kind = GuestRouteKind::Ok;
    std::size_t index = 0;   // SlaveToggle, ScriptToggle (SIZE_MAX when unparsable)
    std::int64_t page = 0;   // SlavePage, ScriptPage
    std::string text;        // Sort key, Quick name
    bool operator==(const GuestRoute&) const = default;
};

enum class RouteKind {
    KeyboardClose, Cancel, ScriptToggle, ScriptPage, ScriptOk, ScriptOkPage, Reverse, TestAll, OnlySpeed,
    OnlyUSpeed, OnlyTopo, UdpType, Hijack, Alive, Sort, SlaveSelect, SlavePage, SlaveMultiToggle, SlaveMultiPage,
    SlaveMultiOk, SelectOk, RuleSettingPage, RuleSetting, RuleNew, RuleClose, CfgPage, CfgContent, CfgComeback,
    CfgReload, CfgSaveAndReload, CfgReloadPage, CfgDel, CfgEdit, LangSelect, LicenseAbout, DemoImage, SpeedStop,
    SpeedRealtimeToggle, Guest, Unknown,
};

std::string_view route_kind_name(RouteKind kind);
std::string_view guest_route_kind_name(GuestRouteKind kind);

struct CallbackRoute {
    RouteKind kind = RouteKind::Unknown;
    /// ScriptToggle name, Sort key, SlaveSelect/SlaveMultiToggle id, LangSelect code, Unknown data.
    std::string text;
    std::int64_t page = 0;   // *Page routes
    std::size_t index = 0;   // CfgContent
    std::optional<std::string> action, name;  // RuleSetting
    GuestRoute guest;        // Guest
    bool operator==(const CallbackRoute&) const = default;
};

/// Raw callback bytes; invalid UTF-8 is replaced like String::from_utf8_lossy.
CallbackRoute route(std::string_view data);
CallbackRoute route_str(std::string_view raw);

}  // namespace koipy::bot
