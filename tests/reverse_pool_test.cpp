// Tests for the reverse connection pool, ported from the unit tests in
// utils/src/miaospeed/reverse_pool.rs, utils/tests/reverse_pool_loopback.rs and
// bot/tests/reverse_client_loopback.rs. The backend side is a blocking Beast client.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/websocket.hpp>

#include "koipy/bot/client.hpp"
#include "koipy/bot/connections.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/miaospeed/reverse_pool.hpp"
#include "koipy/miaospeed/signature.hpp"
#include "koipy/value.hpp"

using namespace koipy;
using namespace koipy::miaospeed;
using namespace std::chrono_literals;
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;

namespace {

const std::string TOKEN = "loopback-token";
const std::string BACKEND = "backend-loopback";

std::int64_t now_secs() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/// Nonces are global to the process, so every test gets fresh ones.
std::string fresh_nonce(const std::string& tag) {
    static std::atomic<int> counter{0};
    return tag + "-" + std::to_string(now_secs()) + "-" + std::to_string(++counter);
}

ReverseEndpointConfig endpoint_config(std::int64_t pool, const std::string& slave_id = BACKEND,
                                      const std::string& token = TOKEN) {
    ReverseEndpointConfig c;
    c.slave_id = slave_id;
    c.token = token;
    c.buildtoken = std::string(DEFAULT_BUILD_TOKEN);
    // Port 0: the kernel picks one, so tests can run side by side.
    c.listen = "127.0.0.1:0";
    c.pool = pool;
    return c;
}

ReverseSigner signer(const std::string& token = TOKEN) { return ReverseSigner{token, std::string(DEFAULT_BUILD_TOKEN)}; }

ReverseHello hello(const std::string& nonce, std::int64_t timestamp, const std::string& token) {
    ReverseHello h;
    h.Version = "4.7.4";
    h.Nonce = nonce;
    h.Timestamp = timestamp;
    h.Sign = signer(token).hello(nonce, std::to_string(timestamp));
    h.Role = std::string(reverse_values::ROLE_SESSION);
    return h;
}

std::string hello_json(const std::string& nonce, const std::string& token, const std::string& role = "session") {
    const auto ts = now_secs();
    Value frame = Value::object();
    frame["Type"] = "hello";
    frame["Protocol"] = "msr-v1";
    frame["Version"] = "4.7.4";
    frame["Nonce"] = nonce;
    frame["Timestamp"] = ts;
    frame["Sign"] = signer(token).hello(nonce, std::to_string(ts));
    frame["Role"] = role;
    return to_json_string(frame, false);
}

/// Plays the backend: a blocking WebSocket client.
class Backend {
public:
    explicit Backend(std::uint16_t port) : ws_(ioc_) {
        asio::ip::tcp::resolver resolver(ioc_);
        beast::get_lowest_layer(ws_).connect(resolver.resolve("127.0.0.1", std::to_string(port)));
        ws_.handshake("127.0.0.1:" + std::to_string(port), "/");
    }
    void send(const std::string& text) {
        ws_.text(true);
        ws_.write(asio::buffer(text));
    }
    /// Next text frame, or empty when the connection closed or timed out.
    std::optional<std::string> read(std::chrono::milliseconds limit = 5s) {
        beast::get_lowest_layer(ws_).expires_after(limit);
        beast::flat_buffer buffer;
        beast::error_code ec;
        ws_.read(buffer, ec);
        if (ec) {
            last_error = ec;
            return std::nullopt;
        }
        return beast::buffers_to_string(buffer.data());
    }
    Value read_json(std::chrono::milliseconds limit = 5s) {
        auto text = read(limit);
        if (!text) throw std::runtime_error("no frame: " + last_error.message());
        return Value::parse(*text);
    }
    websocket::close_reason close_reason() const { return ws_.reason(); }
    void close() {
        beast::error_code ec;
        beast::get_lowest_layer(ws_).expires_after(2s);
        ws_.close(websocket::close_code::normal, ec);
    }
    beast::error_code last_error;

private:
    asio::io_context ioc_;
    websocket::stream<beast::tcp_stream> ws_;
};

/// Dials in, says hello and returns the ack.
std::pair<std::unique_ptr<Backend>, ReverseAck> dial_and_handshake(std::uint16_t port, const std::string& nonce,
                                                                   const std::string& token = TOKEN) {
    auto backend = std::make_unique<Backend>(port);
    backend->send(hello_json(nonce, token));
    const auto raw = backend->read_json();
    EXPECT_EQ(raw.value("Type", ""), "ack") << to_json_string(raw, false);
    return {std::move(backend), ReverseAck::from_obj(raw)};
}

std::string read_error(Backend& backend) {
    const auto raw = backend.read_json();
    EXPECT_EQ(raw.value("Type", ""), "error") << to_json_string(raw, false);
    return raw.value("Error", "");
}

template <class Pred>
bool eventually(Pred pred, std::chrono::milliseconds limit = 2s) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(10ms);
    }
    return pred();
}

}  // namespace

