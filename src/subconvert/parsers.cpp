// Port of utils/src/subconvet/parsers.rs.
#include "koipy/subconvert/parsers.hpp"

#include <utility>
#include <algorithm>
#include <functional>
#include <optional>

#include <arpa/inet.h>

#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/yaml_dump.hpp"

namespace koipy::subconvert {

const std::vector<std::string> SUPPORTED_PROXY_TYPES = {
    "anytls", "http", "hysteria", "hysteria2", "miu", "mieru", "ss", "ssr",
    "socks5", "trojan", "tuic", "vless", "vmess", "wireguard", "x365",
};

namespace {

using Opt = std::optional<std::string>;
using Port = std::optional<std::uint16_t>;

[[noreturn]] void invalid(const std::string& msg) { throw ParseError(ParseError::Kind::Invalid, msg); }
[[noreturn]] void not_matched(const std::string& msg) { throw ParseError(ParseError::Kind::NotMatched, msg); }

const Value* first_truthy(std::initializer_list<const Value*> candidates) {
    for (const Value* v : candidates) {
        if (v && truthy(*v)) return v;
    }
    return nullptr;
}

std::string as_py_str(const Value& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    if (value.is_number()) return number_to_string(value);
    if (value.is_null()) return "None";
    std::string s = yaml_dump(value);
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

Opt query_str(const Value& query, std::string_view key) {
    const Value* v = get(query, key);
    if (v && v->is_string()) return v->get<std::string>();
    return std::nullopt;
}

Opt query_first(const Value& query, std::initializer_list<std::string_view> keys) {
    for (auto key : keys) {
        const Value* v = get(query, key);
        if (v && truthy(*v)) return as_py_str(*v);
    }
    return std::nullopt;
}

Value& ensure_map(Proxy& proxy, const std::string& key) {
    Value& entry = proxy[key];
    if (!entry.is_object()) entry = Value::object();
    return entry;
}

Value opt_value(const Opt& v) { return v ? Value(*v) : Value(nullptr); }

void set_port(Proxy& proxy, Port port) {
    proxy["port"] = port ? Value(static_cast<std::int64_t>(*port)) : Value(nullptr);
}

Port port_cast(std::optional<std::int64_t> p) {
    if (!p) return std::nullopt;
    return static_cast<std::uint16_t>(static_cast<std::uint64_t>(*p) & 0xFFFF);
}

Value split_list(std::string_view raw) {
    Value out = Value::array();
    for (const auto& part : split(raw, ",")) {
        std::string_view t = trim(part);
        if (!t.empty()) out.push_back(std::string(t));
    }
    return out;
}

std::optional<std::uint32_t> parse_u32(std::string_view text) {
    auto v = parse_u64(text);
    if (!v || *v > 0xFFFFFFFFull) return std::nullopt;
    return static_cast<std::uint32_t>(*v);
}

std::optional<std::uint16_t> parse_u16(std::string_view text) {
    auto v = parse_u64(text);
    if (!v || *v > 0xFFFF) return std::nullopt;
    return static_cast<std::uint16_t>(*v);
}

bool ieq(std::string_view a, std::string_view b) { return ascii_lower(a) == ascii_lower(b); }

std::vector<std::string> split_any(std::string_view text, std::string_view seps) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        std::size_t idx = text.find_first_of(seps, start);
        out.emplace_back(text.substr(start, idx == std::string_view::npos ? std::string_view::npos : idx - start));
        if (idx == std::string_view::npos) break;
        start = idx + 1;
    }
    return out;
}

void apply_ech(Value& proxy, std::string_view ech) {
    if (trim(ech).empty()) return;
    Value& opts = ensure_map(proxy, "ech-opts");
    opts["enable"] = true;
    if (ech.find("://") == std::string_view::npos) {
        opts["config"] = std::string(ech);
    } else if (auto plus = ech.find('+'); plus != std::string_view::npos) {
        opts["query-server-name"] = std::string(ech.substr(0, plus));
    }
}

// ---------------------------------------------------------------- xhttp (parsers/xhttp.rs)

namespace xhttp {

// serde_json's `value[key]` on a non-object (or a missing key) is null.
const Value& at(const Value& v, std::string_view key) {
    static const Value null_value;
    if (!v.is_object()) return null_value;
    const Value* found = get(v, key);
    return found ? *found : null_value;
}

bool is_true(const Value& v) { return v.is_boolean() && v.get<bool>(); }

void strings(Value& out, const Value& input, std::initializer_list<std::pair<const char*, const char*>> keys) {
    for (const auto& [from, to] : keys) {
        const Value& v = at(input, from);
        if (v.is_string() && !trim(v.get_ref<const std::string&>()).empty()) out[to] = v;
    }
}

std::optional<std::int64_t> integer(const Value& v) {
    if (v.is_number_integer()) {
        if (v.is_number_unsigned() && v.get<std::uint64_t>() > static_cast<std::uint64_t>(INT64_MAX)) return std::nullopt;
        return v.get<std::int64_t>();
    }
    if (v.is_string()) return parse_i64(trim(v.get_ref<const std::string&>()));
    return std::nullopt;
}

std::optional<Value> range(const Value& v, std::uint64_t min, bool as_text) {
    constexpr std::uint64_t MAX = 9007199254740991ull;
    auto parse = [&](std::string_view s) -> std::optional<std::uint64_t> {
        auto n = parse_u64(trim(s));
        if (!n || *n < min || *n > MAX) return std::nullopt;
        return n;
    };
    std::uint64_t n = 0;
    if (v.is_string()) {
        const auto& s = v.get_ref<const std::string&>();
        if (auto dash = s.find('-'); dash != std::string::npos) {
            auto a = parse(std::string_view(s).substr(0, dash));
            auto b = parse(std::string_view(s).substr(dash + 1));
            if (!a || !b || *a > *b) return std::nullopt;
            if (*a != *b) return Value(std::to_string(*a) + "-" + std::to_string(*b));
            n = *a;
        } else {
            auto a = parse(s);
            if (!a) return std::nullopt;
            n = *a;
        }
    } else if (v.is_number_unsigned() || (v.is_number_integer() && v.get<std::int64_t>() >= 0)) {
        n = v.get<std::uint64_t>();
        if (n < min || n > MAX) return std::nullopt;
    } else {
        return std::nullopt;
    }
    if (as_text) return Value(std::to_string(n));
    return Value(static_cast<std::int64_t>(n));
}

void fields(Value& out, const Value& extra) {
    if (!extra.is_object()) return;
    const Value& headers_in = at(extra, "headers");
    if (headers_in.is_object()) {
        for (auto it = headers_in.begin(); it != headers_in.end(); ++it) {
            if (!it.value().is_string()) continue;
            Value& headers = ensure_map(out, "headers");
            if (ieq(it.key(), "host")) {
                if (!headers.contains("Host")) headers["Host"] = it.value();
            } else {
                headers[it.key()] = it.value();
            }
        }
    }
    strings(out, extra,
            {
                {"xPaddingKey", "x-padding-key"},
                {"xPaddingHeader", "x-padding-header"},
                {"xPaddingPlacement", "x-padding-placement"},
                {"xPaddingMethod", "x-padding-method"},
                {"uplinkHTTPMethod", "uplink-http-method"},
                {"sessionPlacement", "session-placement"},
                {"sessionIDPlacement", "session-placement"},
                {"sessionKey", "session-key"},
                {"sessionIDKey", "session-key"},
                {"sessionIDTable", "session-table"},
                {"seqPlacement", "seq-placement"},
                {"seqKey", "seq-key"},
                {"uplinkDataPlacement", "uplink-data-placement"},
                {"uplinkDataKey", "uplink-data-key"},
            });
    for (const auto& [from, to] : {std::pair{"noGRPCHeader", "no-grpc-header"},
                                   std::pair{"xPaddingObfsMode", "x-padding-obfs-mode"}}) {
        if (is_true(at(extra, from))) out[to] = true;
    }
    struct RangeKey {
        const char* from;
        const char* to;
        std::uint64_t min;
        bool text;
    };
    for (const RangeKey& k : {RangeKey{"xPaddingBytes", "x-padding-bytes", 1, true},
                              RangeKey{"sessionIDLength", "session-length", 1, true},
                              RangeKey{"uplinkChunkSize", "uplink-chunk-size", 0, false},
                              RangeKey{"scMaxEachPostBytes", "sc-max-each-post-bytes", 1, false},
                              RangeKey{"scMinPostsIntervalMs", "sc-min-posts-interval-ms", 0, false}}) {
        if (auto v = range(at(extra, k.from), k.min, k.text)) out[k.to] = *v;
    }
    if (auto n = integer(at(extra, "maxReceiveBufferPerStream")); n && *n >= 0 && *n <= 2147483647) {
        out["max-receive-buffer-per-stream"] = *n;
    }
    const Value& xmux = at(extra, "xmux");
    if (xmux.is_object()) {
        Value reuse = Value::object();
        for (const auto& [from, to] : {std::pair{"maxConnections", "max-connections"},
                                       std::pair{"maxConcurrency", "max-concurrency"},
                                       std::pair{"cMaxReuseTimes", "c-max-reuse-times"},
                                       std::pair{"hMaxRequestTimes", "h-max-request-times"},
                                       std::pair{"hMaxReusableSecs", "h-max-reusable-secs"}}) {
            if (auto v = range(at(xmux, from), 0, true)) reuse[to] = *v;
        }
        if (auto n = integer(at(xmux, "hKeepAlivePeriod"))) reuse["h-keep-alive-period"] = *n;
        if (!reuse.empty()) out["reuse-settings"] = std::move(reuse);
    }
}

bool security_is(const Value& input, std::initializer_list<std::string_view> names) {
    const Value& v = at(input, "security");
    if (!v.is_string()) return false;
    for (auto n : names) {
        if (ieq(v.get_ref<const std::string&>(), n)) return true;
    }
    return false;
}

std::optional<Value> download(const Value& input) {
    Value out = Value::object();
    if (const Value& net = at(input, "network");
        net.is_string() && (ieq(net.get_ref<const std::string&>(), "xhttp") ||
                            ieq(net.get_ref<const std::string&>(), "splithttp"))) {
        out["network"] = "xhttp";
    }
    strings(out, input, {{"address", "server"}});
    if (auto port = integer(at(input, "port")); port && *port >= 1 && *port <= 65535) out["port"] = *port;
    if (security_is(input, {"tls", "reality"})) out["tls"] = true;
    const Value& tls = at(input, "tlsSettings");
    const Value& reality = at(input, "realitySettings");
    for (const Value* source : {&tls, &reality}) {
        strings(out, *source, {{"serverName", "servername"}, {"fingerprint", "client-fingerprint"}});
    }
    if (const Value& alpn = at(tls, "alpn"); alpn.is_array() && !alpn.empty()) {
        bool all = true;
        for (const auto& item : alpn) {
            if (!item.is_string() || item.get_ref<const std::string&>().empty()) all = false;
        }
        if (all) out["alpn"] = alpn;
    }
    if (is_true(at(tls, "allowInsecure"))) out["skip-cert-verify"] = true;
    if (const Value& ech = at(tls, "echConfigList"); ech.is_string()) apply_ech(out, ech.get_ref<const std::string&>());
    if (security_is(input, {"reality"})) {
        const Value& key = at(reality, "publicKey");
        if (!key.is_string() || trim(key.get_ref<const std::string&>()).empty()) return std::nullopt;
    }
    if (reality.is_object()) {
        Value opts = Value::object();
        strings(opts, reality, {{"publicKey", "public-key"}, {"shortId", "short-id"}});
        if (!opts.empty()) out["reality-opts"] = std::move(opts);
    }
    const Value& settings = at(input, "xhttpSettings");
    strings(out, settings, {{"path", "path"}, {"host", "host"}, {"mode", "mode"}});
    fields(out, settings);
    fields(out, at(settings, "extra"));
    return out;
}

void apply(Proxy& proxy, const Value& query) {
    Value& opts = ensure_map(proxy, "xhttp-opts");
    for (const char* key : {"path", "host", "mode"}) {
        if (auto s = query_str(query, key)) opts[key] = *s;
    }
    auto raw = query_str(query, "extra");
    if (!raw) return;
    Value extra;
    try {
        extra = Value::parse(*raw);
    } catch (const std::exception&) {
        return;
    }
    fields(opts, extra);
    const Value& settings = at(extra, "downloadSettings");
    if (settings.is_object()) {
        auto down = download(settings);
        if (!down) invalid("missing XHTTP download REALITY public key");
        if (!down->empty()) opts["download-settings"] = std::move(*down);
    }
}

}  // namespace xhttp

// ---------------------------------------------------------------- transport / tls / reality

void set_transport(Proxy& proxy, const Value& query, const Opt& network) {
    Opt raw = network ? network : query_first(query, {"type", "network", "net"});
    if (!raw) return;
    std::string net = *raw == "splithttp" ? std::string("xhttp") : *raw;
    if (net.empty() || net == "tcp" || net == "none") return;
    if (net == "httpupgrade") {
        proxy["network"] = "ws";
        ensure_map(proxy, "ws-opts")["v2ray-http-upgrade"] = true;
    } else {
        proxy["network"] = net;
    }
    auto decoded = [&](std::initializer_list<std::string_view> keys) {
        return query_first(query, keys).value_or("");
    };
    if (net == "xhttp") {
        xhttp::apply(proxy, query);
    } else if (net == "ws" || net == "httpupgrade") {
        Value& opts = ensure_map(proxy, "ws-opts");
        std::string path = decoded({"path", "wspath", "ws-path"});
        std::string host = decoded({"host", "wsHost", "ws-host"});
        if (auto q = path.find('?'); q != std::string::npos) {
            std::string base = path.substr(0, q);
            std::vector<std::string> keep;
            for (const auto& param : split(std::string_view(path).substr(q + 1), "&")) {
                std::optional<std::uint32_t> size;
                if (param.rfind("ed=", 0) == 0) size = parse_u32(std::string_view(param).substr(3));
                if (size) {
                    opts["max-early-data"] = static_cast<std::int64_t>(*size);
                    opts["early-data-header-name"] = "Sec-WebSocket-Protocol";
                } else {
                    keep.push_back(param);
                }
            }
            if (opts.contains("max-early-data")) path = keep.empty() ? base : base + "?" + join(keep, "&");
        }
        if (!path.empty()) opts["path"] = path;
        if (!host.empty()) ensure_map(opts, "headers")["Host"] = host;
    } else if (net == "grpc") {
        Value& opts = ensure_map(proxy, "grpc-opts");
        std::string service_name = decoded({"serviceName", "service-name"});
        if (!service_name.empty()) opts["grpc-service-name"] = service_name;
        if (auto authority = query_str(query, "authority")) opts["grpc-authority"] = *authority;
    } else if (net == "h2" || net == "http") {
        Value& opts = ensure_map(proxy, "h2-opts");
        std::string path = decoded({"path", "wspath", "ws-path"});
        std::string host = decoded({"host", "wsHost", "ws-host"});
        if (!path.empty()) opts["path"] = path;
        if (!host.empty()) opts["host"] = split_list(host);
    }
}

void apply_cert(Proxy& proxy, const Value& query) {
    if (auto vcn = query_first(query, {"vcn", "name-cert-verify"})) {
        for (const auto& part : split(*vcn, ",")) {
            std::string_view t = trim(part);
            if (!t.empty()) {
                proxy["name-cert-verify"] = std::string(t);
                break;
            }
        }
    }
    if (auto ech = query_str(query, "ech")) apply_ech(proxy, *ech);
    if (auto fp = query_str(query, "pcs")) proxy["tls-fingerprint"] = *fp;
}

void apply_flags(Proxy& proxy, const Value& query) {
    for (const char* key : {"udp", "tfo"}) {
        if (auto value = query_str(query, key)) proxy[key] = value->empty() || to_bool(*value);
    }
}

void apply_tls(Proxy& proxy, const Value& query, const Opt& security) {
    apply_cert(proxy, query);
    Opt sec = security ? security : query_first(query, {"security", "tls"});
    bool tls_query = false;
    if (const Value* tls = get(query, "tls")) tls_query = value_to_bool(*tls);
    if ((sec && (ieq(*sec, "tls") || ieq(*sec, "reality"))) || tls_query) proxy["tls"] = true;
    if (auto sni = query_first(query, {"sni", "peer", "servername"})) {
        std::string decoded = unquote(*sni);
        proxy["servername"] = decoded;
        proxy["sni"] = decoded;
    }
    if (auto fp = query_first(query, {"fp", "client-fingerprint", "fingerprint"})) proxy["client-fingerprint"] = *fp;
    if (auto alpn = query_first(query, {"alpn"})) {
        Value parts = Value::array();
        for (const auto& part : split(unquote(*alpn), ",")) {
            if (!part.empty()) parts.push_back(part);
        }
        proxy["alpn"] = std::move(parts);
    }
    if (const Value* insecure =
            first_truthy({get(query, "allowInsecure"), get(query, "insecure"), get(query, "skip-cert-verify")});
        insecure && value_to_bool(*insecure)) {
        proxy["skip-cert-verify"] = true;
    }
}

void apply_reality(Proxy& proxy, const Value& query) {
    Value opts = Value::object();
    if (query.contains("pbk")) {
        if (const Value* v = get(query, "support-x25519mlkem768");
            v && (value_to_bool(*v) || (v->is_string() && ieq(v->get_ref<const std::string&>(), "t")))) {
            opts["support-x25519mlkem768"] = true;
        }
    }
    if (auto pbk = query_str(query, "pbk")) opts["public-key"] = *pbk;
    if (auto sid = query_str(query, "sid")) opts["short-id"] = *sid;
    if (auto spx = query_str(query, "spx")) opts["spider-x"] = unquote(*spx);
    if (!opts.empty()) proxy["reality-opts"] = opts;
}

void apply_ss_plugin(Proxy& proxy, const Opt& plugin_raw) {
    if (!plugin_raw || plugin_raw->empty()) return;
    std::vector<std::string> parts;
    for (const auto& part : split(*plugin_raw, ";")) {
        if (!part.empty()) parts.push_back(unquote(part));
    }
    if (parts.empty()) return;
    const std::string& plugin_name = parts[0];
    Value params = Value::object();
    for (std::size_t i = 1; i < parts.size(); ++i) {
        auto eq = parts[i].find('=');
        if (eq != std::string::npos) {
            params[parts[i].substr(0, eq)] = parts[i].substr(eq + 1);
        } else {
            params[parts[i]] = true;
        }
    }
    if (plugin_name == "obfs-local" || plugin_name == "simple-obfs" || plugin_name == "obfs") {
        proxy["plugin"] = "obfs";
        Value opts = Value::object();
        opts["mode"] = opt_value(query_first(params, {"obfs", "mode"}));
        opts["host"] = opt_value(query_first(params, {"obfs-host", "host"}));
        proxy["plugin-opts"] = opts;
    } else if (plugin_name == "v2ray-plugin") {
        proxy["plugin"] = "v2ray-plugin";
        Value opts = Value::object();
        Opt mode = query_first(params, {"mode"});
        Opt host = query_first(params, {"host", "obfs-host"});
        Opt path = query_first(params, {"path"});
        const Value* tls = get(params, "tls");
        opts["mode"] = mode.value_or("websocket");
        opts["host"] = opt_value(host);
        opts["path"] = opt_value(path);
        opts["tls"] = tls != nullptr && value_to_bool(*tls);
        proxy["plugin-opts"] = opts;
    }
}

std::string strip_scheme(std::string_view line, std::string_view prefix) {
    if (line.substr(0, prefix.size()) == prefix) return std::string(line.substr(prefix.size()));
    return std::string(line);
}

Proxy parse_ss_uri(std::string_view line) {
    std::string body = strip_scheme(line, "ss://");
    auto [raw, fragment] = split_fragment(body);
    std::string content = raw, query_raw;
    if (auto q = raw.find('?'); q != std::string::npos) {
        content = raw.substr(0, q);
        query_raw = raw.substr(q + 1);
    }
    Value query = parse_query(query_raw);
    std::string userinfo, host_port;
    if (content.find('@') != std::string::npos) {
        auto [ui, hp] = split_userinfo_hostport(content);
        std::string decoded = unquote(ui);
        userinfo = decoded.find(':') != std::string::npos ? decoded : b64decode_component(decoded);
        host_port = hp;
    } else {
        std::string decoded = b64decode_component(content);
        auto [ui, hp] = split_userinfo_hostport(decoded);
        userinfo = ui;
        host_port = hp;
    }
    auto colon = userinfo.find(':');
    if (colon == std::string::npos) invalid("invalid ss userinfo");
    std::string cipher = userinfo.substr(0, colon);
    std::string password = userinfo.substr(colon + 1);
    std::string_view hp = host_port;
    while (!hp.empty() && hp.back() == '/') hp.remove_suffix(1);
    auto [server, port] = split_host_port(hp, std::nullopt);
    Proxy proxy = Value::object();
    proxy["name"] = name(fragment, "ss", server, port);
    proxy["type"] = "ss";
    proxy["server"] = server;
    set_port(proxy, port);
    proxy["cipher"] = cipher;
    proxy["password"] = password;
    apply_ss_plugin(proxy, query_str(query, "plugin"));
    apply_flags(proxy, query);
    if (query.contains("security") || query.contains("type")) {
        apply_tls(proxy, query, std::nullopt);
        apply_reality(proxy, query);
        set_transport(proxy, query, std::nullopt);
    }
    return proxy;
}

Proxy parse_ssr_uri(std::string_view line) {
    std::string decoded = b64decode_component(strip_scheme(line, "ssr://"));
    std::string main = decoded, query_raw;
    if (auto idx = decoded.find("/?"); idx != std::string::npos) {
        main = decoded.substr(0, idx);
        query_raw = decoded.substr(idx + 2);
    }
    std::vector<std::string> parts = split(main, ":");
    if (parts.size() < 6) invalid("invalid ssr uri");
    Value query = parse_query(query_raw);
    std::string password = b64decode_component(parts[5]);
    auto b64_param = [&](std::string_view key) {
        auto v = query_str(query, key);
        return v && !v->empty() ? b64decode_component(*v) : std::string();
    };
    std::string remarks = b64_param("remarks");
    auto port = int_or_none(Value(parts[1]));
    Proxy proxy = Value::object();
    proxy["name"] = remarks.empty() ? default_name("ssr", parts[0], port_cast(port)) : remarks;
    proxy["type"] = "ssr";
    proxy["server"] = parts[0];
    proxy["port"] = port ? Value(*port) : Value(nullptr);
    proxy["cipher"] = parts[3];
    proxy["password"] = password;
    proxy["protocol"] = parts[2];
    proxy["obfs"] = parts[4];
    proxy["protocol-param"] = b64_param("protoparam");
    proxy["obfs-param"] = b64_param("obfsparam");
    return proxy;
}

std::optional<std::int64_t> json_int(const Value& v) {
    if (v.is_number()) return number_as_i64(v);
    if (v.is_string()) return parse_i64(trim(v.get_ref<const std::string&>()));
    return std::nullopt;
}

Proxy parse_vmess_uri(std::string_view line) {
    std::string body = b64decode_component(strip_scheme(line, "vmess://"));
    Value data;
    try {
        data = Value::parse(body);
    } catch (const std::exception& e) {
        invalid(std::string("invalid vmess json: ") + e.what());
    }
    if (!data.is_object()) invalid("vmess payload is not an object");
    auto pick = [&](std::initializer_list<std::string_view> keys) -> std::optional<Value> {
        for (auto key : keys) {
            const Value* v = get(data, key);
            if (v && truthy(*v)) return *v;
        }
        return std::nullopt;
    };
    auto pick_str = [&](std::initializer_list<std::string_view> keys) -> Opt {
        auto v = pick(keys);
        if (!v) return std::nullopt;
        if (v->is_string()) return v->get<std::string>();
        return to_json_string(*v, false);
    };
    std::string server = pick_str({"add", "server"}).value_or("");
    std::optional<std::int64_t> port;
    if (auto p = pick({"port"})) port = json_int(*p);
    Proxy proxy = Value::object();
    proxy["name"] = pick_str({"ps", "name"}).value_or(default_name("vmess", server, port_cast(port)));
    proxy["type"] = "vmess";
    proxy["server"] = server;
    proxy["port"] = port ? Value(*port) : Value(nullptr);
    proxy["uuid"] = opt_value(pick_str({"id", "uuid"}));
    std::int64_t aid = 0;
    if (auto a = pick({"aid", "alterId"})) aid = json_int(*a).value_or(0);
    proxy["alterId"] = aid;
    proxy["cipher"] = pick_str({"scy", "cipher"}).value_or("auto");
    Value query = Value::object();
    const std::pair<const char*, const char*> mapping[] = {
        {"type", "net"},   {"path", "path"}, {"host", "host"}, {"security", "tls"},
        {"sni", "sni"},    {"alpn", "alpn"}, {"fp", "fp"},     {"pbk", "pbk"},
        {"sid", "sid"},    {"vcn", "vcn"},   {"support-x25519mlkem768", "support-x25519mlkem768"},
        {"ech", "ech"},
    };
    for (const auto& [key, json_key] : mapping) {
        if (const Value* v = get(data, json_key)) query[key] = *v;
    }
    apply_tls(proxy, query, std::nullopt);
    set_transport(proxy, query, std::nullopt);
    apply_reality(proxy, query);
    if (const Value* scv = get(data, "skip-cert-verify"); scv && scv->is_boolean() && scv->get<bool>()) {
        proxy["skip-cert-verify"] = true;
    }
    return proxy;
}

struct UriBase {
    UrlSplit parsed;
    Value query;
    std::string server;
    Port port;
};

UriBase uri_base(std::string_view line) {
    UriBase b;
    b.parsed = urlsplit(line);
    b.query = parse_query(b.parsed.query);
    b.server = b.parsed.hostname;
    b.port = b.parsed.port;
    return b;
}

Proxy start_proxy(const UriBase& b, std::string_view ptype) {
    Proxy proxy = Value::object();
    proxy["name"] = name(unquote(b.parsed.fragment), ptype, b.server, b.port);
    proxy["type"] = std::string(ptype);
    proxy["server"] = b.server;
    set_port(proxy, b.port);
    return proxy;
}

std::string user(const UriBase& b) { return unquote(b.parsed.username.value_or("")); }

Proxy parse_vless_uri(std::string_view line) {
    std::string_view body = line.substr(std::string_view("vless://").size());
    std::size_t end = body.find_first_of("?#");
    if (end == std::string_view::npos) end = body.size();
    bool encoded = body.substr(0, end).find('@') == std::string_view::npos;
    UrlSplit parsed;
    if (encoded) {
        std::string address = b64decode_text(body.substr(0, end));
        std::string_view addr = address;
        if (auto colon = addr.find(':'); colon != std::string_view::npos &&
                                          addr.substr(0, colon).find('@') == std::string_view::npos) {
            addr = addr.substr(colon + 1);
        }
        parsed = urlsplit("vless://" + std::string(addr) + std::string(body.substr(end)));
    } else {
        parsed = urlsplit(line);
    }
    Value query = parse_query(parsed.query);
    std::string server = parsed.hostname;
    Port port = parsed.port;
    if (server.empty() || port.value_or(0) == 0 || !parsed.username || parsed.username->empty()) {
        invalid("invalid VLESS address");
    }
    bool legacy = !query.contains("type") && query.contains("obfs");
    if (legacy) query["type"] = query["obfs"];
    if ((legacy || encoded) && query_str(query, "type") == Opt("grpc") && !query.contains("serviceName") &&
        query.contains("path")) {
        query["serviceName"] = query["path"];
    }
    std::string label = parsed.fragment.empty() ? query_first(query, {"remarks", "remark"}).value_or("")
                                                : unquote(parsed.fragment);
    Proxy proxy = Value::object();
    proxy["name"] = name(label, "vless", server, port);
    proxy["type"] = "vless";
    proxy["server"] = server;
    set_port(proxy, port);
    proxy["uuid"] = unquote(parsed.username.value_or(""));
    proxy["udp"] = true;
    Opt flow = query_str(query, "flow");
    if (!flow) {
        Opt xtls = query_str(query, "xtls");
        if (xtls == Opt("1")) flow = "xtls-rprx-direct";
        else if (xtls == Opt("2")) flow = "xtls-rprx-vision";
    }
    if (flow) proxy["flow"] = *flow;
    if (auto pe = query_str(query, "packetEncoding")) {
        if (*pe == "packet") proxy["packet-encoding"] = "packetaddr";
        else if (*pe == "xudp") proxy["packet-encoding"] = "xudp";
    }
    if (auto enc = query_str(query, "encryption"); enc && *enc != "none") proxy["encryption"] = *enc;
    if (auto fm = query_str(query, "fm")) {
        try {
            Value mask = Value::parse(*fm);
            if (mask.is_object()) proxy["finalmask"] = std::move(mask);
        } catch (const std::exception&) {
        }
    }
    apply_flags(proxy, query);
    apply_tls(proxy, query, std::nullopt);
    set_transport(proxy, query, std::nullopt);
    auto sec = query_str(query, "security");
    if (query.contains("pbk") || (sec && ieq(*sec, "reality"))) {
        proxy["tls"] = true;
        apply_reality(proxy, query);
    }
    return proxy;
}

bool is_ipv6(const std::string& text) {
    in6_addr addr{};
    return inet_pton(AF_INET6, text.c_str(), &addr) == 1;
}

bool has_unicode_whitespace(std::string_view text) {
    for (char32_t c : utf8_decode(text)) {
        if (is_unicode_whitespace(c)) return true;
    }
    return false;
}

Proxy parse_trojan_uri(std::string_view line) {
    UrlSplit parsed = urlsplit(line);
    Value query = parse_query(parsed.query);
    std::string_view authority = line.substr(std::string_view("trojan://").size());
    authority = authority.substr(0, authority.find_first_of("?#"));
    while (!authority.empty() && authority.back() == '/') authority.remove_suffix(1);
    auto at = authority.rfind('@');
    if (at == std::string_view::npos) invalid("missing Trojan password");
    std::string_view password = authority.substr(0, at);
    std::string_view host = authority.substr(at + 1);
    const std::string& server = parsed.hostname;
    bool has_port = !host.empty() && host[0] == '['
                        ? !(host.size() > 1 && host.back() == ']')
                        : host.find(':') != std::string_view::npos;
    if (password.empty() || server.empty() || host.find('/') != std::string_view::npos ||
        has_unicode_whitespace(server) || (server.find(':') != std::string::npos && !is_ipv6(server)) ||
        (has_port && parsed.port.value_or(0) == 0)) {
        invalid("invalid Trojan address");
    }
    Port port = parsed.port ? parsed.port : Port(443);
    if (!query.contains("type")) {
        if (auto ws = query_str(query, "ws"); ws && (ws->empty() || to_bool(*ws))) query["type"] = "ws";
    }
    Proxy proxy = Value::object();
    proxy["name"] = name(unquote(parsed.fragment), "trojan", server, port);
    proxy["type"] = "trojan";
    proxy["server"] = server;
    set_port(proxy, port);
    proxy["password"] = unquote(password);
    proxy["udp"] = true;
    apply_flags(proxy, query);
    apply_tls(proxy, query, std::string("tls"));
    apply_reality(proxy, query);
    set_transport(proxy, query, std::nullopt);
    return proxy;
}

// ---------------------------------------------------------------- mieru (parsers/mieru.rs)

std::uint16_t port_start(std::string_view range) {
    auto parse = [](std::string_view s) -> std::uint16_t {
        auto n = parse_u16(s);
        if (!n || *n == 0 || (!s.empty() && s[0] == '+')) invalid("invalid port range");
        return *n;
    };
    if (auto dash = range.find('-'); dash != std::string_view::npos) {
        std::uint16_t start = parse(range.substr(0, dash));
        if (start > parse(range.substr(dash + 1))) invalid("invalid port range");
        return start;
    }
    return parse(range);
}

std::vector<Proxy> parse_mieru(std::string_view line) {
    UrlSplit parsed = urlsplit(line);
    auto error = [] { invalid("invalid Mieru link"); };
    if (!parsed.username || parsed.username->empty()) error();
    if (!parsed.password || parsed.password->empty()) error();
    if (parsed.hostname.empty() || parsed.port || !(parsed.path.empty() || parsed.path == "/")) error();
    Proxy base = Value::object();
    base["type"] = "mieru";
    base["username"] = unquote(*parsed.username);
    base["password"] = unquote(*parsed.password);
    base["server"] = parsed.hostname;
    base["udp"] = true;
    std::vector<std::string> ports, protocols, transport;
    std::string label = unquote(parsed.fragment);
    for (const auto& part : split(parsed.query, "&")) {
        auto eq = part.find('=');
        if (eq == std::string::npos) continue;
        std::string key = part.substr(0, eq);
        std::string value = unquote_plus(std::string_view(part).substr(eq + 1));
        if (key == "port") {
            ports.push_back(value);
        } else if (key == "protocol") {
            protocols.push_back(value);
        } else if (key == "transport") {
            transport.push_back(value);
        } else if (key == "profile" && label.empty()) {
            label = value;
        } else if ((key == "multiplexing" || key == "handshake-mode" || key == "traffic-pattern") &&
                   !base.contains(key) && !value.empty()) {
            base[key] = value;
        }
    }
    if (label.empty()) label = parsed.hostname;
    if (protocols.empty()) protocols = transport;
    if (ports.empty() || ports.size() != protocols.size()) error();
    bool multi = ports.size() > 1;
    std::vector<Proxy> out;
    for (std::size_t i = 0; i < ports.size(); ++i) {
        const std::string& port = ports[i];
        std::uint16_t start = port_start(port);
        std::string protocol = ascii_upper(protocols[i]);
        if (protocol != "TCP" && protocol != "UDP") error();
        Proxy node = base;
        node["name"] = multi ? label + ":" + port + "/" + protocol : label;
        node["transport"] = protocol;
        if (port.find('-') != std::string::npos) {
            node["port-range"] = port;
        } else {
            node["port"] = static_cast<std::int64_t>(start);
        }
        out.push_back(std::move(node));
    }
    return out;
}

Proxy parse_mieru_uri(std::string_view line) {
    auto nodes = parse_mieru(line);
    if (nodes.empty()) invalid("missing Mieru port");
    return nodes.front();
}

Proxy parse_hysteria2_uri(std::string_view line) {
    UrlSplit parsed = urlsplit(line);
    Value query = parse_query(parsed.query);
    std::string_view authority = line;
    if (auto sep = line.find("://"); sep != std::string_view::npos) authority = line.substr(sep + 3);
    authority = authority.substr(0, authority.find_first_of("/?#"));
    std::string_view host = authority;
    if (auto at = host.rfind('@'); at != std::string_view::npos) host = host.substr(at + 1);
    std::optional<std::string_view> ports;
    if (auto colon = host.rfind(':'); colon != std::string_view::npos && !(!host.empty() && host.back() == ']')) {
        ports = host.substr(colon + 1);
    }
    Port port = 443;
    if (ports) {
        auto bindings = split_any(*ports, ",;");
        for (const auto& binding : bindings) port_start(binding);
        port = port_start(bindings.front());
    }
    const std::string& server = parsed.hostname;
    Proxy proxy = Value::object();
    proxy["name"] = name(unquote(parsed.fragment), "hysteria2", server, port);
    proxy["type"] = "hysteria2";
    proxy["server"] = server;
    set_port(proxy, port);
    proxy["password"] = unquote(parsed.username.value_or(""));
    if (auto sni = query_str(query, "sni")) proxy["sni"] = unquote(*sni);
    if (auto alpn = query_str(query, "alpn")) proxy["alpn"] = split_list(*alpn);
    if (auto obfs = query_str(query, "obfs")) proxy["obfs"] = *obfs;
    if (auto op = query_first(query, {"obfs-password", "obfsParam"})) proxy["obfs-password"] = *op;
    apply_cert(proxy, query);
    for (const auto& [key, field] : {std::pair{"upmbps", "up"}, std::pair{"downmbps", "down"}}) {
        if (auto v = query_str(query, key)) proxy[field] = *v;
    }
    if (auto pin = query_str(query, "pinSHA256")) proxy["tls-fingerprint"] = *pin;
    if (auto hop = query_first(query, {"hop-interval", "hop_interval"})) proxy["hop-interval"] = *hop;
    if (auto keepalive = query_str(query, "keepalive")) {
        if (auto v = parse_u32(*keepalive)) proxy["keepalive"] = static_cast<std::int64_t>(*v);
    }
    if (ports && ports->find_first_of("-,;") != std::string_view::npos) proxy["ports"] = std::string(*ports);
    if (auto mp = query_first(query, {"mport", "ports"})) proxy["ports"] = *mp;
    if (const Value* v = first_truthy({get(query, "insecure"), get(query, "allowInsecure")});
        v && value_to_bool(*v)) {
        proxy["skip-cert-verify"] = true;
    }
    return proxy;
}

Proxy parse_hysteria_uri(std::string_view line) {
    UriBase b = uri_base(line);
    Proxy proxy = start_proxy(b, "hysteria");
    std::string from_user = user(b);
    Opt auth = from_user.empty() ? query_first(b.query, {"auth", "auth_str"}) : Opt(from_user);
    if (auth) proxy["auth-str"] = *auth;
    if (auto protocol = query_str(b.query, "protocol")) proxy["protocol"] = *protocol;
    if (auto sni = query_first(b.query, {"sni", "peer"})) proxy["sni"] = unquote(*sni);
    if (auto obfs = query_first(b.query, {"obfs", "obfsParam"})) proxy["obfs"] = *obfs;
    if (auto up = query_str(b.query, "upmbps")) proxy["up"] = *up;
    if (auto down = query_str(b.query, "downmbps")) proxy["down"] = *down;
    if (const Value* v = first_truthy({get(b.query, "insecure"), get(b.query, "allowInsecure")});
        v && value_to_bool(*v)) {
        proxy["skip-cert-verify"] = true;
    }
    return proxy;
}

Proxy parse_tuic_uri(std::string_view line) {
    UriBase b = uri_base(line);
    Proxy proxy = start_proxy(b, "tuic");
    proxy["uuid"] = user(b);
    proxy["password"] = unquote(b.parsed.password.value_or(""));
    proxy["udp"] = true;
    if (auto v = query_first(b.query, {"congestion_control", "congestion-controller"})) {
        proxy["congestion-controller"] = *v;
    }
    if (auto v = query_first(b.query, {"udp_relay_mode", "udp-relay-mode"})) proxy["udp-relay-mode"] = *v;
    if (auto sni = query_str(b.query, "sni")) proxy["sni"] = unquote(*sni);
    if (auto alpn = query_str(b.query, "alpn")) proxy["alpn"] = split_list(*alpn);
    if (const Value* v = first_truthy({get(b.query, "allow_insecure"), get(b.query, "insecure")});
        v && value_to_bool(*v)) {
        proxy["skip-cert-verify"] = true;
    }
    if (const Value* v = first_truthy({get(b.query, "disable_sni"), get(b.query, "disable-sni")});
        v && value_to_bool(*v)) {
        proxy["disable-sni"] = true;
    }
    return proxy;
}

Proxy parse_anytls_uri(std::string_view line) {
    UriBase b = uri_base(line);
    if (!b.port) b.port = 443;
    Proxy proxy = start_proxy(b, "anytls");
    proxy["password"] = user(b);
    apply_tls(proxy, b.query, std::string("tls"));
    apply_flags(proxy, b.query);
    apply_reality(proxy, b.query);
    set_transport(proxy, b.query, std::nullopt);
    const Value* reuse = get(b.query, "disable-reuse");
    if (!reuse) reuse = get(b.query, "disable_reuse");
    if (reuse) proxy["disable-reuse"] = value_to_bool(*reuse);
    return proxy;
}

Proxy parse_x365_uri(std::string_view line) {
    UriBase b = uri_base(line);
    if (b.server.empty() || !b.port) invalid("invalid x365 uri");
    std::string network = ascii_lower(query_first(b.query, {"type", "network"}).value_or(""));
    std::optional<Value> alpn;
    if (network == "h1" || network == "http") {
        alpn = Value::array({"http/1.1"});
    } else if (!(network.empty() || network == "xhttp" || network == "splithttp")) {
        invalid("unsupported x365 transport: " + network);
    }
    std::string fp = query_first(b.query, {"fp"}).value_or("");
    std::string fingerprint = (fp.empty() || fp == "chrome120") ? "chrome" : fp;
    std::string host = unquote(query_first(b.query, {"host"}).value_or(""));
    std::string sni = unquote(query_first(b.query, {"sni"}).value_or(""));
    Proxy proxy = start_proxy(b, "x365");
    proxy["uuid"] = user(b);
    proxy["client-fingerprint"] = fingerprint;
    if (alpn) proxy["alpn"] = *alpn;
    if (!sni.empty()) {
        proxy["servername"] = sni;
    } else if (!host.empty()) {
        proxy["servername"] = host;
    }
    if (auto pbk = query_str(b.query, "pbk")) {
        Value opts = Value::object();
        opts["public-key"] = *pbk;
        opts["short-id"] = query_str(b.query, "sid").value_or("");
        proxy["reality-opts"] = opts;
    }
    Value xhttp = Value::object();
    if (auto path = query_str(b.query, "path")) xhttp["path"] = unquote(*path);
    if (!host.empty()) xhttp["host"] = host;
    if (auto token = query_str(b.query, "token")) {
        Value headers = Value::object();
        headers["Authorization"] = "Bearer " + *token;
        xhttp["headers"] = headers;
    }
    if (!xhttp.empty()) proxy["xhttp-opts"] = xhttp;
    return proxy;
}

Proxy parse_miu_uri(std::string_view line) {
    UriBase b = uri_base(line);
    if (b.server.empty() || !b.port) invalid("invalid miu uri");
    Proxy proxy = start_proxy(b, "miu");
    proxy["psk"] = user(b);
    auto udp = query_str(b.query, "udp");
    proxy["udp"] = udp && to_bool(*udp);
    proxy["tls"] = true;
    proxy["network"] = "tcp";
    const Value* insecure =
        first_truthy({get(b.query, "allowInsecure"), get(b.query, "insecure"), get(b.query, "skip-cert-verify")});
    proxy["skip-cert-verify"] = insecure != nullptr && value_to_bool(*insecure);
    std::string sni = unquote(query_first(b.query, {"sni", "servername", "peer"}).value_or(""));
    if (!sni.empty()) proxy["sni"] = sni;
    if (auto fp = query_str(b.query, "fp")) proxy["client-fingerprint"] = unquote(*fp);
    if (auto pbk = query_str(b.query, "pbk")) {
        Value opts = Value::object();
        opts["public-key"] = *pbk;
        opts["short-id"] = query_str(b.query, "sid").value_or("");
        proxy["reality-opts"] = opts;
    }
    std::string pin = unquote(query_first(b.query, {"tls-fingerprint", "fingerprint", "pin"}).value_or(""));
    if (!pin.empty()) {
        proxy["tls-fingerprint"] = pin;
        proxy["fingerprint"] = pin;
    }
    return proxy;
}

Proxy parse_socks_uri(std::string_view line) {
    UriBase b = uri_base(line);
    Proxy proxy = start_proxy(b, "socks5");
    if (b.parsed.username) proxy["username"] = unquote(*b.parsed.username);
    if (b.parsed.password) proxy["password"] = unquote(*b.parsed.password);
    std::string scheme = ascii_lower(b.parsed.scheme);
    if (scheme.size() >= 4 && scheme.substr(scheme.size() - 4) == "+tls") proxy["tls"] = true;
    return proxy;
}

Proxy parse_http_proxy_uri(std::string_view line) {
    UrlSplit parsed = urlsplit(line);
    if (!parsed.port && !parsed.username && parsed.fragment.empty()) {
        not_matched("plain http url is not treated as a proxy node");
    }
    std::uint16_t port = parsed.port.value_or(parsed.scheme == "https" ? 443 : 80);
    Proxy proxy = Value::object();
    proxy["name"] = name(unquote(parsed.fragment), "http", parsed.hostname, port);
    proxy["type"] = "http";
    proxy["server"] = parsed.hostname;
    proxy["port"] = static_cast<std::int64_t>(port);
    proxy["tls"] = parsed.scheme == "https";
    if (parsed.username) proxy["username"] = unquote(*parsed.username);
    if (parsed.password) proxy["password"] = unquote(*parsed.password);
    return proxy;
}

Proxy parse_wireguard_uri(std::string_view line) {
    UriBase b = uri_base(line);
    Proxy proxy = start_proxy(b, "wireguard");
    proxy["private-key"] = opt_value(query_first(b.query, {"private-key", "privateKey"}));
    proxy["public-key"] = opt_value(query_first(b.query, {"public-key", "publicKey"}));
    proxy["ip"] = opt_value(query_first(b.query, {"ip", "address"}));
    proxy["udp"] = true;
    if (auto allowed = query_str(b.query, "allowed-ips")) proxy["allowed-ips"] = split_list(*allowed);
    if (auto reserved = query_str(b.query, "reserved")) {
        Value values = Value::array();
        for (const auto& part : split(*reserved, ",")) {
            auto v = parse_i64(trim(part));
            values.push_back(v ? Value(*v) : Value(nullptr));
        }
        proxy["reserved"] = values;
    }
    return proxy;
}

// ---------------------------------------------------------------- platform lines

std::string trim_quotes(std::string_view s) {
    std::size_t b = 0, e = s.size();
    while (b < e && (s[b] == '"' || s[b] == '\'')) ++b;
    while (e > b && (s[e - 1] == '"' || s[e - 1] == '\'')) --e;
    return std::string(s.substr(b, e - b));
}

Value platform_options(const std::vector<std::string>& tokens) {
    Value options = Value::object();
    for (const auto& token : tokens) {
        auto eq = token.find('=');
        if (eq == std::string::npos) continue;
        std::string key = ascii_lower(trim(std::string_view(token).substr(0, eq)));
        std::string value = trim_quotes(trim(std::string_view(token).substr(eq + 1)));
        options[key] = value;
    }
    return options;
}

std::vector<std::string> positional_of(const std::vector<std::string>& tokens, std::size_t from) {
    std::vector<std::string> out;
    for (std::size_t i = from; i < tokens.size(); ++i) {
        if (tokens[i].find('=') == std::string::npos) out.push_back(tokens[i]);
    }
    return out;
}

void apply_platform_options(Proxy& proxy, const Value& options, const std::vector<std::string>& positional) {
    std::string ptype = as_str(proxy["type"]).value_or("");
    auto positional_at = [&](std::size_t idx) -> Opt {
        if (idx < positional.size()) return positional[idx];
        return std::nullopt;
    };
    auto or_else = [](Opt a, const std::function<Opt()>& b) { return a ? a : b(); };
    if (ptype == "ss" || ptype == "ssr") {
        proxy["cipher"] = opt_value(or_else(query_first(options, {"encrypt-method", "method"}), [&] { return positional_at(2); }));
        proxy["password"] = opt_value(or_else(query_first(options, {"password"}), [&] { return positional_at(3); }));
        if (ptype == "ssr") {
            proxy["protocol"] = opt_value(query_first(options, {"protocol"}));
            proxy["obfs"] = opt_value(query_first(options, {"obfs"}));
        }
    } else if (ptype == "snell") {
        if (auto psk = query_str(options, "psk")) proxy["psk"] = *psk;
        if (const Value* v = get(options, "version")) {
            if (auto version = int_or_none(*v)) proxy["version"] = *version;
        }
        if (const Value* v = get(options, "udp-port")) {
            if (auto udp_port = int_or_none(*v)) proxy["udp-port"] = *udp_port;
        }
        if (auto mode = query_str(options, "obfs")) {
            Value& opts = ensure_map(proxy, "obfs-opts");
            opts["mode"] = *mode;
            if (auto host = query_str(options, "obfs-host")) opts["host"] = *host;
        }
    } else if (ptype == "mieru") {
        for (const char* key : {"username", "password", "traffic-pattern", "handshake-mode", "multiplexing"}) {
            if (auto v = query_str(options, key)) proxy[key] = *v;
        }
        std::string transport;
        if (auto t = query_str(options, "transport")) {
            transport = *t;
        } else {
            const Value* uot = get(options, "udp-over-tcp");
            transport = uot && value_to_bool(*uot) ? "TCP" : "UDP";
        }
        proxy["transport"] = ascii_upper(transport);
    } else if (ptype == "hysteria2" || ptype == "anytls") {
        if (auto pw = query_first(options, {"password", "auth"})) proxy["password"] = *pw;
        for (const auto& [key, mode] : {std::pair{"gecko-password", "gecko"}, std::pair{"salamander-password", "salamander"}}) {
            if (auto password = query_str(options, key)) {
                proxy["obfs"] = mode;
                proxy["obfs-password"] = *password;
            }
        }
    } else if (ptype == "trojan") {
        proxy["password"] = opt_value(or_else(query_first(options, {"password"}), [&] { return positional_at(2); }));
        proxy["udp"] = true;
    } else if (ptype == "vmess") {
        proxy["uuid"] = opt_value(query_first(options, {"username", "uuid"}));
        std::int64_t aid = 0;
        if (auto a = query_first(options, {"alterId", "alter-id"})) aid = parse_i64(trim(*a)).value_or(0);
        proxy["alterId"] = aid;
        proxy["cipher"] = query_first(options, {"vmess-aead", "cipher"}).value_or("auto");
    } else if (ptype == "vless") {
        proxy["uuid"] = opt_value(query_first(options, {"username", "uuid"}));
        proxy["udp"] = true;
    } else if (ptype == "http" || ptype == "socks5") {
        if (auto u = query_first(options, {"username"})) proxy["username"] = *u;
        if (auto p = query_first(options, {"password"})) proxy["password"] = *p;
    }
    if (auto key = query_first(options, {"reality-public-key", "reality-base64-pubkey", "public-key"})) {
        Value& reality = ensure_map(proxy, "reality-opts");
        reality["public-key"] = *key;
        for (const auto& [from, to] : {std::pair{"reality-short-id", "short-id"},
                                       std::pair{"reality-hex-shortid", "short-id"},
                                       std::pair{"reality-mldsa65-verify", "mldsa65-verify"}}) {
            if (auto value = query_str(options, from)) reality[to] = *value;
        }
        proxy["tls"] = true;
    }
    if (ptype == "vless") {
        if (auto flow = query_first(options, {"flow", "vless-flow"})) proxy["flow"] = *flow;
        if (auto enc = query_first(options, {"encryption", "vless-encryption"})) proxy["encryption"] = *enc;
    }
    if (auto alpn = query_first(options, {"tls-alpn", "alpn"})) proxy["alpn"] = split_list(*alpn);
    if (auto verify = query_str(options, "tls-verification");
        verify && *verify != "true" && *verify != "false" && *verify != "1" && *verify != "0") {
        proxy["name-cert-verify"] = *verify;
    }
    if (auto v = query_first(options, {"server-cert-verify-name", "name-cert-verify"})) proxy["name-cert-verify"] = *v;
    if (auto fp = query_str(options, "client-fingerprint")) proxy["client-fingerprint"] = *fp;
    if (const Value* tls = get(options, "tls"); tls && value_to_bool(*tls)) proxy["tls"] = true;
    if (auto sni = query_first(options, {"sni", "tls-name", "servername", "tls-host"})) proxy["sni"] = *sni;
    if (const Value* skip = get(options, "skip-cert-verify"); skip && value_to_bool(*skip)) {
        proxy["skip-cert-verify"] = true;
    }
    const Value* udp = get(options, "udp");
    if (!udp) udp = get(options, "udp-relay");
    if (udp) proxy["udp"] = value_to_bool(*udp);
    auto flag = [&](const char* key) {
        const Value* v = get(options, key);
        return v && value_to_bool(*v);
    };
    Opt network;
    if (flag("xhttp")) {
        network = "xhttp";
    } else if (flag("http-upgrade")) {
        network = "httpupgrade";
    } else if (flag("grpc")) {
        network = "grpc";
    } else if (flag("ws")) {
        network = "ws";
    } else if (auto n = query_first(options, {"network"})) {
        network = n;
    } else if (auto t = query_first(options, {"type"});
               t && (*t == "ws" || *t == "grpc" || *t == "h2" || *t == "http" || *t == "httpupgrade" ||
                     *t == "xhttp")) {
        network = t;
    }
    Value tq = Value::object();
    tq["type"] = opt_value(network);
    tq["path"] = opt_value(query_first(options, {"xhttp-path", "ws-path", "path"}));
    tq["host"] = opt_value(query_first(options, {"xhttp-host", "ws-host", "host"}));
    tq["serviceName"] = opt_value(query_first(options, {"grpc-service-name"}));
    for (const std::string key : {"mode", "extra"}) {
        const Value* v = get(options, "xhttp-" + key);
        if (!v) v = get(options, key);
        if (v) tq[key] = *v;
    }
    set_transport(proxy, tq, network);
}

std::optional<Proxy> parse_named_platform(std::string_view name_text, const std::string& ptype,
                                          const std::vector<std::string>& tokens) {
    Value options = platform_options(std::vector<std::string>(tokens.begin() + 1, tokens.end()));
    std::vector<std::string> positional = positional_of(tokens, 1);
    std::string normalized = ptype;
    if (ptype == "shadowsocks") normalized = "ss";
    else if (ptype == "shadowsocksr") normalized = "ssr";
    else if (ptype == "socks5-tls") normalized = "socks5";
    else if (ptype == "https") normalized = "http";
    Opt server = !positional.empty() ? Opt(positional[0]) : query_first(options, {"server"});
    std::optional<std::int64_t> port;
    if (positional.size() > 1) port = parse_i64(trim(positional[1]));
    if (!port) {
        if (auto p = query_first(options, {"port"})) port = parse_i64(trim(*p));
    }
    Proxy proxy = Value::object();
    proxy["name"] = std::string(name_text);
    proxy["type"] = normalized;
    proxy["server"] = opt_value(server);
    proxy["port"] = port ? Value(*port) : Value(nullptr);
    if (ptype == "socks5-tls" || ptype == "https") proxy["tls"] = true;
    try {
        apply_platform_options(proxy, options, positional);
    } catch (const ParseError&) {
        return std::nullopt;
    }
    return proxy;
}

std::optional<Proxy> parse_qx_platform(const std::string& ptype, const std::vector<std::string>& tokens) {
    Value options = platform_options(tokens);
    std::vector<std::string> positional = positional_of(tokens, 0);
    std::string normalized = ptype == "shadowsocks" ? "ss" : ptype;
    std::string host_port =
        !positional.empty() ? positional[0] : query_first(options, {"server"}).value_or("");
    std::string server;
    std::optional<std::int64_t> port;
    if (host_port.find(':') != std::string::npos && !query_first(options, {"server"})) {
        auto [h, p] = split_host_port(host_port, std::nullopt);
        server = h;
        if (p) port = *p;
    } else {
        server = query_first(options, {"server"}).value_or(host_port);
        if (auto p = query_first(options, {"port"})) port = parse_i64(trim(*p));
    }
    std::string display = query_first(options, {"tag", "name"}).value_or(default_name(normalized, server, port_cast(port)));
    Proxy proxy = Value::object();
    proxy["name"] = display;
    proxy["type"] = normalized;
    proxy["server"] = server;
    proxy["port"] = port ? Value(*port) : Value(nullptr);
    try {
        apply_platform_options(proxy, options, positional);
    } catch (const ParseError&) {
        return std::nullopt;
    }
    if (normalized == "mieru") {
        const Value* relay = get(options, "udp-relay");
        const Value* uot = get(options, "udp-over-tcp");
        proxy["udp"] = relay && value_to_bool(*relay) && uot && value_to_bool(*uot);
        if (!options.contains("transport")) swap_remove_key(proxy, "transport");
    }
    if (normalized == "hysteria2") proxy["tls"] = true;
    return proxy;
}

std::optional<Proxy> parse_platform_line(std::string_view line) {
    auto eq = line.find('=');
    if (eq == std::string_view::npos) return std::nullopt;
    std::string left(trim(line.substr(0, eq)));
    std::vector<std::string> tokens = split_csv(line.substr(eq + 1));
    if (tokens.empty()) return std::nullopt;
    std::string first = ascii_lower(trim(tokens[0]));
    static const std::vector<std::string> named = {
        "shadowsocks", "ss",    "shadowsocksr", "ssr",        "trojan", "vmess",     "vless", "http",
        "https",       "socks5", "socks5-tls",  "snell",      "hysteria2", "mieru",  "anytls",
    };
    if (std::find(named.begin(), named.end(), first) != named.end()) return parse_named_platform(left, first, tokens);
    static const std::vector<std::string> qx = {
        "shadowsocks", "ss",    "shadowsocksr", "ssr",    "trojan",    "vmess", "vless",
        "http",        "https", "socks5",       "hysteria2", "mieru",  "anytls",
    };
    std::string lower_left = ascii_lower(left);
    if (std::find(qx.begin(), qx.end(), lower_left) == qx.end()) return std::nullopt;
    std::vector<std::string> merged;
    merged.reserve(tokens.size());
    for (auto& token : tokens) {
        bool joined = false;
        if (token.find('=') == std::string::npos && !merged.empty()) {
            std::string& previous = merged.back();
            if (auto peq = previous.find('='); peq != std::string::npos) {
                std::string_view key = trim(std::string_view(previous).substr(0, peq));
                if (key == "password" || key == "gecko-password" || key == "salamander-password" || key == "tls-alpn") {
                    previous += ",";
                    previous += token;
                    joined = true;
                }
            }
        }
        if (!joined) merged.push_back(std::move(token));
    }
    if (lower_left == "hysteria2") {
        bool gecko = false, salamander = false;
        for (const auto& s : merged) {
            if (s.rfind("gecko-password=", 0) == 0) gecko = true;
            if (s.rfind("salamander-password=", 0) == 0) salamander = true;
        }
        if (gecko && salamander) return std::nullopt;
    }
    return parse_qx_platform(lower_left, merged);
}

// ---------------------------------------------------------------- structured documents

bool looks_like_proxy_dict(const Value& value) {
    if (!value.is_object()) return false;
    const Value* t = get(value, "type");
    if (!t || !t->is_string()) return false;
    if (value.contains("server")) return true;
    std::string ty = ascii_lower(t->get<std::string>());
    return ty == "direct" || ty == "easytier" || ty == "zerotier" || ty == "tailscale";
}

Proxy structured_proxy(Value map) {
    if (ieq(map["type"].get<std::string>(), "wireguard")) {
        if (const Value* ips = get(map, "allowed-ips"); ips && ips->is_string()) {
            map["allowed-ips"] = split_list(ips->get_ref<const std::string&>());
        }
    }
    if (Value* peers = get_mut(map, "peers"); peers && peers->is_array()) {
        for (auto& peer : *peers) {
            if (!peer.is_object()) continue;
            if (const Value* ips = get(peer, "allowed-ips"); ips && ips->is_string()) {
                peer["allowed-ips"] = split_list(ips->get_ref<const std::string&>());
            }
        }
    }
    return normalize_proxy(std::move(map));
}

// Proxy entries are moved out of `data`; the rest of it is left as it was.
std::vector<Proxy> extract_structured_proxies(Value& data) {
    std::vector<Proxy> out;
    auto collect = [&](Value& items) {
        out.reserve(items.size());
        for (auto& p : items) {
            if (looks_like_proxy_dict(p)) out.push_back(structured_proxy(std::move(p)));
        }
    };
    if (data.is_object()) {
        if (Value* proxies = get_mut(data, "proxies"); proxies && proxies->is_array()) {
            collect(*proxies);
            return out;
        }
        if (looks_like_proxy_dict(data)) out.push_back(structured_proxy(data));
        return out;
    }
    if (data.is_array()) collect(data);
    return out;
}

std::vector<std::string> extract_comments(std::string_view text) {
    std::vector<std::string> out;
    for (const auto& line : python_splitlines(text)) {
        std::string t(trim(line));
        if (t.rfind("#!", 0) == 0) out.push_back(t);
    }
    return out;
}

std::optional<SubscriptionDocument> parse_structured_document(std::string_view text) {
    Value data;
    try {
        data = load_yaml(text);
    } catch (const std::exception&) {
        return std::nullopt;
    }
    auto proxies = extract_structured_proxies(data);
    if (proxies.empty()) return std::nullopt;
    SubscriptionDocument doc;
    doc.proxies = std::move(proxies);
    if (Value* dns = get_mut(data, "dns"); dns && dns->is_object() && !dns->empty()) {
        doc.metadata["dns"] = std::move(*dns);
    }
    doc.comments = extract_comments(text);
    return doc;
}

std::optional<Proxy> parse_structured_line(std::string_view line) {
    if (!(line.rfind("{", 0) == 0 || line.rfind("- {", 0) == 0)) return std::nullopt;
    std::string body = line.rfind("- ", 0) == 0 ? std::string(trim(line.substr(2))) : std::string(line);
    Value data;
    try {
        data = load_yaml(body);
    } catch (const std::exception&) {
        return std::nullopt;
    }
    auto proxies = extract_structured_proxies(data);
    if (proxies.size() == 1) return proxies[0];
    return std::nullopt;
}

std::string maybe_decode_subscription_base64(const std::string& text) {
    // `compact` is the text without Unicode whitespace. Any other character
    // outside the base64 alphabets returns the text unchanged (as the "://"
    // check would too), so the scan stops at the first one.
    std::string compact;
    std::size_t i = 0;
    while (i < text.size()) {
        auto b = static_cast<unsigned char>(text[i]);
        char32_t c = b;
        std::size_t n = 1;
        if (b >= 0x80) {
            n = utf8_decode_at(text, i, c);
            if (n == 0) return text;  // U+FFFD is not base64 either
        }
        i += n;
        if (is_unicode_whitespace(c)) continue;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                  c == '-' || c == '+' || c == '/' || c == '=';
        if (!ok) return text;
        compact.push_back(static_cast<char>(c));
    }
    if (compact.empty() || compact.size() < 12) return text;
    std::string decoded = b64decode_text(compact);
    if (decoded.empty() || decoded == text) return text;
    if (decoded.find("://") != std::string::npos || decoded.find("proxies:") != std::string::npos ||
        decoded.find('\n') != std::string::npos) {
        return decoded;
    }
    return text;
}

std::vector<std::string> iter_subscription_lines(const std::string& text) {
    // Lines end at \r\n, \r or \n (the text normalized to \n, then split).
    std::vector<std::string> out;
    std::string_view rest = text;
    while (true) {
        std::size_t idx = rest.find_first_of("\r\n");
        std::string_view raw = rest.substr(0, idx);
        std::string_view line = trim(raw);
        if (!line.empty() && line[0] != '#' && line[0] != ';') {
            if (line.substr(0, 2) == "- ") line = trim(line.substr(2));
            out.emplace_back(line);
        }
        if (idx == std::string_view::npos) break;
        std::size_t next = idx + 1;
        if (rest[idx] == '\r' && next < rest.size() && rest[next] == '\n') ++next;
        rest.remove_prefix(next);
    }
    return out;
}

using UriParser = Proxy (*)(std::string_view);

const std::vector<std::pair<std::string, UriParser>>& prefix_parsers() {
    static const std::vector<std::pair<std::string, UriParser>> table = {
        {"ss://", parse_ss_uri},
        {"ssr://", parse_ssr_uri},
        {"vmess://", parse_vmess_uri},
        {"vless://", parse_vless_uri},
        {"trojan://", parse_trojan_uri},
        {"hysteria2://", parse_hysteria2_uri},
        {"hy2://", parse_hysteria2_uri},
        {"hysteria://", parse_hysteria_uri},
        {"hy://", parse_hysteria_uri},
        {"tuic://", parse_tuic_uri},
        {"anytls://", parse_anytls_uri},
        {"x365://", parse_x365_uri},
        {"miu://", parse_miu_uri},
        {"mierus://", parse_mieru_uri},
        {"socks://", parse_socks_uri},
        {"socks5://", parse_socks_uri},
        {"socks5+tls://", parse_socks_uri},
        {"http://", parse_http_proxy_uri},
        {"https://", parse_http_proxy_uri},
        {"wireguard://", parse_wireguard_uri},
    };
    return table;
}

}  // namespace

