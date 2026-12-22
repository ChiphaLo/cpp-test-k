// Port of utils/src/miaospeed/reverse_pool.rs: the listener that reverse miaospeed
// backends dial into, and the pool of their connections that speed-test tasks borrow.
//
// All socket work runs on one background I/O thread (Boost.Asio coroutines);
// tasks borrow sessions from their own threads and block on condition variables.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "koipy/config/model.hpp"
#include "koipy/miaospeed/reverse.hpp"

namespace koipy::miaospeed {

/// Default address for the reverse listener.
inline constexpr std::string_view DEFAULT_REVERSE_LISTEN = "127.0.0.1:8766";
/// Default pool size and its hard limit.
inline constexpr std::int64_t DEFAULT_REVERSE_POOL = 1;
inline constexpr std::int64_t MAX_REVERSE_POOL = 16;
/// Application name sent in the reverse handshake.
inline constexpr std::string_view REVERSE_APP_NAME = "koipy";
/// Maximum wait for an available connection.
inline constexpr std::chrono::seconds ACQUIRE_TIMEOUT{15};

inline constexpr std::size_t REVERSE_RECEIVE_FRAME_LIMIT = 32;
inline constexpr std::size_t REVERSE_RECEIVE_BYTE_LIMIT = 8 * 1024 * 1024;

/// Bytes of received frames that no task has read yet, across every reverse connection.
std::size_t reverse_buffered_bytes();

/// WebSocket close codes used by the pool.
enum class ReverseCloseCode : std::uint16_t { Normal = 1000, Away = 1001, Again = 1013 };

/// Limits the pool size to 1 through 16; no value gives 1.
std::int64_t normalize_pool(std::optional<std::int64_t> value);

/// Parses `reverseListen` into (host, port), accepting a bare port and `:port`.
/// Throws std::runtime_error with upstream's message.
std::pair<std::string, std::uint16_t> split_listen(std::string_view listen);

/// Listener settings for one reverse backend.
struct ReverseEndpointConfig {
    std::string slave_id;
    std::string token;
    std::string buildtoken;
    std::string listen;
    bool tls = false;
    std::string cert_file;
    std::string key_file;
    std::int64_t pool = DEFAULT_REVERSE_POOL;

    static ReverseEndpointConfig from_slave(const config::MiaoSpeedSlave& slave);
    /// What a reload compares to decide whether the listener must restart.
    std::tuple<std::string, std::string, std::string, bool, std::string, std::string, std::int64_t> fingerprint()
        const;
    std::pair<std::string, std::uint16_t> listen_addr() const { return split_listen(listen); }
    bool operator==(const ReverseEndpointConfig&) const = default;
};

/// Recently used hello nonces, kept until they expire.
class NonceCache {
public:
    NonceCache(std::chrono::milliseconds ttl, std::size_t capacity);
    /// True when the nonce was seen before (a replay).
    bool seen_before(const std::string& nonce);
    std::size_t size() const { return seen_.size(); }

private:
    std::chrono::milliseconds ttl_;
    std::size_t capacity_;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> seen_;
};

/// Text of a hello timestamp as it was signed: strings as-is, numbers in JSON form, null as "".
std::string reverse_timestamp_text(const Value& value);

/// Checks incoming hellos against one endpoint's settings.
class ReverseHandshake {
public:
    explicit ReverseHandshake(ReverseEndpointConfig config);
    ReverseAck ack(const ReverseHello& hello, const std::string& session_id) const;
    static ReverseError error(const std::string& reason);
    /// Empty when the hello is accepted.
    std::optional<ReverseDecodeError> verify(const ReverseHello& hello) const;

private:
    ReverseEndpointConfig config_;
    ReverseSigner signer_;
};

/// One frame as a borrowing task sees it.
struct SessionFrame {
    enum class Kind { Text, Binary, Closed };
    Kind kind = Kind::Closed;
    std::string text;
    static SessionFrame make_text(std::string t) { return {Kind::Text, std::move(t)}; }
    static SessionFrame of(Kind k) { return {k, {}}; }
    bool operator==(const SessionFrame&) const = default;
};

namespace detail {
class ReverseConn;
}

/// A handshaken connection from a reverse backend.
class ReverseSession {
public:
    ReverseSession(std::string id, std::string slave_id, std::shared_ptr<detail::ReverseConn> conn);
    ~ReverseSession();
    ReverseSession(const ReverseSession&) = delete;
    ReverseSession& operator=(const ReverseSession&) = delete;