// ---------------------------------------------------------------------------
// Unit tests (reverse_pool.rs)
// ---------------------------------------------------------------------------

TEST(ReversePool, NormalizePoolClampsLikePython) {
    EXPECT_EQ(normalize_pool(std::nullopt), 1);
    EXPECT_EQ(normalize_pool(0), 1);
    EXPECT_EQ(normalize_pool(-5), 1);
    EXPECT_EQ(normalize_pool(7), 7);
    EXPECT_EQ(normalize_pool(99), 16);
}

TEST(ReversePool, SplitListenToleratesShorthands) {
    using P = std::pair<std::string, std::uint16_t>;
    EXPECT_EQ(split_listen("127.0.0.1:8766"), (P{"127.0.0.1", 8766}));
    EXPECT_EQ(split_listen(":9000"), (P{"127.0.0.1", 9000}));
    EXPECT_EQ(split_listen("9001"), (P{"127.0.0.1", 9001}));
    EXPECT_EQ(split_listen(""), (P{"127.0.0.1", 8766}));
    EXPECT_EQ(split_listen("  0.0.0.0:7000 "), (P{"0.0.0.0", 7000}));
    EXPECT_THROW(split_listen("http://x:1"), std::runtime_error);
    EXPECT_THROW(split_listen("no-port"), std::runtime_error);
}

TEST(ReversePool, EndpointConfigFromSlave) {
    config::MiaoSpeedSlave slave;
    slave.id = "rev";
    slave.reverse = true;
    slave.token = "t";
    auto c = ReverseEndpointConfig::from_slave(slave);
    EXPECT_EQ(c.slave_id, "rev");
    EXPECT_EQ(c.token, "t");
    EXPECT_EQ(c.buildtoken, DEFAULT_BUILD_TOKEN);
    EXPECT_EQ(c.listen, DEFAULT_REVERSE_LISTEN);
    EXPECT_EQ(c.pool, 1);
    slave.buildtoken = "bt";
    slave.reverseListen = ":9100";
    slave.reverseTLS = true;
    c = ReverseEndpointConfig::from_slave(slave);
    EXPECT_EQ(c.buildtoken, "bt");
    EXPECT_EQ(c.listen, ":9100");
    EXPECT_TRUE(c.tls);
    EXPECT_EQ(c.listen_addr(), (std::pair<std::string, std::uint16_t>{"127.0.0.1", 9100}));
}

TEST(ReversePool, HandshakeAcceptsASignedHello) {
    const ReverseHandshake handshake(endpoint_config(1));
    const auto frame = hello(fresh_nonce("nonce"), now_secs(), TOKEN);
    EXPECT_FALSE(handshake.verify(frame).has_value());
    const auto ack = handshake.ack(frame, "sess-1");
    EXPECT_EQ(ack.Type, reverse_values::TYPE_ACK);
    EXPECT_EQ(ack.Protocol, reverse_values::PROTOCOL_V1);
    EXPECT_EQ(ack.Name, REVERSE_APP_NAME);
    EXPECT_EQ(ack.SessionID, "sess-1");
    EXPECT_EQ(ack.Pool, 1);
    EXPECT_TRUE(ack.Control);
    EXPECT_EQ(ack.Sign, signer().ack(frame.Sign));
    auto control = frame;
    control.Role = std::string(reverse_values::ROLE_CONTROL);
    EXPECT_EQ(handshake.ack(control, "ctl").Pool, 0);
}

