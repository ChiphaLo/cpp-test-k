// Loopback tests for the Miaospeed WebSocket client (transport.rs's dial_ws,
// TaskSocket and the HTTP CONNECT tunnel). The server side is a small Beast
// echo server on 127.0.0.1, with a self-signed certificate made at start-up.

#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <atomic>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>
#include <mutex>

#include "koipy/error.hpp"
#include "koipy/miaospeed/transport.hpp"
#include "support/test_cert.hpp"

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace ms = koipy::miaospeed;
using tcp = asio::ip::tcp;
using namespace std::chrono_literals;
using koipy::test::make_self_signed;
using koipy::test::TestCert;

// Unblocks a thread sitting in accept() on 127.0.0.1:port.
void wake(unsigned short port) {
    asio::io_context ioc;
    tcp::socket s(ioc);
    boost::system::error_code ec;
    s.connect({asio::ip::make_address("127.0.0.1"), port}, ec);
}

// Echoes text frames as "echo:<text>", replies "binary" to binary frames,
// and stays silent on "silent". Records the last request's User-Agent.
class EchoServer {
public:
    explicit EchoServer(const TestCert* cert = nullptr) : acceptor_(ioc_, {asio::ip::make_address("127.0.0.1"), 0}) {
        if (cert) {
            ssl_ = std::make_unique<asio::ssl::context>(asio::ssl::context::tls_server);
            ssl_->use_certificate_chain(asio::buffer(cert->cert_pem));
            ssl_->use_private_key(asio::buffer(cert->key_pem), asio::ssl::context::pem);
        }
        thread_ = std::thread([this] { run(); });
    }
    ~EchoServer() {
        stop_ = true;
        wake(port());
        if (thread_.joinable()) thread_.join();
        for (auto& t : conns_) t.join();
    }
    unsigned short port() const { return acceptor_.local_endpoint().port(); }
    std::string user_agent() {
        std::lock_guard lock(mu_);
        return user_agent_;
    }
    std::string close_reason() {
        std::lock_guard lock(mu_);
        return close_reason_;
    }

private:
    void run() {
        while (!stop_) {
            boost::system::error_code ec;
            tcp::socket sock(ioc_);
            acceptor_.accept(sock, ec);
            if (ec || stop_) return;
            conns_.emplace_back([this, s = std::move(sock)]() mutable { handle(std::move(s)); });
        }
    }

    void handle(tcp::socket sock) {
        {
            try {
                if (ssl_) {
                    websocket::stream<asio::ssl::stream<tcp::socket>> ws(std::move(sock), *ssl_);
                    ws.next_layer().handshake(asio::ssl::stream_base::server);
                    loop(ws);
                } else {
                    websocket::stream<tcp::socket> ws(std::move(sock));
                    loop(ws);
                }
            } catch (const std::exception&) {
                // Client went away or failed the TLS handshake.
            }
        }
    }

    template <class WS>
    void loop(WS& ws) {
        beast::http::request<beast::http::string_body> req;
        beast::flat_buffer buf;
        beast::http::read(ws.next_layer(), buf, req);
        {
            std::lock_guard lock(mu_);
            user_agent_ = std::string(req[beast::http::field::user_agent]);
        }
        ws.accept(req);
        for (;;) {
            beast::flat_buffer frame;
            boost::system::error_code ec;
            ws.read(frame, ec);
            if (ec) {
                std::lock_guard lock(mu_);
                close_reason_ = std::string(ws.reason().reason.c_str());
                return;
            }
            const std::string text = beast::buffers_to_string(frame.data());
            if (!ws.got_text()) {
                ws.text(true);
                ws.write(asio::buffer(std::string("binary")));
            } else if (text == "pause-reader") {
                ws.text(true);
                ws.write(asio::buffer(std::string("paused")));
                std::this_thread::sleep_for(500ms);
                return;
            } else if (text == "late") {
                std::this_thread::sleep_for(10ms);
                ws.text(true);
                ws.write(asio::buffer(std::string("late")));
            } else if (text == "silent") {
                continue;
            } else if (text == "send-binary") {
                ws.binary(true);
                ws.write(asio::buffer(std::string("\x01\x02")));
            } else {
                ws.text(true);
                ws.write(asio::buffer("echo:" + text));
            }
        }
    }

