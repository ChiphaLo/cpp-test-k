// Port of utils/src/subconvet/parsers.rs.
#include "koipy/subconvert/parsers.hpp"

#include <utility>
#include <algorithm>
#include <functional>
#include <optional>

#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/yaml_dump.hpp"

namespace koipy::subconvert {

const std::vector<std::string> SUPPORTED_PROXY_TYPES = {
    "anytls", "http", "hysteria", "hysteria2", "miu", "ss", "ssr",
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
    for (const auto& part : split(unquote(raw), ",")) {
        if (!part.empty()) out.push_back(part);
    }
    return out;
}

void set_transport(Proxy& proxy, const Value& query, const Opt& network) {
    Opt raw = network ? network : query_first(query, {"type", "network", "net"});
    if (!raw) return;
    const std::string& net = *raw;
    if (net.empty() || net == "tcp" || net == "none") return;
    if (net == "httpupgrade") {
        proxy["network"] = "ws";
        ensure_map(proxy, "ws-opts")["v2ray-http-upgrade"] = true;
    } else {
        proxy["network"] = net;
    }
    std::string path = unquote(query_first(query, {"path", "wspath", "ws-path"}).value_or(""));
    std::string host = unquote(query_first(query, {"host", "wsHost", "ws-host"}).value_or(""));
    std::string service_name = unquote(query_first(query, {"serviceName", "service-name"}).value_or(""));
    std::string network_now = as_str(proxy["network"]).value_or("");
    if (network_now == "ws") {
        Value& opts = ensure_map(proxy, "ws-opts");
        if (!path.empty()) opts["path"] = path;
        if (!host.empty()) {
            if (!opts.contains("headers") || !opts["headers"].is_object()) opts["headers"] = Value::object();
            opts["headers"]["Host"] = host;
        }
    } else if (network_now == "grpc") {
        Value& opts = ensure_map(proxy, "grpc-opts");
        if (!service_name.empty()) opts["grpc-service-name"] = service_name;
        if (auto authority = query_str(query, "authority")) opts["grpc-authority"] = *authority;
    } else if (network_now == "h2" || network_now == "http") {
        Value& opts = ensure_map(proxy, "h2-opts");
        if (!path.empty()) opts["path"] = path;
        if (!host.empty()) opts["host"] = Value::array({host});
    }
}

void apply_tls(Proxy& proxy, const Value& query, const Opt& security) {
    Opt sec_raw = security ? security : query_first(query, {"security", "tls"});
    std::string sec = ascii_lower(sec_raw.value_or(""));
    if (sec == "tls" || sec == "reality") proxy["tls"] = true;
    if (const Value* tls = get(query, "tls"); tls && value_to_bool(*tls)) proxy["tls"] = true;
    if (sec == "reality") proxy["tls"] = true;
    if (auto sni = query_first(query, {"sni", "peer", "servername"})) {
        std::string decoded = unquote(*sni);
        proxy["servername"] = decoded;
        proxy["sni"] = decoded;
    }
    if (auto fp = query_first(query, {"fp"})) proxy["client-fingerprint"] = *fp;
    if (auto alpn = query_first(query, {"alpn"})) proxy["alpn"] = split_list(*alpn);
    if (const Value* insecure =
            first_truthy({get(query, "allowInsecure"), get(query, "insecure"), get(query, "skip-cert-verify")});
        insecure && value_to_bool(*insecure)) {
        proxy["skip-cert-verify"] = true;
    }
}

void apply_reality(Proxy& proxy, const Value& query) {
    Value opts = Value::object();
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
    auto [server, port] = split_host_port(host_port, std::nullopt);
    Proxy proxy = Value::object();
    proxy["name"] = name(fragment, "ss", server, port);
    proxy["type"] = "ss";
    proxy["server"] = server;
    set_port(proxy, port);
    proxy["cipher"] = cipher;
    proxy["password"] = password;
    apply_ss_plugin(proxy, query_str(query, "plugin"));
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
        {"type", "net"}, {"path", "path"}, {"host", "host"}, {"security", "tls"},
        {"sni", "sni"},  {"alpn", "alpn"}, {"fp", "fp"},
    };
    for (const auto& [key, json_key] : mapping) {
        if (const Value* v = get(data, json_key)) query[key] = *v;
    }
    apply_tls(proxy, query, std::nullopt);
    set_transport(proxy, query, std::nullopt);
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
    UriBase b = uri_base(line);
    Proxy proxy = start_proxy(b, "vless");
    proxy["uuid"] = user(b);
    proxy["udp"] = true;
    if (auto flow = query_str(b.query, "flow")) proxy["flow"] = *flow;
    apply_tls(proxy, b.query, std::nullopt);
    set_transport(proxy, b.query, std::nullopt);
    if (auto sec = query_first(b.query, {"security"}); sec && ascii_lower(*sec) == "reality") {
        apply_reality(proxy, b.query);
    }
    return proxy;
}

