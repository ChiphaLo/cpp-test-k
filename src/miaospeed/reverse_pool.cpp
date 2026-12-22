// Port of utils/src/miaospeed/reverse_pool.rs.
//
// Upstream runs each connection as three tokio tasks (writer, reader, pinger). Here
// they are Boost.Asio coroutines on one shared I/O thread; the state that borrowing
// tasks touch (frames, outgoing commands, the dead flag) sits behind a mutex.

#include "koipy/miaospeed/reverse_pool.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <future>
#include <map>
#include <thread>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>

#include "koipy/error.hpp"
#include "koipy/log.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/miaospeed/signature.hpp"
#include "koipy/miaospeed/transport.hpp"
#include "koipy/version.hpp"

namespace koipy::miaospeed {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
namespace ssl = asio::ssl;
using tcp = asio::ip::tcp;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

constexpr auto HELLO_TIMEOUT = 10s;
/// Allowed hello timestamp drift (replay protection, not a sync requirement).
constexpr double HELLO_MAX_SKEW_SECS = 3600.0;
/// Above this drift only a warning is logged.
constexpr double HELLO_DRIFT_WARN_SECS = 60.0;
constexpr double READ_WINDOW_FACTOR = 2.0;
constexpr double MIN_READ_WINDOW = 30.0;
/// Pings never go faster than this (the backend's `reverseHeartbeatMinSecs` is 10 too).
constexpr double MIN_PING_INTERVAL = 10.0;
/// Control link read window: two heartbeat intervals.
constexpr auto CONTROL_READ_WINDOW = 60s;
constexpr auto SCALE_INTERVAL = 5s;
/// Longer than one backend scale round trip (its `reverseScaleReplyTimeout` is 5 s).
constexpr auto SCALE_ACK_TIMEOUT = 10s;
/// Demand has to stay low this long before the pool shrinks.
constexpr auto SHRINK_HOLD = 60s;
constexpr auto RECLAIM_GRACE = 500ms;
constexpr int RECLAIM_ATTEMPTS = 3;
constexpr auto CLOSE_WAIT = 2s;
/// Close code when this side drops a connection but wants the backend to dial again later
/// (1013 TRY_AGAIN_LATER). The backend redials at once on 1000/1001/1006, so "pool full" and
/// "endpoint replaced" must not use the normal code, or it turns into a hot redial loop.
constexpr ReverseCloseCode BUSY_CLOSE = ReverseCloseCode::Again;
constexpr std::string_view SIGN_MISMATCH =
    "handshake signature mismatch, check the token and the buildtoken of this backend";

std::atomic<std::size_t> g_buffered_bytes{0};

double now_secs() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string session_id(std::string_view prefix) {
    const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    return std::format("{}{:x}", prefix, static_cast<std::uint64_t>(nanos));
}

bool constant_time_eq(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < left.size(); ++i)
        diff |= static_cast<unsigned char>(left[i]) ^ static_cast<unsigned char>(right[i]);
    return diff == 0;
}

bool is_ascii(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

NonceCache& global_nonces_locked(std::unique_lock<std::mutex>& lock) {
    static std::mutex mutex;
    static NonceCache cache(std::chrono::hours(1), 4096);
    lock = std::unique_lock(mutex);
    return cache;
}

/// The shared I/O thread. Never destroyed, so sockets that outlive main() stay valid.
class IoRuntime {
public:
    static IoRuntime& get() {
        static IoRuntime* runtime = new IoRuntime();
        return *runtime;
    }
    asio::io_context& ioc() { return ioc_; }
    asio::any_io_executor executor() { return ioc_.get_executor(); }
    bool on_io_thread() { return ioc_.get_executor().running_in_this_thread(); }

    /// Runs `fn` on the I/O thread and waits for it.
    template <class Fn>
    void run_and_wait(Fn&& fn) {
        if (on_io_thread()) {
            fn();
            return;
        }
        std::promise<void> done;
        auto future = done.get_future();
        asio::post(ioc_, [&] {
            fn();
            done.set_value();
        });
        future.wait();
    }

private:
    IoRuntime() : guard_(asio::make_work_guard(ioc_)) {
        std::thread([this] {
            for (;;) {
                try {
                    ioc_.run();
                    return;
                } catch (const std::exception& e) {
                    log::error(std::string("反向连接 I/O 线程异常: ") + e.what());
                }
            }
        }).detach();
    }

    asio::io_context ioc_;
    asio::executor_work_guard<asio::io_context::executor_type> guard_;
};

websocket::close_reason close_reason(ReverseCloseCode code) {
    return websocket::close_reason(static_cast<websocket::close_code>(static_cast<std::uint16_t>(code)));
}

}  // namespace

std::size_t reverse_buffered_bytes() { return g_buffered_bytes.load(std::memory_order_relaxed); }

std::int64_t normalize_pool(std::optional<std::int64_t> value) {
    if (!value) return DEFAULT_REVERSE_POOL;
    return std::clamp(*value, DEFAULT_REVERSE_POOL, MAX_REVERSE_POOL);
}

std::pair<std::string, std::uint16_t> split_listen(std::string_view listen) {
    std::string_view raw = listen;
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) raw.remove_suffix(1);
    if (raw.empty()) raw = DEFAULT_REVERSE_LISTEN;
    std::string patched;
    if (raw.starts_with(':')) {
        patched = "127.0.0.1:" + std::string(raw.substr(1));
    } else if (std::all_of(raw.begin(), raw.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        patched = "127.0.0.1:" + std::string(raw);
    } else {
        patched = std::string(raw);
    }
    MiaoSpeedEndpoint endpoint;
    try {
        endpoint = MiaoSpeedEndpoint::from_address(patched, std::nullopt);
    } catch (const std::exception& e) {
        throw std::runtime_error(e.what());
    }
    if (endpoint.port < 0 || endpoint.port > 65535)
        throw std::runtime_error("端口超出范围: " + std::to_string(endpoint.port));
    return {endpoint.host, static_cast<std::uint16_t>(endpoint.port)};
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

ReverseEndpointConfig ReverseEndpointConfig::from_slave(const config::MiaoSpeedSlave& slave) {
    ReverseEndpointConfig c;
    c.slave_id = slave.transport_key();
    c.token = slave.token.value_or("");
    c.buildtoken = slave.buildtoken && !slave.buildtoken->empty() ? *slave.buildtoken
                                                                     : std::string(DEFAULT_BUILD_TOKEN);
    const bool blank = std::all_of(slave.reverseListen.begin(), slave.reverseListen.end(),
                                   [](char ch) { return std::isspace(static_cast<unsigned char>(ch)); });
    c.listen = blank ? std::string(DEFAULT_REVERSE_LISTEN) : slave.reverseListen;
    c.tls = slave.reverseTLS;
    c.cert_file = slave.reverseCertFile;
    c.key_file = slave.reverseKeyFile;
    c.pool = DEFAULT_REVERSE_POOL;
    return c;
}

std::tuple<std::string, std::string, std::string, bool, std::string, std::string, std::int64_t>
ReverseEndpointConfig::fingerprint() const {
    return {token, buildtoken, listen, tls, cert_file, key_file, pool};
}

// ---------------------------------------------------------------------------
// Handshake
// ---------------------------------------------------------------------------

NonceCache::NonceCache(std::chrono::milliseconds ttl, std::size_t capacity)
    : ttl_(std::max(ttl, std::chrono::milliseconds(1000))), capacity_(std::max<std::size_t>(capacity, 1)) {}

bool NonceCache::seen_before(const std::string& nonce) {
    const auto now = Clock::now();
    if (seen_.contains(nonce)) return true;
    if (seen_.size() >= capacity_) {
        std::erase_if(seen_, [&](const auto& item) { return now - item.second > ttl_; });
        while (seen_.size() >= capacity_ && !seen_.empty()) seen_.erase(seen_.begin());
    }
    seen_.emplace(nonce, now);
    return false;
}

std::string reverse_timestamp_text(const Value& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_null()) return "";
    if (value.is_number_unsigned()) return std::to_string(value.get<std::uint64_t>());
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    if (value.is_number_float()) return zmij_format(value.get<double>());
    return to_json_string(value, false);
}

ReverseHandshake::ReverseHandshake(ReverseEndpointConfig config)
    : config_(std::move(config)), signer_{config_.token, config_.buildtoken} {}