    asio::io_context ioc_;
    tcp::acceptor acceptor_;
    std::unique_ptr<asio::ssl::context> ssl_;
    std::thread thread_;
    std::vector<std::thread> conns_;
    std::atomic<bool> stop_{false};
    std::mutex mu_;
    std::string user_agent_;
    std::string close_reason_;
};

// An HTTP CONNECT proxy that relays one connection, checking basic auth when set.
class ConnectProxy {
public:
    explicit ConnectProxy(std::string expect_auth = "")
        : expect_auth_(std::move(expect_auth)), acceptor_(ioc_, {asio::ip::make_address("127.0.0.1"), 0}) {
        thread_ = std::thread([this] { run(); });
    }
    ~ConnectProxy() {
        if (!accepted_) wake(port());
        if (thread_.joinable()) thread_.join();
    }
    unsigned short port() const { return acceptor_.local_endpoint().port(); }
    int tunnels() const { return tunnels_; }

private:
    void run() {
        boost::system::error_code ec;
        tcp::socket client(ioc_);
        acceptor_.accept(client, ec);
        accepted_ = true;
        if (ec) return;
        asio::streambuf head;
        asio::read_until(client, head, "\r\n\r\n", ec);
        std::string text(asio::buffers_begin(head.data()), asio::buffers_end(head.data()));
        if (!expect_auth_.empty() && text.find("Proxy-Authorization: Basic " + expect_auth_) == std::string::npos) {
            asio::write(client, asio::buffer(std::string("HTTP/1.1 407 Proxy Authentication Required\r\n\r\n")), ec);
            return;
        }
        const auto sp = text.find(' ');
        const auto target = text.substr(sp + 1, text.find(' ', sp + 1) - sp - 1);
        const auto colon = target.rfind(':');
        tcp::socket upstream(ioc_);
        upstream.connect({asio::ip::make_address(target.substr(0, colon)),
                          static_cast<unsigned short>(std::stoi(target.substr(colon + 1)))},
                         ec);
        if (ec) return;
        ++tunnels_;
        asio::write(client, asio::buffer(std::string("HTTP/1.1 200 Connection established\r\n\r\n")), ec);
        std::thread up([&] { pump(client, upstream); });
        pump(upstream, client);
        up.join();
    }
    static void pump(tcp::socket& from, tcp::socket& to) {
        char buf[4096];
        boost::system::error_code ec;
        for (;;) {
            const auto n = from.read_some(asio::buffer(buf), ec);
            if (ec) break;
            asio::write(to, asio::buffer(buf, n), ec);
            if (ec) break;
        }
        to.shutdown(tcp::socket::shutdown_both, ec);
    }

    std::string expect_auth_;
    asio::io_context ioc_;
    tcp::acceptor acceptor_;
    std::thread thread_;
    std::atomic<int> tunnels_{0};
    std::atomic<bool> accepted_{false};
};

std::string url(const char* scheme, unsigned short port) {
    return std::string(scheme) + "://127.0.0.1:" + std::to_string(port) + "/";
}