Proxy parse_trojan_uri(std::string_view line) {
    UriBase b = uri_base(line);
    Proxy proxy = start_proxy(b, "trojan");
    proxy["password"] = user(b);
    proxy["udp"] = true;
    apply_tls(proxy, b.query, std::string("tls"));
    set_transport(proxy, b.query, std::nullopt);
    return proxy;
}

Proxy parse_hysteria2_uri(std::string_view line) {
    UriBase b = uri_base(line);
    Proxy proxy = start_proxy(b, "hysteria2");
    proxy["password"] = user(b);
    if (auto sni = query_str(b.query, "sni")) proxy["sni"] = unquote(*sni);
    if (auto alpn = query_str(b.query, "alpn")) proxy["alpn"] = split_list(*alpn);
    if (auto obfs = query_str(b.query, "obfs")) proxy["obfs"] = *obfs;
    if (auto op = query_first(b.query, {"obfs-password", "obfsParam"})) proxy["obfs-password"] = *op;
    if (auto ports = query_first(b.query, {"mport", "ports"})) proxy["ports"] = *ports;
    if (const Value* v = first_truthy({get(b.query, "insecure"), get(b.query, "allowInsecure")});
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
    Proxy proxy = start_proxy(b, "anytls");
    proxy["password"] = user(b);
    apply_tls(proxy, b.query, std::string("tls"));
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
    if (const Value* tls = get(options, "tls"); tls && value_to_bool(*tls)) proxy["tls"] = true;
    if (auto sni = query_first(options, {"sni", "tls-name", "servername"})) proxy["sni"] = *sni;
    if (const Value* skip = get(options, "skip-cert-verify"); skip && value_to_bool(*skip)) {
        proxy["skip-cert-verify"] = true;
    }
    if (const Value* udp = get(options, "udp"); udp && value_to_bool(*udp)) proxy["udp"] = true;
    Opt network;
    if (const Value* ws = get(options, "ws"); ws && value_to_bool(*ws)) {
        network = "ws";
    } else if (auto n = query_first(options, {"network"})) {
        network = n;
    } else if (auto t = query_first(options, {"type"}); t && (*t == "ws" || *t == "grpc" || *t == "h2" || *t == "http")) {
        network = t;
    }
    Value tq = Value::object();
    tq["type"] = opt_value(network);
    tq["path"] = opt_value(query_first(options, {"ws-path", "path"}));
    tq["host"] = opt_value(query_first(options, {"ws-host", "host"}));
    tq["serviceName"] = opt_value(query_first(options, {"grpc-service-name"}));
    set_transport(proxy, tq, network);
}

Proxy parse_named_platform(std::string_view name_text, const std::string& ptype,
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
    apply_platform_options(proxy, options, positional);
    return proxy;
}

Proxy parse_qx_platform(const std::string& ptype, const std::vector<std::string>& tokens) {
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
    apply_platform_options(proxy, options, positional);
    return proxy;
}

std::optional<Proxy> parse_platform_line(std::string_view line) {
    auto eq = line.find('=');
    if (eq == std::string_view::npos) return std::nullopt;
    std::string left(trim(line.substr(0, eq)));
    std::vector<std::string> tokens = split_csv(line.substr(eq + 1));
    if (tokens.empty()) return std::nullopt;
    std::string first = ascii_lower(trim(tokens[0]));
    static const std::vector<std::string> named = {"shadowsocks", "ss",   "shadowsocksr", "ssr",
                                                   "trojan",      "vmess", "vless",       "http",
                                                   "https",       "socks5", "socks5-tls"};
    if (std::find(named.begin(), named.end(), first) != named.end()) return parse_named_platform(left, first, tokens);
    static const std::vector<std::string> qx = {"shadowsocks", "ss",    "shadowsocksr", "ssr",   "trojan",
                                                "vmess",       "vless", "http",         "https", "socks5"};
    std::string lower_left = ascii_lower(left);
    if (std::find(qx.begin(), qx.end(), lower_left) != qx.end()) return parse_qx_platform(lower_left, tokens);
    return std::nullopt;
}

// ---------------------------------------------------------------- structured documents

bool looks_like_proxy_dict(const Value& value) {
    if (!value.is_object()) return false;
    const Value* t = get(value, "type");
    if (!t || !t->is_string()) return false;
    return value.contains("server") || ascii_lower(t->get<std::string>()) == "direct";
}

// Proxy entries are moved out of `data`; the rest of it is left as it was.
std::vector<Proxy> extract_structured_proxies(Value& data) {
    std::vector<Proxy> out;
    auto collect = [&](Value& items) {
        out.reserve(items.size());
        for (auto& p : items) {
            if (looks_like_proxy_dict(p)) out.push_back(normalize_proxy(std::move(p)));
        }
    };
    if (data.is_object()) {
        if (Value* proxies = get_mut(data, "proxies"); proxies && proxies->is_array()) {
            collect(*proxies);
            return out;
        }
        if (looks_like_proxy_dict(data)) out.push_back(normalize_proxy(std::as_const(data)));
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
