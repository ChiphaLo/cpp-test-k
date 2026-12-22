// Loopback tests for the Web API listener (HTTP and HTTPS) and its start-up checks.
#include "koipy/bot/webapi_server.hpp"

#include <gtest/gtest.h>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <filesystem>
#include <fstream>

#include <unistd.h>

#include "koipy/bot/webapi.hpp"
#include "support/test_cert.hpp"

using namespace koipy;
using namespace koipy::bot;
using namespace koipy::bot::webapi;
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = asio::ip::tcp;

namespace {

AppState make_state(const std::string& password = "pw") {
    config::KoiConfig cfg;
    cfg.webapi.enable = true;
    cfg.webapi.password = password;
    cfg.webapi.allowOrigins = {"http://ok"};
    return AppState(std::move(cfg), builtin_language());
}

http::request<http::string_body> request(http::verb verb, const std::string& target, const std::string& body = "",
                                         bool password = true) {
    http::request<http::string_body> req{verb, target, 11};
    req.set(http::field::host, "127.0.0.1");
    if (password) req.set("X-Access-Password", "pw");
    if (!body.empty()) {
        req.set(http::field::content_type, "application/json");
        req.body() = body;
    }
    req.prepare_payload();
    return req;
}

template <class Stream>
http::response<http::string_body> roundtrip(Stream& stream, beast::flat_buffer& buffer,
                                            const http::request<http::string_body>& req) {
    http::write(stream, req);
    http::response<http::string_body> res;
    http::read(stream, buffer, res);
    return res;
}

std::filesystem::path temp_dir(const std::string& name) {
    auto dir = std::filesystem::temp_directory_path() / ("koipy-webapi-" + name + "-" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

std::uint16_t free_port() {
    asio::io_context ioc;
    tcp::acceptor a(ioc, {asio::ip::make_address("127.0.0.1"), 0});
    return a.local_endpoint().port();
}

}  // namespace

TEST(WebApiServer, ServesHttpWithKeepAliveAndHeaders) {
    auto state = make_state();
    auto server = WebApiServer::listen(state, "127.0.0.1", 0, std::nullopt);
    ASSERT_NE(server->port(), 0);
    EXPECT_FALSE(server->tls());

    asio::io_context ioc;
    beast::tcp_stream stream(ioc);
    stream.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), server->port()));
    beast::flat_buffer buffer;

    auto health = request(http::verb::get, "/api/health", "", false);
    health.set(http::field::origin, "http://ok");
    auto res = roundtrip(stream, buffer, health);
    EXPECT_EQ(res.result_int(), 200u);
    EXPECT_EQ(res.body(), R"({"success":true,"data":{"status":"ok"}})");
    EXPECT_EQ(res[http::field::content_type], "application/json");
    EXPECT_EQ(res["Access-Control-Allow-Origin"], "http://ok");
    EXPECT_EQ(res["X-Frame-Options"], "DENY");
    EXPECT_TRUE(res.keep_alive());

    // Same connection: a password-protected edit with a query string elsewhere.
    res = roundtrip(stream, buffer,
                    request(http::verb::patch, "/api/config/path",
                            R"({"op":"set","path":"network.userAgent","value":"Over/HTTP"})"));
    EXPECT_EQ(res.result_int(), 200u) << res.body();
    EXPECT_EQ(state.config()->network.userAgent, "Over/HTTP");

    res = roundtrip(stream, buffer, request(http::verb::get, "/api/config/paths?prefix=$.network"));
    EXPECT_EQ(res.result_int(), 200u);
    const auto paths = Value::parse(res.body())["data"]["paths"];
    ASSERT_FALSE(paths.empty());
    for (const auto& p : paths) EXPECT_EQ(p.get<std::string>().rfind("$.network", 0), 0u);

    res = roundtrip(stream, buffer, request(http::verb::get, "/api/config", "", false));
    EXPECT_EQ(res.result_int(), 401u);
    EXPECT_EQ(res["Access-Control-Allow-Origin"], "");

    res = roundtrip(stream, buffer, request(http::verb::options, "/api/config", "", false));
    EXPECT_EQ(res.result_int(), 204u);
    EXPECT_EQ(res["X-Content-Type-Options"], "nosniff");

    res = roundtrip(stream, buffer, request(http::verb::get, "/api/config/export"));
    EXPECT_EQ(res.result_int(), 200u);
    EXPECT_EQ(res[http::field::content_type], "application/x-yaml");
    EXPECT_EQ(res["Content-Disposition"], "attachment; filename=config.yaml");
    EXPECT_NE(res.body().find("userAgent: Over/HTTP"), std::string::npos);

    server->stop();
    server->stop();  // idempotent
}

TEST(WebApiServer, LockoutCountsPerAddress) {
    auto state = make_state();
    auto server = WebApiServer::listen(state, "127.0.0.1", 0, std::nullopt);
    asio::io_context ioc;
    beast::tcp_stream stream(ioc);
    stream.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), server->port()));
    beast::flat_buffer buffer;
    auto bad = request(http::verb::get, "/api/config", "", false);
    bad.set("X-Access-Password", "nope");
    for (int i = 0; i < 8; ++i) EXPECT_EQ(roundtrip(stream, buffer, bad).result_int(), 401u);
    const auto locked = roundtrip(stream, buffer, request(http::verb::get, "/api/config"));
    EXPECT_EQ(locked.result_int(), 429u);
    EXPECT_EQ(locked["Retry-After"], "300");

    // A new connection from the same address is still locked (upstream keyed by ip:port,
    // so reconnecting reset the count and the lockout never held).
    beast::tcp_stream fresh(ioc);
    fresh.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), server->port()));
    beast::flat_buffer buffer2;
    EXPECT_EQ(roundtrip(fresh, buffer2, request(http::verb::get, "/api/config")).result_int(), 429u);
}

