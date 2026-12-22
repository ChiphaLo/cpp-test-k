// Port of bot/src/miaospeed/client.rs: one speed-test session with a
// Miaospeed backend, and the backend ping.
//
// The original is async (tokio). This port blocks the calling thread: the
// socket is read with TaskSocket::recv, and a stop from the connection table
// reaches it through CancelToken::flag().
#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/bot/connections.hpp"
#include "koipy/bot/request.hpp"
#include "koipy/bot/results.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"
#include "koipy/miaospeed/transport.hpp"
#include "koipy/miaospeed/types.hpp"
#include "koipy/value.hpp"

namespace koipy::bot {

class ProgressObserver;

struct PingResult {
    double latency = 0.0;
    double connect_ms = 0.0;
    // Empty on success, else one of connect_timeout, configuration, busy,
    // unreachable, handshake, disconnected, response_timeout,
    // invalid_response, remote_error.
    std::string error;
    std::string version;
};

// Maximum wait for a ping response.
inline constexpr std::chrono::seconds PING_READ_TIMEOUT{10};
// Minimum time allowed between node results.
inline constexpr std::chrono::seconds SESSION_IDLE_TIMEOUT{180};

// Localized texts the client needs.
class LangTexts {
public:
    virtual ~LangTexts() = default;
    virtual std::string error() const = 0;
    virtual std::string ws_conn_err5() const = 0;
    virtual std::string ws_conn_err4() const = 0;
    virtual std::string ws_conn_err6() const = 0;
    virtual std::string no_backend_progress() const { return "Backend produced no new node results"; }
};

// The reverse pool's view of a backend, used to explain a failed ping.
// Until the reverse pool is ported nothing is registered.
struct ReversePoolProbe {
    bool (*registered)(const std::string& slave_id) = nullptr;
    std::size_t (*connected_count)(const std::string& slave_id) = nullptr;
};
void set_reverse_pool_probe(ReversePoolProbe probe);

// Whether a response field holds a nonempty or nonzero value (Python truthiness).
bool truthy_field(const Value& obj, std::string_view key);

// Renews its deadline only when the number of finished nodes grows.
class ProgressWatchdog {
public:
    using Clock = std::chrono::steady_clock;
    explicit ProgressWatchdog(std::chrono::milliseconds window);

    void record(std::size_t completed);
    // Time left, or nothing once the deadline has passed.
    std::optional<std::chrono::milliseconds> remaining() const;
    BackendError error(const LangTexts& lang) const;

    Clock::time_point deadline;

private:
    std::chrono::milliseconds window_;
    std::size_t completed_ = 0;
};

class MiaoSpeedClient {
public:
    using Headers = std::vector<std::pair<std::string, std::string>>;
    // Opens the task socket. Defaults to the backend's transport; tests swap it.
    using SocketOpener =
        std::function<std::unique_ptr<miaospeed::TaskSocket>(const Headers&, std::chrono::milliseconds)>;

    // Throws BackendError(Configuration) for an empty matrix list or a bad transport.
    MiaoSpeedClient(config::MiaoSpeedSlave slave, miaospeed::SlaveRequest request, std::vector<Value> nodes,
                    BackendRunMetadata metadata = {});

    void set_geo(const SlaveRuntimeOption& runtime) { accumulator.set_geo(runtime); }
    std::string hash_miaospeed(std::string_view token, std::string_view request) const;
    // Signs the request in place and returns its challenge.
    std::string sign_request();

    // Runs the task; errors end up in result.data["error"].
    TaskResult start(const std::string& task_key, const std::shared_ptr<ConnectionRegistry>& registry,
                     ProgressObserver* observer, const LangTexts& lang);

    std::pair<std::int64_t, std::string> ping() const;
    PingResult ping_result(std::chrono::milliseconds connect, std::chrono::milliseconds response) const;
    static bool is_alive(const config::MiaoSpeedSlave& slave);

    // Session idle window: at least SESSION_IDLE_TIMEOUT, else twice the
    // download and upload durations plus 30 s.
    std::chrono::seconds progress_timeout() const;

    enum class FrameAction { Continue, Progress, Complete };
    // Handles one text frame; `progress` receives the parsed response for FrameAction::Progress.
    FrameAction handle_text(const std::string& text, const LangTexts& lang, miaospeed::SlaveResponse* progress);
    std::string error_text(const BackendError& err, const LangTexts& lang) const;

    config::MiaoSpeedSlave slave;
    miaospeed::SlaveRequest request;
    std::vector<Value> nodes;
    BackendRunMetadata metadata;
    std::string buildtoken;
    std::string token;
    miaospeed::SslType ssl_type = miaospeed::SslType::None;
    ResultAccumulator accumulator;
    std::chrono::steady_clock::time_point last_progress;
    // Throttles progress displays for reverse backends (upstream 89bac28).
    std::chrono::steady_clock::time_point next_display{};
    std::optional<std::size_t> last_display_count;
    bool realtime_flag = false;
    bool realtime_flag2 = false;
    SocketOpener opener;

private:
    void run_session(const std::string& task_key, const std::shared_ptr<ConnectionRegistry>& registry,
                     ProgressObserver* observer, const LangTexts& lang);
    void read_frames(miaospeed::TaskSocket& socket, const CancelToken& cancel, ProgressObserver* observer,
                     const LangTexts& lang, ProgressWatchdog& watchdog);
    // `retry` allows one retry of a transient dial failure (task connections only).
    std::unique_ptr<miaospeed::TaskSocket> open_socket(const Headers& headers, std::chrono::milliseconds timeout,
                                                       bool retry = false, const std::atomic<bool>* cancel = nullptr) const;

    std::shared_ptr<miaospeed::MiaoSpeedTransport> transport_;
};

}  // namespace koipy::bot