TEST(ReversePool, HandshakeRejectsBadSignatureAndReplays) {
    const ReverseHandshake handshake(endpoint_config(1));
    auto wrong = hello(fresh_nonce("bad"), now_secs(), "other-token");
    wrong.Sign = "deadbeef";
    auto rejection = handshake.verify(wrong);
    ASSERT_TRUE(rejection);
    EXPECT_FALSE(rejection->silent);
    EXPECT_EQ(rejection->message,
              "handshake signature mismatch, check the token and the buildtoken of this backend");
    wrong.Sign = "签名";
    EXPECT_EQ(handshake.verify(wrong)->message, rejection->message);

    const auto frame = hello(fresh_nonce("replay"), now_secs(), TOKEN);
    EXPECT_FALSE(handshake.verify(frame));
    rejection = handshake.verify(frame);
    ASSERT_TRUE(rejection);
    EXPECT_EQ(rejection->message, "replayed reverse hello");
}

TEST(ReversePool, HandshakeRejectsWrongProtocolAndClock) {
    const ReverseHandshake handshake(endpoint_config(1));
    auto frame = hello(fresh_nonce("proto"), now_secs(), TOKEN);
    frame.Protocol = "msr-v2";
    EXPECT_EQ(handshake.verify(frame)->message, "invalid reverse hello, expected protocol msr-v1");
    frame = hello("", now_secs(), TOKEN);
    EXPECT_EQ(handshake.verify(frame)->message, "invalid reverse hello, empty nonce");

    const auto skewed = now_secs() - 7200;
    frame = hello(fresh_nonce("skew"), skewed, TOKEN);
    const auto rejection = handshake.verify(frame);
    ASSERT_TRUE(rejection);
    EXPECT_NE(rejection->message.find("clock"), std::string::npos) << rejection->message;
    EXPECT_TRUE(rejection->message.starts_with("handshake timestamp is +720")) << rejection->message;
    EXPECT_NE(rejection->message.find("allowed ±3600s"), std::string::npos) << rejection->message;

    // A signed but unreadable timestamp.
    frame = hello(fresh_nonce("ts"), now_secs(), TOKEN);
    frame.Timestamp = "soon";
    frame.Sign = signer().hello(frame.Nonce, "soon");
    EXPECT_EQ(handshake.verify(frame)->message, "invalid reverse hello, bad timestamp");
}

TEST(ReversePool, TimestampTextKeepsTheWireForm) {
    EXPECT_EQ(reverse_timestamp_text(Value("1700000000")), "1700000000");
    EXPECT_EQ(reverse_timestamp_text(Value(1700000000)), "1700000000");
    EXPECT_EQ(reverse_timestamp_text(Value(-5)), "-5");
    EXPECT_EQ(reverse_timestamp_text(Value(1.5)), "1.5");
    EXPECT_EQ(reverse_timestamp_text(Value(nullptr)), "");
}

TEST(ReversePool, NonceCacheRejectsReplaysAndIsBounded) {
    NonceCache cache(60s, 2);
    EXPECT_FALSE(cache.seen_before("a"));
    EXPECT_TRUE(cache.seen_before("a"));
    EXPECT_FALSE(cache.seen_before("b"));
    EXPECT_FALSE(cache.seen_before("c"));
    EXPECT_LE(cache.size(), 2u);
}

TEST(ReversePool, BudgetIsPerBackend) {
    auto pool = std::make_shared<ReversePool>(1, std::nullopt);
    pool->register_backend("a");
    pool->register_backend("b");
    pool->set_initial_budget("a", 2);
    EXPECT_EQ(pool->budget_of("a"), 2);
    EXPECT_EQ(pool->budget_of("b"), 1);
    EXPECT_EQ(pool->max_total(), 3u);
    EXPECT_FALSE(pool->register_backend("a"));
    EXPECT_EQ(std::make_shared<ReversePool>(4, 2)->max_total(), 4u);
}

TEST(ReversePool, CountsDemandFromBorrowedAndWaiting) {
    auto pool = std::make_shared<ReversePool>(1, std::nullopt);
    pool->register_backend("a");
    pool->note_borrowed("a", 1);
    pool->note_waiting("a", 2);
    EXPECT_EQ(pool->demand_of("a"), 3);
    pool->note_borrowed("a", -1);
    pool->note_waiting("a", -5);
    EXPECT_EQ(pool->demand_of("a"), 0) << "counts never go negative";
}

