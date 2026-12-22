#include "koipy/bot/client.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <limits>

#include "koipy/bot/ops.hpp"
#include "koipy/bot/progress.hpp"
#include "koipy/error.hpp"
#include "koipy/log.hpp"
#include "koipy/miaospeed/signature.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

namespace {

std::atomic<bool (*)(const std::string&)> g_registered{nullptr};
std::atomic<std::size_t (*)(const std::string&)> g_connected_count{nullptr};

bool debug_wire() { return std::getenv("KOIPY_DEBUG_WIRE") != nullptr; }

// The first 600 characters, like `chars().take(600)`.
std::string head600(const std::string& text) {
    const auto chars = utf8_decode(text);
    return utf8_encode(std::u32string_view(chars).substr(0, 600));
}

}  // namespace

void set_reverse_pool_probe(ReversePoolProbe probe) {
    g_registered.store(probe.registered);
    g_connected_count.store(probe.connected_count);
}

bool truthy_field(const Value& obj, std::string_view key) {
    if (!obj.is_object()) return false;
    const auto it = obj.find(std::string(key));
    if (it == obj.end() || it->is_null()) return false;
    if (it->is_string()) return !it->get_ref<const std::string&>().empty();
    if (it->is_array() || it->is_object()) return !it->empty();
    if (it->is_boolean()) return it->get<bool>();
    if (it->is_number()) return it->get<double>() != 0.0;
    return false;
}

ProgressWatchdog::ProgressWatchdog(std::chrono::milliseconds window)
    : deadline(Clock::now() + window), window_(window) {}

void ProgressWatchdog::record(std::size_t completed) {
    if (completed > completed_) {
        completed_ = completed;
        deadline = Clock::now() + window_;
    }
}

std::optional<std::chrono::milliseconds> ProgressWatchdog::remaining() const {
    const auto now = Clock::now();
    if (deadline <= now) return std::nullopt;
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
    // Below a millisecond still counts as time left, as with a nonzero Duration.
    if (left.count() == 0) left = std::chrono::milliseconds(1);
    return left;
}

BackendError ProgressWatchdog::error(const LangTexts& lang) const {
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(window_).count();
    return BackendError(BackendErrorKind::Stalled,
                        lang.no_backend_progress() + " (" + std::to_string(secs) + " s)");
}

MiaoSpeedClient::MiaoSpeedClient(config::MiaoSpeedSlave slave_in, miaospeed::SlaveRequest request_in,
                                 std::vector<Value> nodes_in, BackendRunMetadata metadata_in)
    : slave(std::move(slave_in)),
      request(std::move(request_in)),
      nodes(std::move(nodes_in)),
      metadata(metadata_in),
      accumulator(request, nodes),
      last_progress(std::chrono::steady_clock::now()) {
    if (request.Options.Matrices.empty())
        throw BackendError(BackendErrorKind::Configuration, "SlaveRequest.Options.Matrices is empty");
    request.Configs.patch_version();
    if (!nodes.empty() && request.Nodes.empty()) {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            miaospeed::SlaveRequestNode node;
            node.Name = std::to_string(i);
            node.Payload = nodes[i].is_string() ? nodes[i].get<std::string>() : to_json_string(nodes[i], false);
            request.Nodes.push_back(std::move(node));
        }
    }
    try {
        transport_ = std::make_shared<miaospeed::MiaoSpeedTransport>(miaospeed::create_miaospeed_transport(slave));
    } catch (const std::exception& e) {
        throw BackendError(BackendErrorKind::Configuration, e.what());
    }
    miaospeed::MiaoSpeedTlsConfig tls_config;
    if (const auto* ws = transport_->ws())
        tls_config = ws->tls_config;
    else
        tls_config = transport_->reverse()->tls_config();
    ssl_type = !tls_config.tls                 ? miaospeed::SslType::None
               : tls_config.skip_cert_verify ? miaospeed::SslType::SelfSigned
                                               : miaospeed::SslType::Secure;
    buildtoken = slave.buildtoken && !slave.buildtoken->empty() ? *slave.buildtoken
                                                                : std::string(DEFAULT_BUILD_TOKEN);
    token = slave.token.value_or("");
    // The accumulator saw the request before its nodes were filled in, as in
    // the original, where it is built from the updated request.
    accumulator = ResultAccumulator(request, nodes);
}

