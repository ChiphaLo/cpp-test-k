#include "koipy/miaospeed/transport.hpp"
#include "koipy/version.hpp"

#include <arpa/inet.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/post.hpp>
#include <future>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <array>
#include <thread>
#include <random>

#include "koipy/error.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::miaospeed {

namespace fs = std::filesystem;
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = boost::beast::websocket;
using tcp = asio::ip::tcp;

std::string default_user_agent() { return std::string("koipy/") + koipy::VERSION + " curl/7.81.0"; }

fs::path default_tls_ca_data() {
    if (const char* p = std::getenv("SSL_CERT_FILE")) return fs::path(p);
    std::error_code ec;
    auto cwd = fs::current_path(ec);
    if (ec) cwd = ".";
    return cwd / "resources/certs/tls-ca-bundle.pem";
}

const std::string_view KOIPY_CA_DATA = R"PEM(-----BEGIN CERTIFICATE-----
MIIFDTCCAvWgAwIBAgIQTQUdP931iZNOaufiA2pXsDANBgkqhkiG9w0BAQsFADAf
MR0wGwYDVQQDDBRLb2lweSBEZXZlbG9wbWVudCBDQTAeFw0yNjA4MDMxNjIyNDla
Fw0zNjA4MDMxNjI3NDlaMB8xHTAbBgNVBAMMFEtvaXB5IERldmVsb3BtZW50IENB
MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEAyXpuA/S91/0iBYzQIf2U
UGrXo0ZWwLAO4+HcOXc+6vSxNmipQQB0zo5awN4l1IchTSVldrF/7OUGm43HEdVV
Yo4k+8TO3u3OmD6qZG0VfRn1U+azjqXnb7DzscpdhJUfjGpBXsWDWJNmczLBzLWV
/zv3L78IXvn9xwKv5bJy5Nw9m8HukeH90STaft9vg2D+ceo0xeb28cEkS+2b2hSk
8tXvmWrUBfGUvDp4zD4Q4YjsBq9bO2Mh3Hgu/PyWUGh3dI5WQeB78Rl7TqyD+qai
IeX7MKjJ4b7q/XWsSCY/F/T5ITvCWaGFqugXX7EqrcdXPIZAXWcY8+sh2f0slV7+
GV/xzz9qXDE7I3hngnHN1cgnnNMdJ56Se/hAagCl5yvM/PYRMK/srAVJ4pqVMCFw
63dOWERKTSqTUxFvy2rjn6t6q5rqtYtIIuHwYJFIcNvUMER9Ufo/2Ho/8S0X/Kpq
olQsop+ax16yD+6vwEwXELBTrb4UuMs2wIy2aUV1NiApeYJ2BR1DEQaMB4rlJ+Gq
2Vty72nZS/r2yYfh9/LV+ntwHXAcvGBHdJmF2tLN1FqjqI64CR9wB6tsRFTbpNqG
PbZg17ou0m394t7JNGjxvyEnADgeo1vrzXdbh29XkmbWeI2w687bLLktj8e1Evs6
gCEuGx1EuXKH3ob/O84u6ukCAwEAAaNFMEMwDgYDVR0PAQH/BAQDAgGGMBIGA1Ud
EwEB/wQIMAYBAf8CAQAwHQYDVR0OBBYEFFgovbyHOlU2+A4vsHcxqnUF3XSFMA0G
CSqGSIb3DQEBCwUAA4ICAQAq4/wlWJVIFRJbsedjVshrob/ZGKBRdLLlbouQhUEs
sSleNBC/+1JyO9mHBxA5DntDDyLYZdBNzQBa/7idFd8KPCfj93r0CLfsm6MJYB21
fzSF/P6/5BairrygIon/99CvyjWkKNJDgJesMPAtSdAV2+LMbwQg5bOXORgKlhY3
YOZ2dmV6ajrEGrrQXQd1QuiHy9WJXmFwOM3rIXyYpvUKeIGiTLjfiKMN37k483Ex
w5+8h7fgm4pAt1qxK+bRkzaKsUMBUq5ZrU8s5EqsslV24kCyks2j+TTDu3GPj9Z1
wPCt3d38zqUe54L3aG1KNqnK6aPFfiG0nm6lnxoTKEybxrfR9wRD38HDW+ufDtLp
MVwpgEL1jhvhcHU/YKpx1xIjXjUjj8qfcIn2Jci7VGml4muKiuX9xk7JG/N/UlpA
ECpr9/3tHonYSL6Tw6WiVzVroEYIBs5mLVIzX7s2VBGMEcTIm6nr32tc6WxSiglj
GM05tfrEfmf5mitNQ55lPGqk3HFkFFs4lfaqyGZa0KEOA7Qdrt09VA/DdeonCs4+
IUhfMyJf45uugmsUrKWolp71y1xV/xxsemw/NIZHza2qsqyyyg3GwLiPN5nADh86
LE++0v1PwcIK0oM+ZO2yCp3Oba7OSywglHwT1ktp1yNrqusrSnjaBUEKgaTvoIH7
6Q==
-----END CERTIFICATE-----
)PEM";