TEST(ReversePool, UnregisterForgetsTheBackend) {
    auto pool = std::make_shared<ReversePool>(1, std::nullopt);
    pool->register_backend("a");
    EXPECT_TRUE(pool->registered("a"));
    pool->unregister_backend("a");
    EXPECT_FALSE(pool->registered("a"));
    EXPECT_EQ(pool->budget_of("a"), 1);
}

TEST(ReversePool, CollectReverseConfigsReportsProblems) {
    auto make = [](std::optional<std::string> id, std::string token, std::string listen = "") {
        config::MiaoSpeedSlave s;
        s.id = std::move(id);
        s.reverse = true;
        s.token = std::move(token);
        s.reverseListen = std::move(listen);
        return s;
    };
    config::MiaoSpeedSlave dialed;
    dialed.id = "dialed";
    auto missing_cert = make("tls", "t", ":9300");
    missing_cert.reverseTLS = true;
    const std::vector<config::MiaoSpeedSlave> slaves = {
        dialed,
        make("a", "t", ":9200"),
        make("a", "t", ":9201"),
        make("b", "", ":9202"),
        make("c", "t", "9200"),
        make("d", "t", "x:y:z"),
        make("e", "t", "127.0.0.1:0"),
        make("f", "t", "127.0.0.1:0"),
        missing_cert,
    };
    const auto collected = collect_reverse_configs(slaves);
    std::vector<std::string> ids;
    for (const auto& c : collected.configs) ids.push_back(c.slave_id);
    EXPECT_EQ(ids, (std::vector<std::string>{"a", "e", "f"}));
    EXPECT_EQ(collected.rejected, (std::set<std::string>{"a", "b", "c", "d", "tls"}));
    ASSERT_EQ(collected.problems.size(), 5u);
    EXPECT_EQ(collected.problems[0], "a: 后端标识 'a' 与 'a' 重复，无法区分连接");
    EXPECT_EQ(collected.problems[1], "b: reverse 需要 token，后端 -connect 会用同一个 token 签名");
    EXPECT_EQ(collected.problems[2],
              "c: 监听地址 9200 与 'a' 冲突（每个反向后端需要独立端口，不填 reverseListen 时默认 127.0.0.1:8766）");
    EXPECT_TRUE(collected.problems[3].starts_with("d: reverseListen 无法解析 (x:y:z): ")) << collected.problems[3];
    EXPECT_EQ(collected.problems[4], "tls: reverseTLS=true 需要 reverseCertFile");
}

// ---------------------------------------------------------------------------
// Loopback (reverse_pool_loopback.rs)
// ---------------------------------------------------------------------------

TEST(ReversePoolLoopback, HandshakeAcksAndServesOneTaskPerBorrow) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    const auto port = endpoint.start(endpoint_config(1));
    EXPECT_TRUE(endpoint.running());
    EXPECT_EQ(endpoint.port(), port);
    EXPECT_EQ(endpoint.key(), BACKEND);

    const auto nonce = fresh_nonce("happy");
    auto [backend, ack] = dial_and_handshake(port, nonce);
    EXPECT_EQ(ack.Name, "koipy");
    EXPECT_EQ(ack.Protocol, "msr-v1");
    EXPECT_EQ(ack.Pool, 1);
    EXPECT_TRUE(ack.Control) << "this side must announce control-link support";
    EXPECT_FALSE(ack.SessionID.empty());

    // First task: borrow, send, receive, return.
    auto lease = pool->acquire(BACKEND, 5s);
    const auto first_id = lease.session()->id;
    backend->send(R"({"ID":"task-1"})");
    auto frame = lease.session()->receive(5000ms);
    ASSERT_TRUE(frame);
    EXPECT_EQ(*frame, SessionFrame::make_text(R"({"ID":"task-1"})"));
    ASSERT_TRUE(lease.session()->send_str(R"({"Result":{"Results":[]},"Error":""})"));
    EXPECT_EQ(backend->read(), R"({"Result":{"Results":[]},"Error":""})");
    lease.release();
    EXPECT_EQ(pool->connected_count(BACKEND), 1u) << "a clean return goes back to the pool";

    // Second task reuses the same connection (the backend shook hands once).
    auto again = pool->acquire(BACKEND, 5s);
    EXPECT_EQ(again.session()->id, first_id);
    backend->send(R"({"ID":"task-2"})");
    frame = again.session()->receive(5000ms);
    ASSERT_TRUE(frame);
    EXPECT_EQ(*frame, SessionFrame::make_text(R"({"ID":"task-2"})"));
    // Nothing more: the receive times out.
    EXPECT_FALSE(again.session()->receive(50ms));
    again.release();

    endpoint.stop();
    EXPECT_FALSE(endpoint.running());
    EXPECT_EQ(pool->connected_count(BACKEND), 0u) << "no pooled connection after stop";
    EXPECT_FALSE(pool->registered(BACKEND));
    // The backend sees the 1013 close.
    EXPECT_FALSE(backend->read());
    EXPECT_EQ(static_cast<int>(backend->close_reason().code), 1013);
}

