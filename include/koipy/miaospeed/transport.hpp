// Port of utils/src/miaospeed/transport.rs and utils/src/tls.rs: endpoint
// parsing, TLS settings, and the direct WebSocket connection to a backend.
// rustls is replaced by OpenSSL and tokio-tungstenite by Boost.Beast.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "koipy/config/model.hpp"

namespace koipy::miaospeed {

/// `koipy/<version> curl/7.81.0`.
std::string default_user_agent();

/// `SSL_CERT_FILE` when set, else `resources/certs/tls-ca-bundle.pem` under the working directory.
std::filesystem::path default_tls_ca_data();

/// The bundled development CA (PEM).
extern const std::string_view KOIPY_CA_DATA;

/// Checks whether an address names a local or private endpoint.
bool is_local_address(std::string_view host);

/// Returns whether a DER certificate mentions a blocked CA (eMudhra/emSign).
bool is_blocked_ca(std::string_view der);

struct MiaoSpeedEndpoint {
    std::string host;
    std::int64_t port = 0;
    std::string path;

    // Throw Error::transport with upstream's texts.
    static MiaoSpeedEndpoint from_slave(const config::MiaoSpeedSlave& slave);
    static MiaoSpeedEndpoint from_address(const std::optional<std::string>& address,
                                          const std::optional<std::string>& path);
    static std::string normalize_path(const std::optional<std::string>& path);
    std::string url_host() const;
    std::string ws_url(std::string_view scheme) const;

    bool operator==(const MiaoSpeedEndpoint&) const = default;
};

struct MiaoSpeedTlsConfig {
    bool tls = false;
    bool mtls = false;
    bool skip_cert_verify = false;
    std::string client_cert_file;
    std::string client_key_file;
    std::string ca_cert_file;

    static MiaoSpeedTlsConfig from_slave(const config::MiaoSpeedSlave& slave);
    void validate() const;
    static std::optional<std::filesystem::path> resolve_file(const std::string& path, std::string_view field_name,
                                                             bool required);

    bool operator==(const MiaoSpeedTlsConfig&) const = default;
};

struct SslContextSpec {
    bool check_hostname = false;
    bool verify_disabled = false;
    bool use_system_roots = false;
    std::vector<std::filesystem::path> ca_files;
    std::optional<std::filesystem::path> client_cert_file;
    std::optional<std::filesystem::path> client_key_file;

    bool operator==(const SslContextSpec&) const = default;
};

/// `SslParam::Off` is an empty optional.
using SslParam = std::optional<SslContextSpec>;

struct MiaoSpeedSslContextFactory {
    const MiaoSpeedTlsConfig& tls_config;
    std::string_view host;

    std::string_view scheme() const { return tls_config.tls ? "wss" : "ws"; }
    SslParam create_ssl_param() const;
};

struct MiaoSpeedWsTransport {
    // HTTP proxy for this backend: its own `proxy`, else KOIPY_HTTP_PROXY.
    std::optional<std::string> proxy;
    MiaoSpeedEndpoint endpoint;
    MiaoSpeedTlsConfig tls_config;
    std::string ws_scheme;
    SslParam ssl_param;

    static MiaoSpeedWsTransport from_slave(const config::MiaoSpeedSlave& slave);
    std::string host() const { return endpoint.url_host(); }
    std::int64_t port() const { return endpoint.port; }
    const std::string& path() const { return endpoint.path; }
    std::string url() const { return endpoint.ws_url(ws_scheme); }
};

struct MiaoSpeedReverseTransport {
    std::string slave_id;
    bool reverse_tls = false;
    SslParam ssl_param;
    std::string ws_scheme;

    static MiaoSpeedReverseTransport from_slave(const config::MiaoSpeedSlave& slave);
    MiaoSpeedTlsConfig tls_config() const;
    std::string host() const { return "reverse"; }
    std::int64_t port() const { return 0; }
    std::string path() const { return "/"; }
    std::string url() const { return ws_scheme + "://" + slave_id + " (reverse)"; }
};

/// One frame as a task sees it, from a dialed or a reverse connection.
struct SocketFrame {
    enum class Kind { Text, Binary, Closed, Timeout, Cancelled };
    Kind kind = Kind::Closed;
    std::string text;