namespace {

struct Net {
    const char* base;
    unsigned prefix;
};

constexpr Net V4_PRIVATE[] = {
    {"0.0.0.0", 8},       {"10.0.0.0", 8},      {"127.0.0.0", 8},      {"169.254.0.0", 16},
    {"172.16.0.0", 12},   {"192.0.0.0", 24},    {"192.0.0.170", 31},   {"192.0.2.0", 24},
    {"192.168.0.0", 16},  {"198.18.0.0", 15},   {"198.51.100.0", 24},  {"203.0.113.0", 24},
    {"240.0.0.0", 4},     {"255.255.255.255", 32},
};

constexpr Net V6_PRIVATE[] = {
    {"::1", 128},  {"::", 128},       {"::ffff:0:0", 96}, {"64:ff9b:1::", 48}, {"100::", 64}, {"2001::", 23},
    {"2001:db8::", 32}, {"2002::", 16}, {"3fff::", 20},    {"fc00::", 7},       {"fe80::", 10},
};

bool v4_in(std::uint32_t ip) {
    for (const auto& n : V4_PRIVATE) {
        in_addr base{};
        if (inet_pton(AF_INET, n.base, &base) != 1) continue;
        const std::uint32_t b = ntohl(base.s_addr);
        const std::uint32_t mask = n.prefix == 0 ? 0 : ~std::uint32_t{0} << (32 - n.prefix);
        if ((ip & mask) == (b & mask)) return true;
    }
    return false;
}

bool v6_in(const unsigned char (&ip)[16]) {
    for (const auto& n : V6_PRIVATE) {
        unsigned char base[16];
        if (inet_pton(AF_INET6, n.base, base) != 1) continue;
        bool match = true;
        for (unsigned bit = 0; bit < n.prefix && match; ++bit) {
            const unsigned byte = bit / 8, shift = 7 - bit % 8;
            match = ((ip[byte] >> shift) & 1) == ((base[byte] >> shift) & 1);
        }
        if (match) return true;
    }
    return false;
}

bool v4_private_or_loopback(std::uint32_t ip) { return (ip >> 24) == 127 || v4_in(ip); }

bool ascii_contains_ci(std::string_view hay, std::string_view needle) {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < needle.size() && ok; ++j) {
            const auto a = static_cast<unsigned char>(hay[i + j]);
            const auto b = static_cast<unsigned char>(needle[j]);
            ok = std::tolower(a) == std::tolower(b);
        }
        if (ok) return true;
    }
    return false;
}

}  // namespace

bool is_blocked_ca(std::string_view der) {
    return ascii_contains_ci(der, "emsign") || ascii_contains_ci(der, "emudhra");
}

bool is_local_address(std::string_view host) {
    std::string_view t = trim(host);
    while (!t.empty() && (t.front() == '[' || t.front() == ']')) t.remove_prefix(1);
    while (!t.empty() && (t.back() == '[' || t.back() == ']')) t.remove_suffix(1);
    while (!t.empty() && t.back() == '.') t.remove_suffix(1);
    const std::string name = ascii_lower(t);
    if (name.empty()) return false;
    if (name == "localhost" || (name.size() > 10 && name.ends_with(".localhost"))) return true;
    in_addr v4{};
    if (inet_pton(AF_INET, name.c_str(), &v4) == 1) return v4_private_or_loopback(ntohl(v4.s_addr));
    unsigned char v6[16];
    if (name.find('%') == std::string::npos && inet_pton(AF_INET6, name.c_str(), v6) == 1) {
        static constexpr unsigned char mapped_prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (std::memcmp(v6, mapped_prefix, 12) == 0) {
            const std::uint32_t ip = (std::uint32_t{v6[12]} << 24) | (std::uint32_t{v6[13]} << 16) |
                                     (std::uint32_t{v6[14]} << 8) | v6[15];
            return v4_private_or_loopback(ip);
        }
        return v6_in(v6);
    }
    return false;
}

// ---------------------------------------------------------------------------
// Endpoint
// ---------------------------------------------------------------------------

MiaoSpeedEndpoint MiaoSpeedEndpoint::from_slave(const config::MiaoSpeedSlave& slave) {
    return from_address(slave.address, slave.path);
}

MiaoSpeedEndpoint MiaoSpeedEndpoint::from_address(const std::optional<std::string>& address,
                                                  const std::optional<std::string>& path) {
    const std::string display = address ? *address : "None";
    const std::string_view raw = trim(address ? std::string_view(*address) : std::string_view());
    if (raw.empty()) throw Error::transport("can not parse address: empty address");
    if (raw.find("://") != std::string_view::npos)
        throw Error::transport("address must be host:port; use tls/mtls fields to choose websocket transport");
    const auto fail = [&]() { return Error::transport("can not parse address: " + display); };

    std::string_view host, port_text;
    if (raw.front() == '[') {
        const auto rest = raw.substr(1);
        const auto close = rest.find(']');
        if (close == std::string_view::npos) throw fail();
        const auto after = rest.substr(close + 1);
        if (after.empty() || after.front() != ':') throw fail();
        host = rest.substr(0, close);
        port_text = after.substr(1);
    } else {
        const auto idx = raw.rfind(':');
        if (idx == std::string_view::npos) throw fail();
        host = raw.substr(0, idx);
        port_text = raw.substr(idx + 1);
    }
    port_text = trim(port_text);
    if (!port_text.empty() && port_text.front() == '+') port_text.remove_prefix(1);
    const auto port = parse_i64(port_text);
    if (!port) throw fail();
    if (host.empty()) throw fail();
    return {std::string(host), *port, normalize_path(path)};
}

std::string MiaoSpeedEndpoint::normalize_path(const std::optional<std::string>& path) {
    std::string_view p = path ? std::string_view(*path) : "/";
    if (p.empty()) p = "/";
    p = trim(p);
    if (p.empty()) p = "/";
    if (p.front() == '/') p.remove_prefix(1);
    return "/" + std::string(p);
}

