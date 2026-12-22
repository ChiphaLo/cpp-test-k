// Ported from bot/src/webapi/{auth,envelope,mod}.rs tests, plus C++ additions.
#include "koipy/bot/webapi.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include <unistd.h>

#include "koipy/bot/state.hpp"
#include "koipy/config/loader.hpp"

using namespace koipy;
using namespace koipy::bot;
using namespace koipy::bot::webapi;

namespace {

AppState state_with_password(const std::string& password) {
    config::KoiConfig cfg;
    cfg.webapi.enable = true;
    cfg.webapi.password = password;
    return AppState(std::move(cfg), builtin_language());
}

ApiRequest authed(const std::string& method, const std::string& path, const std::string& body = "") {
    ApiRequest req(method, path);
    req.headers["X-Access-Password"] = "pw";
    req.body = body;
    return req;
}

Value body_of(const ApiResponse& resp) { return Value::parse(resp.body); }

bool has_header(const ApiResponse& resp, const std::string& name, const std::string& value_part = "") {
    for (const auto& [k, v] : resp.extra_headers) {
        if (k == name && v.find(value_part) != std::string::npos) return true;
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------- auth.rs

TEST(WebApiAuth, AllowsWithCorrectPasswordAndClearsFailures) {
    AuthFailBook book;
    EXPECT_EQ(authorize(book, "pw", "wrong", "c1", 100.0), AuthOutcome::unauthorized());
    EXPECT_EQ(authorize(book, "pw", "pw", "c1", 101.0), AuthOutcome::allow());
    EXPECT_FALSE(book.state_of("c1").has_value());
}

TEST(WebApiAuth, LocksAfterEightFailuresWithinWindow) {
    AuthFailBook book;
    for (int i = 0; i < 7; ++i) EXPECT_EQ(authorize(book, "pw", "bad", "c1", 100.0 + i), AuthOutcome::unauthorized());
    EXPECT_EQ(authorize(book, "pw", "bad", "c1", 107.0), AuthOutcome::unauthorized());
    const auto state = book.state_of("c1");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->count, 0);
    EXPECT_DOUBLE_EQ(state->lock_until, 107.0 + AUTH_LOCK_SECONDS);
    EXPECT_EQ(authorize(book, "pw", "pw", "c1", 110.0), AuthOutcome::locked(297));
}

TEST(WebApiAuth, LockExpiresAndWindowResets) {
    AuthFailBook book;
    for (int i = 0; i < 8; ++i) (void)authorize(book, "pw", "bad", "c1", 100.0 + i);
    EXPECT_EQ(authorize(book, "pw", "pw", "c1", 408.0), AuthOutcome::allow());
}

TEST(WebApiAuth, StaleWindowResetsCount) {
    AuthFailBook book;
    for (int i = 0; i < 5; ++i) (void)authorize(book, "pw", "bad", "c1", 100.0 + i);
    for (int i = 0; i < 4; ++i) (void)authorize(book, "pw", "bad", "c1", 200.0 + i);
    ASSERT_TRUE(book.state_of("c1").has_value());
    EXPECT_EQ(book.state_of("c1")->count, 4);
}

TEST(WebApiAuth, PruneRemovesOnlyStaleEntries) {
    AuthFailBook book;
    book.record_failure("fresh", 100.0);
    book.insert("stale", AuthFailState{1, 0.0, 0.0, 0.0});
    book.prune(200.0);
    EXPECT_TRUE(book.state_of("fresh").has_value());
    EXPECT_FALSE(book.state_of("stale").has_value());
}

TEST(WebApiAuth, EmptyConfiguredPasswordIsRejectedByAuthorize) {
    AuthFailBook book;
    EXPECT_EQ(authorize(book, "", "anything", "c1", 0.0), AuthOutcome::unauthorized());
}

// ------------------------------------------------------------ envelope.rs

TEST(WebApiEnvelope, OkEnvelopeOmitsNullData) {
    EXPECT_EQ(ok_empty(), Value::parse(R"({"success":true})"));
    EXPECT_EQ(ok_response(Value::parse(R"({"a":1})")), Value::parse(R"({"success":true,"data":{"a":1}})"));
    EXPECT_EQ(ok_response(Value()), Value::parse(R"({"success":true})"));
}

TEST(WebApiEnvelope, ErrEnvelopeDetailsOptional) {
    EXPECT_EQ(err_response("bad"), Value::parse(R"({"success":false,"error":"bad"})"));
    EXPECT_EQ(err_response("bad", Value("why")), Value::parse(R"({"success":false,"error":"bad","details":"why"})"));
}

TEST(WebApiEnvelope, WildcardOriginIsDropped) {
    config::WebApiCfg cfg;
    cfg.allowOrigins = {"*", "http://a.b", "http://a.b"};
    EXPECT_EQ(allowed_origins(cfg), std::vector<std::string>{"http://a.b"});
}

TEST(WebApiEnvelope, CorsHeadersOnlyForAllowedOrigin) {
    const std::vector<std::string> allowed{"http://ok"};
    EXPECT_TRUE(cors_headers("http://no", allowed).empty());
    EXPECT_TRUE(cors_headers(std::nullopt, allowed).empty());
    const auto headers = cors_headers("http://ok", allowed);
    const auto has = [&](const std::string& k, const std::string& v) {
        return std::find(headers.begin(), headers.end(), std::make_pair(k, v)) != headers.end();
    };
    EXPECT_TRUE(has("Access-Control-Allow-Origin", "http://ok"));
    EXPECT_TRUE(has("Vary", "Origin"));
}

TEST(WebApiEnvelope, BindAddressVariants) {
    using P = std::pair<std::string, std::uint16_t>;
    EXPECT_EQ(resolve_bind_address(""), P("127.0.0.1", 8899));
    EXPECT_EQ(resolve_bind_address("9000"), P("127.0.0.1", 9000));
    EXPECT_EQ(resolve_bind_address("0.0.0.0:1234"), P("0.0.0.0", 1234));
    EXPECT_EQ(resolve_bind_address("http://1.2.3.4:5678"), P("1.2.3.4", 5678));
    EXPECT_EQ(resolve_bind_address("https://a.b"), P("a.b", 8899));
    EXPECT_EQ(resolve_bind_address("[::1]:7777"), P("::1", 7777));
    EXPECT_EQ(resolve_bind_address("[::1]"), P("::1", 8899));
    EXPECT_EQ(resolve_bind_address("hostonly"), P("hostonly", 8899));
    EXPECT_EQ(resolve_bind_address("host:abc"), P("host:abc", 8899));
}

TEST(WebApiEnvelope, BindAddressUrlQuirks) {
    using P = std::pair<std::string, std::uint16_t>;
    // The url crate drops a port that equals the scheme's default, so the API default applies.
    EXPECT_EQ(resolve_bind_address("http://1.2.3.4:80"), P("1.2.3.4", 8899));
    EXPECT_EQ(resolve_bind_address("https://Host.Example:8443/path"), P("host.example", 8443));
    EXPECT_EQ(resolve_bind_address("http://[::1]:9001"), P("[::1]", 9001));
    EXPECT_EQ(resolve_bind_address("http://:9001"), P("127.0.0.1", 8899));
    EXPECT_EQ(resolve_bind_address("  0  "), P("0", 8899));
    EXPECT_EQ(resolve_bind_address("+9000"), P("127.0.0.1", 9000));
}

TEST(WebApiEnvelope, SchemaTypes) {
    EXPECT_EQ(schema_of(Value::parse(R"({"a":1})")),
              Value::parse(R"({"type":"object","properties":{"a":{"type":"integer"}}})"));
    EXPECT_EQ(schema_of(Value::parse("[1.5]")), Value::parse(R"({"type":"array","items":{"type":"number"}})"));
    EXPECT_EQ(schema_of(Value(true)), Value::parse(R"({"type":"boolean"})"));
    EXPECT_EQ(schema_of(Value()), Value::parse(R"({"type":"null"})"));
    EXPECT_EQ(schema_of(Value::array()), Value::parse(R"({"type":"array","items":{"type":"unknown"}})"));
    EXPECT_EQ(schema_of(Value("s")), Value::parse(R"({"type":"string"})"));
}

TEST(WebApiEnvelope, SecurityHeadersMatchUpstream) {
    const auto headers = security_headers();
    ASSERT_EQ(headers.size(), 5u);
    EXPECT_EQ(headers[4].second,
              "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; "
              "connect-src 'self'; font-src 'self' data:; object-src 'none'; base-uri 'self'; form-action 'self'; "
              "frame-ancestors 'none'");
}

// ----------------------------------------------------------------- mod.rs

TEST(WebApi, HealthIsOpenAndEnveloped) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto resp = handle_request(state, api, ApiRequest("GET", "/api/health"), "c", 0.0);
    EXPECT_EQ(resp.status, 200);
    EXPECT_EQ(resp.body, R"({"success":true,"data":{"status":"ok"}})");
    EXPECT_EQ(resp.content_type, "application/json");
}

TEST(WebApi, MissingPasswordConfigRefusesService) {
    auto state = state_with_password("");
    WebApiState api;
    EXPECT_EQ(handle_request(state, api, ApiRequest("GET", "/api/config"), "c", 0.0).status, 503);
    auto blank = state_with_password("   ");
    EXPECT_EQ(handle_request(blank, api, ApiRequest("GET", "/api/config"), "c", 0.0).status, 503);
}

TEST(WebApi, WrongPasswordThenLockout) {
    auto state = state_with_password("pw");
    WebApiState api;
    ApiRequest req("GET", "/api/config");
    req.headers["X-Access-Password"] = "bad";
    for (int i = 0; i < 8; ++i) EXPECT_EQ(handle_request(state, api, req, "c", 100.0).status, 401);
    const auto resp = handle_request(state, api, req, "c", 100.0);
    EXPECT_EQ(resp.status, 429);
    EXPECT_TRUE(has_header(resp, "Retry-After", "300"));
    EXPECT_EQ(body_of(resp)["details"], "retry after 300s");
    // Another client is not locked.
    EXPECT_EQ(handle_request(state, api, authed("GET", "/api/config"), "other", 100.0).status, 200);
}

// Each connection has a new source port; the lockout must follow the address.
TEST(WebApi, LockoutCountsPerAddressNotPerConnection) {
    auto state = state_with_password("pw");
    WebApiState api;
    ApiRequest req("GET", "/api/config");
    req.headers["X-Access-Password"] = "bad";
    for (int i = 0; i < 8; ++i)
        EXPECT_EQ(handle_request(state, api, req, "127.0.0.1:" + std::to_string(40000 + i), 100.0).status, 401);
    EXPECT_EQ(handle_request(state, api, authed("GET", "/api/config"), "127.0.0.1:50000", 100.0).status, 429);
    for (int i = 0; i < 8; ++i)
        EXPECT_EQ(handle_request(state, api, req, "[::1]:" + std::to_string(40000 + i), 100.0).status, 401);
    EXPECT_EQ(handle_request(state, api, authed("GET", "/api/config"), "[::1]:50001", 100.0).status, 429);
    EXPECT_EQ(handle_request(state, api, authed("GET", "/api/config"), "10.0.0.2:50002", 100.0).status, 200);
}

TEST(WebApi, GetConfigReturnsEnvelopedConfig) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto resp = handle_request(state, api, authed("GET", "/api/config"), "c", 0.0);
    EXPECT_EQ(resp.status, 200);
    const auto body = body_of(resp);
    EXPECT_EQ(body["success"], true);
    EXPECT_TRUE(body["data"]["config"].is_object());
}