TEST(WebApiServer, ServesHttpsWithTheConfiguredCertificate) {
    const auto dir = temp_dir("tls");
    const auto cert = test::make_self_signed("localhost");
    std::ofstream(dir / "cert.pem") << cert.cert_pem;
    std::ofstream(dir / "key.pem") << cert.key_pem;

    auto state = make_state();
    {
        auto cfg = *state.config();
        cfg.webapi.tls = true;
        cfg.webapi.tlsCertFile = "cert.pem";
        cfg.webapi.tlsKeyFile = "key.pem";
        state.replace_config(std::move(cfg));
    }
    state.set_config_path((dir / "config.yaml").string());
    const auto files = build_tls_config(state, *state.config());
    ASSERT_TRUE(files.has_value());
    EXPECT_EQ(files->cert, dir / "cert.pem");
    EXPECT_EQ(files->key, dir / "key.pem");

    auto server = WebApiServer::listen(state, "127.0.0.1", 0, files);
    EXPECT_TRUE(server->tls());
    asio::io_context ioc;
    asio::ssl::context ctx(asio::ssl::context::tls_client);
    ctx.add_certificate_authority(asio::buffer(cert.cert_pem));
    ctx.set_verify_mode(asio::ssl::verify_peer);
    beast::ssl_stream<beast::tcp_stream> stream(ioc, ctx);
    beast::get_lowest_layer(stream).connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), server->port()));
    stream.handshake(asio::ssl::stream_base::client);
    beast::flat_buffer buffer;
    const auto res = roundtrip(stream, buffer, request(http::verb::get, "/api/config"));
    EXPECT_EQ(res.result_int(), 200u);
    EXPECT_TRUE(Value::parse(res.body())["data"]["config"]["webapi"]["tls"].get<bool>());

    // A plain-text client gets nothing useful from the TLS port, and the server keeps going.
    {
        beast::tcp_stream plain(ioc);
        plain.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), server->port()));
        beast::flat_buffer b;
        http::write(plain, request(http::verb::get, "/api/health"));
        http::response<http::string_body> r;
        beast::error_code ec;
        http::read(plain, b, r, ec);
        EXPECT_TRUE(ec);
    }
    beast::ssl_stream<beast::tcp_stream> again(ioc, ctx);
    beast::get_lowest_layer(again).connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), server->port()));
    again.handshake(asio::ssl::stream_base::client);
    beast::flat_buffer buffer2;
    EXPECT_EQ(roundtrip(again, buffer2, request(http::verb::get, "/api/health")).result_int(), 200u);
    server.reset();
    std::filesystem::remove_all(dir);
}

TEST(WebApiServer, TlsConfigChecksTheFiles) {
    const auto dir = temp_dir("tlscfg");
    auto state = make_state();
    state.set_config_path((dir / "config.yaml").string());
    auto cfg = *state.config();
    EXPECT_FALSE(build_tls_config(state, cfg).has_value()) << "tls off";

    cfg.webapi.tls = true;
    try {
        (void)build_tls_config(state, cfg);
        FAIL();
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "`webapi.tls=true` requires non-empty `webapi.tlsCertFile`");
    }
    cfg.webapi.tlsCertFile = "missing.pem";
    try {
        (void)build_tls_config(state, cfg);
        FAIL();
    } catch (const std::runtime_error& e) {
        EXPECT_EQ(std::string(e.what()), "TLS cert file not found: " + (dir / "missing.pem").string());
    }
    std::ofstream(dir / "both.pem") << "x";
    cfg.webapi.tlsCertFile = (dir / "both.pem").string();
    auto files = build_tls_config(state, cfg);
    ASSERT_TRUE(files.has_value());
    EXPECT_EQ(files->key, files->cert) << "the key defaults to the certificate file";
    cfg.webapi.tlsKeyFile = "nokey.pem";
    try {
        (void)build_tls_config(state, cfg);
        FAIL();
    } catch (const std::runtime_error& e) {
        EXPECT_EQ(std::string(e.what()), "TLS key file not found: " + (dir / "nokey.pem").string());
    }
    std::filesystem::remove_all(dir);
}

TEST(WebApiServer, StartFollowsTheConfig) {
    auto state = make_state();
    auto cfg = *state.config();

    cfg.webapi.enable = false;
    state.replace_config(cfg);
    EXPECT_EQ(WebApiServer::start(state), nullptr) << "disabled";

    cfg.webapi.enable = true;
    cfg.webapi.password = "  ";
    state.replace_config(cfg);
    EXPECT_EQ(WebApiServer::start(state), nullptr) << "no password";

    cfg.webapi.password = "pw";
    cfg.webapi.tls = true;
    state.replace_config(cfg);
    EXPECT_EQ(WebApiServer::start(state), nullptr) << "tls without a certificate";

    cfg.webapi.tls = false;
    const auto port = free_port();
    cfg.webapi.address = "127.0.0.1:" + std::to_string(port);
    state.replace_config(cfg);
    auto server = WebApiServer::start(state);
    ASSERT_NE(server, nullptr);
    EXPECT_EQ(server->port(), port);
    EXPECT_EQ(WebApiServer::start(state), nullptr) << "the port is taken";

    asio::io_context ioc;
    beast::tcp_stream stream(ioc);
    stream.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), port));
    beast::flat_buffer buffer;
    EXPECT_EQ(roundtrip(stream, buffer, request(http::verb::get, "/api/health")).result_int(), 200u);
    server->stop();
    http::write(stream, request(http::verb::get, "/api/health"));
    http::response<http::string_body> res;
    beast::error_code ec;
    http::read(stream, buffer, res, ec);
    EXPECT_TRUE(ec) << "stop() drops open connections";
}