std::string MiaoSpeedEndpoint::url_host() const {
    if (host.find(':') != std::string::npos && !(host.starts_with('[') && host.ends_with(']')))
        return "[" + host + "]";
    return host;
}

std::string MiaoSpeedEndpoint::ws_url(std::string_view scheme) const {
    return std::string(scheme) + "://" + url_host() + ":" + std::to_string(port) + path;
}

// ---------------------------------------------------------------------------
// TLS settings
// ---------------------------------------------------------------------------

MiaoSpeedTlsConfig MiaoSpeedTlsConfig::from_slave(const config::MiaoSpeedSlave& slave) {
    return {slave.tls,
            slave.mtls,
            slave.skipCertVerify,
            std::string(trim(slave.clientCertFile)),
            std::string(trim(slave.clientKeyFile)),
            std::string(trim(slave.caCertFile))};
}

void MiaoSpeedTlsConfig::validate() const {
    if (mtls && !tls) throw Error::transport("mtls requires tls=true");
    if (!tls) return;
    if (mtls) {
        resolve_file(client_cert_file, "clientCertFile", true);
        resolve_file(client_key_file, "clientKeyFile", false);
    }
    resolve_file(ca_cert_file, "caCertFile", false);
}

namespace {

std::optional<fs::path> home_dir() {
    if (const char* p = std::getenv("USERPROFILE")) return fs::path(p);
    if (const char* p = std::getenv("HOME")) return fs::path(p);
    return std::nullopt;
}

fs::path expand_user(const std::string& path) {
    if (path == "~") {
        if (auto h = home_dir()) return *h;
    } else if (path.starts_with("~/")) {
        if (auto h = home_dir()) return *h / path.substr(2);
    }
    return fs::path(path);
}

}  // namespace

std::optional<fs::path> MiaoSpeedTlsConfig::resolve_file(const std::string& path, std::string_view field_name,
                                                         bool required) {
    if (path.empty()) {
        if (required) throw Error::transport("mtls requires " + std::string(field_name));
        return std::nullopt;
    }
    fs::path resolved = expand_user(path);
    if (!resolved.is_absolute()) {
        std::error_code ec;
        auto cwd = fs::current_path(ec);
        resolved = (ec ? fs::path(".") : cwd) / resolved;
    }
    std::error_code ec;
    if (!fs::is_regular_file(resolved, ec))
        throw Error::transport(std::string(field_name) + " not found: " + resolved.string());
    return resolved;
}

SslParam MiaoSpeedSslContextFactory::create_ssl_param() const {
    const auto& cfg = tls_config;
    cfg.validate();
    if (!cfg.tls) return std::nullopt;
    if (cfg.skip_cert_verify && !cfg.mtls) return std::nullopt;

    const bool local = is_local_address(host);
    std::error_code ec;
    const fs::path bundle = default_tls_ca_data();
    const bool bundle_exists = fs::is_regular_file(bundle, ec);
    SslContextSpec spec;
    if (bundle_exists) spec.ca_files.push_back(bundle);
    spec.use_system_roots = !bundle_exists;
    if (!cfg.mtls && cfg.ca_cert_file.empty()) {
        spec.check_hostname = !local;
        return spec;
    }
    if (auto ca = MiaoSpeedTlsConfig::resolve_file(cfg.ca_cert_file, "caCertFile", false))
        spec.ca_files.push_back(*ca);
    if (cfg.mtls) {
        spec.client_cert_file = MiaoSpeedTlsConfig::resolve_file(cfg.client_cert_file, "clientCertFile", true);
        spec.client_key_file = MiaoSpeedTlsConfig::resolve_file(cfg.client_key_file, "clientKeyFile", false);
    }
    spec.check_hostname = !local && !cfg.skip_cert_verify;
    spec.verify_disabled = cfg.skip_cert_verify;
    return spec;
}

// ---------------------------------------------------------------------------
// OpenSSL client context (build_client_config)
// ---------------------------------------------------------------------------

namespace {

std::string openssl_error() {
    const unsigned long code = ERR_get_error();
    if (code == 0) return "unknown error";
    char buf[256];
    ERR_error_string_n(code, buf, sizeof buf);
    ERR_clear_error();
    return buf;
}

int add_pem_certs(X509_STORE* store, std::string_view pem, const std::string& what) {
    std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())),
                                                 &BIO_free);
    int added = 0;
    while (X509* cert = PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr)) {
        X509_STORE_add_cert(store, cert);  // duplicates are fine
        X509_free(cert);
        ++added;
    }
    const unsigned long err = ERR_peek_last_error();
    if (err != 0 && ERR_GET_REASON(err) != PEM_R_NO_START_LINE)
        throw Error::transport("bad certificate PEM: " + what + ": " + openssl_error());
    ERR_clear_error();
    return added;
}

std::string read_file(const fs::path& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) throw Error::io(path.string(), errno);
    std::string out;
    char buf[8192];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return out;
}

int verify_blocked(int preverify_ok, X509_STORE_CTX* ctx) {
    if (!preverify_ok) return 0;
    X509* cert = X509_STORE_CTX_get_current_cert(ctx);
    unsigned char* der = nullptr;
    const int len = i2d_X509(cert, &der);
    if (len > 0) {
        const bool blocked = is_blocked_ca(std::string_view(reinterpret_cast<const char*>(der), len));
        OPENSSL_free(der);
        if (blocked) {
            X509_STORE_CTX_set_error(ctx, X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY);
            return 0;
        }
    }
    return 1;
}

}  // namespace

