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

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace ms = koipy::miaospeed;
using tcp = asio::ip::tcp;
using namespace std::chrono_literals;

// Unblocks a thread sitting in accept() on 127.0.0.1:port.
void wake(unsigned short port) {
    asio::io_context ioc;
    tcp::socket s(ioc);
    boost::system::error_code ec;
    s.connect({asio::ip::make_address("127.0.0.1"), port}, ec);
}

struct TestCert {
    std::string cert_pem;
    std::string key_pem;
};

TestCert make_self_signed(const std::string& cn) {
    EVP_PKEY* key = EVP_EC_gen("P-256");
    X509* x = X509_new();
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), -60);
    X509_gmtime_adj(X509_getm_notAfter(x), 3600);
    X509_set_pubkey(x, key);
    X509_NAME* name = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(cn.c_str()), -1, -1,
                               0);
    X509_set_issuer_name(x, name);
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, x, x, nullptr, nullptr, 0);
    for (const char* ext : {"DNS:localhost,IP:127.0.0.1"}) {
        X509_EXTENSION* e = X509V3_EXT_conf_nid(nullptr, &ctx, NID_subject_alt_name, ext);
        X509_add_ext(x, e, -1);
        X509_EXTENSION_free(e);
    }
    X509_EXTENSION* bc = X509V3_EXT_conf_nid(nullptr, &ctx, NID_basic_constraints, "critical,CA:TRUE");
    X509_add_ext(x, bc, -1);
    X509_EXTENSION_free(bc);
    X509_sign(x, key, EVP_sha256());
    TestCert out;
    BIO* b = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(b, x);
    char* data = nullptr;
    long n = BIO_get_mem_data(b, &data);
    out.cert_pem.assign(data, n);
    BIO_free(b);
    b = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(b, key, nullptr, nullptr, 0, nullptr, nullptr);
    n = BIO_get_mem_data(b, &data);
    out.key_pem.assign(data, n);
    BIO_free(b);
    X509_free(x);
    EVP_PKEY_free(key);
    return out;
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
    EXPECT_EQ(server.user_agent(), "koipy/3.0.0 curl/7.81.0");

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
        EXPECT_TRUE(std::string(e.what()).starts_with("传输层错误: ws connect failed: ")) << e.what();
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
        EXPECT_STREQ(e.what(), "传输层错误: proxy rejected: HTTP/1.1 407 Proxy Authentication Required");
    }
    EXPECT_THROW(ms::dial_ws(url("ws", server.port()), std::nullopt, {}, "http://127.0.0.1", 1s), koipy::Error);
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