ReverseAck ReverseHandshake::ack(const ReverseHello& hello, const std::string& session_id) const {
    ReverseAck ack;
    ack.Sign = signer_.ack(hello.Sign);
    ack.Version = VERSION;
    ack.Name = std::string(REVERSE_APP_NAME);
    ack.Timestamp = static_cast<std::int64_t>(now_secs());
    ack.SessionID = session_id;
    ack.Pool = hello.is_control() ? 0 : config_.pool;
    // Tell the backend that a control link is supported, so it dials one.
    ack.Control = true;
    return ack;
}

ReverseError ReverseHandshake::error(const std::string& reason) {
    ReverseError e;
    e.Error = reason;
    return e;
}

std::optional<ReverseDecodeError> ReverseHandshake::verify(const ReverseHello& hello) const {
    auto rejected = [](std::string message) { return ReverseDecodeError{false, std::move(message)}; };
    if (hello.Protocol != reverse_values::PROTOCOL_V1)
        return rejected("invalid reverse hello, expected protocol " + std::string(reverse_values::PROTOCOL_V1));
    if (hello.Nonce.empty()) return rejected("invalid reverse hello, empty nonce");
    if (!is_ascii(hello.Sign)) return rejected(std::string(SIGN_MISMATCH));
    // The signature covers the raw Timestamp, so check it before reading the time.
    const auto expected = signer_.hello(hello.Nonce, reverse_timestamp_text(hello.Timestamp));
    if (!constant_time_eq(hello.Sign, expected)) return rejected(std::string(SIGN_MISMATCH));
    const auto drift = hello.timestamp_drift();
    if (!drift) return rejected("invalid reverse hello, bad timestamp");
    if (std::abs(*drift) > HELLO_MAX_SKEW_SECS)
        return rejected(std::format("handshake timestamp is {:+.0f}s off, allowed ±{}s (check the clock on both hosts)",
                                    *drift, rust_display_float(HELLO_MAX_SKEW_SECS)));
    if (std::abs(*drift) > HELLO_DRIFT_WARN_SECS)
        log::warn(std::format("反向端点：后端时钟偏差较大，超过 ±3600s 会被拒绝 backend={} drift_secs={}",
                              config_.slave_id, rust_display_float(*drift)));
    std::unique_lock<std::mutex> lock;
    auto& nonces = global_nonces_locked(lock);
    if (nonces.seen_before(hello.Nonce)) return rejected("replayed reverse hello");
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// One connection: writer, reader, pinger and read-window coroutines
// ---------------------------------------------------------------------------

namespace detail {

class ReverseConn : public std::enable_shared_from_this<ReverseConn> {
public:
    using FrameHandler = std::function<bool(const SessionFrame&)>;

    explicit ReverseConn(asio::any_io_executor ex) : ex_(std::move(ex)), wake_(ex_), ping_timer_(ex_), watchdog_(ex_) {
        wake_.expires_at(Clock::time_point::max());
    }
    virtual ~ReverseConn() {
        std::lock_guard lock(mutex_);
        g_buffered_bytes.fetch_sub(frame_bytes_, std::memory_order_relaxed);
    }

    /// Control links handle frames on the I/O thread instead of queueing them.
    void set_on_frame(FrameHandler handler) { on_frame_ = std::move(handler); }
    /// Runs once on the I/O thread when the connection dies.
    void set_on_dead(std::function<void()> fn) { on_dead_ = std::move(fn); }

    /// Starts the coroutines; call on the I/O thread.
    virtual void start(std::chrono::milliseconds read_window, std::optional<std::chrono::milliseconds> ping) = 0;

    bool is_dead() const {
        std::lock_guard lock(mutex_);
        return dead_;
    }
    bool overflowed() const {
        std::lock_guard lock(mutex_);
        return overflowed_;
    }

    void mark_dead() {
        {
            std::lock_guard lock(mutex_);
            if (dead_) return;
            dead_ = true;
        }
        cv_.notify_all();
        asio::post(ex_, [self = shared_from_this()] { self->on_dead_io(); });
    }

    bool send_text(std::string text) { return enqueue(Cmd{Cmd::Text, std::move(text), {}}); }

    /// Queues a close frame; the connection counts as dead once the writer takes it.
    void request_close(ReverseCloseCode code) {
        {
            std::lock_guard lock(mutex_);
            if (dead_ || close_requested_) return;
            close_requested_ = true;
            out_.push_back(Cmd{Cmd::Close, {}, code});
        }
        wake_writer();
    }

    /// Blocking close as upstream's WsConn::close: wait up to 2 s, then cut the socket.
    void close(ReverseCloseCode code) {
        if (IoRuntime::get().on_io_thread()) {
            request_close(code);
            return;
        }
        if (!is_dead()) {
            request_close(code);
            wait_dead_for(CLOSE_WAIT);
            mark_dead();
        }
    }

    void wait_dead() {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&] { return dead_; });
    }
    bool wait_dead_for(std::chrono::milliseconds limit) {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, limit, [&] { return dead_; });
    }

    void drain_frames() {
        std::lock_guard lock(mutex_);
        frames_.clear();
        g_buffered_bytes.fetch_sub(frame_bytes_, std::memory_order_relaxed);
        frame_bytes_ = 0;
    }

    std::optional<SessionFrame> receive(std::optional<std::chrono::milliseconds> timeout,
                                        const std::atomic<bool>* cancel, bool* cancelled) {
        const auto deadline = timeout ? Clock::now() + *timeout : Clock::time_point::max();
        std::unique_lock lock(mutex_);
        for (;;) {
            if (overflowed_) {
                frames_.clear();
                g_buffered_bytes.fetch_sub(frame_bytes_, std::memory_order_relaxed);
                frame_bytes_ = 0;
                return SessionFrame::of(SessionFrame::Kind::Closed);
            }
            if (!frames_.empty()) {
                auto [frame, bytes] = std::move(frames_.front());
                frames_.pop_front();
                frame_bytes_ -= bytes;
                g_buffered_bytes.fetch_sub(bytes, std::memory_order_relaxed);
                return frame;
            }
            if (dead_) return SessionFrame::of(SessionFrame::Kind::Closed);
            if (cancel && cancel->load()) {
                if (cancelled) *cancelled = true;
                return std::nullopt;
            }
            const auto now = Clock::now();
            if (now >= deadline) return std::nullopt;
            auto step = deadline - now;
            if (cancel) step = std::min<Clock::duration>(step, 50ms);
            cv_.wait_for(lock, step);
        }
    }

    // Test hooks.
    std::size_t queued_frames() const {
        std::lock_guard lock(mutex_);
        return frames_.size();
    }
    std::size_t queued_bytes() const {
        std::lock_guard lock(mutex_);
        return frame_bytes_;
    }

protected:
    struct Cmd {
        enum Kind { Text, Ping, Close } kind;
        std::string text;
        ReverseCloseCode code;
    };

    bool enqueue(Cmd cmd) {
        {
            std::lock_guard lock(mutex_);
            if (dead_ || out_.size() >= REVERSE_RECEIVE_FRAME_LIMIT) return false;
            out_.push_back(std::move(cmd));
        }
        wake_writer();
        return true;
    }

    void wake_writer() {
        asio::post(ex_, [self = shared_from_this()] { self->wake_.cancel(); });
    }

    /// Next command, or empty when dead (the writer then closes) or nothing is queued.
    std::optional<Cmd> next_cmd(bool& dead) {
        std::lock_guard lock(mutex_);
        dead = dead_;
        if (dead_ || out_.empty()) return std::nullopt;
        Cmd cmd = std::move(out_.front());
        out_.pop_front();
        return cmd;
    }

    /// Hands a frame to the reader's consumer; false stops the reader.
    bool deliver(SessionFrame frame) {
        if (on_frame_) return on_frame_(frame);
        const std::size_t bytes = frame.kind == SessionFrame::Kind::Text ? frame.text.size() : 0;
        {
            std::lock_guard lock(mutex_);
            if (dead_) return false;
            if (frames_.size() >= REVERSE_RECEIVE_FRAME_LIMIT || frame_bytes_ + bytes > REVERSE_RECEIVE_BYTE_LIMIT) {
                overflowed_ = true;
            } else {
                frames_.emplace_back(std::move(frame), bytes);
                frame_bytes_ += bytes;
                g_buffered_bytes.fetch_add(bytes, std::memory_order_relaxed);
            }
        }
        cv_.notify_all();
        if (overflowed()) {
            log::warn(std::format("Closing reverse connection after receive buffer overflow frame_limit={} byte_limit={}",
                                  REVERSE_RECEIVE_FRAME_LIMIT, REVERSE_RECEIVE_BYTE_LIMIT));
            return false;
        }
        return true;
    }

    /// Ping from the heartbeat coroutine; a full queue kills the connection.
    bool queue_ping() { return enqueue(Cmd{Cmd::Ping, {}, {}}); }

    virtual void close_socket() = 0;

    void on_dead_io() {
        wake_.cancel();
        ping_timer_.cancel();
        watchdog_.cancel();
        if (on_dead_) {
            auto fn = std::move(on_dead_);
            on_dead_ = nullptr;
            fn();
        }
        on_frame_ = nullptr;
    }

    asio::any_io_executor ex_;
    asio::steady_timer wake_;
    asio::steady_timer ping_timer_;
    asio::steady_timer watchdog_;
    Clock::time_point last_activity_ = Clock::now();

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool dead_ = false;
    bool overflowed_ = false;
    bool close_requested_ = false;
    std::deque<std::pair<SessionFrame, std::size_t>> frames_;
    std::size_t frame_bytes_ = 0;
    std::deque<Cmd> out_;
    FrameHandler on_frame_;
    std::function<void()> on_dead_;
};