// Builds an SSL_CTX (owned by the caller) from the spec.
SSL_CTX* build_client_context(const SslContextSpec& spec) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) throw Error::transport("tls verifier setup failed: " + openssl_error());
    std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> guard(ctx, &SSL_CTX_free);
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    if (spec.verify_disabled) {
        SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);
    } else {
        X509_STORE* store = SSL_CTX_get_cert_store(ctx);
        if (spec.use_system_roots) SSL_CTX_set_default_verify_paths(ctx);
        add_pem_certs(store, KOIPY_CA_DATA, "bundled CA");
        for (const auto& file : spec.ca_files) add_pem_certs(store, read_file(file), file.string());
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, &verify_blocked);
    }
    if (spec.client_cert_file) {
        const std::string pem = read_file(*spec.client_cert_file);
        if (pem.find("-----BEGIN CERTIFICATE-----") != std::string::npos) {
            if (!spec.client_key_file)
                throw Error::transport("mtls requires a separate clientKeyFile for rustls");
            if (SSL_CTX_use_certificate_chain_file(ctx, spec.client_cert_file->c_str()) != 1)
                throw Error::transport("bad client certificate: " + openssl_error());
            if (SSL_CTX_use_PrivateKey_file(ctx, spec.client_key_file->c_str(), SSL_FILETYPE_PEM) != 1)
                throw Error::transport("bad client key: " + openssl_error());
            if (SSL_CTX_check_private_key(ctx) != 1)
                throw Error::transport("client auth setup failed: " + openssl_error());
        }
    }
    return guard.release();
}

// ---------------------------------------------------------------------------
// WebSocket client
// ---------------------------------------------------------------------------

namespace {

struct ParsedUrl {
    bool secure = false;
    std::string host;  // without brackets
    std::string port;
    std::string target;
    std::string host_header;

    // `host:port` as upstream's CONNECT line writes it (IPv6 hosts in brackets).
    std::string host_header_for_connect() const {
        return (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + port;
    }
};

ParsedUrl parse_ws_url(const std::string& url) {
    ParsedUrl out;
    std::string_view rest(url);
    if (rest.starts_with("wss://")) {
        out.secure = true;
        rest.remove_prefix(6);
    } else if (rest.starts_with("ws://")) {
        rest.remove_prefix(5);
    } else {
        throw Error::transport("invalid ws request: URL scheme not supported");
    }
    const auto slash = rest.find('/');
    std::string_view authority = rest.substr(0, slash);
    out.target = slash == std::string_view::npos ? "/" : std::string(rest.substr(slash));
    out.host_header = std::string(authority);
    if (authority.starts_with('[')) {
        const auto close = authority.find(']');
        if (close == std::string_view::npos) throw Error::transport("invalid ws url: invalid IPv6 address");
        out.host = std::string(authority.substr(1, close - 1));
        const auto after = authority.substr(close + 1);
        out.port = after.starts_with(':') ? std::string(after.substr(1)) : "";
    } else {
        const auto colon = authority.rfind(':');
        out.host = std::string(authority.substr(0, colon));
        out.port = colon == std::string_view::npos ? "" : std::string(authority.substr(colon + 1));
    }
    if (out.host.empty()) throw Error::transport("missing host in ws url");
    if (out.port.empty()) out.port = out.secure ? "443" : "80";
    return out;
}

struct ProxyUrl {
    std::string host;
    std::string port;
    std::optional<std::pair<std::string, std::string>> auth;
};

// Only `http://[user:pass@]host[:port]` proxies; the port defaults to 80.
ProxyUrl parse_proxy_url(const std::string& raw) {
    const auto invalid = [] { return Error::transport("invalid HTTP proxy URL"); };
    const std::string proxy(trim(raw));
    const auto scheme_end = proxy.find("://");
    if (scheme_end == std::string::npos || ascii_lower(proxy.substr(0, scheme_end)) != "http") throw invalid();
    std::string_view rest = std::string_view(proxy).substr(scheme_end + 3);
    rest = rest.substr(0, rest.find_first_of("/?#"));
    ProxyUrl out;
    if (const auto at = rest.rfind('@'); at != std::string_view::npos) {
        const auto userinfo = rest.substr(0, at);
        rest = rest.substr(at + 1);
        const auto colon = userinfo.find(':');
        std::string user(userinfo.substr(0, colon));
        std::string pass(colon == std::string_view::npos ? "" : userinfo.substr(colon + 1));
        if (!user.empty()) out.auth = std::make_pair(percent_decode(user), percent_decode(pass));
    }
    std::string_view port;
    bool has_port = false;
    if (rest.starts_with('[')) {
        const auto close = rest.find(']');
        if (close == std::string_view::npos) throw invalid();
        out.host = std::string(rest.substr(1, close - 1));
        if (rest.substr(close + 1).starts_with(':')) {
            port = rest.substr(close + 2);
            has_port = true;
        } else if (close + 1 != rest.size()) {
            throw invalid();
        }
    } else {
        const auto colon = rest.rfind(':');
        out.host = std::string(rest.substr(0, colon));
        if (colon != std::string_view::npos) {
            port = rest.substr(colon + 1);
            has_port = true;
        }
    }
    if (out.host.empty()) throw invalid();
    if (!has_port || port.empty()) {
        out.port = "80";
    } else {
        const auto n = parse_u64(port);
        if (!n || port[0] == '+' || *n > 65535) throw invalid();
        out.port = std::to_string(*n);
    }
    return out;
}

// `{:?}` of a std::time::Duration (whole milliseconds only).
std::string rust_duration_debug(std::chrono::milliseconds d) {
    const auto ms = d.count();
    if (ms % 1000 == 0) return std::to_string(ms / 1000) + "s";
    if (ms < 1000) return std::to_string(ms) + "ms";
    std::string frac = std::to_string(ms % 1000);
    frac.insert(0, 3 - frac.size(), '0');
    while (frac.back() == '0') frac.pop_back();
    return std::to_string(ms / 1000) + "." + frac + "s";
}

template <class Op>
void run_with_deadline(asio::io_context& ioc, std::chrono::milliseconds timeout, Op&& cancel_all, bool& done, const std::atomic<bool>* cancel = nullptr) {
    ioc.restart();
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!done) {
        const auto now = std::chrono::steady_clock::now();
        const bool stopped = cancel && cancel->load();
        if (stopped || now >= deadline) {
            cancel_all();
            ioc.restart();
            ioc.run_for(std::chrono::milliseconds(200));
            // A cancellation callback may have set done during the drain.
            // It did not complete within the budget: report the original timeout.
            done = false;
            if (stopped) throw Error::transport("connection cancelled");
            return;
        }
        ioc.run_one_until(std::min(deadline, now + std::chrono::milliseconds(20)));
        if (ioc.stopped()) ioc.restart();
    }
}

// One failed dial attempt; transient failures are retried once by open().
struct DialFailure {
    Error error;
    bool transient = false;
};

// The I/O failures that upstream retries: timeouts, resets, aborts, broken
// pipes and connections that end early (including a cut WebSocket upgrade).
bool is_transient(const boost::system::error_code& ec) {
    return ec == asio::error::timed_out || ec == asio::error::connection_reset ||
           ec == asio::error::connection_aborted || ec == asio::error::broken_pipe || ec == asio::error::eof ||
           ec == beast::error::timeout || ec == beast::http::error::end_of_stream ||
           ec == beast::http::error::partial_message || ec == asio::ssl::error::stream_truncated;
}

class DialedSocket final : public TaskSocket {
public:
    using Plain = websocket::stream<beast::tcp_stream>;
    using Secure = websocket::stream<asio::ssl::stream<beast::tcp_stream>>;