TEST(MiaospeedTransport, PlainEchoTimeoutAndClose) {
    EchoServer server;
    auto sock = ms::dial_ws(url("ws", server.port()), std::nullopt, {{"User-Agent", ms::default_user_agent()}},
                            std::nullopt, 5s);
    EXPECT_FALSE(sock->is_reverse());
    sock->send_text("hello");
    EXPECT_EQ(sock->recv(2s), ms::SocketFrame::make_text("echo:hello"));
    sock->send_text("send-binary");
    EXPECT_EQ(sock->recv(2s).kind, ms::SocketFrame::Kind::Binary);
    EXPECT_EQ(server.user_agent(), "koipy/3.0.2 curl/7.81.0");

    sock->send_text("silent");
    EXPECT_EQ(sock->recv(100ms).kind, ms::SocketFrame::Kind::Timeout);
    sock->finish_clean();
    EXPECT_EQ(sock->recv(100ms).kind, ms::SocketFrame::Kind::Closed);
}

TEST(MiaospeedTransport, CancelAndCleanClose) {
    EchoServer server;
    auto sock = ms::dial_ws(url("ws", server.port()), std::nullopt, {}, std::nullopt, 5s);
    std::atomic<bool> cancel{false};
    std::thread canceller([&] {
        std::this_thread::sleep_for(100ms);
        cancel = true;
    });
    EXPECT_EQ(sock->recv(std::nullopt, &cancel).kind, ms::SocketFrame::Kind::Cancelled);
    canceller.join();

    auto again = ms::dial_ws(url("ws", server.port()), std::nullopt, {}, std::nullopt, 5s);
    again->send_text("x");
    EXPECT_EQ(again->recv(2s).text, "echo:x");
    again->finish_clean();
    for (int i = 0; i < 50 && server.close_reason().empty(); ++i) std::this_thread::sleep_for(20ms);
    EXPECT_EQ(server.close_reason(), "(EOF)The connection is closed by the peer.");
}

TEST(MiaospeedTransport, ConnectErrorsAreTransportErrors) {
    asio::io_context probe_ioc;
    tcp::acceptor probe(probe_ioc, {asio::ip::make_address("127.0.0.1"), 0});
    const auto port = probe.local_endpoint().port();
    probe.close();
    try {
        ms::dial_ws(url("ws", port), std::nullopt, {}, std::nullopt, 2s);
        FAIL() << "expected a connect error";
    } catch (const koipy::Error& e) {
        EXPECT_EQ(e.kind(), koipy::Error::Kind::Transport);
        EXPECT_TRUE(std::string(e.what()).starts_with("传输层错误: TCP connect failed: ")) << e.what();
    }
    EXPECT_THROW(ms::dial_ws("http://x/", std::nullopt, {}, std::nullopt, 1s), koipy::Error);
    EchoServer server;
    EXPECT_THROW(ms::dial_ws(url("ws", server.port()), std::nullopt, {{"Bad Name", "v"}}, std::nullopt, 1s),
                 koipy::Error);
}

TEST(MiaospeedTransport, TlsVerificationModes) {
    const TestCert cert = make_self_signed("localhost");
    EchoServer server(&cert);
    const auto wss = url("wss", server.port());

    // SslParam::Off over wss disables verification.
    auto off = ms::dial_ws(wss, std::nullopt, {}, std::nullopt, 5s);
    off->send_text("a");
    EXPECT_EQ(off->recv(2s).text, "echo:a");
    off->finish_clean();

    // Verifying against the system roots and the bundled CA fails.
    ms::SslContextSpec strict;
    strict.check_hostname = true;
    EXPECT_THROW(ms::dial_ws(wss, strict, {}, std::nullopt, 5s), koipy::Error);

    // Trusting the certificate as a CA file works, hostname included (127.0.0.1 is in the SAN).
    const auto dir = std::filesystem::temp_directory_path() / "koipy-transport-test";
    std::filesystem::create_directories(dir);
    const auto ca = dir / "ca.pem";
    std::ofstream(ca) << cert.cert_pem;
    strict.ca_files = {ca};
    auto ok = ms::dial_ws(wss, strict, {}, std::nullopt, 5s);
    ok->send_text("b");
    EXPECT_EQ(ok->recv(2s).text, "echo:b");
    ok->finish_clean();

    // With hostname checks off (a local address), the CA must still match.
    ms::SslContextSpec local = strict;
    local.check_hostname = false;
    auto lok = ms::dial_ws(wss, local, {}, std::nullopt, 5s);
    lok->finish_clean();
    local.ca_files.clear();
    EXPECT_THROW(ms::dial_ws(wss, local, {}, std::nullopt, 5s), koipy::Error);
    std::filesystem::remove_all(dir);
}