template <class WS>
class WsConn final : public ReverseConn {
public:
    WsConn(asio::any_io_executor ex, std::shared_ptr<WS> ws) : ReverseConn(std::move(ex)), ws_(std::move(ws)), force_(ex_) {}

    void start(std::chrono::milliseconds read_window, std::optional<std::chrono::milliseconds> ping) override {
        auto self = std::static_pointer_cast<WsConn>(shared_from_this());
        ws_->control_callback([raw = this](websocket::frame_type, beast::string_view) { raw->last_activity_ = Clock::now(); });
        last_activity_ = Clock::now();
        asio::co_spawn(ex_, self->writer(), asio::detached);
        asio::co_spawn(ex_, self->reader(), asio::detached);
        asio::co_spawn(ex_, self->watchdog(read_window), asio::detached);
        if (ping) asio::co_spawn(ex_, self->pinger(*ping), asio::detached);
    }

private:
    void close_socket() override {
        if (socket_closed_) return;
        socket_closed_ = true;
        force_.cancel();
        beast::error_code ec;
        beast::get_lowest_layer(*ws_).socket().close(ec);
    }

    /// Sends a close frame, cutting the socket if that takes longer than 2 s.
    asio::awaitable<void> graceful_close(websocket::close_reason reason) {
        auto self = shared_from_this();
        force_.expires_after(CLOSE_WAIT);
        force_.async_wait([self, raw = this](const beast::error_code& ec) {
            if (!ec) raw->close_socket();
        });
        beast::error_code ec;
        co_await ws_->async_close(reason, asio::redirect_error(asio::use_awaitable, ec));
        close_socket();
    }

    asio::awaitable<void> writer() {
        auto self = shared_from_this();
        for (;;) {
            bool dead = false;
            auto cmd = next_cmd(dead);
            if (dead) {
                co_await graceful_close(websocket::close_reason{});
                co_return;
            }
            if (!cmd) {
                beast::error_code ec;
                co_await wake_.async_wait(asio::redirect_error(asio::use_awaitable, ec));
                continue;
            }
            beast::error_code ec;
            switch (cmd->kind) {
                case Cmd::Text:
                    ws_->text(true);
                    co_await ws_->async_write(asio::buffer(cmd->text), asio::redirect_error(asio::use_awaitable, ec));
                    break;
                case Cmd::Ping:
                    co_await ws_->async_ping({}, asio::redirect_error(asio::use_awaitable, ec));
                    break;
                case Cmd::Close:
                    // Upstream marks the link dead once the close frame is on its way.
                    mark_dead();
                    co_await graceful_close(close_reason(cmd->code));
                    co_return;
            }
            if (ec) break;
        }
        mark_dead();
        close_socket();
    }

    asio::awaitable<void> reader() {
        auto self = shared_from_this();
        beast::flat_buffer buffer;
        for (;;) {
            beast::error_code ec;
            co_await ws_->async_read(buffer, asio::redirect_error(asio::use_awaitable, ec));
            if (ec) break;
            last_activity_ = Clock::now();
            SessionFrame frame = ws_->got_text() ? SessionFrame::make_text(beast::buffers_to_string(buffer.data()))
                                                 : SessionFrame::of(SessionFrame::Kind::Binary);
            buffer.consume(buffer.size());
            if (!deliver(std::move(frame))) break;
        }
        mark_dead();
    }

    asio::awaitable<void> watchdog(std::chrono::milliseconds window) {
        auto self = shared_from_this();
        for (;;) {
            watchdog_.expires_at(last_activity_ + window);
            beast::error_code ec;
            co_await watchdog_.async_wait(asio::redirect_error(asio::use_awaitable, ec));
            if (is_dead()) co_return;
            if (Clock::now() >= last_activity_ + window) {
                log::warn(std::format("反向会话：读窗口内没有任何帧，判定链路已死 seconds={}",
                                      std::chrono::duration_cast<std::chrono::seconds>(window).count()));
                mark_dead();
                co_return;
            }
        }
    }

    asio::awaitable<void> pinger(std::chrono::milliseconds interval) {
        auto self = shared_from_this();
        for (;;) {
            ping_timer_.expires_after(interval);
            beast::error_code ec;
            co_await ping_timer_.async_wait(asio::redirect_error(asio::use_awaitable, ec));
            if (is_dead()) co_return;
            if (!queue_ping()) {
                mark_dead();
                co_return;
            }
        }
    }

    std::shared_ptr<WS> ws_;
    asio::steady_timer force_;
    bool socket_closed_ = false;
};

}  // namespace detail

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

ReverseSession::ReverseSession(std::string id_, std::string slave_id_, std::shared_ptr<detail::ReverseConn> conn)
    : id(std::move(id_)), slave_id(std::move(slave_id_)), conn_(std::move(conn)) {}

ReverseSession::~ReverseSession() {
    // Upstream's WsConn aborts its tasks on drop: the socket goes with the last owner.
    if (conn_ && !conn_->is_dead()) conn_->mark_dead();
}

bool ReverseSession::alive() const { return !conn_->is_dead(); }

bool ReverseSession::send_str(const std::string& text) { return conn_->send_text(text); }

std::optional<SessionFrame> ReverseSession::receive(std::optional<std::chrono::milliseconds> timeout,
                                                    const std::atomic<bool>* cancel, bool* cancelled) {
    return conn_->receive(timeout, cancel, cancelled);
}

void ReverseSession::close(ReverseCloseCode code) {
    conn_->close(code);
    if (conn_->overflowed()) conn_->drain_frames();
}

void ReverseSession::close_async(ReverseCloseCode code) { conn_->request_close(code); }

void ReverseSession::wait_closed() { conn_->wait_dead(); }

bool ReverseSession::wait_closed_for(std::chrono::milliseconds limit) { return conn_->wait_dead_for(limit); }

bool ReverseSession::overflowed() const { return conn_->overflowed(); }

// ---------------------------------------------------------------------------
// Pool
// ---------------------------------------------------------------------------

ReversePoolError ReversePoolError::not_registered(const std::string& slave_id) {
    return {Kind::NotRegistered, "backend '" + slave_id +
                                     "' has no reverse endpoint registered; enable reverse=true on this slave and "
                                     "restart koipy"};
}

ReversePoolError ReversePoolError::no_connection(const std::string& slave_id, std::uint64_t timeout_secs) {
    return {Kind::NoConnection,
            "no live reverse connection for backend '" + slave_id + "' after " + std::to_string(timeout_secs) +
                "s; check that miaospeed runs with -connect and that the tokens match, and that the backend "
                "accepted the pool size this endpoint asked it for"};
}

namespace {
/// Every register gets a fresh generation, so a lease from before a reload never goes back into
/// the new pool (upstream restarts the count at 1 after unregister; a process-wide counter cannot collide).
std::atomic<std::uint64_t> g_generation{0};

template <class Map>
auto get_or(const Map& map, const std::string& key, typename Map::mapped_type fallback) {
    const auto it = map.find(key);
    return it == map.end() ? fallback : it->second;
}
}  // namespace