TEST(WebApi, PatchPathSetAndGetRoundtrip) {
    auto state = state_with_password("pw");
    WebApiState api;
    auto resp = handle_request(
        state, api, authed("PATCH", "/api/config/path", R"({"op":"set","path":"network.userAgent","value":"UA/1.0"})"),
        "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_EQ(state.config()->network.userAgent, "UA/1.0");
    resp = handle_request(state, api, authed("PATCH", "/api/config/path", R"({"op":"get","path":"network.userAgent"})"),
                          "c", 0.0);
    ASSERT_EQ(resp.status, 200);
    const auto body = body_of(resp);
    EXPECT_EQ(body["data"]["path"], "$.network.userAgent");
    EXPECT_EQ(body["data"]["value"], "UA/1.0");
}

TEST(WebApi, PathRequiresDollarPrefixNormalization) {
    const Value ab("a.b"), dollar(" $.a"), blank("  "), number(3);
    EXPECT_EQ(normalize_path(&ab), "$.a.b");
    EXPECT_EQ(normalize_path(&dollar), "$.a");
    EXPECT_THROW(normalize_path(&blank), std::invalid_argument);
    EXPECT_THROW(normalize_path(nullptr), std::invalid_argument);
    EXPECT_THROW(normalize_path(&number), std::invalid_argument);
}

TEST(WebApi, UnsupportedOpIsRejected) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto resp =
        handle_request(state, api, authed("PATCH", "/api/config/path", R"({"op":"frobnicate","path":"a"})"), "c", 0.0);
    EXPECT_EQ(resp.status, 400);
    EXPECT_EQ(body_of(resp)["error"], "unsupported op, expected get/set/del");
}