TEST(ReversePoolLoopback, BadSignatureIsRejectedWithAReason) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    const auto port = endpoint.start(endpoint_config(1));
    Backend backend(port);
    backend.send(hello_json(fresh_nonce("bad-sign"), "wrong-token"));
    const auto reason = read_error(backend);
    EXPECT_NE(reason.find("signature mismatch"), std::string::npos) << reason;
    EXPECT_EQ(pool->connected_count(BACKEND), 0u);
    endpoint.stop();
}

TEST(ReversePoolLoopback, ReplayedHelloIsRejected) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    const auto port = endpoint.start(endpoint_config(1));
    const auto nonce = fresh_nonce("replay");
    auto [first, ack] = dial_and_handshake(port, nonce);
    EXPECT_EQ(ack.Pool, 1);
    Backend second(port);
    // Same nonce on a new connection (signed with the same timestamp second, so the sign matches).
    second.send(hello_json(nonce, TOKEN));
    const auto reason = read_error(second);
    // Either the replay check or, if the second ticked, the signature differs only in the timestamp
    // and the nonce is still the one already seen.
    EXPECT_EQ(reason, "replayed reverse hello");
    endpoint.stop();
}

TEST(ReversePoolLoopback, SilentRejectsCloseWithoutAReply) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    const auto port = endpoint.start(endpoint_config(1));
    Backend backend(port);
    backend.send("not json");
    EXPECT_FALSE(backend.read());
    EXPECT_EQ(backend.last_error, websocket::error::closed);

    Backend wrong_type(port);
    wrong_type.send(R"({"Type":"scale","Pool":2,"Seq":1})");
    EXPECT_EQ(read_error(wrong_type), "invalid reverse hello, expected Type 'hello'");
    endpoint.stop();
}

TEST(ReversePoolLoopback, AcquireWithoutAListenerReportsNotRegistered) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    try {
        (void)pool->acquire("nobody", 50ms);
        FAIL() << "nothing to borrow without a listener";
    } catch (const ReversePoolError& e) {
        EXPECT_EQ(e.kind(), ReversePoolError::Kind::NotRegistered);
        EXPECT_STREQ(e.what(),
                     "backend 'nobody' has no reverse endpoint registered; enable reverse=true on this slave and "
                     "restart koipy");
    }
}

TEST(ReversePoolLoopback, CancelledAcquireReleasesDemand) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    endpoint.start(endpoint_config(1));
    std::atomic<bool> cancelled{false};
    std::jthread trigger([&] { std::this_thread::sleep_for(60ms); cancelled = true; });
    auto start = std::chrono::steady_clock::now();
    EXPECT_THROW(pool->acquire(BACKEND, 3s, &cancelled), ReversePoolError);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 500ms);
    EXPECT_EQ(pool->demand_of(BACKEND), 0);
    endpoint.stop();
}

TEST(ReversePoolLoopback, AcquireTimesOutWhenTheBackendNeverDialsIn) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    endpoint.start(endpoint_config(1));
    const auto started = std::chrono::steady_clock::now();
    try {
        (void)pool->acquire(BACKEND, 200ms);
        FAIL() << "borrowing must time out";
    } catch (const ReversePoolError& e) {
        EXPECT_EQ(e.kind(), ReversePoolError::Kind::NoConnection);
        EXPECT_NE(std::string(e.what()).find("no live reverse connection for backend 'backend-loopback' after 0s"),
                  std::string::npos)
            << e.what();
    }
    EXPECT_GE(std::chrono::steady_clock::now() - started, 200ms);
    EXPECT_EQ(pool->demand_of(BACKEND), 0);
    endpoint.stop();
}

