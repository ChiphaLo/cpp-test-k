// The Web API's HTTP/1.1 listener (the serving half of bot/src/webapi/mod.rs),
// built on Boost.Beast with optional TLS. Requests are answered by
// webapi::handle_request on the server's own I/O thread.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "koipy/bot/state.hpp"

namespace koipy::bot::webapi {

struct TlsFiles {
    std::filesystem::path cert;
    std::filesystem::path key;
};

// None when webapi.tls is off. Relative paths resolve against the config file's
// directory (else "."); the key defaults to the certificate file. Throws
// std::runtime_error with upstream's messages when a file is missing.
std::optional<TlsFiles> build_tls_config(const AppState& state, const config::KoiConfig& cfg);

class WebApiServer {
public:
    // Starts from webapi.* in the current config. Returns null, after logging why, when the
    // API is disabled, has no password, or cannot listen; upstream does the same.
    static std::unique_ptr<WebApiServer> start(AppState& state);
    // Listens on host:port (0 picks a free port). Throws std::runtime_error.
    static std::unique_ptr<WebApiServer> listen(AppState& state, const std::string& host, std::uint16_t port,
                                                const std::optional<TlsFiles>& tls);

    WebApiServer(const WebApiServer&) = delete;
    WebApiServer& operator=(const WebApiServer&) = delete;
    ~WebApiServer();

    std::uint16_t port() const;
    bool tls() const;
    // Stops the I/O thread, then closes the listener and every open connection. Idempotent;
    // port() is 0 afterwards.
    void stop();

    struct Impl;

private:
    explicit WebApiServer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace koipy::bot::webapi