TEST(WebApi, ValidateRejectsNonObjectPayload) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto resp = handle_request(state, api, authed("POST", "/api/config/validate", "[1,2,3]"), "c", 0.0);
    EXPECT_EQ(resp.status, 400);
    const auto body = body_of(resp);
    EXPECT_EQ(body["error"], "config validation failed");
    EXPECT_EQ(body["details"], "config payload must be a JSON object");
}

TEST(WebApi, ApplyModeUnknownIsRejected) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto resp = handle_request(state, api, authed("POST", "/api/config/apply", R"({"mode":"explode"})"), "c", 0.0);
    EXPECT_EQ(resp.status, 400);
    EXPECT_EQ(body_of(resp)["error"], "unsupported mode, expected memory_only/save/save_reload/discard_reload");
}

TEST(WebApi, PathsListingReportsCount) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto resp = handle_request(state, api, authed("GET", "/api/config/paths"), "c", 0.0);
    EXPECT_EQ(resp.status, 200);
    const auto body = body_of(resp);
    EXPECT_GT(body["data"]["count"].get<std::uint64_t>(), 0u);
    EXPECT_EQ(body["data"]["count"].get<std::size_t>(), body["data"]["paths"].size());
}

TEST(WebApi, ExportReturnsYamlAttachment) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto resp = handle_request(state, api, authed("GET", "/api/config/export"), "c", 0.0);
    EXPECT_EQ(resp.status, 200);
    EXPECT_EQ(resp.content_type, "application/x-yaml");
    EXPECT_TRUE(has_header(resp, "Content-Disposition", "config.yaml"));
    EXPECT_NE(resp.body.find("webapi:"), std::string::npos);
}