std::string MiaoSpeedClient::hash_miaospeed(std::string_view token_in, std::string_view request_in) const {
    const std::string request_json = request.to_json();
    return miaospeed::hash_ms(buildtoken, token_in.empty() ? std::string_view(token) : token_in,
                              request_in.empty() ? std::string_view(request_json) : request_in);
}

std::string MiaoSpeedClient::sign_request() {
    request = request.signed_with(token, buildtoken);
    return request.Challenge;
}

std::unique_ptr<miaospeed::TaskSocket> MiaoSpeedClient::open_socket(const Headers& headers,
                                                                    std::chrono::milliseconds timeout,
                                                                    bool retry, const std::atomic<bool>* cancel) const {
    if (opener) return opener(headers, timeout);
    return transport_->open(headers, timeout, retry, cancel);
}

TaskResult MiaoSpeedClient::start(const std::string& task_key, const std::shared_ptr<ConnectionRegistry>& registry,
                                  ProgressObserver* observer, const LangTexts& lang) {
    ActiveWorkGuard active(ActiveWork::Backend);
    TaskResult result;
    result.startTime = now_secs();
    std::string error_text_value;
    try {
        run_session(task_key, registry, observer, lang);
        result.data = accumulator.take_final_result();
    } catch (const BackendError& err) {
        error_text_value = error_text(err, lang);
    }
    result.endTime = now_secs();
    result.timeUsed = std::max(result.endTime - result.startTime, 0.0);
    if (!error_text_value.empty()) {
        result.data["error"] = error_text_value;
        if (observer) {
            // The original gives the error display 5 s; here it runs to completion.
            try {
                observer->on_error(*this, error_text_value);
            } catch (const std::exception& e) {
                log::warn(std::string("Backend error presentation failed: ") + e.what());
            }
        }
    }
    return result;
}

void MiaoSpeedClient::run_session(const std::string& task_key, const std::shared_ptr<ConnectionRegistry>& registry,
                                  ProgressObserver* observer, const LangTexts& lang) {
    const Headers headers{{"User-Agent", miaospeed::default_user_agent()}};
    ConnectionGuard guard(registry, task_key);
    const CancelToken& cancel = *guard.cancel();
    if (cancel.raised()) throw BackendError(BackendErrorKind::Cancelled, "");

    std::unique_ptr<miaospeed::TaskSocket> socket;
    try {
        socket = open_socket(headers, std::chrono::seconds(15), true, cancel.flag());
    } catch (const BackendError&) {
        throw;
    } catch (const std::exception& e) {
        if (cancel.raised()) throw BackendError(BackendErrorKind::Cancelled, "");
        throw BackendError(BackendErrorKind::Connection, e.what());
    }
    if (cancel.raised()) {
        socket->abort();
        throw BackendError(BackendErrorKind::Cancelled, "");
    }

    sign_request();
    last_progress = std::chrono::steady_clock::now();
    const std::string json = request.to_json();
    if (debug_wire()) log::info("[wire→] len=" + std::to_string(json.size()) + " head=" + head600(json));
    try {
        socket->send_bounded(json, std::chrono::seconds(30), cancel.flag());
    } catch (const std::exception& e) {
        socket->abort();
        if (cancel.raised()) throw BackendError(BackendErrorKind::Cancelled, "");
        std::string message = e.what();
        // TaskSocket already words its error as "send request failed: …".
        if (message.find("send request failed") == std::string::npos) message = "send request failed: " + message;
        throw BackendError(BackendErrorKind::Connection, message);
    }
    if (cancel.raised()) {
        socket->abort();
        throw BackendError(BackendErrorKind::Cancelled, "");
    }

    ProgressWatchdog watchdog(progress_timeout());
    try {
        read_frames(*socket, cancel, observer, lang, watchdog);
    } catch (const BackendError& error) {
        socket->abort();
        if (error.kind == BackendErrorKind::Stalled && accumulator.try_recover_progress()) {
            log::warn("Recovered a complete result from backend progress (" + task_key + ")");
            return;
        }
        throw;
    }
    socket->finish_clean();
}