ReversePool::ReversePool(std::int64_t max_per_slave, std::optional<std::int64_t> max_total)
    : max_per_slave_(normalize_pool(max_per_slave)) {
    if (max_total) max_total_ = std::max(*max_total, max_per_slave_);
}

std::int64_t ReversePool::budget_locked(const Inner& inner, const std::string& slave_id) const {
    return get_or(inner.budget, slave_id, max_per_slave_);
}

std::size_t ReversePool::pooled_locked(const Inner& inner) {
    std::size_t total = 0;
    for (const auto& [_, queue] : inner.queues) total += queue.size();
    return total;
}

std::size_t ReversePool::total_locked(const Inner& inner) const {
    if (max_total_) return static_cast<std::size_t>(*max_total_);
    if (inner.queues.empty()) return static_cast<std::size_t>(max_per_slave_);
    std::int64_t sum = 0;
    for (const auto& [slave_id, _] : inner.queues) sum += budget_locked(inner, slave_id);
    return static_cast<std::size_t>(sum);
}

bool ReversePool::registered(const std::string& slave_id) const {
    std::lock_guard lock(mutex_);
    return inner_.queues.contains(slave_id);
}

bool ReversePool::register_backend(const std::string& slave_id) {
    std::lock_guard lock(mutex_);
    if (inner_.queues.contains(slave_id)) return false;
    inner_.queues[slave_id];
    inner_.budget.try_emplace(slave_id, max_per_slave_);
    inner_.in_use[slave_id] = 0;
    inner_.waiters[slave_id] = 0;
    inner_.arrivals[slave_id] = 0;
    inner_.generation[slave_id] = ++g_generation;
    return true;
}

void ReversePool::unregister_backend(const std::string& slave_id) {
    std::lock_guard lock(mutex_);
    inner_.queues.erase(slave_id);
    inner_.budget.erase(slave_id);
    inner_.arrivals.erase(slave_id);
    inner_.in_use.erase(slave_id);
    inner_.waiters.erase(slave_id);
    inner_.generation.erase(slave_id);
}

std::uint64_t ReversePool::generation_of(const std::string& slave_id) const {
    std::lock_guard lock(mutex_);
    return get_or(inner_.generation, slave_id, std::uint64_t{0});
}

std::int64_t ReversePool::budget_of(const std::string& slave_id) const {
    std::lock_guard lock(mutex_);
    return budget_locked(inner_, slave_id);
}

void ReversePool::set_initial_budget(const std::string& slave_id, std::int64_t budget) {
    std::lock_guard lock(mutex_);
    inner_.budget[slave_id] = normalize_pool(budget);
}

void ReversePool::set_budget(const std::string& slave_id, std::int64_t budget) {
    std::lock_guard lock(mutex_);
    inner_.budget[slave_id] = normalize_pool(budget);
}

std::int64_t ReversePool::demand_of(const std::string& slave_id) const {
    std::lock_guard lock(mutex_);
    return get_or(inner_.in_use, slave_id, std::int64_t{0}) + get_or(inner_.waiters, slave_id, std::int64_t{0});
}

void ReversePool::note_waiting(const std::string& slave_id, std::int64_t delta) {
    std::lock_guard lock(mutex_);
    if (auto it = inner_.waiters.find(slave_id); it != inner_.waiters.end())
        it->second = std::max<std::int64_t>(it->second + delta, 0);
}

void ReversePool::note_borrowed(const std::string& slave_id, std::int64_t delta) {
    std::lock_guard lock(mutex_);
    if (auto it = inner_.in_use.find(slave_id); it != inner_.in_use.end())
        it->second = std::max<std::int64_t>(it->second + delta, 0);
}

std::size_t ReversePool::pooled_count() const {
    std::lock_guard lock(mutex_);
    return pooled_locked(inner_);
}

std::size_t ReversePool::connected_count(const std::string& slave_id) const {
    std::lock_guard lock(mutex_);
    const auto it = inner_.queues.find(slave_id);
    return it == inner_.queues.end() ? 0 : it->second.size();
}

std::size_t ReversePool::max_total() const {
    std::lock_guard lock(mutex_);
    return total_locked(inner_);
}

bool ReversePool::can_accept(const std::string& slave_id) const {
    std::lock_guard lock(mutex_);
    const auto it = inner_.queues.find(slave_id);
    if (it == inner_.queues.end()) return false;
    return static_cast<std::int64_t>(it->second.size()) < budget_locked(inner_, slave_id) &&
           pooled_locked(inner_) < total_locked(inner_);
}

bool ReversePool::put(const std::string& slave_id, const std::shared_ptr<ReverseSession>& session) {
    {
        std::lock_guard lock(mutex_);
        const auto it = inner_.queues.find(slave_id);
        if (it == inner_.queues.end()) return false;
        if (static_cast<std::int64_t>(it->second.size()) >= budget_locked(inner_, slave_id) ||
            pooled_locked(inner_) >= total_locked(inner_))
            return false;
        if (session->arrival.load() == 0) {
            const auto next = get_or(inner_.arrivals, slave_id, std::int64_t{0}) + 1;
            inner_.arrivals[slave_id] = next;
            session->arrival.store(next);
        }
        it->second.push_back(session);
    }
    notify_.notify_all();
    return true;
}

bool ReversePool::discard(const std::string& slave_id, const std::shared_ptr<ReverseSession>& session) {
    std::lock_guard lock(mutex_);
    const auto it = inner_.queues.find(slave_id);
    if (it == inner_.queues.end()) return false;
    const auto before = it->second.size();
    std::erase(it->second, session);
    return it->second.size() != before;
}

std::size_t ReversePool::purge_dead(const std::string& slave_id) {
    std::lock_guard lock(mutex_);
    const auto it = inner_.queues.find(slave_id);
    if (it == inner_.queues.end()) return 0;
    const auto before = it->second.size();
    std::erase_if(it->second, [](const auto& session) { return !session->alive(); });
    return before - it->second.size();
}

std::vector<std::shared_ptr<ReverseSession>> ReversePool::take_newest_idle(const std::string& slave_id,
                                                                          std::size_t count) {
    if (count == 0) return {};
    std::lock_guard lock(mutex_);
    const auto it = inner_.queues.find(slave_id);
    if (it == inner_.queues.end()) return {};
    std::vector<std::shared_ptr<ReverseSession>> pooled(it->second.begin(), it->second.end());
    it->second.clear();
    std::stable_sort(pooled.begin(), pooled.end(),
                     [](const auto& a, const auto& b) { return a->arrival.load() < b->arrival.load(); });
    const std::size_t keep = pooled.size() > count ? pooled.size() - count : 0;
    std::vector<std::shared_ptr<ReverseSession>> chosen(pooled.begin() + static_cast<std::ptrdiff_t>(keep),
                                                        pooled.end());
    it->second.insert(it->second.end(), pooled.begin(), pooled.begin() + static_cast<std::ptrdiff_t>(keep));
    return chosen;
}

void ReversePool::drop_slave(const std::string& slave_id) {
    std::vector<std::shared_ptr<ReverseSession>> sessions;
    {
        std::lock_guard lock(mutex_);
        if (auto it = inner_.queues.find(slave_id); it != inner_.queues.end()) {
            sessions.assign(it->second.begin(), it->second.end());
            inner_.queues.erase(it);
        }
        inner_.budget.erase(slave_id);
        inner_.arrivals.erase(slave_id);
        inner_.in_use.erase(slave_id);
        inner_.waiters.erase(slave_id);
        inner_.generation.erase(slave_id);
    }
    for (const auto& session : sessions) session->close(BUSY_CLOSE);
    notify_.notify_all();
}