TEST(MiaospeedTransport, HttpConnectProxyTunnel) {
    EchoServer server;
    ConnectProxy proxy("dTpw");  // base64("u:pw")
    auto sock = ms::dial_ws(url("ws", server.port()), std::nullopt, {},
                            "http://u:pw@127.0.0.1:" + std::to_string(proxy.port()), 5s);
    sock->send_text("via-proxy");
    EXPECT_EQ(sock->recv(2s).text, "echo:via-proxy");
    EXPECT_EQ(proxy.tunnels(), 1);
    sock->finish_clean();

    ConnectProxy strict("bm9wZTpub3Bl");
    try {
        ms::dial_ws(url("ws", server.port()), std::nullopt, {}, "http://127.0.0.1:" + std::to_string(strict.port()),
                    5s);
        FAIL() << "expected a proxy rejection";
    } catch (const koipy::Error& e) {
        EXPECT_STREQ(e.what(), "传输层错误: HTTP CONNECT failed: proxy returned HTTP 407");
    }
    // Only http:// proxies with a host are accepted (upstream 68230a4).
    for (const char* bad : {"socks5://127.0.0.1:1080", "http://:8080", "http://[::1", "http://h:99999"}) {
        try {
            ms::dial_ws(url("ws", server.port()), std::nullopt, {}, std::string(bad), 1s);
            ADD_FAILURE() << bad;
        } catch (const koipy::Error& e) {
            EXPECT_STREQ(e.what(), "传输层错误: invalid HTTP proxy URL") << bad;
        }
    }
}

// A listener that takes connections into its backlog and never answers.
struct SilentListener {
    asio::io_context ioc;
    tcp::acceptor acceptor{ioc, {asio::ip::make_address("127.0.0.1"), 0}};
    unsigned short port() const { return acceptor.local_endpoint().port(); }
};

TEST(MiaospeedTransport, ShortReadRejectsLateFrame) {
    EchoServer server;
    auto socket = ms::dial_ws(url("ws", server.port()), {}, {}, {}, 3s);
    socket->send_text("late");
    EXPECT_EQ(socket->recv(1ms).kind, ms::SocketFrame::Kind::Timeout);
    EXPECT_EQ(socket->recv(1ms).kind, ms::SocketFrame::Kind::Closed);
}

TEST(MiaospeedTransport, BoundedWriteTimeoutAndCancel) {
    EchoServer server;
    const std::string payload(16 * 1024 * 1024, 'x');
    for (bool stop : {false, true}) {
        auto socket = ms::dial_ws(url("ws", server.port()), {}, {}, {}, 3s);
        socket->send_text("pause-reader");
        ASSERT_EQ(socket->recv(1s).text, "paused");
        std::atomic<bool> cancel{false};
        std::jthread trigger([&] { if (stop) { std::this_thread::sleep_for(50ms); cancel = true; } });
        auto start = std::chrono::steady_clock::now();
        try {
            socket->send_bounded(payload, stop ? 3s : 80ms, &cancel);
            FAIL() << "unexpected completion";
        } catch (const koipy::Error& e) {
            EXPECT_NE(std::string(e.what()).find(stop ? "cancelled" : "timed out"), std::string::npos) << e.what();
        }
        EXPECT_LT(std::chrono::steady_clock::now() - start, 400ms);
    }
}