std::vector<std::string> split_csv(std::string_view value) {
    std::vector<std::string> items;
    std::u32string current;
    std::optional<char32_t> quote;
    int depth = 0;
    for (char32_t ch : utf8_decode(value)) {
        if (quote) {
            current.push_back(ch);
            if (ch == *quote) quote.reset();
            continue;
        }
        if (ch == U'\'' || ch == U'"') {
            quote = ch;
            current.push_back(ch);
            continue;
        }
        if (ch == U'[' || ch == U'{' || ch == U'(') {
            ++depth;
        } else if ((ch == U']' || ch == U'}' || ch == U')') && depth > 0) {
            --depth;
        }
        if (ch == U',' && depth == 0) {
            items.emplace_back(trim(utf8_encode(current)));
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) items.emplace_back(trim(utf8_encode(current)));
    std::vector<std::string> out;
    for (auto& item : items) {
        if (!item.empty()) out.push_back(std::move(item));
    }
    return out;
}

Proxy SubscriptionParser::parse_line(std::string_view raw_line) const {
    std::string_view line = trim(raw_line);
    if (line.empty()) not_matched("empty line");
    auto starts_with_ci = [&](std::string_view prefix) {
        if (line.size() < prefix.size()) return false;
        for (std::size_t i = 0; i < prefix.size(); ++i) {
            char c = line[i];
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
            if (c != prefix[i]) return false;
        }
        return true;
    };
    if (line.rfind("{", 0) == 0 || line.rfind("- {", 0) == 0) {
        auto p = parse_structured_line(line);
        if (!p) not_matched("not a structured proxy line");
        return *p;
    }
    for (const auto& [prefix, parser] : prefix_parsers()) {
        if (starts_with_ci(prefix)) return parser(line);
    }
    if (line.find('=') != std::string_view::npos) {
        auto p = parse_platform_line(line);
        if (!p) not_matched("not a supported platform line");
        return *p;
    }
    not_matched("unsupported line: " + take_chars(line, 48));
}

bool is_proxy_link(std::string_view input) {
    // Split at the first ':' or full-width '：'.
    std::size_t ascii = input.find(':');
    std::size_t wide = input.find("\xEF\xBC\x9A");
    std::size_t sep = std::min(ascii, wide);
    if (sep == std::string_view::npos) return false;
    std::string_view scheme = input.substr(0, sep);
    std::string_view rest = input.substr(sep + (sep == ascii ? 1 : 3));
    if (rest.substr(0, 2) != "//") return false;
    for (const auto& [prefix, parser] : prefix_parsers()) {
        (void)parser;
        if (prefix == "http://" || prefix == "https://") continue;
        if (ieq(std::string_view(prefix).substr(0, prefix.size() - 3), scheme)) return true;
    }
    return false;
}

std::vector<Proxy> SubscriptionParser::parse(std::string_view raw) const { return parse_document(raw).proxies; }

SubscriptionDocument SubscriptionParser::parse_document(std::string_view raw) const {
    std::string text(raw);
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
    if (auto doc = parse_structured_document(text); doc && !doc->proxies.empty()) return std::move(*doc);
    std::string decoded = maybe_decode_subscription_base64(text);
    if (decoded != text) {
        if (auto doc = parse_structured_document(decoded); doc && !doc->proxies.empty()) return std::move(*doc);
        text = decoded;
    }
    SubscriptionDocument out;
    std::optional<ParseError> first_error;
    for (const auto& line : iter_subscription_lines(text)) {
        if (line.size() >= 9 && ieq(std::string_view(line).substr(0, 9), "mierus://")) {
            try {
                auto nodes = parse_mieru(line);
                for (auto& node : nodes) out.proxies.push_back(std::move(node));
            } catch (const ParseError&) {
                if (strict_) throw;
            }
            continue;
        }
        try {
            out.proxies.push_back(normalize_proxy(parse_line(line)));
        } catch (const ParseError& e) {
            if (strict_) throw;
            if (!first_error) first_error = e;
        }
    }
    return out;
}

std::vector<Proxy> parse_subscription(std::string_view raw, bool strict) {
    return SubscriptionParser(strict).parse(raw);
}

Proxy parse_line(std::string_view line) { return SubscriptionParser().parse_line(line); }

std::vector<Proxy> parse_structured(std::string_view text) {
    auto doc = parse_structured_document(text);
    return doc ? doc->proxies : std::vector<Proxy>{};
}

}  // namespace koipy::subconvert