TEST(ReversePoolLoopback, ADroppedLeaseDoesNotReturnTheConnection) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    const auto port = endpoint.start(endpoint_config(1));
    auto [backend, ack] = dial_and_handshake(port, fresh_nonce("drop"));
    ASSERT_TRUE(eventually([&] { return pool->connected_count(BACKEND) == 1; }));
    std::shared_ptr<ReverseSession> session;
    {
        auto lease = pool->acquire(BACKEND, 5s);
        session = lease.session();
        EXPECT_EQ(pool->demand_of(BACKEND), 1);
        // Dropped without release: a dirty connection is closed, never pooled.
    }
    EXPECT_EQ(pool->demand_of(BACKEND), 0);
    EXPECT_TRUE(session->wait_closed_for(2s));
    EXPECT_EQ(pool->connected_count(BACKEND), 0u);
    // The backend sees a normal close (the pool could still take it).
    EXPECT_FALSE(backend->read());
    EXPECT_EQ(static_cast<int>(backend->close_reason().code), 1000);
    endpoint.stop();
}

TEST(ReversePoolLoopback, FullPoolRefusesAnotherConnection) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    const auto port = endpoint.start(endpoint_config(1));
    auto [first, ack] = dial_and_handshake(port, fresh_nonce("full-1"));
    ASSERT_TRUE(eventually([&] { return pool->connected_count(BACKEND) == 1; }));
    Backend second(port);
    second.send(hello_json(fresh_nonce("full-2"), TOKEN));
    EXPECT_EQ(read_error(second), "too many reverse connections for this backend");
    EXPECT_EQ(pool->connected_count(BACKEND), 1u);
    endpoint.stop();
}

TEST(ReversePoolLoopback, ABackendThatHangsUpLeavesThePool) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    const auto port = endpoint.start(endpoint_config(1));
    auto [backend, ack] = dial_and_handshake(port, fresh_nonce("hangup"));
    ASSERT_TRUE(eventually([&] { return pool->connected_count(BACKEND) == 1; }));
    backend->close();
    EXPECT_TRUE(eventually([&] { return pool->connected_count(BACKEND) == 0; }));
    endpoint.stop();
}

TEST(ReversePoolLoopback, ConnectionStopsWhenTheReceiveBufferFills) {
    struct Case {
        std::size_t size, count;
    };
    for (const auto& [size, count] : {Case{1, REVERSE_RECEIVE_FRAME_LIMIT + 1},
                                      Case{REVERSE_RECEIVE_BYTE_LIMIT / 2 + 1, 2}}) {
        auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
        ReverseEndpoint endpoint(pool);
        const auto port = endpoint.start(endpoint_config(1));
        auto [backend, ack] = dial_and_handshake(port, fresh_nonce("overflow"));
        auto lease = pool->acquire(BACKEND, 5s);
        const std::string payload(size, 'a');
        for (std::size_t i = 0; i < count; ++i) backend->send(payload);
        ASSERT_TRUE(lease.session()->wait_closed_for(5s)) << "size " << size;
        EXPECT_TRUE(lease.session()->overflowed());
        EXPECT_LE(reverse_buffered_bytes(), REVERSE_RECEIVE_BYTE_LIMIT);
        const auto frame = lease.session()->receive(100ms);
        ASSERT_TRUE(frame);
        EXPECT_EQ(frame->kind, SessionFrame::Kind::Closed) << "an overflowed link reads as closed";
        lease.close(ReverseCloseCode::Away);
        endpoint.stop();
    }
    EXPECT_EQ(reverse_buffered_bytes(), 0u);
}

TEST(ReversePoolLoopback, StartRejectsABusyPortAndASecondStart) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint first(pool);
    const auto port = first.start(endpoint_config(1, "a"));
    try {
        first.start(endpoint_config(1, "a"));
        FAIL();
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "reverse endpoint for 'a' is already running");
    }
    ReverseEndpoint second(pool);
    auto taken = endpoint_config(1, "b");
    taken.listen = "127.0.0.1:" + std::to_string(port);
    try {
        second.start(taken);
        FAIL();
    } catch (const std::runtime_error& e) {
        EXPECT_TRUE(std::string(e.what()).starts_with("reverse endpoint cannot listen on 127.0.0.1:" +
                                                      std::to_string(port) + ": "))
            << e.what();
    }
    EXPECT_FALSE(second.running());
    ReverseEndpoint unnamed(pool);
    try {
        unnamed.start(endpoint_config(1, ""));
        FAIL();
    } catch (const std::runtime_error& e) {
        EXPECT_STREQ(e.what(), "reverse endpoint needs a slave id");
    }
    first.stop();
}

