#include "koipy/bot/webapi_server.hpp"

#include <chrono>
#include <thread>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>

#include "koipy/bot/webapi.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot::webapi {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;

namespace {

constexpr std::size_t BODY_LIMIT = 16 * 1024 * 1024;
constexpr auto IO_TIMEOUT = std::chrono::seconds(30);

std::filesystem::path resolve_webapi_file(const AppState& state, std::string_view raw) {
    const auto trimmed = trim(raw);
    if (trimmed.empty()) throw std::runtime_error("empty file path");
    std::filesystem::path path{std::string(trimmed)};
    if (path.is_absolute()) return path;
    std::filesystem::path base = ".";
    if (const auto config_path = state.config_path()) {
        const auto parent = std::filesystem::path(*config_path).parent_path();
        // Rust's Path::parent() of "config.yaml" is "", which joins like ".".
        base = parent;
    }
    return base / path;
}

double now_seconds() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Rust SocketAddr Display: "1.2.3.4:5" or "[::1]:5".
std::string peer_string(const tcp::endpoint& ep) {
    const auto address = ep.address();
    const std::string host = address.is_v6() ? "[" + address.to_string() + "]" : address.to_string();
    return host + ":" + std::to_string(ep.port());
}

// hyper's uri().path(): the request target without its query; an absolute-form
// target drops the scheme and authority.
std::pair<std::string, std::string> split_target(std::string_view target) {
    if (const auto scheme = target.find("://"); scheme != std::string_view::npos && target.front() != '/') {
        const auto slash = target.find('/', scheme + 3);
        const auto query = target.find('?', scheme + 3);
        const auto start = std::min(slash, query);
        target = start == std::string_view::npos ? std::string_view() : target.substr(start);
    }
    const auto q = target.find('?');
    std::string path(target.substr(0, q));
    if (path.empty()) path = "/";
    std::string query = q == std::string_view::npos ? std::string() : std::string(target.substr(q + 1));
    return {path, query};
}

}  // namespace

std::optional<TlsFiles> build_tls_config(const AppState& state, const config::KoiConfig& cfg) {
    if (!cfg.webapi.tls) return std::nullopt;
    const std::string cert_raw(trim(cfg.webapi.tlsCertFile));
    if (cert_raw.empty()) throw std::runtime_error("`webapi.tls=true` requires non-empty `webapi.tlsCertFile`");
    const auto cert = resolve_webapi_file(state, cert_raw);
    if (!std::filesystem::is_regular_file(cert)) throw std::runtime_error("TLS cert file not found: " + cert.string());
    const std::string key_raw(trim(cfg.webapi.tlsKeyFile));
    std::filesystem::path key = cert;
    if (!key_raw.empty()) {
        key = resolve_webapi_file(state, key_raw);
        if (!std::filesystem::is_regular_file(key)) throw std::runtime_error("TLS key file not found: " + key.string());
    }
    return TlsFiles{cert, key};
}

struct WebApiServer::Impl {
    AppState& state;
    WebApiState api;
    asio::io_context ioc{1};
    tcp::acceptor acceptor{ioc};
    std::shared_ptr<ssl::context> tls;
    std::thread thread;

    explicit Impl(AppState& s) : state(s) {}

    ApiResponse answer(const http::request<http::string_body>& req, const std::string& client) {
        ApiRequest api_req;
        api_req.method = std::string(req.method_string());
        auto [path, query] = split_target(std::string_view(req.target().data(), req.target().size()));
        api_req.path = std::move(path);
        api_req.query = parse_query(query);
        for (const auto& field : req) {
            api_req.headers[ascii_lower(std::string(field.name_string()))] = std::string(field.value());
        }
        api_req.body = req.body();
        ApiResponse resp;
        try {
            resp = handle_request(state, api, api_req, client, now_seconds());
        } catch (const std::exception& e) {
            log::error(std::string("Web API request failed: ") + e.what());
            resp = ApiResponse::json(500, err_response("internal error"));
        }
        decorate(resp, api_req, *state.config());
        return resp;
    }

    template <class Stream>
    asio::awaitable<void> serve(Stream& stream, std::string client) {
        beast::flat_buffer buffer;
        for (;;) {
            http::request_parser<http::string_body> parser;
            parser.body_limit(BODY_LIMIT);
            beast::get_lowest_layer(stream).expires_after(IO_TIMEOUT);
            beast::error_code ec;
            co_await http::async_read(stream, buffer, parser, asio::redirect_error(asio::use_awaitable, ec));
            if (ec) co_return;
            const auto req = parser.release();
            const ApiResponse resp = answer(req, client);

            http::response<http::string_body> res;
            res.version(req.version());
            res.result(resp.status);
            if (!resp.content_type.empty()) res.set(http::field::content_type, resp.content_type);
            for (const auto& [name, value] : resp.extra_headers) res.insert(name, value);
            res.keep_alive(req.keep_alive());
            res.body() = resp.body;
            res.prepare_payload();
            beast::get_lowest_layer(stream).expires_after(IO_TIMEOUT);
            co_await http::async_write(stream, res, asio::redirect_error(asio::use_awaitable, ec));
            if (ec || !res.keep_alive()) co_return;
        }
    }

    asio::awaitable<void> serve_plain(tcp::socket socket, std::string client) {
        beast::tcp_stream stream(std::move(socket));
        co_await serve(stream, std::move(client));
        beast::error_code ec;
        stream.socket().shutdown(tcp::socket::shutdown_send, ec);
    }