TEST(WebApi, CorsHeadersAppliedForAllowedOrigin) {
    auto state = state_with_password("pw");
    {
        auto cfg = *state.config();
        cfg.webapi.allowOrigins = {"http://ok"};
        state.replace_config(std::move(cfg));
    }
    WebApiState api;
    ApiRequest req("GET", "/api/health");
    req.headers["Origin"] = "http://ok";
    auto resp = handle_request(state, api, req, "c", 0.0);
    decorate(resp, req, *state.config());
    EXPECT_TRUE(has_header(resp, "Access-Control-Allow-Origin", "http://ok"));
    EXPECT_TRUE(has_header(resp, "X-Content-Type-Options"));
}

TEST(WebApi, OptionsPreflightReturns204) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto resp = handle_request(state, api, ApiRequest("OPTIONS", "/api/config"), "c", 0.0);
    EXPECT_EQ(resp.status, 204);
    EXPECT_TRUE(resp.body.empty());
    EXPECT_TRUE(resp.content_type.empty());
}

// ------------------------------------------------------------ C++ additions

TEST(WebApi, HeaderLookupIgnoresCase) {
    auto state = state_with_password("pw");
    WebApiState api;
    ApiRequest req("get", "/api/config");
    req.headers["x-access-password"] = "pw";
    EXPECT_EQ(handle_request(state, api, req, "c", 0.0).status, 200);
}