    const std::string id;
    const std::string slave_id;
    std::atomic<std::int64_t> arrival{0};

    bool alive() const;
    bool released() const { return released_.load(); }
    void borrow() { released_.store(false); }
    void release() { released_.store(true); }
    /// False when the connection is closed (upstream: "reverse connection is closed").
    bool send_str(const std::string& text);
    /// Next frame. Empty on timeout or when `cancel` turns true (`cancelled` says which).
    /// A dead connection gives Closed.
    std::optional<SessionFrame> receive(std::optional<std::chrono::milliseconds> timeout,
                                        const std::atomic<bool>* cancel = nullptr, bool* cancelled = nullptr);
    /// Sends a close frame and waits up to 2 s (only starts the close on the I/O thread).
    void close(ReverseCloseCode code);
    /// Starts the close without waiting.
    void close_async(ReverseCloseCode code);
    void wait_closed();
    bool wait_closed_for(std::chrono::milliseconds limit);
    bool overflowed() const;

private:
    std::atomic<bool> released_{false};
    std::shared_ptr<detail::ReverseConn> conn_;
};

/// Error reported while borrowing a reverse connection.
class ReversePoolError : public std::runtime_error {
public:
    enum class Kind { NotRegistered, NoConnection };
    static ReversePoolError not_registered(const std::string& slave_id);
    static ReversePoolError no_connection(const std::string& slave_id, std::uint64_t timeout_secs);
    Kind kind() const { return kind_; }

private:
    ReversePoolError(Kind kind, const std::string& message) : std::runtime_error(message), kind_(kind) {}
    Kind kind_;
};

class ReversePool;

/// A borrowed session. `release()` hands it back clean; anything else closes it.
class SessionLease {
public:
    SessionLease(std::shared_ptr<ReverseSession> session, std::string slave_id, std::shared_ptr<ReversePool> pool,
                 std::uint64_t generation);
    SessionLease(SessionLease&& other) noexcept;
    SessionLease& operator=(SessionLease&&) = delete;
    SessionLease(const SessionLease&) = delete;
    ~SessionLease();

    const std::shared_ptr<ReverseSession>& session() const { return session_; }
    /// Clean return: the connection goes back to the pool for the next task.
    void release();
    /// Closes this connection (dirty, cancelled or failed).
    void close(ReverseCloseCode code);

private:
    std::shared_ptr<ReverseSession> session_;
    std::string slave_id_;
    std::shared_ptr<ReversePool> pool_;
    std::uint64_t generation_ = 0;
    bool finished_ = false;
};

/// Pooled reverse connections, per backend.
class ReversePool : public std::enable_shared_from_this<ReversePool> {
public:
    ReversePool(std::int64_t max_per_slave, std::optional<std::int64_t> max_total);