SessionLease ReversePool::acquire(const std::string& slave_id, std::chrono::milliseconds timeout, const std::atomic<bool>* cancel) {
    std::unique_lock lock(mutex_);
    if (!inner_.queues.contains(slave_id)) throw ReversePoolError::not_registered(slave_id);
    const auto started = Clock::now();
    auto adjust = [&](std::unordered_map<std::string, std::int64_t>& map, std::int64_t delta) {
        if (auto it = map.find(slave_id); it != map.end()) it->second = std::max<std::int64_t>(it->second + delta, 0);
    };
    adjust(inner_.waiters, 1);
    std::shared_ptr<ReverseSession> found;
    std::uint64_t generation = 0;
    for (;;) {
        const auto elapsed = Clock::now() - started;
        if (elapsed >= timeout || (cancel && cancel->load())) break;
        const auto remaining = timeout - elapsed;
        generation = get_or(inner_.generation, slave_id, std::uint64_t{0});
        if (auto it = inner_.queues.find(slave_id); it != inner_.queues.end()) {
            while (!it->second.empty()) {
                auto session = std::move(it->second.front());
                it->second.pop_front();
                if (session->alive()) {
                    found = std::move(session);
                    break;
                }
            }
        }
        if (found) break;
        // Re-check at least every 200 ms, like upstream's Notify fallback.
        notify_.wait_for(lock, std::min<Clock::duration>(remaining, cancel ? 20ms : 200ms));
    }
    adjust(inner_.waiters, -1);
    if (!found) {
        throw ReversePoolError::no_connection(
            slave_id, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(timeout).count()));
    }
    found->borrow();
    adjust(inner_.in_use, 1);
    lock.unlock();
    return SessionLease(std::move(found), slave_id, shared_from_this(), generation);
}

void ReversePool::shutdown() {
    std::vector<std::shared_ptr<ReverseSession>> drained;
    {
        std::lock_guard lock(mutex_);
        for (auto& [_, queue] : inner_.queues)
            for (auto& session : queue) drained.push_back(std::move(session));
        inner_.queues.clear();
        inner_.budget.clear();
        inner_.arrivals.clear();
        inner_.in_use.clear();
        inner_.waiters.clear();
        inner_.generation.clear();
    }
    for (const auto& session : drained) session->close(BUSY_CLOSE);
    notify_.notify_all();
}

// ---------------------------------------------------------------------------
// Lease
// ---------------------------------------------------------------------------

SessionLease::SessionLease(std::shared_ptr<ReverseSession> session, std::string slave_id,
                           std::shared_ptr<ReversePool> pool, std::uint64_t generation)
    : session_(std::move(session)), slave_id_(std::move(slave_id)), pool_(std::move(pool)), generation_(generation) {}

SessionLease::SessionLease(SessionLease&& other) noexcept
    : session_(std::move(other.session_)),
      slave_id_(std::move(other.slave_id_)),
      pool_(std::move(other.pool_)),
      generation_(other.generation_),
      finished_(other.finished_) {
    other.finished_ = true;
}

void SessionLease::release() {
    if (finished_) return;
    finished_ = true;
    session_->release();
    pool_->note_borrowed(slave_id_, -1);
    const bool replaced = pool_->generation_of(slave_id_) != generation_;
    if (!replaced && pool_->put(slave_id_, session_)) {
        log::debug("反向会话已归还到池 session=" + session_->id);
        return;
    }
    // It does not fit (pool full or endpoint replaced): make the backend back off instead of
    // dialing straight back into the same refusal.
    const bool busy = replaced || !pool_->can_accept(slave_id_);
    session_->close_async(busy ? BUSY_CLOSE : ReverseCloseCode::Normal);
}

void SessionLease::close(ReverseCloseCode code) {
    if (finished_) return;
    finished_ = true;
    pool_->note_borrowed(slave_id_, -1);
    session_->close(code);
}

SessionLease::~SessionLease() {
    if (finished_ || !session_) return;
    finished_ = true;
    pool_->note_borrowed(slave_id_, -1);
    const bool busy = pool_->generation_of(slave_id_) != generation_ || !pool_->can_accept(slave_id_);
    session_->close_async(busy ? BUSY_CLOSE : ReverseCloseCode::Normal);
}

// ---------------------------------------------------------------------------
// Listener
// ---------------------------------------------------------------------------