    DialedSocket() = default;

    void connect(const std::string& url, const SslParam& ssl_param,
                 const std::vector<std::pair<std::string, std::string>>& headers,
                 const std::optional<std::string>& proxy_url, std::chrono::milliseconds timeout, const std::atomic<bool>* cancel) {
        const ParsedUrl u = parse_ws_url(url);
        for (const auto& [name, value] : headers) {
            if (name.empty() || name.find_first_of(" \t\r\n:") != std::string::npos)
                throw Error::transport("invalid header name: invalid HTTP header name");
            if (value.find_first_of("\r\n") != std::string::npos)
                throw Error::transport("invalid header value: failed to parse header value");
        }
        if (parse_u64(u.port).value_or(0) == 0 || parse_u64(u.port).value_or(0) > 65535)
            throw Error::transport("invalid backend port");
        const std::optional<ProxyUrl> proxy =
            proxy_url ? std::optional<ProxyUrl>(parse_proxy_url(*proxy_url)) : std::nullopt;
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        const auto remaining = [&] {
            return std::max(std::chrono::milliseconds(1), std::chrono::duration_cast<std::chrono::milliseconds>(
                                                              deadline - std::chrono::steady_clock::now()));
        };
        // One budget covers every stage; the error names the stage that ran out.
        const auto timed_out = [&](const char* stage) {
            return DialFailure{Error::transport(std::string(stage) + " timed out after " +
                                                rust_duration_debug(timeout) + " (total connection budget)"),
                               true};
        };
        const auto failed = [&](const char* stage, const boost::system::error_code& ec) {
            return DialFailure{Error::transport(std::string(stage) + " failed: " + ec.message()), is_transient(ec)};
        };

        beast::tcp_stream tcp(ioc_);
        const std::string connect_host = proxy ? proxy->host : u.host;
        const std::string connect_port = proxy ? proxy->port : u.port;
        boost::system::error_code ec;
        bool done = false;
        tcp::resolver::results_type endpoints;
        // A per-socket resolver can block its io_context destructor in
        // getaddrinfo even after cancel(). Never give a DNS worker references
        // to the caller, socket, or cancellation flag.
        auto address = asio::ip::make_address(connect_host, ec);
        const auto numeric_port = parse_u64(connect_port);
        if (!ec && numeric_port && *numeric_port > 0 && *numeric_port <= 65535) {
            endpoints = tcp::resolver::results_type::create(
                tcp::endpoint(address, static_cast<unsigned short>(*numeric_port)),
                connect_host, connect_port);
        } else {
            using Answer = std::pair<boost::system::error_code, tcp::resolver::results_type>;
            static asio::thread_pool dns_workers(4);
            auto reply = std::make_shared<std::promise<Answer>>();
            auto future = reply->get_future();
            asio::post(dns_workers, [reply, connect_host, connect_port, deadline] {
                try {
                    if (std::chrono::steady_clock::now() >= deadline) return;
                    asio::io_context context;
                    tcp::resolver resolver(context);
                    boost::system::error_code error;
                    auto result = resolver.resolve(connect_host, connect_port, error);
                    reply->set_value({error, std::move(result)});
                } catch (...) {
                    reply->set_exception(std::current_exception());
                }
            });
            for (;;) {
                const auto now = std::chrono::steady_clock::now();
                if (cancel && cancel->load()) throw Error::transport("connection cancelled");
                if (now >= deadline) throw timed_out("DNS lookup");
                if (future.wait_until(std::min(deadline, now + std::chrono::milliseconds(20))) ==
                    std::future_status::ready) break;
            }
            if (std::chrono::steady_clock::now() >= deadline) throw timed_out("DNS lookup");
            std::tie(ec, endpoints) = future.get();
        }
        if (ec) throw DialFailure{Error::transport("DNS lookup failed: " + ec.message()), false};
        done = false;
        tcp.expires_after(remaining());
        tcp.async_connect(endpoints, [&](auto e, auto) {
            ec = e;
            done = true;
        });
        run_with_deadline(ioc_, remaining(), [&] { tcp.cancel(); }, done, cancel);
        if (!done || ec == beast::error::timeout) throw timed_out("TCP connect");
        if (ec) throw failed("TCP connect", ec);
        tcp.expires_never();

        if (proxy) http_connect_tunnel(tcp, *proxy, u, deadline, timed_out, cancel);

        if (u.secure) {
            const SslContextSpec spec = ssl_param ? *ssl_param : SslContextSpec{false, true, false, {}, {}, {}};
            ssl_ctx_ = std::make_unique<asio::ssl::context>(build_client_context(spec));
            auto ws = std::make_unique<Secure>(std::move(tcp), *ssl_ctx_);
            SSL* ssl = ws->next_layer().native_handle();
            in6_addr probe6{};
            in_addr probe4{};
            const bool is_ip = inet_pton(AF_INET, u.host.c_str(), &probe4) == 1 ||
                               inet_pton(AF_INET6, u.host.c_str(), &probe6) == 1;
            if (!is_ip) SSL_set_tlsext_host_name(ssl, u.host.c_str());
            if (!spec.verify_disabled && spec.check_hostname) {
                if (is_ip)
                    X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), u.host.c_str());
                else
                    SSL_set1_host(ssl, u.host.c_str());
            }
            done = false;
            beast::get_lowest_layer(*ws).expires_after(remaining());
            ws->next_layer().async_handshake(asio::ssl::stream_base::client, [&](auto e) {
                ec = e;
                done = true;
            });
            run_with_deadline(ioc_, remaining(), [&] { beast::get_lowest_layer(*ws).cancel(); }, done, cancel);
            if (!done || ec == beast::error::timeout) throw timed_out("TLS handshake");
            if (ec) throw failed("TLS handshake", ec);
            handshake(*ws, u, headers, remaining(), timed_out, failed, cancel);
            secure_ = std::move(ws);
        } else {
            auto ws = std::make_unique<Plain>(std::move(tcp));
            handshake(*ws, u, headers, remaining(), timed_out, failed, cancel);
            plain_ = std::move(ws);
        }
    }

    bool is_reverse() const override { return false; }

    void send_text(const std::string& text) override {
        send_bounded(text, std::chrono::seconds(30), nullptr);
    }

    void send_bounded(const std::string& text, std::chrono::milliseconds timeout,
                      const std::atomic<bool>* cancel) override {
        if (closed_ || (cancel && cancel->load()) || timeout.count() <= 0)
            throw Error::transport("send request failed: closed, cancelled or expired");
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        with_stream([&](auto& ws) {
            boost::system::error_code ec;
            bool done = false;
            ws.text(true);
            ws.async_write(asio::buffer(text), [&](auto error, std::size_t) {
                ec = error;
                done = true;
            });
            ioc_.restart();
            while (!done && !(cancel && cancel->load())) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) break;
                ioc_.run_one_until(std::min(deadline, now + std::chrono::milliseconds(20)));
            }
            const bool stopped = cancel && cancel->load();
            if (!done || stopped || std::chrono::steady_clock::now() >= deadline) {
                // The buffer and completion references must outlive the write.
                closed_ = true;
                beast::get_lowest_layer(ws).close();
                ioc_.restart();
                while (!done && ioc_.run_one()) {}
                throw Error::transport(stopped ? "send request failed: cancelled" : "send request failed: timed out");
            }
            if (ec) throw Error::transport("send request failed: " + ec.message());
        });
    }

    SocketFrame recv(std::optional<std::chrono::milliseconds> timeout, const std::atomic<bool>* cancel) override {
        if (closed_) return SocketFrame::of(SocketFrame::Kind::Closed);
        SocketFrame result;
        with_stream([&](auto& ws) {
            beast::flat_buffer buffer;
            boost::system::error_code ec;
            bool done = false;
            const auto deadline = timeout ? std::chrono::steady_clock::now() + *timeout
                                          : std::chrono::steady_clock::time_point::max();
            bool expired = false;
            ws.async_read(buffer, [&](auto e, std::size_t) {
                expired = std::chrono::steady_clock::now() >= deadline;
                ec = e;
                done = true;
            });
            ioc_.restart();
            while (!done) {
                if (cancel && cancel->load()) {
                    result = SocketFrame::of(SocketFrame::Kind::Cancelled);
                    break;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    result = SocketFrame::of(SocketFrame::Kind::Timeout);
                    break;
                }
                ioc_.run_one_until(std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(20)));
                if (ioc_.stopped()) ioc_.restart();
            }
            if (!done || expired || (cancel && cancel->load())) {
                result = SocketFrame::of(cancel && cancel->load() ? SocketFrame::Kind::Cancelled : SocketFrame::Kind::Timeout);
                beast::get_lowest_layer(ws).close();
                ioc_.restart();
                while (!done && ioc_.run_one()) {}
                closed_ = true;
                return;
            }
            if (ec) {
                closed_ = true;
                result = SocketFrame::of(SocketFrame::Kind::Closed);
                return;
            }
            if (ws.got_text())
                result = SocketFrame::make_text(beast::buffers_to_string(buffer.data()));
            else
                result = SocketFrame::of(SocketFrame::Kind::Binary);
        });
        return result;
    }

    void finish_clean() override { close(); }
    void abort() override { close(); }

