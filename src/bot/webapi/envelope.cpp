// Port of bot/src/webapi/envelope.rs.
#include <algorithm>
#include <cctype>

#include "koipy/bot/webapi.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot::webapi {

namespace {

constexpr const char* DEFAULT_HOST = "127.0.0.1";
constexpr std::uint16_t DEFAULT_PORT = 8899;

// Rust `str::parse::<u16>()`: an optional '+', then one or more ASCII digits, at most 65535.
std::optional<std::uint16_t> parse_u16(std::string_view s) {
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    if (s.empty()) return std::nullopt;
    std::uint32_t value = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + static_cast<std::uint32_t>(c - '0');
        if (value > 65535) return std::nullopt;
    }
    return static_cast<std::uint16_t>(value);
}

// The host and port the `url` crate reports for an http(s) URL: host_str() keeps
// IPv6 brackets and lowercases names, and port() is empty for the scheme's default port.
// Returns nullopt where Url::parse would fail.
std::optional<std::pair<std::string, std::optional<std::uint16_t>>> parse_http_url(std::string_view rest,
                                                                                     std::uint16_t scheme_port) {
    const auto end = rest.find_first_of("/?#\\");
    std::string_view authority = rest.substr(0, end);
    if (const auto at = authority.rfind('@'); at != std::string_view::npos) authority.remove_prefix(at + 1);
    std::string_view host, port_text;
    bool has_port = false;
    if (!authority.empty() && authority.front() == '[') {
        const auto close = authority.find(']');
        if (close == std::string_view::npos) return std::nullopt;
        host = authority.substr(0, close + 1);
        const auto tail = authority.substr(close + 1);
        if (!tail.empty()) {
            if (tail.front() != ':') return std::nullopt;
            has_port = true;
            port_text = tail.substr(1);
        }
    } else {
        const auto colon = authority.find(':');
        host = authority.substr(0, colon);
        if (colon != std::string_view::npos) {
            has_port = true;
            port_text = authority.substr(colon + 1);
        }
    }
    if (host.empty() || host == "[]") return std::nullopt;
    std::optional<std::uint16_t> port;
    if (has_port && !port_text.empty()) {
        // The url crate takes digits only (no '+').
        if (!std::all_of(port_text.begin(), port_text.end(), [](char c) { return c >= '0' && c <= '9'; }))
            return std::nullopt;
        auto parsed = parse_u16(port_text);
        if (!parsed) return std::nullopt;
        if (*parsed != scheme_port) port = parsed;
    }
    return std::make_pair(ascii_lower(host), port);
}

}  // namespace

Value ok_response(Value data) {
    Value payload = Value::object();
    payload["success"] = true;
    if (!data.is_null()) payload["data"] = std::move(data);
    return payload;
}

Value ok_empty() {
    Value payload = Value::object();
    payload["success"] = true;
    return payload;
}

Value err_response(std::string_view message, std::optional<Value> details) {
    Value payload = Value::object();
    payload["success"] = false;
    payload["error"] = std::string(message);
    if (details) payload["details"] = std::move(*details);
    return payload;
}

std::vector<std::string> allowed_origins(const config::WebApiCfg& web_cfg) {
    std::vector<std::string> cleaned;
    for (const auto& origin : web_cfg.allowOrigins) {
        const auto trimmed = trim(origin);
        if (!trimmed.empty()) cleaned.emplace_back(trimmed);
    }
    if (std::find(cleaned.begin(), cleaned.end(), "*") != cleaned.end()) {
        log::warn("Ignoring insecure wildcard in `webapi.allowOrigins` for management API.");
        cleaned.erase(std::remove(cleaned.begin(), cleaned.end(), "*"), cleaned.end());
    }
    std::vector<std::string> seen;
    for (auto& origin : cleaned) {
        if (std::find(seen.begin(), seen.end(), origin) == seen.end()) seen.push_back(std::move(origin));
    }
    return seen;
}

Headers cors_headers(std::optional<std::string_view> origin, const std::vector<std::string>& allowed) {
    if (!origin || std::find(allowed.begin(), allowed.end(), *origin) == allowed.end()) return {};
    return {
        {"Access-Control-Allow-Origin", std::string(*origin)},
        {"Access-Control-Allow-Credentials", "true"},
        {"Access-Control-Allow-Headers", "Content-Type, X-Access-Password"},
        {"Access-Control-Allow-Methods", "GET,POST,PUT,PATCH,DELETE,OPTIONS"},
        {"Vary", "Origin"},
    };
}

Headers security_headers() {
    return {
        {"X-Content-Type-Options", "nosniff"},
        {"Referrer-Policy", "no-referrer"},
        {"Permissions-Policy", "geolocation=(), microphone=(), camera=()"},
        {"X-Frame-Options", "DENY"},
        {"Content-Security-Policy",
         "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; "
         "connect-src 'self'; font-src 'self' data:; object-src 'none'; base-uri 'self'; form-action 'self'; "
         "frame-ancestors 'none'"},
    };
}

std::pair<std::string, std::uint16_t> resolve_bind_address(std::string_view address) {
    const std::string_view raw = trim(address);
    if (raw.empty()) return {DEFAULT_HOST, DEFAULT_PORT};

    const bool http = raw.rfind("http://", 0) == 0;
    const bool https = raw.rfind("https://", 0) == 0;
    if (http || https) {
        const auto rest = raw.substr(http ? 7 : 8);
        if (auto parsed = parse_http_url(rest, http ? 80 : 443)) {
            return {parsed->first, parsed->second.value_or(DEFAULT_PORT)};
        }
        return {DEFAULT_HOST, DEFAULT_PORT};
    }

    if (raw.front() == '[') {
        const auto rest = raw.substr(1);
        const auto end = rest.find(']');
        if (end != std::string_view::npos && end > 0) {
            const std::string host(rest.substr(0, end));
            const auto tail = rest.substr(end + 1);
            if (!tail.empty() && tail.front() == ':') {
                if (auto port = parse_u16(tail.substr(1)); port && *port >= 1) return {host, *port};
            }
            return {host, DEFAULT_PORT};
        }
    }

    if (const auto colon = raw.rfind(':'); colon != std::string_view::npos) {
        const auto host = raw.substr(0, colon);
        if (!host.empty()) {
            if (auto port = parse_u16(raw.substr(colon + 1)); port && *port >= 1) return {std::string(host), *port};
        }
    }

    if (auto port = parse_u16(raw); port && *port >= 1) return {DEFAULT_HOST, *port};
    return {std::string(raw), DEFAULT_PORT};
}

Value schema_of(const Value& value) {
    Value out = Value::object();
    if (value.is_object()) {
        Value properties = Value::object();
        for (auto it = value.begin(); it != value.end(); ++it) properties[it.key()] = schema_of(it.value());
        out["type"] = "object";
        out["properties"] = std::move(properties);
    } else if (value.is_array()) {
        out["type"] = "array";
        if (value.empty()) {
            Value unknown = Value::object();
            unknown["type"] = "unknown";
            out["items"] = std::move(unknown);
        } else {
            out["items"] = schema_of(value.front());
        }
    } else if (value.is_boolean()) {
        out["type"] = "boolean";
    } else if (value.is_number_integer()) {
        out["type"] = "integer";
    } else if (value.is_number()) {
        out["type"] = "number";
    } else if (value.is_null()) {
        out["type"] = "null";
    } else {
        out["type"] = "string";
    }
    return out;
}

}  // namespace koipy::bot::webapi