TEST(WebApi, InvalidJsonBodyAndNotFound) {
    auto state = state_with_password("pw");
    WebApiState api;
    for (const auto* body : {"", "{", "{} trailing", "\xff"}) {
        const auto resp = handle_request(state, api, authed("PUT", "/api/config", body), "c", 0.0);
        EXPECT_EQ(resp.status, 400);
        EXPECT_EQ(body_of(resp)["error"], "invalid json body");
    }
    const auto resp = handle_request(state, api, authed("GET", "/api/nothing"), "c", 0.0);
    EXPECT_EQ(resp.status, 404);
    EXPECT_EQ(body_of(resp)["error"], "not found");
    // Paths outside /api/ need no password.
    EXPECT_EQ(handle_request(state, api, ApiRequest("GET", "/"), "c", 0.0).status, 404);
}

namespace {

void add_secrets(AppState& state) {
    auto cfg = *state.config();
    cfg.bot.bot_token = "123456:secret-bot-token";
    cfg.bot.api_hash = "secret-api-hash";
    cfg.subscription.age.secretKey = "AGE-SECRET-KEY-1SECRET";
    cfg.slaveConfig.slaves = std::vector<Value>{
        Value::parse(R"({"id":"msA","type":"miaospeed","address":"127.0.0.1:8765","token":"secret-slave-token"})"),
        Value::parse(R"({"id":"ws1","type":"fulltclash","address":"127.0.0.1:8766","token":"secret-ws-token"})"),
    };
    state.replace_config(std::move(cfg));
}

void expect_no_secret(const std::string& text) {
    for (const auto* secret : {"secret-bot-token", "secret-api-hash", "AGE-SECRET-KEY-1SECRET", "\"pw\"",
                               "secret-slave-token", "secret-ws-token"}) {
        EXPECT_EQ(text.find(secret), std::string::npos) << secret << " leaked in " << text;
    }
}

}  // namespace

TEST(WebApi, ConfigReadsMaskSecrets) {
    auto state = state_with_password("pw");
    add_secrets(state);
    WebApiState api;
    const auto resp = handle_request(state, api, authed("GET", "/api/config"), "c", 0.0);
    ASSERT_EQ(resp.status, 200);
    expect_no_secret(resp.body);
    const auto cfg = body_of(resp)["data"]["config"];
    EXPECT_EQ(cfg["bot"]["bot-token"], "***");
    EXPECT_EQ(cfg["bot"]["api-hash"], "***");
    EXPECT_EQ(cfg["subscription"]["age"]["secretKey"], "***");
    EXPECT_EQ(cfg["webapi"]["password"], "***");
    ASSERT_EQ(cfg["slaveConfig"]["slaves"].size(), 2u);
    for (const auto& slave : cfg["slaveConfig"]["slaves"]) EXPECT_EQ(slave["token"], "***") << slave;

    const auto exported = handle_request(state, api, authed("GET", "/api/config/export"), "c", 0.0);
    ASSERT_EQ(exported.status, 200);
    expect_no_secret(exported.body);
    EXPECT_NE(exported.body.find("***"), std::string::npos);

    for (const auto* path : {"bot", "bot.bot-token", "bot.api-hash", "webapi.password", "subscription.age", "slaveConfig",
                              "slaveConfig.slaves"}) {
        const auto got = handle_request(
            state, api, authed("PATCH", "/api/config/path", std::string(R"({"op":"get","path":")") + path + R"("})"),
            "c", 0.0);
        ASSERT_EQ(got.status, 200) << path << ": " << got.body;
        expect_no_secret(got.body);
    }
}

TEST(WebApi, EmptySecretsStayEmpty) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto cfg = body_of(handle_request(state, api, authed("GET", "/api/config"), "c", 0.0))["data"]["config"];
    EXPECT_EQ(cfg["subscription"]["age"]["secretKey"], "");
    EXPECT_EQ(cfg["webapi"]["password"], "***");
}