namespace detail {

struct EndpointState {
    ReverseEndpointConfig config;
    std::shared_ptr<ReversePool> pool;
    std::shared_ptr<ssl::context> tls;
    std::atomic<bool> closing{false};
    std::unique_ptr<tcp::acceptor> acceptor;
    std::mutex links_mutex;
    std::vector<std::shared_ptr<ReverseConn>> control_links;
};

namespace {

using PlainWs = websocket::stream<beast::tcp_stream>;
using SecureWs = websocket::stream<ssl::stream<beast::tcp_stream>>;

template <class WS>
asio::awaitable<void> close_ws(WS& ws, websocket::close_reason reason) {
    beast::get_lowest_layer(ws).expires_after(CLOSE_WAIT);
    beast::error_code ec;
    co_await ws.async_close(reason, asio::redirect_error(asio::use_awaitable, ec));
    beast::get_lowest_layer(ws).socket().close(ec);
}

/// Refuses a connection with a reason the backend can log.
template <class WS>
asio::awaitable<void> reject(WS& ws, const std::string& reason) {
    beast::get_lowest_layer(ws).expires_after(CLOSE_WAIT);
    beast::error_code ec;
    ws.text(true);
    co_await ws.async_write(asio::buffer(ReverseHandshake::error(reason).to_json()),
                            asio::redirect_error(asio::use_awaitable, ec));
    co_await close_ws(ws, close_reason(ReverseCloseCode::Normal));
}

/// Reads the hello frame. Beast answers pings while it reads.
template <class WS>
asio::awaitable<std::variant<ReverseHello, ReverseDecodeError>> read_hello(WS& ws) {
    auto silent = [](std::string message) { return ReverseDecodeError{true, std::move(message)}; };
    beast::get_lowest_layer(ws).expires_after(HELLO_TIMEOUT);
    beast::flat_buffer buffer;
    beast::error_code ec;
    co_await ws.async_read(buffer, asio::redirect_error(asio::use_awaitable, ec));
    beast::get_lowest_layer(ws).expires_never();
    if (ec == beast::error::timeout) co_return silent("no reverse hello within the handshake timeout");
    if (ec == websocket::error::closed || ec == asio::error::eof)
        co_return silent("connection closed before the reverse hello");
    if (ec) co_return silent("reverse handshake failed: " + ec.message());
    if (!ws.got_text()) co_return silent("reverse handshake opened with a non-text frame");
    Value raw;
    try {
        raw = Value::parse(beast::buffers_to_string(buffer.data()));
    } catch (const std::exception& e) {
        co_return silent(std::string("reverse hello is not JSON: ") + e.what());
    }
    auto decoded = decode_reverse_frame(raw);
    if (auto* error = std::get_if<ReverseDecodeError>(&decoded)) co_return *error;
    auto& frame = std::get<ReverseFrame>(decoded);
    if (auto* hello = std::get_if<ReverseHello>(&frame)) co_return *hello;
    co_return ReverseDecodeError{false, "invalid reverse hello, expected Type 'hello'"};
}

/// A control link's state on the I/O thread.
struct ControlLink {
    explicit ControlLink(asio::any_io_executor ex) : signal(ex), sleep(ex) {
        signal.expires_at(Clock::time_point::max());
    }
    std::shared_ptr<ReverseConn> conn;
    std::deque<ReverseScaleAck> replies;
    asio::steady_timer signal;
    asio::steady_timer sleep;
};

/// Closes the extra idle connections after a shrink (1013 so the backend backs off).
asio::awaitable<void> reclaim_idle(std::shared_ptr<ReversePool> pool, std::string slave_id, std::size_t target) {
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int attempt = 0; attempt < RECLAIM_ATTEMPTS; ++attempt) {
        const auto connected = pool->connected_count(slave_id);
        if (connected <= target) co_return;
        const auto reclaimed = pool->take_newest_idle(slave_id, connected - target);
        if (reclaimed.empty()) co_return;
        for (const auto& session : reclaimed) session->close_async(BUSY_CLOSE);
        // The backend redials connections it did not mark retired; give it a moment before counting.
        timer.expires_after(RECLAIM_GRACE);
        beast::error_code ec;
        co_await timer.async_wait(asio::redirect_error(asio::use_awaitable, ec));
    }
    const auto connected = pool->connected_count(slave_id);
    if (connected > target)
        log::warn(std::format("反向端点：后端仍持有超出目标的连接，留到下一轮处理 backend={} excess={} target={}",
                              slave_id, connected - target, target));
}

/// Sends one pool size and waits for the answer; the budget changes only once the backend confirms.
///
/// Changing the budget first would make the scale loop read its own guess as applied and never
/// resend, so one lost grow frame would keep the pool below demand for good.
asio::awaitable<bool> push_scale(std::shared_ptr<ControlLink> link, std::shared_ptr<ReversePool> pool,
                                 const ReverseEndpointConfig& config, std::int64_t target, std::int64_t seq) {
    const auto previous = pool->budget_of(config.slave_id);
    const bool growing = target > previous;
    ReverseScale scale;
    scale.Pool = target;
    scale.Seq = seq;
    if (!link->conn->send_text(scale.to_json())) co_return false;
    const auto deadline = Clock::now() + SCALE_ACK_TIMEOUT;
    std::optional<ReverseScaleAck> reply;
    for (;;) {
        while (!link->replies.empty() && !reply) {
            auto next = std::move(link->replies.front());
            link->replies.pop_front();
            if (next.Seq == seq) {
                reply = std::move(next);
            } else {
                log::warn(std::format("反向端点：跳过过期的 scale 应答 backend={} stale_seq={} waiting={}",
                                      config.slave_id, next.Seq, seq));
            }
        }
        if (reply) break;
        if (link->conn->is_dead()) {
            log::warn("反向端点：等待 scale 应答时控制链断开 backend=" + config.slave_id);
            break;
        }
        if (Clock::now() >= deadline) {
            log::warn(std::format("反向端点：后端没有在超时内确认池大小 backend={} seq={}", config.slave_id, seq));
            break;
        }
        link->signal.expires_at(deadline);
        beast::error_code ec;
        co_await link->signal.async_wait(asio::redirect_error(asio::use_awaitable, ec));
    }
    // Leave the budget alone; the next round tries again.
    if (!reply) co_return false;
    if (!reply->Error.empty()) {
        log::warn(std::format("反向端点：后端拒绝池大小 backend={} target={} error={}", config.slave_id, target,
                              reply->Error));
        co_return false;
    }
    pool->set_budget(config.slave_id, reply->Pool);
    log::info(std::format("反向端点：池大小已生效 backend={} pool={} requested={} seq={}", config.slave_id,
                          reply->Pool, target, seq));
    if (!growing)
        co_await reclaim_idle(pool, config.slave_id, static_cast<std::size_t>(std::max<std::int64_t>(reply->Pool, 0)));
    co_return true;
}

/// Serves a control link: scale replies in, pool sizes out.
template <class WS>
asio::awaitable<void> serve_control(std::shared_ptr<WS> ws, ReverseHello hello, ReverseHandshake handshake,
                                    std::shared_ptr<EndpointState> ctx) {
    auto ex = co_await asio::this_coro::executor;
    const auto ack = handshake.ack(hello, session_id("ctl-"));
    beast::error_code ec;
    ws->text(true);
    co_await ws->async_write(asio::buffer(ack.to_json()), asio::redirect_error(asio::use_awaitable, ec));
    if (ec) co_return;
    const auto& backend = ctx->config.slave_id;
    log::info("反向端点：后端控制链已连接 backend=" + backend);

    auto link = std::make_shared<ControlLink>(ex);
    auto conn = std::make_shared<WsConn<WS>>(ex, ws);
    link->conn = conn;
    std::weak_ptr<ControlLink> weak = link;
    conn->set_on_frame([weak, backend](const SessionFrame& frame) {
        auto link = weak.lock();
        if (!link || frame.kind != SessionFrame::Kind::Text) return true;
        Value raw;
        try {
            raw = Value::parse(frame.text);
        } catch (const std::exception& e) {
            log::warn(std::format("反向端点：控制链收到非 JSON 帧 backend={} error={}", backend, e.what()));
            return true;
        }
        auto decoded = decode_reverse_reply(raw);
        if (auto* error = std::get_if<ReverseDecodeError>(&decoded)) {
            log::warn(std::format("反向端点：控制链收到坏应答 backend={} error={}", backend, error->message));
            return true;
        }
        if (link->replies.size() >= REVERSE_RECEIVE_FRAME_LIMIT) return false;
        link->replies.push_back(std::get<ReverseScaleAck>(std::move(decoded)));
        link->signal.cancel();
        return true;
    });
    conn->set_on_dead([weak] {
        if (auto link = weak.lock()) {
            link->signal.cancel();
            link->sleep.cancel();
        }
    });
    // The backend pings the control link; this side sends no heartbeat.
    conn->start(CONTROL_READ_WINDOW, std::nullopt);
    {
        std::lock_guard lock(ctx->links_mutex);
        ctx->control_links.push_back(conn);
    }

    std::int64_t seq = 0;
    auto held_since = Clock::now();
    while (!conn->is_dead()) {
        const auto need = ctx->pool->demand_of(backend);
        const auto applied = ctx->pool->budget_of(backend);
        const auto now = Clock::now();
        if (need >= applied) held_since = now;
        auto target = applied;
        if (need > applied) {
            // Tasks are waiting: grow now.
            target = normalize_pool(need);
        } else if (now - held_since >= SHRINK_HOLD) {
            target = normalize_pool(need);
        }
        if (target != applied && co_await push_scale(link, ctx->pool, ctx->config, target, seq)) ++seq;
        if (conn->is_dead()) break;
        link->sleep.expires_after(SCALE_INTERVAL);
        co_await link->sleep.async_wait(asio::redirect_error(asio::use_awaitable, ec));
    }
    {
        std::lock_guard lock(ctx->links_mutex);
        std::erase(ctx->control_links, std::static_pointer_cast<ReverseConn>(conn));
    }
    log::info("反向端点：后端控制链已断开 backend=" + backend);
}

template <class WS>
asio::awaitable<void> serve_ws(std::shared_ptr<WS> ws, std::string peer, std::shared_ptr<EndpointState> ctx) {
    auto ex = co_await asio::this_coro::executor;
    const auto& backend = ctx->config.slave_id;
    if (ctx->closing.load()) {
        // The listener is shutting down: refuse right after the upgrade so the backend backs off
        // instead of hanging in the handshake read.
        co_await close_ws(*ws, close_reason(BUSY_CLOSE));
        co_return;
    }
    const ReverseHandshake handshake(ctx->config);
    auto read = co_await read_hello(*ws);
    if (auto* error = std::get_if<ReverseDecodeError>(&read)) {
        if (error->silent) {
            log::debug("反向端点：静默拒绝握手 reason=" + error->message);
            co_await close_ws(*ws, websocket::close_reason{});
        } else {
            log::warn(std::format("反向端点：拒绝握手 backend={} peer={} reason={}", backend, peer, error->message));
            co_await reject(*ws, error->message);
        }
        co_return;
    }
    auto hello = std::get<ReverseHello>(std::move(read));
    if (auto rejection = handshake.verify(hello)) {
        if (rejection->silent) {
            co_await close_ws(*ws, websocket::close_reason{});
        } else {
            log::warn(
                std::format("反向端点：拒绝握手 backend={} peer={} reason={}", backend, peer, rejection->message));
            co_await reject(*ws, rejection->message);
        }
        co_return;
    }

    if (hello.is_control()) {
        co_await serve_control(ws, std::move(hello), handshake, ctx);
        co_return;
    }

    auto& pool = ctx->pool;
    if (!pool->registered(backend)) {
        log::warn("反向端点：丢弃一条连接，该后端的监听器正在关闭 backend=" + backend);
        co_await close_ws(*ws, close_reason(BUSY_CLOSE));
        co_return;
    }
    if (const auto reclaimed = pool->purge_dead(backend); reclaimed > 0)
        log::info(std::format("反向端点：清理了已死的池连接 backend={} count={}", backend, reclaimed));
    if (!pool->can_accept(backend)) {
        log::warn(std::format("反向端点：该后端连接已满，拒绝新的一条 backend={} pooled={} total={}", backend,
                              pool->connected_count(backend), pool->pooled_count()));
        co_await reject(*ws, "too many reverse connections for this backend");
        co_return;
    }

    const auto id = session_id("");
    const auto ack = handshake.ack(hello, id);
    beast::error_code ec;
    ws->text(true);
    co_await ws->async_write(asio::buffer(ack.to_json()), asio::redirect_error(asio::use_awaitable, ec));
    if (ec) co_return;
    const double heartbeat = static_cast<double>(DEFAULT_REVERSE_HEARTBEAT_SECS);
    const auto read_window = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::duration<double>(std::max(heartbeat * READ_WINDOW_FACTOR, MIN_READ_WINDOW)));
    const auto ping_interval = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::duration<double>(std::max(heartbeat, MIN_PING_INTERVAL)));
    auto conn = std::make_shared<WsConn<WS>>(ex, ws);
    auto session = std::make_shared<ReverseSession>(id, backend, conn);
    std::weak_ptr<ReverseSession> weak_session = session;
    std::weak_ptr<ReversePool> weak_pool = pool;
    conn->set_on_dead([weak_session, weak_pool, backend] {
        auto session = weak_session.lock();
        auto pool = weak_pool.lock();
        if (session && pool) pool->discard(backend, session);
    });
    conn->start(read_window, ping_interval);
    if (!pool->put(backend, session)) {
        log::warn("反向端点：连接放不进池，丢弃 backend=" + backend);
        session->close_async(BUSY_CLOSE);
        co_return;
    }
    log::info(std::format("反向端点：后端已连接 backend={} peer={} pooled={}", backend, peer,
                          pool->connected_count(backend)));
}