    bool registered(const std::string& slave_id) const;
    /// Registers a backend; true when it was not registered before.
    bool register_backend(const std::string& slave_id);
    void unregister_backend(const std::string& slave_id);
    std::uint64_t generation_of(const std::string& slave_id) const;
    std::int64_t budget_of(const std::string& slave_id) const;
    void set_initial_budget(const std::string& slave_id, std::int64_t budget);
    void set_budget(const std::string& slave_id, std::int64_t budget);
    /// Demand = borrowed + waiting.
    std::int64_t demand_of(const std::string& slave_id) const;
    void note_waiting(const std::string& slave_id, std::int64_t delta);
    void note_borrowed(const std::string& slave_id, std::int64_t delta);
    std::size_t pooled_count() const;
    std::size_t connected_count(const std::string& slave_id) const;
    /// Shared limit: when not set, the sum of the backends' budgets.
    std::size_t max_total() const;
    bool can_accept(const std::string& slave_id) const;
    /// Puts a session in the pool; false when it does not fit (the caller closes it).
    bool put(const std::string& slave_id, const std::shared_ptr<ReverseSession>& session);
    bool discard(const std::string& slave_id, const std::shared_ptr<ReverseSession>& session);
    std::size_t purge_dead(const std::string& slave_id);
    /// Takes the newest `count` idle sessions (for shrinking) and keeps the oldest.
    std::vector<std::shared_ptr<ReverseSession>> take_newest_idle(const std::string& slave_id, std::size_t count);
    /// Forgets a removed backend and closes its pooled sessions.
    void drop_slave(const std::string& slave_id);
    /// Waits for a pooled session; throws ReversePoolError.
    SessionLease acquire(const std::string& slave_id, std::chrono::milliseconds timeout, const std::atomic<bool>* cancel = nullptr);
    void shutdown();

private:
    struct Inner {
        std::unordered_map<std::string, std::deque<std::shared_ptr<ReverseSession>>> queues;
        std::unordered_map<std::string, std::int64_t> budget, in_use, waiters, arrivals;
        std::unordered_map<std::string, std::uint64_t> generation;
    };
    std::int64_t budget_locked(const Inner& inner, const std::string& slave_id) const;
    std::size_t total_locked(const Inner& inner) const;
    static std::size_t pooled_locked(const Inner& inner);

    mutable std::mutex mutex_;
    std::condition_variable notify_;
    Inner inner_;
    std::int64_t max_per_slave_;
    std::optional<std::int64_t> max_total_;
};

namespace detail {
struct EndpointState;
}

/// Listener accepting reverse connections for one backend.
class ReverseEndpoint {
public:
    explicit ReverseEndpoint(std::shared_ptr<ReversePool> pool);
    ~ReverseEndpoint();
    ReverseEndpoint(const ReverseEndpoint&) = delete;
    ReverseEndpoint& operator=(const ReverseEndpoint&) = delete;

    std::string key() const;
    /// The bound port (differs from the configured one when that is 0).
    std::optional<std::uint16_t> port() const;
    bool running() const;
    std::optional<ReverseEndpointConfig> config() const;
    /// Starts listening; returns the bound port. Throws std::runtime_error with upstream's message.
    std::uint16_t start(const ReverseEndpointConfig& config);
    void stop();

private:
    std::shared_ptr<ReversePool> pool_;
    mutable std::mutex mutex_;
    std::optional<ReverseEndpointConfig> config_;
    std::optional<std::uint16_t> bound_port_;
    std::shared_ptr<detail::EndpointState> state_;
};

struct CollectedReverseConfigs {
    std::vector<ReverseEndpointConfig> configs;
    std::vector<std::string> problems;
    std::set<std::string> rejected;
};

/// Listener settings for the configured reverse backends, with the problems found.
CollectedReverseConfigs collect_reverse_configs(const std::vector<config::MiaoSpeedSlave>& slaves);

/// The miaospeed backends of `slaveConfig.slaves`.
std::vector<config::MiaoSpeedSlave> miaospeed_slaves_from_config(const config::KoiConfig& config);

/// Keeps the running reverse listeners in step with the configuration.
class ReverseSupervisor {
public:
    std::vector<std::shared_ptr<ReverseEndpoint>> endpoints() const;
    /// Updates the listeners; returns the problems and start errors.
    std::vector<std::string> refresh(const std::vector<config::MiaoSpeedSlave>& slaves);
    std::vector<std::string> refresh_from_config(const config::KoiConfig& config);
    void shutdown();

private:
    mutable std::mutex endpoints_mutex_;
    std::vector<std::shared_ptr<ReverseEndpoint>> endpoints_;
    std::mutex refresh_mutex_;
};

/// The process-wide pool.
const std::shared_ptr<ReversePool>& global_pool();
/// The process-wide supervisor.
ReverseSupervisor& global_supervisor();

/// Makes reverse transports borrow from global_pool() (set_reverse_opener).
void install_reverse_pool();

}  // namespace koipy::miaospeed