TEST(ReversePoolLoopback, ControlLinkGrowsThePoolWhenTasksWait) {
    auto pool = std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL, std::nullopt);
    ReverseEndpoint endpoint(pool);
    const auto port = endpoint.start(endpoint_config(1));
    auto [session_backend, ack] = dial_and_handshake(port, fresh_nonce("ctl-session"));
    ASSERT_TRUE(eventually([&] { return pool->connected_count(BACKEND) == 1; }));

    Backend control(port);
    control.send(hello_json(fresh_nonce("ctl"), TOKEN, "control"));
    const auto control_ack = ReverseAck::from_obj(control.read_json());
    EXPECT_EQ(control_ack.Pool, 0);
    EXPECT_TRUE(control_ack.SessionID.starts_with("ctl-"));

    // One task holds the only connection and a second waits: demand 2 > budget 1.
    auto held = pool->acquire(BACKEND, 5s);
    auto waiting = std::async(std::launch::async, [&] {
        try {
            return std::optional(pool->acquire(BACKEND, 8s));
        } catch (const ReversePoolError&) {
            return std::optional<SessionLease>();
        }
    });
    const auto scale = ReverseScale::from_obj(control.read_json(8s));
    EXPECT_EQ(scale.Pool, 2);
    EXPECT_EQ(scale.Seq, 0);
    ReverseScaleAck reply;
    reply.Seq = 0;
    reply.Pool = 2;
    control.send(reply.to_json());
    EXPECT_TRUE(eventually([&] { return pool->budget_of(BACKEND) == 2; }, 3s));

    // The backend dials a second connection; the waiting task gets it.
    auto [second_backend, second_ack] = dial_and_handshake(port, fresh_nonce("ctl-session-2"));
    auto lease = waiting.get();
    ASSERT_TRUE(lease);
    EXPECT_NE(lease->session()->id, held.session()->id);
    lease->release();
    held.release();
    EXPECT_EQ(pool->connected_count(BACKEND), 2u);
    endpoint.stop();
    EXPECT_FALSE(control.read());
}

// ---------------------------------------------------------------------------
// Speed-test client over a reverse connection (reverse_client_loopback.rs)
// ---------------------------------------------------------------------------

namespace {

struct FakeLang final : bot::LangTexts {
    std::string error() const override { return "❌错误:"; }
    std::string ws_conn_err5() const override { return "❌已取消:"; }
    std::string ws_conn_err4() const override { return "❌连接超时:"; }
    std::string ws_conn_err6() const override { return "❌连接断开:"; }
};

const std::string CLIENT_TOKEN = "reverse-loopback-token";

std::string result_frame(const std::string& version) {
    return R"({"Result":{"Results":[{"Grouping":"","ProxyInfo":{"Name":"n1","Address":"1.2.3.4:443","Type":"ss"},)"
           R"("InvokeDuration":1,"Matrices":[{"Type":"TEST_PING_RTT","Payload":"{\"Value\": 42}"}]}]},)"
           R"("MiaoSpeedVersion":")" +
           version + R"("})";
}

config::MiaoSpeedSlave reverse_slave(const std::string& slave_id) {
    config::MiaoSpeedSlave s;
    s.id = slave_id;
    s.reverse = true;
    s.token = CLIENT_TOKEN;
    return s;
}

SlaveRequest ping_request() {
    SlaveRequest r;
    r.Options.Matrices = {SlaveRequestMatrixEntry::ping()};
    r.Basics.ID = "task-1";
    r.Basics.Slave = "reverse";
    r.Basics.SlaveName = "reverse";
    return r;
}

/// A backend that answers `replies` requests with a result, then only listens.
struct AnsweringBackend {
    AnsweringBackend(std::uint16_t port, const std::string& nonce, int replies) {
        backend = std::make_unique<Backend>(port);
        backend->send(hello_json(nonce, CLIENT_TOKEN));
        const auto ack = backend->read_json();
        EXPECT_EQ(ack.value("Type", ""), "ack");
        session = ack.value("SessionID", "");
        worker = std::thread([this, replies] {
            int answered = 0;
            while (!stop.load()) {
                auto text = backend->read(200ms);
                if (!text) {
                    if (backend->last_error == beast::error::timeout) continue;
                    return;
                }
                if (answered >= replies) continue;
                ++answered;
                backend->send(result_frame("9.9.9"));
            }
        });
    }
    ~AnsweringBackend() {
        stop = true;
        if (worker.joinable()) worker.join();
    }
    std::unique_ptr<Backend> backend;
    std::string session;
    std::atomic<bool> stop{false};
    std::thread worker;
};