private:
    template <class WS, class TimedOut, class Failed>
    void handshake(WS& ws, const ParsedUrl& u, const std::vector<std::pair<std::string, std::string>>& headers,
                   std::chrono::milliseconds timeout, TimedOut&& timed_out, Failed&& failed, const std::atomic<bool>* cancel) {
        ws.set_option(websocket::stream_base::decorator([headers](websocket::request_type& req) {
            for (const auto& [name, value] : headers) req.set(name, value);
        }));
        beast::get_lowest_layer(ws).expires_after(timeout);
        boost::system::error_code ec;
        bool done = false;
        ws.async_handshake(u.host_header, u.target, [&](auto e) {
            ec = e;
            done = true;
        });
        run_with_deadline(ioc_, timeout, [&] { beast::get_lowest_layer(ws).cancel(); }, done, cancel);
        if (!done || ec == beast::error::timeout) throw timed_out("WebSocket handshake");
        if (ec) throw failed("WebSocket handshake", ec);
        beast::get_lowest_layer(ws).expires_never();
    }

    // HTTP CONNECT through `proxy`; any 2xx status opens the tunnel.
    template <class TimedOut>
    void http_connect_tunnel(beast::tcp_stream& tcp, const ProxyUrl& proxy, const ParsedUrl& u,
                             std::chrono::steady_clock::time_point deadline, TimedOut&& timed_out, const std::atomic<bool>* cancel) {
        const auto remaining = [&] {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) throw timed_out("HTTP CONNECT");
            return std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
        };
        const auto fail = [](const std::string& why, bool transient) {
            return DialFailure{Error::transport("HTTP CONNECT failed: " + why), transient};
        };
        std::string request = "CONNECT " + u.host_header_for_connect() + " HTTP/1.1\r\nHost: " +
                              u.host_header_for_connect() + "\r\n";
        if (proxy.auth)
            request += "Proxy-Authorization: Basic " + base64_encode(proxy.auth->first + ":" + proxy.auth->second) +
                       "\r\n";
        request += "\r\n";
        boost::system::error_code ec;
        bool done = false;
        const auto write_budget = remaining();
        tcp.expires_at(deadline);
        asio::async_write(tcp, asio::buffer(request), [&](auto e, std::size_t) {
            ec = e;
            done = true;
        });
        run_with_deadline(ioc_, write_budget, [&] { tcp.cancel(); }, done, cancel);
        if (!done || ec == beast::error::timeout) throw timed_out("HTTP CONNECT");
        if (ec) throw fail(ec.message(), is_transient(ec));
        std::string response;
        std::array<char, 1024> buf{};
        // Read only up to the blank line so the tunnel's first bytes stay unread.
        while (!response.ends_with("\r\n\r\n")) {
            if (response.size() >= 16384) throw fail("proxy headers too large", false);
            std::size_t got = 0;
            done = false;
            const auto read_budget = remaining();
            tcp.socket().async_receive(asio::buffer(buf), asio::socket_base::message_peek, [&](auto e, std::size_t n) {
                ec = e;
                got = n;
                done = true;
            });
            run_with_deadline(ioc_, read_budget, [&] { tcp.cancel(); }, done, cancel);
            if (!done) throw timed_out("HTTP CONNECT");
            if (ec == asio::error::eof || (!ec && got == 0)) throw fail("proxy closed connection", true);
            if (ec) throw fail(ec.message(), is_transient(ec));
            // Consume up to and including the end of the headers, never past it.
            std::string_view peeked(buf.data(), got);
            std::size_t take = got;
            const std::string joined = response + std::string(peeked);
            if (auto end = joined.find("\r\n\r\n"); end != std::string::npos) take = end + 4 - response.size();
            std::size_t read = 0;
            while (read < take) {
                read += tcp.socket().receive(asio::buffer(buf.data() + read, take - read), 0, ec);
                if (ec) throw fail(ec.message(), is_transient(ec));
            }
            response.append(peeked.substr(0, take));
        }
        tcp.expires_never();
        const std::string line = response.substr(0, response.find("\r\n"));
        const auto fields = split_whitespace(line);
        if (fields.empty() || (fields[0] != "HTTP/1.0" && fields[0] != "HTTP/1.1"))
            throw fail("invalid proxy response", false);
        const auto status = fields.size() > 1 ? parse_u64(fields[1]) : std::nullopt;
        if (!status || fields[1][0] == '+' || *status > 65535) throw fail("invalid proxy status", false);
        if (*status < 200 || *status > 299) throw fail("proxy returned HTTP " + std::to_string(*status), false);
    }

    template <class F>
    void with_stream(F&& f) {
        if (secure_)
            f(*secure_);
        else if (plain_)
            f(*plain_);
        else
            throw Error::transport("send request failed: not connected");
    }

    void close() {
        if (closed_ || (!plain_ && !secure_)) return;
        closed_ = true;
        with_stream([&](auto& ws) {
            beast::get_lowest_layer(ws).expires_after(std::chrono::seconds(2));
            bool done = false;
            ws.async_close(websocket::close_reason(websocket::close_code::going_away,
                                                   "(EOF)The connection is closed by the peer."),
                           [&](auto) { done = true; });
            run_with_deadline(ioc_, std::chrono::seconds(2), [&] { beast::get_lowest_layer(ws).cancel(); }, done);
        });
    }

    asio::io_context ioc_;
    std::unique_ptr<asio::ssl::context> ssl_ctx_;
    std::unique_ptr<Plain> plain_;
    std::unique_ptr<Secure> secure_;
    bool closed_ = false;
};