    asio::awaitable<void> serve_tls(tcp::socket socket, std::string client) {
        beast::ssl_stream<beast::tcp_stream> stream(beast::tcp_stream(std::move(socket)), *tls);
        beast::get_lowest_layer(stream).expires_after(IO_TIMEOUT);
        beast::error_code ec;
        co_await stream.async_handshake(ssl::stream_base::server, asio::redirect_error(asio::use_awaitable, ec));
        if (ec) {
            log::debug("TLS handshake failed: " + ec.message());
            co_return;
        }
        co_await serve(stream, std::move(client));
        beast::get_lowest_layer(stream).expires_after(std::chrono::seconds(5));
        co_await stream.async_shutdown(asio::redirect_error(asio::use_awaitable, ec));
    }

    asio::awaitable<void> accept_loop() {
        for (;;) {
            beast::error_code ec;
            tcp::socket socket = co_await acceptor.async_accept(asio::redirect_error(asio::use_awaitable, ec));
            if (ec) {
                if (ec == asio::error::operation_aborted || !acceptor.is_open()) co_return;
                continue;
            }
            const auto peer = socket.remote_endpoint(ec);
            std::string client = ec ? std::string("unknown") : peer_string(peer);
            if (tls) {
                asio::co_spawn(ioc, serve_tls(std::move(socket), std::move(client)), asio::detached);
            } else {
                asio::co_spawn(ioc, serve_plain(std::move(socket), std::move(client)), asio::detached);
            }
        }
    }
};

WebApiServer::WebApiServer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

WebApiServer::~WebApiServer() { stop(); }

std::uint16_t WebApiServer::port() const {
    if (!impl_) return 0;
    beast::error_code ec;
    return impl_->acceptor.local_endpoint(ec).port();
}

bool WebApiServer::tls() const { return impl_ && impl_->tls; }

void WebApiServer::stop() {
    if (!impl_) return;
    impl_->ioc.stop();
    if (impl_->thread.joinable()) impl_->thread.join();
    // Destroying the I/O context destroys the pending coroutines, which closes the
    // listener and every open connection.
    impl_.reset();
    log::info("Web config API shutting down");
}

std::unique_ptr<WebApiServer> WebApiServer::listen(AppState& state, const std::string& host, std::uint16_t port,
                                                   const std::optional<TlsFiles>& tls) {
    auto impl = std::make_unique<Impl>(state);
    if (tls) {
        auto context = std::make_shared<ssl::context>(ssl::context::tls_server);
        beast::error_code ec;
        context->use_certificate_chain_file(tls->cert.string(), ec);
        if (ec) throw std::runtime_error(tls->cert.string() + ": " + ec.message());
        context->use_private_key_file(tls->key.string(), ssl::context::pem, ec);
        if (ec) throw std::runtime_error(tls->key.string() + ": " + ec.message());
        impl->tls = std::move(context);
    }
    beast::error_code ec;
    tcp::resolver resolver(impl->ioc);
    const auto results = resolver.resolve(host, std::to_string(port), tcp::resolver::passive, ec);
    if (ec) throw std::runtime_error(ec.message());
    std::string last_error = "no address";
    bool bound = false;
    // Like tokio's TcpListener::bind, take the first resolved address that binds.
    for (const auto& entry : results) {
        auto& acceptor = impl->acceptor;
        const auto endpoint = entry.endpoint();
        acceptor.open(endpoint.protocol(), ec);
        if (!ec) acceptor.set_option(asio::socket_base::reuse_address(true), ec);
        if (!ec) acceptor.bind(endpoint, ec);
        if (!ec) acceptor.listen(asio::socket_base::max_listen_connections, ec);
        if (!ec) {
            bound = true;
            break;
        }
        last_error = ec.message();
        beast::error_code ignored;
        acceptor.close(ignored);
    }
    if (!bound) throw std::runtime_error(last_error);
    asio::co_spawn(impl->ioc, impl->accept_loop(), asio::detached);
    Impl* raw = impl.get();
    impl->thread = std::thread([raw] {
        for (;;) {
            try {
                raw->ioc.run();
                return;
            } catch (const std::exception& e) {
                log::error(std::string("Web API I/O error: ") + e.what());
            }
        }
    });
    return std::unique_ptr<WebApiServer>(new WebApiServer(std::move(impl)));
}

std::unique_ptr<WebApiServer> WebApiServer::start(AppState& state) {
    const auto cfg = state.config();
    if (!cfg->webapi.enable) {
        log::debug("Web config API disabled (`webapi.enable=false`).");
        return nullptr;
    }
    if (access_password(*cfg).empty()) {
        log::error("Web config API refused to start: `webapi.password` must be non-empty.");
        return nullptr;
    }
    const auto [host, port] = resolve_bind_address(cfg->webapi.address);
    std::optional<TlsFiles> tls;
    try {
        tls = build_tls_config(state, *cfg);
    } catch (const std::exception& e) {
        log::error(std::string("Failed to start Web config API: ") + e.what());
        return nullptr;
    }
    const std::string where = std::string(tls ? "https" : "http") + "://" + host + ":" + std::to_string(port);
    try {
        auto server = listen(state, host, port, tls);
        log::info("Web config API started at " + where);
        return server;
    } catch (const std::exception& e) {
        log::error("Failed to start Web config API at " + where + ": " + e.what());
        return nullptr;
    }
}

}  // namespace koipy::bot::webapi