asio::awaitable<void> serve_socket(tcp::socket socket, std::shared_ptr<EndpointState> ctx) {
    beast::error_code ec;
    const auto remote = socket.remote_endpoint(ec);
    const std::string peer = ec ? std::string("?") : remote.address().to_string() + ":" + std::to_string(remote.port());
    if (ctx->tls) {
        auto ws = std::make_shared<SecureWs>(beast::tcp_stream(std::move(socket)), *ctx->tls);
        beast::get_lowest_layer(*ws).expires_after(HELLO_TIMEOUT);
        co_await ws->next_layer().async_handshake(ssl::stream_base::server,
                                                  asio::redirect_error(asio::use_awaitable, ec));
        if (ec) {
            log::debug("反向端点：TLS 握手失败 error=" + ec.message());
            co_return;
        }
        co_await ws->async_accept(asio::redirect_error(asio::use_awaitable, ec));
        if (ec) {
            log::debug("反向端点：WebSocket 升级失败 error=" + ec.message());
            co_return;
        }
        beast::get_lowest_layer(*ws).expires_never();
        co_await serve_ws(ws, peer, ctx);
    } else {
        auto ws = std::make_shared<PlainWs>(beast::tcp_stream(std::move(socket)));
        beast::get_lowest_layer(*ws).expires_after(HELLO_TIMEOUT);
        co_await ws->async_accept(asio::redirect_error(asio::use_awaitable, ec));
        if (ec) {
            log::debug("反向端点：WebSocket 升级失败 error=" + ec.message());
            co_return;
        }
        beast::get_lowest_layer(*ws).expires_never();
        co_await serve_ws(ws, peer, ctx);
    }
}

asio::awaitable<void> accept_loop(std::shared_ptr<EndpointState> ctx) {
    auto ex = co_await asio::this_coro::executor;
    for (;;) {
        beast::error_code ec;
        tcp::socket socket = co_await ctx->acceptor->async_accept(asio::redirect_error(asio::use_awaitable, ec));
        if (ec) {
            if (ec == asio::error::operation_aborted || !ctx->acceptor->is_open()) co_return;
            continue;
        }
        asio::co_spawn(ex, serve_socket(std::move(socket), ctx), asio::detached);
    }
}

std::shared_ptr<ssl::context> build_tls_acceptor(const ReverseEndpointConfig& config) {
    if (config.cert_file.empty()) throw std::runtime_error("reverseTLS 需要 reverseCertFile");
    std::optional<std::filesystem::path> cert_path, key_path;
    try {
        cert_path = MiaoSpeedTlsConfig::resolve_file(config.cert_file, "reverseCertFile", true);
        key_path = MiaoSpeedTlsConfig::resolve_file(config.key_file, "reverseKeyFile", false);
    } catch (const std::exception& e) {
        throw std::runtime_error(e.what());
    }
    if (!cert_path) throw std::runtime_error("reverseTLS 需要 reverseCertFile");
    auto context = std::make_shared<ssl::context>(ssl::context::tls_server);
    boost::system::error_code ec;
    context->use_certificate_chain_file(cert_path->string(), ec);
    if (ec) throw std::runtime_error(cert_path->string() + ": " + ec.message());
    // A certificate file may also hold the private key.
    const auto key = key_path ? *key_path : *cert_path;
    context->use_private_key_file(key.string(), ssl::context::pem, ec);
    if (ec) throw std::runtime_error(key.string() + ": " + ec.message());
    return context;
}

}  // namespace
}  // namespace detail

ReverseEndpoint::ReverseEndpoint(std::shared_ptr<ReversePool> pool) : pool_(std::move(pool)) {}

ReverseEndpoint::~ReverseEndpoint() {
    if (running()) stop();
}

std::string ReverseEndpoint::key() const {
    std::lock_guard lock(mutex_);
    return config_ ? config_->slave_id : std::string();
}

std::optional<std::uint16_t> ReverseEndpoint::port() const {
    std::lock_guard lock(mutex_);
    return bound_port_;
}

bool ReverseEndpoint::running() const {
    std::lock_guard lock(mutex_);
    return config_.has_value();
}

std::optional<ReverseEndpointConfig> ReverseEndpoint::config() const {
    std::lock_guard lock(mutex_);
    return config_;
}

std::uint16_t ReverseEndpoint::start(const ReverseEndpointConfig& config) {
    if (running()) throw std::runtime_error("reverse endpoint for '" + config.slave_id + "' is already running");
    if (config.slave_id.empty()) throw std::runtime_error("reverse endpoint needs a slave id");
    const auto [host, port] = config.listen_addr();
    std::shared_ptr<ssl::context> tls;
    if (config.tls) tls = detail::build_tls_acceptor(config);

    auto& runtime = IoRuntime::get();
    auto state = std::make_shared<detail::EndpointState>();
    state->config = config;
    state->pool = pool_;
    state->tls = tls;
    state->acceptor = std::make_unique<tcp::acceptor>(runtime.ioc());
    std::uint16_t bound = 0;
    {
        beast::error_code ec;
        tcp::resolver resolver(runtime.ioc());
        const auto results = resolver.resolve(host, std::to_string(port), ec);
        auto fail = [&](const std::string& reason) {
            return std::runtime_error("reverse endpoint cannot listen on " + config.listen + ": " + reason);
        };
        if (ec) throw fail(ec.message());
        if (results.empty()) throw fail("no address");
        const auto endpoint = results.begin()->endpoint();
        auto& acceptor = *state->acceptor;
        acceptor.open(endpoint.protocol(), ec);
        if (!ec) acceptor.set_option(asio::socket_base::reuse_address(true), ec);
        if (!ec) acceptor.bind(endpoint, ec);
        if (!ec) acceptor.listen(asio::socket_base::max_listen_connections, ec);
        if (ec) throw fail(ec.message());
        bound = acceptor.local_endpoint(ec).port();
        if (ec) throw std::runtime_error("reverse endpoint cannot read its port: " + ec.message());
    }

    const bool created = pool_->register_backend(config.slave_id);
    pool_->set_initial_budget(config.slave_id, config.pool);
    asio::co_spawn(runtime.ioc(), detail::accept_loop(state), asio::detached);
    {
        std::lock_guard lock(mutex_);
        config_ = config;
        bound_port_ = bound;
        state_ = state;
    }
    if (created) log::debug("反向端点已注册到连接池 backend=" + config.slave_id);
    const std::string scheme = config.tls ? "wss" : "ws";
    log::info(std::format("反向端点已开始监听 backend={} address={}://{}:{}", config.slave_id, scheme, host, bound));
    if (!config.tls && host != "127.0.0.1" && host != "localhost" && host != "::1")
        log::warn("反向端点监听在非回环地址且未启用 TLS；端口暴露到公网时请用 reverseTLS 配好证书 backend=" +
                  config.slave_id);
    return bound;
}

void ReverseEndpoint::stop() {
    std::optional<ReverseEndpointConfig> config;
    std::shared_ptr<detail::EndpointState> state;
    {
        std::lock_guard lock(mutex_);
        config = std::move(config_);
        config_.reset();
        bound_port_.reset();
        state = std::move(state_);
    }
    std::vector<std::shared_ptr<detail::ReverseConn>> links;
    if (state) {
        state->closing.store(true);
        IoRuntime::get().run_and_wait([&] {
            beast::error_code ec;
            state->acceptor->close(ec);
        });
        std::lock_guard lock(state->links_mutex);
        links = std::move(state->control_links);
        state->control_links.clear();
    }
    for (const auto& link : links) link->close(ReverseCloseCode::Normal);
    if (config) pool_->drop_slave(config->slave_id);
}