ReverseOpener g_reverse_opener = nullptr;
std::mutex g_reverse_mutex;

}  // namespace

std::unique_ptr<TaskSocket> dial_ws(const std::string& url, const SslParam& ssl_param,
                                    const std::vector<std::pair<std::string, std::string>>& headers,
                                    const std::optional<std::string>& proxy_url, std::chrono::milliseconds timeout,
                                    bool retry, const std::atomic<bool>* cancel) {
    for (int attempt = 1;; ++attempt) {
        // Each attempt gets the whole budget, as upstream gives each attempt its own deadline.
        if (cancel && cancel->load()) throw Error::transport("connection cancelled");
        auto socket = std::make_unique<DialedSocket>();
        try {
            socket->connect(url, ssl_param, headers, proxy_url, timeout, cancel);
            return socket;
        } catch (DialFailure& failure) {
            if (!(retry && attempt == 1 && failure.transient)) throw std::move(failure.error);
            thread_local std::mt19937 rng{std::random_device{}()};
            const int delay_ms = std::uniform_int_distribution<int>(300, 800)(rng);
            log::warn(std::string("Retrying backend connection after ") + std::to_string(delay_ms) +
                      " ms: " + failure.error.what());
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
            while (std::chrono::steady_clock::now() < until) {
                if (cancel && cancel->load()) throw Error::transport("connection cancelled");
                std::this_thread::sleep_until(std::min(until, std::chrono::steady_clock::now() + std::chrono::milliseconds(20)));
            }
        }
    }
}