TEST(WebApi, SavingMaskedConfigKeepsSecrets) {
    auto state = state_with_password("pw");
    add_secrets(state);
    WebApiState api;
    // A panel reads the config, changes one setting and sends all of it back.
    auto read = body_of(handle_request(state, api, authed("GET", "/api/config"), "c", 0.0))["data"]["config"];
    read["network"]["userAgent"] = "Panel/1";
    Value payload = Value::object();
    payload["config"] = read;
    auto resp = handle_request(state, api, authed("PUT", "/api/config", payload.dump()), "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    expect_no_secret(resp.body);
    const auto live = state.config();
    EXPECT_EQ(live->network.userAgent, "Panel/1");
    EXPECT_EQ(live->bot.bot_token, "123456:secret-bot-token");
    EXPECT_EQ(live->bot.api_hash, "secret-api-hash");
    EXPECT_EQ(live->subscription.age.secretKey, "AGE-SECRET-KEY-1SECRET");
    EXPECT_EQ(live->webapi.password, "pw");
    const auto slave_token = [&](std::size_t i) { return (*state.config()->slaveConfig.slaves)[i]["token"]; };
    EXPECT_EQ(slave_token(0), "secret-slave-token");
    EXPECT_EQ(slave_token(1), "secret-ws-token");

    // Validating a masked config checks the values in effect, and changes nothing.
    resp = handle_request(state, api, authed("POST", "/api/config/validate", payload.dump()), "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    expect_no_secret(resp.body);

    // A path write of the mask keeps the value too.
    resp = handle_request(state, api,
                          authed("PATCH", "/api/config/path", R"({"op":"set","path":"bot.bot-token","value":"***"})"),
                          "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_EQ(state.config()->bot.bot_token, "123456:secret-bot-token");
    resp = handle_request(state, api,
                          authed("PATCH", "/api/config/path", R"({"op":"set","path":"bot","value":{"bot-token":"***","api-hash":"***"}})"),
                          "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_EQ(state.config()->bot.bot_token, "123456:secret-bot-token");
    EXPECT_EQ(state.config()->bot.api_hash, "secret-api-hash");

    // Writing the whole backend list back keeps each backend's own token.
    auto slaves = body_of(handle_request(state, api,
                                         authed("PATCH", "/api/config/path", R"({"op":"get","path":"slaveConfig.slaves"})"),
                                         "c", 0.0))["data"]["value"];
    ASSERT_EQ(slaves.size(), 2u);
    slaves[1]["comment"] = "edited";
    Value set = Value::object();
    set["op"] = "set";
    set["path"] = "slaveConfig.slaves";
    set["value"] = slaves;
    resp = handle_request(state, api, authed("PATCH", "/api/config/path", set.dump()), "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_EQ(slave_token(0), "secret-slave-token");
    EXPECT_EQ(slave_token(1), "secret-ws-token");
    EXPECT_EQ((*state.config()->slaveConfig.slaves)[1]["comment"], "edited");
}

TEST(WebApi, NewSecretValuesAreApplied) {
    auto state = state_with_password("pw");
    add_secrets(state);
    WebApiState api;
    auto resp = handle_request(
        state, api, authed("PUT", "/api/config", R"({"config":{"bot":{"bot-token":"999:new"},"webapi":{"password":"pw2"}}})"),
        "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_EQ(state.config()->bot.bot_token, "999:new");
    EXPECT_EQ(state.config()->webapi.password, "pw2");
    EXPECT_EQ(state.config()->bot.api_hash, "secret-api-hash");
    EXPECT_EQ((*state.config()->slaveConfig.slaves)[0]["token"], "secret-slave-token");
    auto req = authed("PATCH", "/api/config/path", R"({"op":"set","path":"subscription.age.secretKey","value":"AGE-NEW"})");
    req.headers["X-Access-Password"] = "pw2";
    resp = handle_request(state, api, req, "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_EQ(state.config()->subscription.age.secretKey, "AGE-NEW");

    req = authed("PUT", "/api/config",
                 R"({"config":{"slaveConfig":{"slaves":[{"id":"msA","type":"miaospeed","token":"new-slave-token"}]}}})");
    req.headers["X-Access-Password"] = "pw2";
    resp = handle_request(state, api, req, "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_EQ((*state.config()->slaveConfig.slaves)[0]["token"], "new-slave-token");
    EXPECT_EQ((*state.config()->slaveConfig.slaves)[1]["token"], "secret-ws-token");
}

TEST(WebApi, PutConfigAppliesThePatchInMemory) {
    auto state = state_with_password("pw");
    WebApiState api;
    auto resp = handle_request(state, api, authed("PUT", "/api/config", R"({"config":{"network":{"userAgent":"X/2"}}})"),
                               "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_EQ(state.config()->network.userAgent, "X/2");
    // The answer is the candidate validated on its own (over defaults).
    EXPECT_EQ(body_of(resp)["data"]["config"]["network"]["userAgent"], "X/2");
    EXPECT_EQ(state.config()->webapi.password, "pw");

    resp = handle_request(state, api, authed("POST", "/api/config/validate", R"({"network":{"userAgent":"Y"}})"), "c",
                          0.0);
    ASSERT_EQ(resp.status, 200);
    EXPECT_EQ(state.config()->network.userAgent, "X/2") << "validate changes nothing";
}

TEST(WebApi, DeletePathRemovesTheValue) {
    auto state = state_with_password("pw");
    WebApiState api;
    ASSERT_EQ(handle_request(state, api,
                             authed("PATCH", "/api/config/path", R"({"op":"set","path":"network.userAgent","value":"Z"})"),
                             "c", 0.0)
                  .status,
              200);
    const auto resp =
        handle_request(state, api, authed("PATCH", "/api/config/path", R"({"op":" DEL ","path":"$.network.userAgent"})"),
                       "c", 0.0);
    ASSERT_EQ(resp.status, 200) << resp.body;
    EXPECT_TRUE(body_of(resp)["data"]["value"].is_null());
    const auto missing = handle_request(
        state, api, authed("PATCH", "/api/config/path", R"({"op":"get","path":"no.such.key"})"), "c", 0.0);
    EXPECT_EQ(missing.status, 400);
    EXPECT_EQ(body_of(missing)["error"], "path operation failed");
    EXPECT_EQ(handle_request(state, api, authed("PATCH", "/api/config/path", R"({"op":"get"})"), "c", 0.0).body,
              R"({"success":false,"error":"path is required"})");
    EXPECT_EQ(handle_request(state, api, authed("PATCH", "/api/config/path", "[]"), "c", 0.0).body,
              R"({"success":false,"error":"payload must be a JSON object"})");
}

TEST(WebApi, PathsAcceptAPrefix) {
    auto state = state_with_password("pw");
    WebApiState api;
    auto req = authed("GET", "/api/config/paths");
    req.query = parse_query("prefix=$.webapi&x");
    const auto body = body_of(handle_request(state, api, req, "c", 0.0));
    ASSERT_GT(body["data"]["count"].get<int>(), 0);
    for (const auto& p : body["data"]["paths"]) EXPECT_EQ(p.get<std::string>().rfind("$.webapi", 0), 0u) << p;
}

TEST(WebApi, SchemaDescribesTheConfig) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto body = body_of(handle_request(state, api, authed("GET", "/api/config/schema"), "c", 0.0));
    EXPECT_EQ(body["data"]["schema"]["type"], "object");
    EXPECT_EQ(body["data"]["schema"]["properties"]["webapi"]["properties"]["enable"]["type"], "boolean");
}

TEST(WebApi, ApplyModesWithoutAConfigPath) {
    auto state = state_with_password("pw");
    WebApiState api;
    const auto mode = [&](const std::string& body) { return handle_request(state, api, authed("POST", "/api/config/apply", body), "c", 0.0); };
    EXPECT_EQ(mode(R"({"mode":" Memory_Only "})").body, R"({"success":true,"data":{"mode":"memory_only","applied":true}})");
    EXPECT_EQ(body_of(mode(R"({"mode":"save"})"))["error"], "save failed");
    EXPECT_EQ(body_of(mode(R"({"mode":"discard_reload"})"))["error"], "discard+reload failed");
    // No body (or a broken one) means save_reload; without a file it only replaces the config.
    EXPECT_EQ(mode("").status, 200);
    EXPECT_EQ(body_of(mode("not json"))["data"]["mode"], "save_reload");
}

TEST(WebApi, ApplyModesWithAConfigFile) {
    const auto dir = std::filesystem::temp_directory_path() / ("koipy-webapi-" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto file = dir / "config.yaml";
    { std::ofstream(file) << "webapi:\n  enable: true\n  password: pw\nnetwork:\n  userAgent: FromFile\n"; }
    auto loaded = config::load_file(file.string());
    AppState state(loaded.config, builtin_language());
    state.set_config_path(file.string());
    WebApiState api;
    const auto call = [&](const std::string& method, const std::string& path, const std::string& body) {
        return handle_request(state, api, authed(method, path, body), "c", 0.0);
    };

    ASSERT_EQ(call("PATCH", "/api/config/path", R"({"op":"set","path":"network.userAgent","value":"Edited"})").status, 200);
    ASSERT_EQ(call("POST", "/api/config/apply", R"({"mode":"discard_reload"})").status, 200);
    EXPECT_EQ(state.config()->network.userAgent, "FromFile");

    ASSERT_EQ(call("PATCH", "/api/config/path", R"({"op":"set","path":"network.userAgent","value":"Saved"})").status, 200);
    ASSERT_EQ(call("POST", "/api/config/apply", R"({"mode":"save"})").status, 200);
    EXPECT_EQ(config::load_file(file.string()).config.network.userAgent, "Saved");

    ASSERT_EQ(call("PATCH", "/api/config/path", R"({"op":"set","path":"network.userAgent","value":"Committed"})").status, 200);
    ASSERT_EQ(call("POST", "/api/config/apply", "{}").status, 200);
    EXPECT_EQ(config::load_file(file.string()).config.network.userAgent, "Committed");
    EXPECT_EQ(state.config()->network.userAgent, "Committed");
    std::filesystem::remove_all(dir);
}

TEST(WebApi, ParseQuerySplitsPairsWithoutDecoding) {
    const auto q = parse_query("a=1&b=x%20y&flag&c=&a=2&d=e=f");
    EXPECT_EQ(q.at("a"), "2");
    EXPECT_EQ(q.at("b"), "x%20y");
    EXPECT_EQ(q.count("flag"), 0u);
    EXPECT_EQ(q.at("c"), "");
    EXPECT_EQ(q.at("d"), "e=f");
    EXPECT_TRUE(parse_query("").empty());
}