TEST(MiaospeedTransport, CancelsUpgradeAndRetrySleep) {
    for (bool retry_wait : {false, true}) {
        SilentListener silent;
        std::atomic<bool> cancel{false};
        std::jthread trigger([&] { std::this_thread::sleep_for(100ms); cancel = true; });
        auto start = std::chrono::steady_clock::now();
        try {
            ms::dial_ws(url("ws", silent.port()), {}, {}, {}, retry_wait ? 40ms : 3s, true, &cancel);
            FAIL() << "unexpected completion";
        } catch (const koipy::Error& e) {
            EXPECT_NE(std::string(e.what()).find("cancelled"), std::string::npos) << e.what();
        }
        EXPECT_LT(std::chrono::steady_clock::now() - start, 300ms);
    }
}

TEST(MiaospeedTransport, StalledHandshakesNameTheirStage) {
    SilentListener silent;
    for (auto [tls, stage] : {std::pair{true, "TLS handshake"}, std::pair{false, "WebSocket handshake"}}) {
        koipy::config::MiaoSpeedSlave slave;
        slave.address = "127.0.0.1:" + std::to_string(silent.port());
        slave.tls = tls;
        slave.skipCertVerify = true;
        const auto t = ms::create_miaospeed_transport(slave);
        try {
            t.open({}, 250ms);
            ADD_FAILURE() << "expected a timeout";
        } catch (const koipy::Error& e) {
            EXPECT_NE(std::string(e.what()).find(std::string(stage) + " timed out after 250ms (total connection budget)"),
                      std::string::npos)
                << e.what();
        }
    }
}

TEST(MiaospeedTransport, RetriesAStalledUpgradeOnce) {
    asio::io_context ioc;
    tcp::acceptor acceptor(ioc, {asio::ip::make_address("127.0.0.1"), 0});
    const auto port = acceptor.local_endpoint().port();
    std::string received;
    bool closed = false;
    std::thread server([&] {
        tcp::socket stalled = acceptor.accept();
        websocket::stream<tcp::socket> ws(acceptor.accept());
        ws.accept();
        beast::flat_buffer buffer;
        ws.read(buffer);
        received = beast::buffers_to_string(buffer.data());
        boost::system::error_code ec;
        buffer.clear();
        ws.read(buffer, ec);
        closed = ec == websocket::error::closed;
    });
    koipy::config::MiaoSpeedSlave slave;
    slave.address = "127.0.0.1:" + std::to_string(port);
    slave.tls = false;
    const auto t = ms::create_miaospeed_transport(slave);
    auto sock = t.open({}, 300ms, true);
    sock->send_text("request");
    sock->finish_clean();
    server.join();
    EXPECT_EQ(received, "request");
    EXPECT_TRUE(closed);
}

TEST(MiaospeedTransport, RejectedUpgradeIsNotRetried) {
    asio::io_context ioc;
    tcp::acceptor acceptor(ioc, {asio::ip::make_address("127.0.0.1"), 0});
    const auto port = acceptor.local_endpoint().port();
    std::thread server([&] {
        tcp::socket s = acceptor.accept();
        asio::streambuf request;
        asio::read_until(s, request, "\r\n\r\n");
        asio::write(s, asio::buffer(std::string("HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n")));
        boost::system::error_code ec;
        s.shutdown(tcp::socket::shutdown_both, ec);
    });
    koipy::config::MiaoSpeedSlave slave;
    slave.address = "127.0.0.1:" + std::to_string(port);
    slave.tls = false;
    const auto t = ms::create_miaospeed_transport(slave);
    try {
        t.open({}, 2s, true);
        ADD_FAILURE() << "expected the upgrade to fail";
    } catch (const koipy::Error& e) {
        EXPECT_NE(std::string(e.what()).find("WebSocket handshake failed"), std::string::npos) << e.what();
    }
    server.join();
    // A second dial would be waiting in the backlog now.
    acceptor.non_blocking(true);
    boost::system::error_code ec;
    tcp::socket extra(ioc);
    acceptor.accept(extra, ec);
    EXPECT_EQ(ec, asio::error::would_block);
}