void MiaoSpeedClient::read_frames(miaospeed::TaskSocket& socket, const CancelToken& cancel,
                                  ProgressObserver* observer, const LangTexts& lang, ProgressWatchdog& watchdog) {
    using Kind = miaospeed::SocketFrame::Kind;
    for (;;) {
        const auto remaining = watchdog.remaining();
        if (!remaining) throw watchdog.error(lang);
        const auto frame = socket.recv(*remaining, cancel.flag());
        switch (frame.kind) {
            case Kind::Text: {
                miaospeed::SlaveResponse response;
                switch (handle_text(frame.text, lang, &response)) {
                    case FrameAction::Complete:
                        return;
                    case FrameAction::Continue:
                        break;
                    case FrameAction::Progress:
                        watchdog.record(accumulator.completed_nodes());
                        if (observer && socket.is_reverse()) {
                            // Reverse backends keep streaming while a display is drawn, so
                            // progress is shown at most every 250 ms, plus the first and last node.
                            const std::size_t completed = accumulator.completed_nodes();
                            const bool milestone = last_display_count != completed &&
                                                   (completed == 1 || completed == nodes.size());
                            if (!milestone && std::chrono::steady_clock::now() < next_display) break;
                            last_display_count = completed;
                            next_display = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
                        }
                        if (observer) {
                            try {
                                observer->on_progress(*this, response);
                            } catch (const std::exception& e) {
                                log::warn(std::string("Progress presentation failed: ") + e.what());
                            }
                            // The original races the display against a stop and the deadline.
                            if (cancel.raised()) throw BackendError(BackendErrorKind::Cancelled, "");
                            if (!watchdog.remaining()) throw watchdog.error(lang);
                        }
                        break;
                }
                break;
            }
            case Kind::Cancelled:
                throw BackendError(BackendErrorKind::Cancelled, "");
            case Kind::Closed:
                throw BackendError(BackendErrorKind::Connection, lang.ws_conn_err6());
            case Kind::Timeout:
                throw watchdog.error(lang);
            case Kind::Binary:
                break;
        }
    }
}

std::chrono::seconds MiaoSpeedClient::progress_timeout() const {
    const auto has_direction = [&](std::string_view direction) {
        return std::any_of(request.Options.Matrices.begin(), request.Options.Matrices.end(), [&](const auto& m) {
            const std::string_view type = miaospeed::matrix_type_str(m.Type);
            return type.substr(0, type.find('_')) == direction;
        });
    };
    const std::int64_t download = has_direction("SPEED") ? std::max<std::int64_t>(request.Configs.DownloadDuration, 0) : 0;
    const std::int64_t upload = has_direction("USPEED") ? std::max<std::int64_t>(request.Configs.UploadDuration, 0) : 0;
    // saturating_add / saturating_mul on i64.
    constexpr std::int64_t max = std::numeric_limits<std::int64_t>::max();
    std::int64_t seconds = download > max - upload ? max : download + upload;
    seconds = seconds > max / 2 ? max : seconds * 2;
    seconds = seconds > max - 30 ? max : seconds + 30;
    return std::max<std::chrono::seconds>(SESSION_IDLE_TIMEOUT, std::chrono::seconds(seconds));
}

MiaoSpeedClient::FrameAction MiaoSpeedClient::handle_text(const std::string& text, const LangTexts& lang,
                                                          miaospeed::SlaveResponse* progress) {
    if (debug_wire()) log::info("[wire←] len=" + std::to_string(text.size()) + " head=" + head600(text));
    Value data;
    try {
        data = Value::parse(text);
    } catch (const std::exception& e) {
        throw BackendError(BackendErrorKind::Protocol, std::string("invalid websocket JSON: ") + e.what());
    }
    if (!data.is_object()) return FrameAction::Continue;
    if (truthy_field(data, "Result")) {
        if (accumulator.wants_geo())
            accumulator.convert_geo_result(data);
        else
            accumulator.convert_result(miaospeed::SlaveResponse::from_obj(data));
        return FrameAction::Complete;
    }
    if (truthy_field(data, "Error")) {
        const auto& err = data["Error"];
        throw BackendError(BackendErrorKind::Remote,
                           lang.error() + " " + (err.is_string() ? err.get<std::string>() : std::string()));
    }
    if (const auto it = data.find("Progress"); it != data.end() && it->is_object() && truthy_field(data, "Progress")) {
        auto response = miaospeed::SlaveResponse::from_obj(data);
        accumulator.convert_progress(response);
        if (progress) *progress = std::move(response);
        return FrameAction::Progress;
    }
    return FrameAction::Continue;
}