    static SocketFrame make_text(std::string t) { return {Kind::Text, std::move(t)}; }
    static SocketFrame of(Kind k) { return {k, {}}; }
    bool operator==(const SocketFrame&) const = default;
};

/// Connection used by one speed-test task.
class TaskSocket {
public:
    virtual ~TaskSocket() = default;
    virtual bool is_reverse() const = 0;
    // Throws Error::transport("send request failed: …").
    virtual void send_text(const std::string& text) = 0;
    // Reverse sockets enqueue immediately; direct sockets override with
    // cancellable, deadline-bounded writes.
    virtual void send_bounded(const std::string& text, std::chrono::milliseconds,
                              const std::atomic<bool>*) { send_text(text); }
    // `cancel`, when given, is polled while waiting.
    virtual SocketFrame recv(std::optional<std::chrono::milliseconds> timeout,
                             const std::atomic<bool>* cancel = nullptr) = 0;
    /// Clean close (dialed: close frame with a 2 s limit; reverse: release to the pool).
    virtual void finish_clean() = 0;
    /// Abort (dialed: same as finish_clean; reverse: close the session).
    virtual void abort() = 0;
};

/// Opens a WebSocket client connection. `proxy_url` is an `http://[user:pass@]host[:port]` proxy.
/// `timeout` covers every connection stage; with `retry`, one transient failure is retried
/// after a short random pause with a fresh budget.
std::unique_ptr<TaskSocket> dial_ws(const std::string& url, const SslParam& ssl_param,
                                    const std::vector<std::pair<std::string, std::string>>& headers,
                                    const std::optional<std::string>& proxy_url, std::chrono::milliseconds timeout,
                                    bool retry = false, const std::atomic<bool>* cancel = nullptr);

/// Opens a reverse-pool lease for `slave_id` within `timeout` (set by the reverse pool;
/// throws Error::transport when unset).
using ReverseOpener = std::unique_ptr<TaskSocket> (*)(const std::string& slave_id, std::chrono::milliseconds timeout, const std::atomic<bool>* cancel);
void set_reverse_opener(ReverseOpener opener);

class MiaoSpeedTransport {
public:
    explicit MiaoSpeedTransport(MiaoSpeedWsTransport t) : inner_(std::move(t)) {}
    explicit MiaoSpeedTransport(MiaoSpeedReverseTransport t) : inner_(std::move(t)) {}

    bool is_reverse() const { return std::holds_alternative<MiaoSpeedReverseTransport>(inner_); }
    std::string ws_scheme() const;
    const SslParam& ssl_param() const;
    std::string host() const;
    std::int64_t port() const;
    std::string path() const;
    std::string url() const;
    const MiaoSpeedWsTransport* ws() const { return std::get_if<MiaoSpeedWsTransport>(&inner_); }
    const MiaoSpeedReverseTransport* reverse() const { return std::get_if<MiaoSpeedReverseTransport>(&inner_); }

    /// Dialed connections use the backend's proxy (see MiaoSpeedWsTransport::proxy). `retry`
    /// allows one retry of a transient dial failure; reverse leases wait up to `timeout`.
    std::unique_ptr<TaskSocket> open(const std::vector<std::pair<std::string, std::string>>& headers,
                                     std::chrono::milliseconds timeout = std::chrono::seconds(15),
                                     bool retry = false, const std::atomic<bool>* cancel = nullptr) const;

private:
    std::variant<MiaoSpeedWsTransport, MiaoSpeedReverseTransport> inner_;
};

MiaoSpeedTransport create_miaospeed_transport(const config::MiaoSpeedSlave& slave);

}  // namespace koipy::miaospeed