TEST(MiaospeedTransport, BackendProxyUsesTheAuthenticatedTunnel) {
    asio::io_context ioc;
    tcp::acceptor proxy(ioc, {asio::ip::make_address("127.0.0.1"), 0});
    const auto port = proxy.local_endpoint().port();
    std::string request_head;
    std::thread server([&] {
        tcp::socket s = proxy.accept();
        asio::streambuf request;
        asio::read_until(s, request, "\r\n\r\n");
        request_head.assign(asio::buffers_begin(request.data()), asio::buffers_end(request.data()));
        // The status arrives in two writes, and the tunnel starts right after it.
        asio::write(s, asio::buffer(std::string("HTTP/1.1 200 OK\r\n\r")));
        std::this_thread::sleep_for(20ms);
        asio::write(s, asio::buffer(std::string("\n")));
        websocket::stream<tcp::socket> ws(std::move(s));
        ws.accept();
        beast::flat_buffer buffer;
        boost::system::error_code ec;
        ws.read(buffer, ec);
    });
    koipy::config::MiaoSpeedSlave slave;
    slave.address = "backend.invalid:443";
    slave.proxy = "  http://user:pass@127.0.0.1:" + std::to_string(port) + "  ";
    slave.tls = false;
    ::setenv("KOIPY_HTTP_PROXY", "http://127.0.0.1:1", 1);  // the backend's own proxy wins
    const auto t = ms::create_miaospeed_transport(slave);
    ::unsetenv("KOIPY_HTTP_PROXY");
    ASSERT_TRUE(t.ws() && t.ws()->proxy);
    auto sock = t.open({}, 2s);
    sock->finish_clean();
    server.join();
    EXPECT_TRUE(request_head.starts_with("CONNECT backend.invalid:443 HTTP/1.1\r\n")) << request_head;
    EXPECT_NE(request_head.find("Proxy-Authorization: Basic dXNlcjpwYXNz\r\n"), std::string::npos);
}

TEST(MiaospeedTransport, ProxyFallsBackToTheEnvironment) {
    koipy::config::MiaoSpeedSlave slave;
    slave.address = "127.0.0.1:1";
    slave.proxy = "   ";
    ::setenv("KOIPY_HTTP_PROXY", "http://env.invalid:3128", 1);
    auto t = ms::create_miaospeed_transport(slave);
    EXPECT_EQ(t.ws()->proxy, std::optional<std::string>("http://env.invalid:3128"));
    ::setenv("KOIPY_HTTP_PROXY", " ", 1);
    t = ms::create_miaospeed_transport(slave);
    EXPECT_FALSE(t.ws()->proxy);
    ::unsetenv("KOIPY_HTTP_PROXY");
}

TEST(MiaospeedTransport, ReverseTransportNeedsThePool) {
    koipy::config::MiaoSpeedSlave slave;
    slave.id = " rev-1 ";
    slave.reverse = true;
    slave.reverseTLS = true;
    const auto t = ms::create_miaospeed_transport(slave);
    EXPECT_TRUE(t.is_reverse());
    EXPECT_EQ(t.url(), "wss://rev-1 (reverse)");
    EXPECT_EQ(t.host(), "reverse");
    EXPECT_EQ(t.port(), 0);
    EXPECT_EQ(t.path(), "/");
    EXPECT_FALSE(t.ssl_param().has_value());
    EXPECT_THROW(t.open({}), koipy::Error);

    koipy::config::MiaoSpeedSlave direct;
    direct.address = "[::1]:9966";
    direct.tls = false;
    const auto d = ms::create_miaospeed_transport(direct);
    EXPECT_EQ(d.url(), "ws://[::1]:9966/");
    EXPECT_EQ(d.host(), "[::1]");
    EXPECT_TRUE(ms::is_blocked_ca("..eMudhra.."));
    EXPECT_FALSE(ms::is_blocked_ca("lets encrypt"));
}

}  // namespace
