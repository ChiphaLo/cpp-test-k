// Port of bot/src/query/{callback_uri,keyboard,api}.rs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/value.hpp"

namespace koipy::localization {
class LanguagePack;
}

namespace koipy::bot {

// --- callback_uri.rs ---

inline constexpr std::string_view KOIPY_SCHEME = "koipy";

struct ParsedCallback {
    std::optional<std::string> path;
    std::map<std::string, std::string> params;
    bool operator==(const ParsedCallback&) const = default;
};

std::string_view strip_scheme(std::string_view cb);
std::pair<std::string, std::string> split_path_query(std::string_view rest);
std::string quote_plus(std::string_view s);
std::string unquote_plus(std::string_view s);
std::vector<std::pair<std::string, std::string>> parse_qs(std::string_view query, bool keep_blank_values);
// Parameters whose value is nullopt are skipped.
std::string build_callback_uri(std::string_view path,
                               const std::vector<std::pair<std::string, std::optional<std::string>>>& params);
std::string build_from_api(std::string_view api_value, const std::vector<std::pair<std::string, std::string>>& params);
ParsedCallback parse_callback(std::string_view cb);

// --- keyboard.rs ---

inline constexpr std::size_t CALLBACK_DATA_MAX_LENGTH = 64;
inline constexpr std::string_view BLANK_BTN = "        ";

struct InlineButton {
    std::string text;
    std::string callback_data;
    std::optional<std::string> url;

    // Visible text passes through loc_button (color markers stripped).
    static InlineButton localized(std::string_view text, std::string callback_data);
    static InlineButton url_button(std::string_view text, std::string url);
    static InlineButton blank();
    bool operator==(const InlineButton&) const = default;
};

using Keyboard = std::vector<std::vector<InlineButton>>;

std::string build_callback_data(std::string_view contentprefix, std::string_view split, std::string_view call_ct);
Keyboard build_content_keyboard(const std::vector<std::string>& content, std::string_view contentprefix,
                                std::string_view split, std::size_t start_idx, std::size_t end_idx,
                                std::size_t column, const std::vector<std::string>* call_content);

struct PageLang {
    std::string page, page1, page2, page3, page4, page5, page6;
    static PageLang from_pack(const localization::LanguagePack& pack);
};

Keyboard page_frame(const PageLang& page_lang, std::string_view pageprefix, std::string_view contentprefix,
                    const std::vector<std::string>& content, std::string_view split, std::int64_t page,
                    std::size_t row, std::size_t column, const std::vector<std::string>* call_content);

struct ConfigButtonLabel {
    static constexpr std::size_t MAX_LENGTH = 64;
    static constexpr std::size_t SHORT_PRIMARY = 12;
    static std::string render(std::size_t index, const Value& item);
};

// --- api.rs ---

namespace api {
inline constexpr std::string_view GUEST = "/api/g/";
inline constexpr std::string_view STOP = "/api/speed/stop";
inline constexpr std::string_view SLAVE_PAGE = "/api/s/page/";
inline constexpr std::string_view SLAVE_CONTENT = "/api/gsid";
inline constexpr std::string_view SLAVE_MULTI_PAGE = "/api/sm/page/";
inline constexpr std::string_view SLAVE_MULTI_CONTENT = "/api/sm/gsid";
inline constexpr std::string_view SLAVE_MULTI_OK = "/api/sm/ok";
inline constexpr std::string_view KEYBOARD_CLOSE = "/api/close";
inline constexpr std::string_view SORT = "/api/sort/";
inline constexpr std::string_view SCRIPT = "/api/script?show=";
inline constexpr std::string_view SCRIPT_PAGE = "/api/script/page/";
inline constexpr std::string_view SCRIPT_OK = "/api/script?action=ok";
inline constexpr std::string_view SELECT_OK = "/api/ok";
inline constexpr std::string_view REVERSE = "/api/button/reverse";
inline constexpr std::string_view NYD = "/api/button/nyd";
inline constexpr std::string_view CANCEL = "/api/cancel";
inline constexpr std::string_view ALIVE = "/api/alive";
inline constexpr std::string_view ONLYTOPO = "/api/script?action=topo";
inline constexpr std::string_view UDPTYPE = "/api/udptype";
inline constexpr std::string_view HIJACK = "/api/hijackdetect";
inline constexpr std::string_view ONLYSPEED = "/api/speed";
inline constexpr std::string_view ONLYUSPEED = "/api/uspeed";
inline constexpr std::string_view OKPAGE = "/api/script?action=okpage";
inline constexpr std::string_view ALL = "/api/script?action=fulltest";
inline constexpr std::string_view SORT_ORIGIN = "/api/sort/origin";
inline constexpr std::string_view SORT_HTTP = "/api/sort/http";
inline constexpr std::string_view SORT_RHTTP = "/api/sort/rhttp";
inline constexpr std::string_view SORT_ASPEED = "/api/sort/aspeed";
inline constexpr std::string_view SORT_ARSPEED = "/api/sort/arspeed";
inline constexpr std::string_view SORT_MSPEED = "/api/sort/mspeed";
inline constexpr std::string_view SORT_MRSPEED = "/api/sort/mrspeed";
inline constexpr std::string_view SORT_RTT = "/api/sort/rtt";
inline constexpr std::string_view SORT_RRTT = "/api/sort/rrtt";
inline constexpr std::string_view BACK = "/api/back";
inline constexpr std::string_view CFG_CT = "/api/config";
inline constexpr std::string_view CFG_CT2 = "/api/config?c=";
inline constexpr std::string_view CFG_DEL = "/api/config/del";
inline constexpr std::string_view CFG_NEW = "/api/config/new";
inline constexpr std::string_view CFG_EDIT = "/api/config/edit";
inline constexpr std::string_view CFG_PRESAVE = "/api/config/presave";
inline constexpr std::string_view CFG_PAGE = "/api/config/page/";
inline constexpr std::string_view CFG_SAVE = "/api/config/save";
inline constexpr std::string_view CFG_RELOAD = "/api/config/reload";
inline constexpr std::string_view CFG_RELOAD_PAGE = "/api/config/reloadPage";
inline constexpr std::string_view CFG_SAVE_AND_RELOAD = "/api/config/saveAndReload";
inline constexpr std::string_view CHANGE_STATUS = "/api/changeStatus";
inline constexpr std::string_view CLOSE = "/api/close";
inline constexpr std::string_view SPEED_STOP = "/api/speed?action=stop";
inline constexpr std::string_view SPEED_REALTIME = "/api/speed?action=realtime";
inline constexpr std::string_view SPEED_REALTIME2 = "/api/speed?action=normal";
inline constexpr std::string_view COMEBACK = "/api/config/comeback";
inline constexpr std::string_view DEMO_IMAGE = "/api/demo/image";
inline constexpr std::string_view RULE_SETTING = "/api/rule?name=";
inline constexpr std::string_view RULE_SETTING_PAGE = "/api/rule?page=";
inline constexpr std::string_view RULE_CLOSE = "/api/rule/close";
inline constexpr std::string_view RULE_NEW = "/api/rule/new";
inline constexpr std::string_view LANG_SELECT = "/api/lang?code=";
inline constexpr std::string_view LICENSE_ABOUT = "/api/license/about";
}  // namespace api

}  // namespace koipy::bot