std::pair<std::unique_ptr<ReverseEndpoint>, std::uint16_t> start_global_endpoint(const std::string& slave_id) {
    install_reverse_pool();
    auto endpoint = std::make_unique<ReverseEndpoint>(global_pool());
    const auto port = endpoint->start(endpoint_config(1, slave_id, CLIENT_TOKEN));
    return {std::move(endpoint), port};
}

}  // namespace

TEST(ReverseClientLoopback, ATaskBorrowsTheConnectionAndReturnsIt) {
    const std::string slave_id = "reverse-task-backend";
    auto [endpoint, port] = start_global_endpoint(slave_id);
    AnsweringBackend backend(port, fresh_nonce("client"), 2);
    ASSERT_TRUE(eventually([&] { return global_pool()->connected_count(slave_id) == 1; }));

    auto registry = std::make_shared<bot::ConnectionRegistry>(bot::ConnectionRegistry::isolated());
    for (const char* task : {"task-1", "task-2"}) {
        bot::MiaoSpeedClient client(reverse_slave(slave_id), ping_request(), {Value::parse(R"({"name":"n1"})")},
                                    {0, 1});
        const auto result = client.start(task, registry, nullptr, FakeLang{});
        EXPECT_FALSE(result.data.contains("error")) << to_json_string(result.data, false);
        EXPECT_EQ(result.data.value("TLS RTT", Value()), Value::parse("[42]"));
        EXPECT_EQ(result.data.value("version", Value()), Value("9.9.9"));
        EXPECT_EQ(global_pool()->connected_count(slave_id), 1u) << "a clean run returns the connection";
    }
    EXPECT_FALSE(backend.session.empty());
    endpoint->stop();
}

TEST(ReverseClientLoopback, ATaskCanBeStoppedThroughTheRegistry) {
    const std::string slave_id = "reverse-cancel-backend";
    auto [endpoint, port] = start_global_endpoint(slave_id);
    AnsweringBackend backend(port, fresh_nonce("cancel"), 0);
    ASSERT_TRUE(eventually([&] { return global_pool()->connected_count(slave_id) == 1; }));

    auto registry = std::make_shared<bot::ConnectionRegistry>(bot::ConnectionRegistry::isolated());
    auto task = std::async(std::launch::async, [&] {
        bot::MiaoSpeedClient client(reverse_slave(slave_id), ping_request(), {Value::parse(R"({"name":"n1"})")},
                                    {0, 1});
        return client.start("reverse-cancel-task", registry, nullptr, FakeLang{});
    });
    ASSERT_TRUE(eventually([&] { return registry->contains("reverse-cancel-task"); }));
    EXPECT_EQ(registry->stop("reverse-cancel-task", 0), "");
    ASSERT_EQ(task.wait_for(5s), std::future_status::ready) << "the task ends after the stop";
    const auto result = task.get();
    EXPECT_EQ(result.data.value("error", ""), "❌已取消:");
    EXPECT_EQ(global_pool()->connected_count(slave_id), 0u) << "a cancelled connection never goes back";
    endpoint->stop();
}

TEST(ReverseClientLoopback, PingReportsTheReverseFailureKinds) {
    install_reverse_pool();
    const auto unregistered = reverse_slave("reverse-nobody");
    bot::MiaoSpeedClient client(unregistered, ping_request(), {}, {0, 1});
    // Not registered: fails at once, without waiting for the acquire timeout.
    const auto started = std::chrono::steady_clock::now();
    bot::set_reverse_pool_probe({[](const std::string& id) { return global_pool()->registered(id); },
                                 [](const std::string& id) { return global_pool()->connected_count(id); }});
    const auto result = client.ping_result(1s, 1s);
    EXPECT_EQ(result.error, "configuration");
    EXPECT_LT(std::chrono::steady_clock::now() - started, 2s);
}
