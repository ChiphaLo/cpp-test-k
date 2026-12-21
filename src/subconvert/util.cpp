// Port of utils/src/subconvet/util.rs.
#include "koipy/subconvert/util.hpp"

#include <type_traits>
#include <utility>

#include "koipy/strutil.hpp"

namespace koipy::subconvert {

std::string unquote(std::string_view value) { return percent_decode(value); }

std::string unquote_plus(std::string_view value) { return unquote(replace_all(value, "+", " ")); }

bool to_bool(std::string_view value) {
    std::string v = ascii_lower(trim(value));
    return v == "1" || v == "true" || v == "yes" || v == "on";
}

bool value_to_bool(const Value& value) {
    if (value.is_boolean()) return value.get<bool>();
    if (value.is_number()) {
        if (value.is_number_float()) return false;
        if (value.is_number_unsigned()) return value.get<std::uint64_t>() == 1;
        return value.get<std::int64_t>() == 1;
    }
    if (value.is_string()) return to_bool(value.get_ref<const std::string&>());
    return false;
}

std::optional<std::int64_t> str_int_or_none(std::string_view value) { return parse_i64(trim(value)); }

std::optional<std::int64_t> int_or_none(const Value& value) {
    if (value.is_number()) return number_as_i64(value);
    if (value.is_string()) return parse_i64(trim(value.get_ref<const std::string&>()));
    return std::nullopt;
}

std::optional<std::string> b64decode_bytes(std::string_view value) {
    std::u32string chars = utf8_decode(trim(value));
    std::string filtered;
    for (char32_t c : chars) {
        if (c == U'\n' || c == U'\r') continue;
        if (c == U'-') c = U'+';
        if (c == U'_') c = U'/';
        bool alpha = c < 0x80 && ((c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z') || (c >= U'0' && c <= U'9') ||
                                  c == U'+' || c == U'/' || c == U'=');
        if (alpha) filtered.push_back(static_cast<char>(c));
    }
    while (filtered.size() % 4 != 0) filtered.push_back('=');
    return base64_decode(filtered);
}

std::string b64decode_text(std::string_view value) {
    auto bytes = b64decode_bytes(value);
    if (!bytes) return "";
    return utf8_lossy(*bytes);
}

std::string b64decode_component(std::string_view value) { return std::string(trim(b64decode_text(unquote(value)))); }

Value parse_query(std::string_view query) {
    Value out = Value::object();
    if (query.empty()) return out;
    for (const auto& pair : split(query, "&")) {
        if (pair.empty()) continue;
        auto eq = pair.find('=');
        std::string key = eq == std::string::npos ? pair : pair.substr(0, eq);
        std::string val = eq == std::string::npos ? "" : pair.substr(eq + 1);
        out[unquote_plus(key)] = unquote_plus(val);
    }
    return out;
}

namespace {

std::optional<std::uint16_t> parse_port(std::string_view text) {
    if (text.empty()) return std::nullopt;
    for (char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
    }
    auto v = parse_u64(text);
    if (!v || *v > 65535) return std::nullopt;
    return static_cast<std::uint16_t>(*v);
}

struct Netloc {
    std::optional<std::string> username;
    std::optional<std::string> password;
    std::string hostname;
    std::optional<std::uint16_t> port;
};

Netloc split_netloc(std::string_view netloc) {
    Netloc out;
    std::optional<std::string_view> userinfo;
    std::string_view host_port = netloc;
    if (auto idx = netloc.rfind('@'); idx != std::string_view::npos) {
        userinfo = netloc.substr(0, idx);
        host_port = netloc.substr(idx + 1);
    }
    if (userinfo) {
        if (auto idx = userinfo->find(':'); idx != std::string_view::npos) {
            out.username = std::string(userinfo->substr(0, idx));
            out.password = std::string(userinfo->substr(idx + 1));
        } else {
            out.username = std::string(*userinfo);
        }
    }
    std::string host;
    if (!host_port.empty() && host_port[0] == '[') {
        std::string_view inner = host_port.substr(1);
        if (auto idx = inner.find(']'); idx != std::string_view::npos) {
            host = std::string(inner.substr(0, idx));
            std::string_view tail = inner.substr(idx + 1);
            if (!tail.empty() && tail[0] == ':') out.port = parse_port(tail.substr(1));
        } else {
            host = std::string(host_port);
        }
    } else if (auto idx = host_port.rfind(':'); idx != std::string_view::npos) {
        std::string_view tail = host_port.substr(idx + 1);
        host = std::string(host_port.substr(0, idx));
        if (!tail.empty()) out.port = parse_port(tail);
    } else {
        host = std::string(host_port);
    }
    out.hostname = ascii_lower(host);
    return out;
}

bool is_ascii_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_ascii_alnum(char c) { return is_ascii_alpha(c) || (c >= '0' && c <= '9'); }

}  // namespace

UrlSplit urlsplit(std::string_view raw) {
    std::string_view rest = raw;
    UrlSplit out;
    if (auto idx = rest.find(':'); idx != std::string_view::npos) {
        std::string_view candidate = rest.substr(0, idx);
        bool valid = !candidate.empty() && is_ascii_alpha(candidate[0]);
        for (char c : candidate) {
            if (!(is_ascii_alnum(c) || c == '+' || c == '-' || c == '.')) valid = false;
        }
        if (valid) {
            out.scheme = ascii_lower(candidate);
            rest = rest.substr(idx + 1);
        }
    }
    if (auto idx = rest.find('#'); idx != std::string_view::npos) {
        out.fragment = std::string(rest.substr(idx + 1));
        rest = rest.substr(0, idx);
    }
    if (auto idx = rest.find('?'); idx != std::string_view::npos) {
        out.query = std::string(rest.substr(idx + 1));
        rest = rest.substr(0, idx);
    }
    std::string_view netloc;
    if (rest.substr(0, 2) == "//") {
        std::string_view after = rest.substr(2);
        std::size_t end = after.find_first_of("/?#");
        if (end == std::string_view::npos) end = after.size();
        netloc = after.substr(0, end);
        rest = after.substr(end);
    }
    Netloc n = split_netloc(netloc);
    out.username = n.username;
    out.password = n.password;
    out.hostname = n.hostname;
    out.port = n.port;
    out.path = std::string(rest);
    return out;
}

std::pair<std::string, std::optional<std::uint16_t>> split_host_port(std::string_view host_port,
                                                                     std::optional<std::uint16_t> default_port) {
    Netloc n = split_netloc(host_port);
    return {n.hostname, n.port ? n.port : default_port};
}

std::pair<std::string, std::string> split_fragment(std::string_view raw) {
    if (auto idx = raw.find('#'); idx != std::string_view::npos) {
        return {std::string(raw.substr(0, idx)), unquote(raw.substr(idx + 1))};
    }
    return {std::string(raw), ""};
}

std::pair<std::string, std::string> split_userinfo_hostport(std::string_view value) {
    if (auto idx = value.rfind('@'); idx != std::string_view::npos) {
        return {std::string(value.substr(0, idx)), std::string(value.substr(idx + 1))};
    }
    return {"", std::string(value)};
}

std::string default_name(std::string_view ptype, std::string_view server, std::optional<std::uint16_t> port) {
    std::string out = std::string(ptype) + " " + std::string(server);
    if (port) out += ":" + std::to_string(*port);
    return out;
}

std::string name(std::string_view fragment, std::string_view ptype, std::string_view server,
                 std::optional<std::uint16_t> port) {
    if (fragment.empty()) return default_name(ptype, server, port);
    return std::string(fragment);
}

namespace {

// Source keys are unique, so entries are appended without the ordered_map
// lookup that operator[] does for every key. With an rvalue source the
// values are moved instead of copied.
template <class Source>
Proxy normalize_proxy_impl(Source&& proxy) {
    constexpr bool kMove =
        !std::is_lvalue_reference_v<Source> && !std::is_const_v<std::remove_reference_t<Source>>;
    Value normalized = Value::object();
    if (!proxy.is_object()) return normalized;
    auto& out = normalized.get_ref<Value::object_t&>();
    out.reserve(proxy.size());
    for (auto it = proxy.begin(); it != proxy.end(); ++it) {
        auto& v = it.value();
        if (v.is_null()) continue;
        if (v.is_string() && v.template get_ref<const std::string&>().empty()) continue;
        if (v.is_array() && v.empty()) continue;
        if (v.is_object()) {
            if (v.empty()) continue;
            Value inner;
            if constexpr (kMove) {
                inner = normalize_proxy_impl(std::move(v));
            } else {
                inner = normalize_proxy_impl(std::as_const(v));
            }
            if (inner.empty()) continue;
            out.emplace_back(it.key(), std::move(inner));
            continue;
        }
        if constexpr (kMove) {
            out.emplace_back(it.key(), std::move(v));
        } else {
            out.emplace_back(it.key(), v);
        }
    }
    if (Value* t = get_mut(normalized, "type"); t && t->is_string()) {
        auto& text = t->get_ref<std::string&>();
        for (char& c : text)
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    if (Value* p = get_mut(normalized, "port")) {
        if (auto parsed = int_or_none(*p)) *p = *parsed;
    }
    return normalized;
}

}  // namespace

Proxy normalize_proxy(const Proxy& proxy) { return normalize_proxy_impl(proxy); }
Proxy normalize_proxy(Proxy&& proxy) { return normalize_proxy_impl(std::move(proxy)); }

}  // namespace koipy::subconvert
