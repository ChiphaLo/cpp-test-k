// Port of bot/src/webapi/{mod,auth,envelope}.rs: the password-protected Web API
// for reading and editing the configuration.
//
// handle_request() is the whole API without network I/O, so it can be tested
// offline; WebApiServer (webapi_server.hpp) serves it over HTTP/1.1 with
// Boost.Beast, optionally behind TLS.
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "koipy/bot/state.hpp"
#include "koipy/config/model.hpp"
#include "koipy/value.hpp"

namespace koipy::bot::webapi {

// ---------------------------------------------------------------- auth.rs

inline constexpr double AUTH_WINDOW_SECONDS = 60.0;
inline constexpr std::int64_t AUTH_MAX_FAILURES = 8;
inline constexpr double AUTH_LOCK_SECONDS = 300.0;

struct AuthFailState {
    std::int64_t count = 0;
    double window_start = 0.0;
    double lock_until = 0.0;
    double last_failure = 0.0;
    bool operator==(const AuthFailState&) const = default;
};

// Failed-attempt table keyed by client (the peer address).
class AuthFailBook {
public:
    // Drops entries that are unlocked and whose last failure is older than two windows.
    void prune(double now);
    // Remaining lockout in whole seconds (at least 1 while locked), else 0.
    std::int64_t lockout_seconds(const std::string& client, double now) const;
    void record_failure(const std::string& client, double now);
    void clear(const std::string& client);

    std::optional<AuthFailState> state_of(const std::string& client) const;
    void insert(const std::string& client, AuthFailState state) { states_[client] = state; }

private:
    std::unordered_map<std::string, AuthFailState> states_;
};

struct AuthOutcome {
    enum class Kind { Allow, Locked, Unauthorized };
    Kind kind = Kind::Unauthorized;
    std::int64_t retry_after = 0;  // Locked only

    static AuthOutcome allow() { return {Kind::Allow, 0}; }
    static AuthOutcome locked(std::int64_t s) { return {Kind::Locked, s}; }
    static AuthOutcome unauthorized() { return {Kind::Unauthorized, 0}; }
    bool operator==(const AuthOutcome&) const = default;
};

// Checks the lockout, then compares the password in constant time.
AuthOutcome authorize(AuthFailBook& book, std::string_view configured_password, std::string_view input_password,
                      const std::string& client, double now);

// ------------------------------------------------------------ envelope.rs

using Headers = std::vector<std::pair<std::string, std::string>>;

// {"success": true, "data": data}; a null `data` is left out.
Value ok_response(Value data);
Value ok_empty();
// {"success": false, "error": message[, "details": details]}.
Value err_response(std::string_view message, std::optional<Value> details = std::nullopt);
// Trimmed, non-empty, de-duplicated allowOrigins; "*" is dropped with a warning.
std::vector<std::string> allowed_origins(const config::WebApiCfg& web_cfg);
// CORS headers when `origin` is allowed, else none.
Headers cors_headers(std::optional<std::string_view> origin, const std::vector<std::string>& allowed);
Headers security_headers();
// webapi.address → (host, port); defaults 127.0.0.1 and 8899.
std::pair<std::string, std::uint16_t> resolve_bind_address(std::string_view address);
// A JSON-schema-like description inferred from a value.
Value schema_of(const Value& value);

// ----------------------------------------------------------------- mod.rs

struct ApiRequest {
    std::string method;
    std::string path;
    std::map<std::string, std::string> query;
    std::map<std::string, std::string> headers;
    std::string body;

    ApiRequest() = default;
    ApiRequest(std::string m, std::string p) : method(std::move(m)), path(std::move(p)) {}
    // Case-insensitive header lookup.
    std::optional<std::string_view> header(std::string_view name) const;
};

struct ApiResponse {
    std::uint16_t status = 200;
    std::string content_type;
    std::string body;
    Headers extra_headers;

    static ApiResponse json(std::uint16_t status, const Value& value);
    static ApiResponse yaml(std::string body);
    std::optional<std::string_view> header(std::string_view name) const;
};

// Shared by all requests of one server: the lockout table and the config edit lock.
struct WebApiState {
    std::mutex book_mu;
    AuthFailBook book;
    std::mutex lock;
};

std::string access_password(const config::KoiConfig& cfg);
// "a.b" → "$.a.b"; a string starting with '$' is kept; else "path is required".
// Throws std::invalid_argument.
std::string normalize_path(const Value* path);
// to_dict_value(true) with YAML key names.
Value serialize_cfg(const config::KoiConfig& cfg);
// Throws std::invalid_argument("config payload must be a JSON object") or the patch error.
config::KoiConfig validate_cfg_obj(const Value& candidate);

// Handles one request (no network I/O). `client` keys the lockout; `now` is in seconds.
ApiResponse handle_request(AppState& state, WebApiState& api, const ApiRequest& req, const std::string& client,
                           double now);
// Adds CORS headers for an allowed Origin and the security headers not already set.
void decorate(ApiResponse& resp, const ApiRequest& req, const config::KoiConfig& cfg);

// "a=1&b=2" → map; pairs without '=' are skipped and nothing is percent-decoded, as upstream.
std::map<std::string, std::string> parse_query(std::string_view query);

}  // namespace koipy::bot::webapi