void set_reverse_opener(ReverseOpener opener) {
    std::lock_guard lock(g_reverse_mutex);
    g_reverse_opener = opener;
}

// ---------------------------------------------------------------------------
// Transports
// ---------------------------------------------------------------------------

MiaoSpeedWsTransport MiaoSpeedWsTransport::from_slave(const config::MiaoSpeedSlave& slave) {
    MiaoSpeedWsTransport t;
    // The backend's own proxy wins over KOIPY_HTTP_PROXY; blank values count as unset.
    if (slave.proxy && !trim(*slave.proxy).empty()) {
        t.proxy = std::string(trim(*slave.proxy));
    } else if (const char* env = std::getenv("KOIPY_HTTP_PROXY"); env && !trim(env).empty()) {
        t.proxy = std::string(env);
    }
    t.endpoint = MiaoSpeedEndpoint::from_slave(slave);
    t.tls_config = MiaoSpeedTlsConfig::from_slave(slave);
    const MiaoSpeedSslContextFactory factory{t.tls_config, t.endpoint.host};
    t.ws_scheme = std::string(factory.scheme());
    t.ssl_param = factory.create_ssl_param();
    return t;
}

MiaoSpeedReverseTransport MiaoSpeedReverseTransport::from_slave(const config::MiaoSpeedSlave& slave) {
    return {slave.transport_key(), slave.reverseTLS, std::nullopt, slave.reverseTLS ? "wss" : "ws"};
}

MiaoSpeedTlsConfig MiaoSpeedReverseTransport::tls_config() const {
    MiaoSpeedTlsConfig cfg;
    cfg.tls = reverse_tls;
    return cfg;
}

std::string MiaoSpeedTransport::ws_scheme() const {
    return std::visit([](const auto& t) { return t.ws_scheme; }, inner_);
}
const SslParam& MiaoSpeedTransport::ssl_param() const {
    return std::visit([](const auto& t) -> const SslParam& { return t.ssl_param; }, inner_);
}
std::string MiaoSpeedTransport::host() const {
    return std::visit([](const auto& t) { return std::string(t.host()); }, inner_);
}
std::int64_t MiaoSpeedTransport::port() const {
    return std::visit([](const auto& t) { return t.port(); }, inner_);
}
std::string MiaoSpeedTransport::path() const {
    return std::visit([](const auto& t) { return std::string(t.path()); }, inner_);
}
std::string MiaoSpeedTransport::url() const {
    return std::visit([](const auto& t) { return t.url(); }, inner_);
}

std::unique_ptr<TaskSocket> MiaoSpeedTransport::open(const std::vector<std::pair<std::string, std::string>>& headers,
                                                     std::chrono::milliseconds timeout, bool retry, const std::atomic<bool>* cancel) const {
    if (const auto* t = ws()) return dial_ws(t->url(), t->ssl_param, headers, t->proxy, timeout, retry, cancel);
    ReverseOpener opener;
    {
        std::lock_guard lock(g_reverse_mutex);
        opener = g_reverse_opener;
    }
    if (!opener) throw Error::transport("reverse pool is not running");
    return opener(reverse()->slave_id, timeout, cancel);
}

MiaoSpeedTransport create_miaospeed_transport(const config::MiaoSpeedSlave& slave) {
    if (slave.is_reverse()) return MiaoSpeedTransport(MiaoSpeedReverseTransport::from_slave(slave));
    return MiaoSpeedTransport(MiaoSpeedWsTransport::from_slave(slave));
}

}  // namespace koipy::miaospeed
