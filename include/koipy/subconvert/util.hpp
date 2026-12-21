// URL / base64 / query helpers for subscription parsing (port of subconvet/util.rs).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "koipy/value.hpp"

namespace koipy::subconvert {

// A proxy entry is an ordered mapping.
using Proxy = Value;

std::string unquote(std::string_view value);
std::string unquote_plus(std::string_view value);
bool to_bool(std::string_view value);
bool value_to_bool(const Value& value);
std::optional<std::int64_t> int_or_none(const Value& value);
std::optional<std::int64_t> str_int_or_none(std::string_view value);
std::optional<std::string> b64decode_bytes(std::string_view value);
std::string b64decode_text(std::string_view value);
std::string b64decode_component(std::string_view value);
Value parse_query(std::string_view query);

struct UrlSplit {
    std::string scheme;
    std::optional<std::string> username;
    std::optional<std::string> password;
    std::string hostname;
    std::optional<std::uint16_t> port;
    std::string path;
    std::string query;
    std::string fragment;
};

UrlSplit urlsplit(std::string_view raw);
std::pair<std::string, std::optional<std::uint16_t>> split_host_port(std::string_view host_port,
                                                                     std::optional<std::uint16_t> default_port);
std::pair<std::string, std::string> split_fragment(std::string_view raw);
std::pair<std::string, std::string> split_userinfo_hostport(std::string_view value);
std::string default_name(std::string_view ptype, std::string_view server, std::optional<std::uint16_t> port);
std::string name(std::string_view fragment, std::string_view ptype, std::string_view server,
                 std::optional<std::uint16_t> port);
Proxy normalize_proxy(const Proxy& proxy);
Proxy normalize_proxy(Proxy&& proxy);

}  // namespace koipy::subconvert