std::string MiaoSpeedClient::error_text(const BackendError& err, const LangTexts& lang) const {
    switch (err.kind) {
        case BackendErrorKind::Remote:
            return err.what();
        case BackendErrorKind::Cancelled:
            return lang.ws_conn_err5();
        default:
            return lang.error() + " " + err.what();
    }
}

std::pair<std::int64_t, std::string> MiaoSpeedClient::ping() const {
    const auto r = ping_result(std::chrono::seconds(3), PING_READ_TIMEOUT);
    if (r.error.empty()) return {std::max<std::int64_t>(std::llround(r.latency), 1), r.version};
    return {0, "N/A"};
}

PingResult MiaoSpeedClient::ping_result(std::chrono::milliseconds connect, std::chrono::milliseconds response) const {
    using Clock = std::chrono::steady_clock;
    const Headers headers{{"User-Agent", miaospeed::default_user_agent()}};
    PingResult result;
    auto start = Clock::now();
    std::unique_ptr<miaospeed::TaskSocket> socket;
    std::string reason;
    try {
        socket = open_socket(headers, connect);
    } catch (const std::exception& e) {
        reason = e.what();
    }
    result.connect_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (!socket) {
        if (reason.find("timed out") != std::string::npos) {
            result.error = "connect_timeout";
        } else if (transport_->is_reverse()) {
            const std::string id = slave.transport_key();
            const auto registered = g_registered.load();
            const auto connected = g_connected_count.load();
            if (!registered || !registered(id))
                result.error = "configuration";
            else if (connected && connected(id) > 0)
                result.error = "busy";
            else
                result.error = "unreachable";
        } else if (reason.find("HTTP error") != std::string::npos) {
            result.error = "handshake";
        } else {
            result.error = "unreachable";
        }
        return result;
    }

    const std::string signed_json = request.signed_with(token, buildtoken).to_json();
    start = Clock::now();
    const auto deadline = start + response;
    std::string failure;
    std::string version;
    try {
        socket->send_bounded(signed_json, response, nullptr);
        for (;;) {
            const auto now = Clock::now();
            if (now >= deadline) {
                failure = "response_timeout";
                break;
            }
            const auto frame =
                socket->recv(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now), nullptr);
            if (frame.kind == miaospeed::SocketFrame::Kind::Timeout) {
                failure = "response_timeout";
                break;
            }
            if (frame.kind != miaospeed::SocketFrame::Kind::Text) {
                failure = "disconnected";
                break;
            }
            Value data;
            try {
                data = Value::parse(frame.text);
            } catch (const std::exception&) {
                failure = "invalid_response";
                break;
            }
            if (!data.is_object()) {
                failure = "invalid_response";
                break;
            }
            if (const auto e = data.find("Error"); e != data.end() && !e->is_null() && *e != Value("")) {
                failure = "remote_error";
                break;
            }
            if (const auto r = data.find("Result"); r != data.end() && !r->is_null()) {
                if (!r->is_object() || r->empty()) {
                    failure = "invalid_response";
                    break;
                }
                version = miaospeed::SlaveResponse::from_obj(data).MiaoSpeedVersion;
                break;
            }
        }
    } catch (const std::exception&) {
        failure = "disconnected";
    }
    if (failure.empty()) {
        const double elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        result.latency = std::max(elapsed, std::numeric_limits<double>::epsilon());
        result.version = version;
        socket->finish_clean();
    } else {
        result.error = failure;
        socket->abort();
    }
    return result;
}

bool MiaoSpeedClient::is_alive(const config::MiaoSpeedSlave& slave) {
    miaospeed::SlaveRequest request;
    request.Options.Filter = "";
    request.Options.Matrices = {miaospeed::SlaveRequestMatrixEntry::ping()};
    request.Basics.ID = "";
    request.Basics.Slave = "";
    request.Basics.SlaveName = "";
    request.Basics.Invoker = slave.invoker.value_or("");
    request.Basics.Version = "";
    try {
        const MiaoSpeedClient client(slave, request, {});
        return client.ping_result(std::chrono::seconds(3), PING_READ_TIMEOUT).latency > 0.0;
    } catch (const BackendError&) {
        return false;
    }
}

}  // namespace koipy::bot