// ---------------------------------------------------------------------------
// Global pool and supervisor
// ---------------------------------------------------------------------------

const std::shared_ptr<ReversePool>& global_pool() {
    static const auto* pool = new std::shared_ptr<ReversePool>(std::make_shared<ReversePool>(DEFAULT_REVERSE_POOL,
                                                                                             std::nullopt));
    return *pool;
}

CollectedReverseConfigs collect_reverse_configs(const std::vector<config::MiaoSpeedSlave>& slaves) {
    CollectedReverseConfigs out;
    std::map<std::string, std::string> seen_keys;
    std::map<std::pair<std::string, std::uint16_t>, std::string> seen_listens;
    for (const auto& slave : slaves) {
        if (!slave.is_reverse()) continue;
        std::string label;
        if (slave.id && !slave.id->empty())
            label = *slave.id;
        else if (!slave.comment.empty())
            label = slave.comment;
        else
            label = "<unnamed>";
        auto config = ReverseEndpointConfig::from_slave(slave);
        std::vector<std::string> issues;
        if (config.slave_id.empty()) {
            issues.push_back(label + ": reverse 需要 id 或 comment 作为后端标识");
        } else if (const auto it = seen_keys.find(config.slave_id); it != seen_keys.end()) {
            issues.push_back(label + ": 后端标识 '" + config.slave_id + "' 与 '" + it->second + "' 重复，无法区分连接");
        }
        if (config.token.empty())
            issues.push_back(label + ": reverse 需要 token，后端 -connect 会用同一个 token 签名");
        std::optional<std::pair<std::string, std::uint16_t>> listen_key;
        try {
            auto addr = config.listen_addr();
            if (addr.second != 0) {
                if (const auto it = seen_listens.find(addr); it != seen_listens.end()) {
                    issues.push_back(label + ": 监听地址 " + config.listen + " 与 '" + it->second +
                                     "' 冲突（每个反向后端需要独立端口，不填 reverseListen 时默认 " +
                                     std::string(DEFAULT_REVERSE_LISTEN) + "）");
                } else {
                    listen_key = std::move(addr);
                }
            }
        } catch (const std::exception& e) {
            issues.push_back(label + ": reverseListen 无法解析 (" + config.listen + "): " + e.what());
        }
        if (config.tls) {
            if (config.cert_file.empty()) issues.push_back(label + ": reverseTLS=true 需要 reverseCertFile");
            for (const auto& [field, path] : {std::pair<const char*, const std::string*>{"reverseCertFile", &config.cert_file},
                                              {"reverseKeyFile", &config.key_file}}) {
                if (path->empty()) continue;
                try {
                    MiaoSpeedTlsConfig::resolve_file(*path, field, true);
                } catch (const std::exception& e) {
                    issues.push_back(label + ": " + e.what());
                }
            }
        }
        if (!issues.empty()) {
            out.problems.insert(out.problems.end(), issues.begin(), issues.end());
            if (!config.slave_id.empty()) out.rejected.insert(config.slave_id);
            continue;
        }
        seen_keys.try_emplace(config.slave_id, label);
        if (listen_key) seen_listens.emplace(*listen_key, label);
        out.configs.push_back(std::move(config));
    }
    return out;
}

std::vector<config::MiaoSpeedSlave> miaospeed_slaves_from_config(const config::KoiConfig& config) {
    std::vector<config::MiaoSpeedSlave> out;
    for (auto& slave : config.slaveConfig.parsed_slaves())
        if (auto* ms = std::get_if<config::MiaoSpeedSlave>(&slave)) out.push_back(std::move(*ms));
    return out;
}

std::vector<std::shared_ptr<ReverseEndpoint>> ReverseSupervisor::endpoints() const {
    std::lock_guard lock(endpoints_mutex_);
    return endpoints_;
}

std::vector<std::string> ReverseSupervisor::refresh(const std::vector<config::MiaoSpeedSlave>& slaves) {
    std::lock_guard guard(refresh_mutex_);
    auto collected = collect_reverse_configs(slaves);
    std::map<std::string, ReverseEndpointConfig> desired;
    for (auto& config : collected.configs) desired.emplace(config.slave_id, std::move(config));
    std::vector<std::shared_ptr<ReverseEndpoint>> kept;
    for (const auto& endpoint : endpoints()) {
        const auto key = endpoint->key();
        if (const auto it = desired.find(key); it != desired.end()) {
            const auto current = endpoint->config();
            if (endpoint->running() && current && current->fingerprint() == it->second.fingerprint()) {
                kept.push_back(endpoint);
                desired.erase(it);
                continue;
            }
        } else if (collected.rejected.contains(key)) {
            // A broken entry: keep the old listener until the config is fixed.
            kept.push_back(endpoint);
            continue;
        }
        endpoint->stop();
    }
    std::vector<std::string> errors;
    for (const auto& [slave_id, config] : desired) {
        auto endpoint = std::make_shared<ReverseEndpoint>(global_pool());
        try {
            endpoint->start(config);
            kept.push_back(endpoint);
        } catch (const std::exception& e) {
            errors.push_back("backend '" + slave_id + "': " + e.what());
            endpoint->stop();
        }
    }
    {
        std::lock_guard lock(endpoints_mutex_);
        endpoints_ = std::move(kept);
    }
    auto messages = std::move(collected.problems);
    messages.insert(messages.end(), errors.begin(), errors.end());
    return messages;
}

std::vector<std::string> ReverseSupervisor::refresh_from_config(const config::KoiConfig& config) {
    return refresh(miaospeed_slaves_from_config(config));
}

void ReverseSupervisor::shutdown() {
    std::lock_guard guard(refresh_mutex_);
    std::vector<std::shared_ptr<ReverseEndpoint>> endpoints;
    {
        std::lock_guard lock(endpoints_mutex_);
        endpoints.swap(endpoints_);
    }
    for (const auto& endpoint : endpoints) endpoint->stop();
    global_pool()->shutdown();
}

ReverseSupervisor& global_supervisor() {
    static auto* supervisor = new ReverseSupervisor();
    return *supervisor;
}

// ---------------------------------------------------------------------------
// Task socket over a lease
// ---------------------------------------------------------------------------

namespace {

class ReverseTaskSocket final : public TaskSocket {
public:
    explicit ReverseTaskSocket(SessionLease lease) : lease_(std::move(lease)) {}
    bool is_reverse() const override { return true; }
    void send_text(const std::string& text) override {
        if (!lease_.session()->send_str(text)) throw Error::transport("reverse connection is closed");
    }
    SocketFrame recv(std::optional<std::chrono::milliseconds> timeout, const std::atomic<bool>* cancel) override {
        bool cancelled = false;
        const auto frame = lease_.session()->receive(timeout, cancel, &cancelled);
        if (!frame) return SocketFrame::of(cancelled ? SocketFrame::Kind::Cancelled : SocketFrame::Kind::Timeout);
        switch (frame->kind) {
            case SessionFrame::Kind::Text: return SocketFrame::make_text(frame->text);
            case SessionFrame::Kind::Binary: return SocketFrame::of(SocketFrame::Kind::Binary);
            case SessionFrame::Kind::Closed: break;
        }
        return SocketFrame::of(SocketFrame::Kind::Closed);
    }
    /// Clean finish hands the connection back to the pool.
    void finish_clean() override { lease_.release(); }
    /// The backend may still be running the abandoned request; its late frames must not reach the
    /// next task, so the connection is closed instead of returned.
    void abort() override { lease_.close(ReverseCloseCode::Away); }

private:
    SessionLease lease_;
};

std::unique_ptr<TaskSocket> open_reverse(const std::string& slave_id, std::chrono::milliseconds timeout, const std::atomic<bool>* cancel) {
    try {
        return std::make_unique<ReverseTaskSocket>(global_pool()->acquire(slave_id, timeout, cancel));
    } catch (const ReversePoolError& e) {
        throw Error::transport(e.what());
    }
}

}  // namespace

void install_reverse_pool() { set_reverse_opener(&open_reverse); }

}  // namespace koipy::miaospeed
