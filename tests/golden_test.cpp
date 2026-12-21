// Differential tests: every case in tests/golden/*.json was run through the
// upstream Rust koipy-core by tools/rust-oracle, which recorded the expected
// result. Here the same case runs through the C++ port and must match.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <functional>
#include <variant>
#include <span>
#include <sstream>
#include <string>

#include "koipy/cleaner/cleaner.hpp"
#include "koipy/config/loader.hpp"
#include "koipy/config/model.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/localization/color.hpp"
#include "koipy/localization/markdown.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/localization/parser.hpp"
#include "koipy/miaospeed/signature.hpp"
#include "koipy/error.hpp"
#include "koipy/miaospeed/types.hpp"
#include "koipy/miaospeed/transport.hpp"
#include "koipy/miaospeed/reverse.hpp"
#include "koipy/parser/command.hpp"
#include "koipy/parser/yaml_path.hpp"
#include "koipy/safe/safe.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/parsers.hpp"
#include "koipy/subconvert/producers.hpp"
#include "koipy/subconvert/util.hpp"
#include "koipy/types/ipcheck.hpp"
#include "koipy/types/items.hpp"
#include "koipy/types/subinfo.hpp"
#include "koipy/subconvert/yaml_dump.hpp"
#include "koipy/value.hpp"

// Bot cases live in golden_bot_cases.cpp.
std::optional<koipy::Value> run_bot_case(const std::string& op, const std::string& input, const koipy::Value& c);

namespace {

using koipy::Value;

std::string str(const Value& c, const char* key) {
    auto it = c.find(key);
    return it != c.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool flag(const Value& c, const char* key, bool def) {
    auto it = c.find(key);
    return it != c.end() && it->is_boolean() ? it->get<bool>() : def;
}

Value optional_str(const std::optional<std::string>& s) { return s ? Value(*s) : Value(nullptr); }

Value proxies_json(const std::vector<koipy::subconvert::Proxy>& proxies) {
    Value out = Value::array();
    for (const auto& p : proxies) out.push_back(p);
    return out;
}

std::vector<std::string> str_list(const Value& c, const char* key) {
    std::vector<std::string> out;
    auto it = c.find(key);
    if (it != c.end() && it->is_array()) {
        for (const auto& v : *it) {
            if (v.is_string()) out.push_back(v.get<std::string>());
        }
    }
    return out;
}

Value loc_meta(const koipy::localization::LocMetadata& meta) {
    Value spans = Value::array();
    for (const auto& sp : meta.spans) {
        Value color = sp.color ? Value{{"value", sp.color->value}, {"rgb", sp.color->is_rgb()}} : Value(nullptr);
        spans.push_back({{"text", sp.text}, {"color", color}, {"emoji_id", sp.emoji_id ? Value(*sp.emoji_id) : Value(nullptr)}});
    }
    auto semantic = meta.semantic_color();
    return {{"text", meta.text}, {"spans", spans}, {"semantic", optional_str(semantic)}};
}

Value entity_json(const koipy::localization::TextEntity& e) {
    using T = koipy::localization::EntityKind::Type;
    Value kind;
    switch (e.kind.type) {
        case T::Bold: kind = {{"type", "Bold"}}; break;
        case T::Italic: kind = {{"type", "Italic"}}; break;
        case T::Underline: kind = {{"type", "Underline"}}; break;
        case T::Strike: kind = {{"type", "Strike"}}; break;
        case T::Spoiler: kind = {{"type", "Spoiler"}}; break;
        case T::Code: kind = {{"type", "Code"}}; break;
        case T::Pre: kind = {{"type", "Pre"}, {"language", e.kind.language}}; break;
        case T::Blockquote: kind = {{"type", "Blockquote"}, {"collapsed", e.kind.collapsed}}; break;
        case T::TextUrl: kind = {{"type", "TextUrl"}, {"url", e.kind.url}}; break;
        case T::MentionName: kind = {{"type", "MentionName"}, {"user_id", e.kind.user_id}}; break;
    }
    kind["offset"] = e.offset;
    kind["length"] = e.length;
    return kind;
}

Value config_summary(const koipy::config::KoiConfig& cfg) {
    using namespace koipy::config;
    Value slaves = Value::array();
    for (const auto& s : cfg.slaveConfig.parsed_slaves()) {
        if (const auto* m = std::get_if<MiaoSpeedSlave>(&s)) {
            slaves.push_back({{"kind", "miaospeed"}, {"unsafe", m->is_unsafe()}, {"ready", m->ready()},
                              {"reverse", m->is_reverse()}, {"key", m->transport_key()}});
        } else {
            const auto& a = std::get<AiohttpWsSlave>(s);
            slaves.push_back({{"kind", "websocket"}, {"id", optional_str(a.id)}, {"path", a.path}});
        }
    }
    Value scripts = Value::array();
    for (const auto& script : cfg.scripts()) scripts.push_back(script.name);
    return {{"yaml", cfg.to_yaml_string()},
            {"yaml_plain", cfg.to_yaml_string_with(false, false)},
            {"json", cfg.to_json_string()},
            {"safe", cfg.safe_copy().to_yaml_string_with(false, true)},
            {"display", cfg.runtime.to_display({"pingURL"})},
            {"slaves", slaves},
            {"admins", admin_ids(cfg.admin)},
            {"scripts", scripts},
            {"islocal", cfg.subconverter.islocal()},
            {"age_key", cfg.subscription.age.effective_secret_key()}};
}

Value item_json(const koipy::types::ItemType& item) {
    Value script = nullptr;
    if (item.script) {
        script = {{"type", item.script->type}, {"name", item.script->name}, {"rank", item.script->rank},
                  {"content", item.script->content}};
    }
    return {{"name", item.name}, {"script", script}};
}

Value str_span(std::span<const std::string_view> items) {
    Value out = Value::array();
    for (auto s : items) out.push_back(std::string(s));
    return out;
}

Value str_list_value(const Value& c, const char* key) {
    Value out = Value::array();
    if (auto it = c.find(key); it != c.end() && it->is_array()) {
        for (const auto& v : *it)
            if (v.is_string()) out.push_back(v);
    }
    return out;
}

// Runs `fn` from the repository root with SSL_CERT_FILE unset, so relative
// TLS paths and the bundled CA resolve as they do for the oracle.
template <class F>
Value in_repo_root(F&& fn) {
    const auto root = std::filesystem::path(KOIPY_RESOURCES_DIR).parent_path();
    const auto old_cwd = std::filesystem::current_path();
    std::optional<std::string> old_cert;
    if (const char* v = std::getenv("SSL_CERT_FILE")) old_cert = v;
    ::unsetenv("SSL_CERT_FILE");
    std::filesystem::current_path(root);
    Value out;
    try {
        out = fn();
    } catch (...) {
        std::filesystem::current_path(old_cwd);
        if (old_cert) ::setenv("SSL_CERT_FILE", old_cert->c_str(), 1);
        throw;
    }
    std::filesystem::current_path(old_cwd);
    if (old_cert) ::setenv("SSL_CERT_FILE", old_cert->c_str(), 1);
    return koipy::load_json(koipy::replace_all(koipy::to_json_string(out, false), root.string() + "/", "{ROOT}/"));
}

Value run_transport_case(const std::string& op, const std::string& input, const Value& c) {
    namespace ms = koipy::miaospeed;
    auto opt_str = [&](const char* key) -> std::optional<std::string> {
        auto it = c.find(key);
        if (it == c.end() || !it->is_string()) return std::nullopt;
        return it->get<std::string>();
    };
    if (op == "ms_endpoint") {
        try {
            const auto ep = ms::MiaoSpeedEndpoint::from_address(opt_str("address"), opt_str("path"));
            return {{"host", ep.host}, {"port", ep.port}, {"path", ep.path},
                    {"url_host", ep.url_host()}, {"ws", ep.ws_url("ws")}, {"wss", ep.ws_url("wss")}};
        } catch (const koipy::Error& e) {
            return {{"error", e.what()}};
        }
    }
    if (op == "ms_is_local") return ms::is_local_address(input);
    if (op == "ms_reverse") {
        const Value parsed = koipy::load_json(input);
        auto err = [](const ms::ReverseDecodeError& e) { return Value{{"silent", e.silent}, {"message", e.message}}; };
        Value frame, reply;
        auto f = ms::decode_reverse_frame(parsed);
        if (auto* ok = std::get_if<ms::ReverseFrame>(&f))
            frame = {{"wire", koipy::to_json_string(ms::reverse_frame_wire_value(*ok), false)}};
        else
            frame = {{"error", err(std::get<ms::ReverseDecodeError>(f))}};
        auto r = ms::decode_reverse_reply(parsed);
        if (auto* ok = std::get_if<ms::ReverseScaleAck>(&r))
            reply = {{"wire", ok->to_json()}};
        else
            reply = {{"error", err(std::get<ms::ReverseDecodeError>(r))}};
        const ms::ReverseSigner signer{str(c, "token"), str(c, "build_token")};
        return {{"frame", frame}, {"reply", reply}, {"hello_sign", signer.hello(str(c, "nonce"), str(c, "ts"))},
                {"ack_sign", signer.ack(str(c, "nonce"))}};
    }
    if (op == "ms_ssl_param") {
        return in_repo_root([&]() -> Value {
            ms::MiaoSpeedTlsConfig cfg;
            cfg.tls = flag(c, "tls", false);
            cfg.mtls = flag(c, "mtls", false);
            cfg.skip_cert_verify = flag(c, "skip", false);
            cfg.client_cert_file = str(c, "cert");
            cfg.client_key_file = str(c, "key");
            cfg.ca_cert_file = str(c, "ca");
            const ms::MiaoSpeedSslContextFactory factory{cfg, input};
            const std::string scheme(factory.scheme());
            try {
                const auto param = factory.create_ssl_param();
                if (!param) return {{"scheme", scheme}, {"param", nullptr}};
                return {{"scheme", scheme},
                        {"param",
                         {{"check_hostname", param->check_hostname},
                          {"verify_disabled", param->verify_disabled},
                          {"use_system_roots", param->use_system_roots},
                          {"ca_files", param->ca_files.size()},
                          {"client_cert", param->client_cert_file.has_value()},
                          {"client_key", param->client_key_file.has_value()}}}};
            } catch (const koipy::Error& e) {
                return {{"scheme", scheme}, {"error", e.what()}};
            }
        });
    }
    if (auto bot = run_bot_case(op, input, c)) return *bot;
    throw std::logic_error("unknown op " + op);
}

Value run_miaospeed_case(const std::string& op, const std::string& input, const Value& c) {
    using namespace koipy;
    namespace ms = koipy::miaospeed;
    auto opt = [&](const char* key) -> const Value* {
        auto it = c.find(key);
        return it == c.end() ? nullptr : &*it;
    };
    auto compact = [](const Value& v) { return to_json_string(v, false); };
    if (op == "ms_request") {
        auto req = ms::SlaveRequest::from_obj(load_json(input));
        if (const Value* extra = opt("extra")) req.apply_extra(extra);
        if (const Value* raw = opt("extra_raw")) {
            const Value extra = load_json(raw->get<std::string>());
            req.apply_extra(&extra);
        }
        const auto signed_req = req.signed_with(str(c, "token"), str(c, "build_token"));
        return {{"json", req.to_json()},
                {"wire", compact(req.to_wire_value())},
                {"signed", signed_req.to_json()},
                {"challenge", signed_req.Challenge}};
    }
    if (op == "ms_response") return compact(ms::SlaveResponse::from_obj(load_json(input)).to_wire_value());
    if (op == "ms_scheme") return compact(ms::MiaoSpeedSchemeData::from_obj(load_json(input)).to_wire_value());
    if (op == "ms_configs") {
        ms::SlaveRequestConfigs cfg;
        if (const Value* option = opt("option")) {
            config::SlaveOption parsed;
            serde::de(*option, parsed);
            cfg = ms::SlaveRequestConfigs::from_option(parsed);
        } else {
            cfg = ms::SlaveRequestConfigs::from_obj(load_json(input));
        }
        if (const Value* rt = opt("runtime")) {
            ms::SlaveRuntimeOption runtime;
            auto s_opt = [&](const char* k) -> std::optional<std::string> {
                auto it = rt->find(k);
                if (it != rt->end() && it->is_string()) return it->get<std::string>();
                return std::nullopt;
            };
            auto i_opt = [&](const char* k) -> std::optional<std::int64_t> {
                auto it = rt->find(k);
                if (it != rt->end() && it->is_number_integer()) return it->get<std::int64_t>();
                return std::nullopt;
            };
            runtime.pingURL = s_opt("pingURL");
            for (const auto& f : str_list_value(*rt, "speedFiles")) runtime.speedFiles.push_back(f.get<std::string>());
            runtime.speedThreads = i_opt("speedThreads");
            runtime.stunURL = s_opt("stunURL");
            runtime.duration = i_opt("duration");
            if (auto it = rt->find("enableDNSInject"); it != rt->end() && it->is_boolean())
                runtime.enableDNSInject = it->get<bool>();
            cfg.merge_runtime(&runtime, opt("dns"), opt("hosts"));
        }
        Value check = nullptr;
        if (flag(c, "check", true)) {
            try {
                cfg.check();
            } catch (const koipy::Error& e) {
                check = e.what();
            }
        }
        return {{"check", check}, {"wire", compact(cfg.to_wire_value())}};
    }
    if (op == "ms_dns") {
        const ms::MihomoDnsInjector injector(opt("dns"), opt("hosts"));
        std::vector<Value> servers;
        if (const Value* list = opt("servers")) servers.assign(list->begin(), list->end());
        Value flags = Value::array();
        for (const auto& s : servers) flags.push_back(ms::MihomoDnsInjector::is_token(s));
        Value token;
        try {
            token = {{"Ok", injector.encode_token()}};
        } catch (const koipy::Error& e) {
            token = {{"Err", e.what()}};
        }
        return {{"token", token}, {"applied", injector.apply(servers, flag(c, "enabled", true))}, {"is_token", flags}};
    }
    if (op == "ms_matrix") {
        return {{"type", std::string(ms::matrix_type_str(ms::matrix_type_from_wire(input)))},
                {"vendor", std::string(ms::vendor_type_str(ms::vendor_type_from_wire(input)))},
                {"script", std::string(ms::script_type_str(ms::script_type_from_wire(input)))}};
    }
    return run_transport_case(op, input, c);
}

Value run_types_case(const std::string& op, const std::string& input, const Value& c) {
    using namespace koipy;
    using namespace koipy::types;
    auto num = [&](const char* key, double fallback) {
        auto it = c.find(key);
        return it != c.end() && it->is_number() ? it->get<double>() : fallback;
    };
    if (op == "format_ms") return NetworkMetrics::format_ms(num("ms", std::nan("")));
    if (op == "metrics") {
        NetworkMetricResult result;
        try {
            serde::de(load_json(input), result);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::string("invalid metrics: ") + e.what());
        }
        Value flags = Value::array();
        for (const auto& m : result.metrics) flags.push_back({m.available(), m.counts_as_failure(), m.is_present()});
        return {{"json", result.to_json()}, {"truthy", result.is_truthy()}, {"flags", flags}};
    }
    if (op == "subinfo") {
        const SubInfo info = SubInfo::from_obj(load_json(input));
        const double now = num("now", 0.0);
        const auto [d, h, m] = info.diff_at(now);
        Value out = {{"info", serde::ser(info)},
                     {"expired_at", info.expired_at(now)},
                     {"diff", {d, h, m}},
                     {"fmt", {info.format_upload(), info.format_download(), info.format_total(), info.format_used(),
                              info.format_remain()}},
                     {"units", {SubInfo::get_uint(info.upload).first, SubInfo::get_uint(info.used).first}}};
        if (info.expire <= 0.0) {
            const auto lang = str(c, "lang");
            const auto pack = lang.empty() ? localization::LanguagePack{}
                                           : localization::LanguagePack::from_yaml_file(
                                                 std::string(KOIPY_RESOURCES_DIR) + "/localization/" + lang);
            out["pretty"] = info.pretty_str(pack);
            out["expstr"] = info.expstr();
        }
        return out;
    }
    if (op == "py_round") {
        const double v = num("value", 0.0);
        return {py_round(v), py_round1(v)};
    }
    if (op == "builtin_item") {
        const auto merged = merge_item_by_name(input);
        return {{"item", item_json(ItemType::from_name(input))},
                {"uspeed", is_uspeed_item(input)},
                {"speed", is_speed_item(input)},
                {"geo", is_geo_item(input)},
                {"ping", is_ping_item(input)},
                {"builtin", is_builtin_item(input)},
                {"merged", merged ? item_json(*merged) : Value(nullptr)},
                {"preset", str_span(BuiltinItemPresetCatalog::items(input))},
                {"command", str_span(BuiltinItemPresetCatalog::command_names(input))}};
    }
    if (op == "item_from_script") {
        std::vector<config::Script> scripts;
        serde::de(load_json(input), scripts);
        std::vector<ItemType> resolved;
        for (const auto& s : scripts) resolved.push_back(ItemType::from_script(s));
        const auto found = script_item_from_scripts(str(c, "name"), scripts);
        sort_items_by_rank(resolved);
        Value sorted = Value::array();
        for (const auto& i : resolved) sorted.push_back(item_json(i));
        return {{"sorted", sorted}, {"found", found ? item_json(*found) : Value(nullptr)}};
    }
    return run_miaospeed_case(op, input, c);
}

Value run_case(const Value& c) {
    using namespace koipy;
    const auto op = str(c, "op");
    const auto input = str(c, "input");
    auto cfg_of = [&]() {
        auto it = c.find("cfg");
        return it == c.end() ? config::SubConverterCfg{} : config::SubConverterCfg::from_value(*it);
    };

    if (op == "urlsplit") {
        auto u = subconvert::urlsplit(input);
        Value out = Value::object();
        out["scheme"] = u.scheme;
        out["username"] = optional_str(u.username);
        out["password"] = optional_str(u.password);
        out["hostname"] = u.hostname;
        out["port"] = u.port ? Value(*u.port) : Value(nullptr);
        out["path"] = u.path;
        out["query"] = u.query;
        out["fragment"] = u.fragment;
        return out;
    }
    if (op == "parse_line") return subconvert::parse_line(input);
    if (op == "parse_subscription") return proxies_json(subconvert::parse_subscription(input, flag(c, "strict", false)));
    if (op == "convert") return subconvert::convert(input, str(c, "target"), flag(c, "strict", false));
    if (op == "yaml_dump") {
        subconvert::YamlDumpOptions options;
        options.allow_unicode = flag(c, "allow_unicode", true);
        options.sort_keys = flag(c, "sort_keys", false);
        return subconvert::yaml_dump(load_yaml(input), options);
    }
    if (op == "infer_value") {
        auto v = parser::infer_and_parse_value(input);
        Value out = Value::object();
        out["value"] = v;
        out["type"] = parser::value_type_display(parser::detect_type(v));
        return out;
    }
    if (op == "parse_command") {
        // try_parse_command must agree with parse_command on every case.
        auto tried = parser::try_parse_command(input);
        if (!tried) EXPECT_THROW(parser::parse_command(input), std::invalid_argument) << input;
        auto p = parser::parse_command(input);
        EXPECT_TRUE(tried && tried->operation == p.operation && tried->path == p.path && tried->value == p.value)
            << input;
        Value out = Value::object();
        out["operation"] = p.operation;
        out["path"] = p.path;
        out["value"] = p.value;
        return out;
    }
    if (op == "yaml_path") {
        auto handler = parser::YamlPathHandler::from_yaml(str(c, "yaml"));
        Value results = Value::array();
        parser::YamlCommandExecutor exec(handler);
        for (const auto& cmd : c.value("commands", Value::array())) {
            auto r = exec.execute(cmd.get<std::string>());
            Value item = Value::object();
            item["ok"] = r.ok;
            item["message"] = r.message;
            item["value"] = r.value ? *r.value : Value(nullptr);
            results.push_back(std::move(item));
        }
        Value out = Value::object();
        out["results"] = std::move(results);
        out["data"] = handler.data();
        out["paths"] = handler.get_all_paths("");
        return out;
    }
    if (op == "b64decode_text") return subconvert::b64decode_text(input);
    if (op == "parse_query") return subconvert::parse_query(input);
    if (op == "split_csv") return subconvert::split_csv(input);
    if (op == "parse_command_option") return cleaner::parse_command_option(input);
    if (op == "parse_site") return cleaner::parse_site(input);
    if (op == "parse_url") {
        if (c.contains("cfg")) {
            auto cfg = cfg_of();
            return optional_str(cleaner::parse_url(input, &cfg));
        }
        return optional_str(cleaner::parse_url(input));
    }
    if (op == "sub_convert") return cleaner::sub_convert(input, cfg_of());
    if (op == "protocol_join") return cleaner::protocol_join(input, cfg_of());
    if (op == "hide_sensitive_address") return cleaner::hide_sensitive_address(input);
    if (op == "is_valid_path") return cleaner::is_valid_path(input);
    if (op == "remove_mentions") {
        std::vector<std::string> names;
        for (const auto& n : c.value("usernames", Value::array())) names.push_back(n.get<std::string>());
        auto r = cleaner::ArgCleaner::remove_standalone_mentions(input, names);
        return r ? Value(*r) : Value(nullptr);
    }
    if (op == "getarg") return cleaner::ArgCleaner::getarg(input, str(c, "sep"));
    if (op == "age_decrypt") return utf8_lossy(safe::decrypt_age_if_needed(input, str(c, "key")));
    if (op == "age_decrypt_sha256") {
        auto out = safe::decrypt_age_if_needed(input, str(c, "key"));
        Value v = Value::object();
        v["len"] = out.size();
        v["sha256"] = safe::sha256_32bytes(utf8_lossy(out));
        return v;
    }
    if (op == "fernet_decrypt") return utf8_lossy(safe::fernet_decrypt(input, str(c, "key")));
    if (op == "xor_text") {
        Value arr = Value::array();
        for (unsigned char b : safe::xor_text(input, str(c, "key"))) arr.push_back(b);
        return arr;
    }
    if (op == "gen_xor_key") return safe::gen_xor_key();
    if (op == "sha256_32bytes") return safe::sha256_32bytes(input);
    if (op == "yaml_roundtrip") return to_yaml_string(load_yaml(input));
    if (op == "config_load") return config_summary(config::KoiConfig::from_yaml_str(input));
    if (op == "config_patch") {
        auto cfg = config::KoiConfig::from_yaml_str(input);
        cfg.apply_patch(load_yaml(str(c, "patch")));
        return cfg.to_yaml_string_with(false, true);
    }
    if (op == "redact_token") return config::redact_token(input);
    if (op == "pixel_threshold") {
        auto p = config::Pixel::from_threshold(input);
        return Value::array({p.width, p.height});
    }
    if (op == "sort_alias") {
        auto alias = config::sort_alias(input);
        return alias ? Value(std::string(*alias)) : Value(nullptr);
    }
    if (op == "speed_format") return std::string(config::speed_format_from_str(input));
    if (op == "log_level_no") {
        auto no = config::log_level_no(input);
        if (!no) return nullptr;
        if (std::isinf(*no)) return "inf";
        return *no;
    }
    if (op == "credentials") {
        auto cfg = config::KoiConfig::from_yaml_str(input);
        auto creds = config::BotCredentials::from_config(cfg.bot);
        return {{"api_id", creds.api_id}, {"api_hash", creds.api_hash}, {"bot_token", creds.bot_token},
                {"redacted", creds.redacted_token()}};
    }
    if (op == "loc_parse") return loc_meta(localization::parse_loc(input, str_list(c, "args")));
    if (op == "format_args") return localization::format_args(input, str_list(c, "args"));
    if (op == "color_parse") return optional_str(localization::color::parse(input));
    if (op == "markdown") {
        auto [text, entities] = localization::parse_markdown(input, flag(c, "strict", true));
        Value list = Value::array();
        for (const auto& e : entities) list.push_back(entity_json(e));
        return {{"text", text}, {"entities", list}};
    }
    if (op == "pack_load") {
        auto pack = localization::LanguagePack::from_yaml_str(input);
        Value entries = Value::array();
        for (const auto& k : pack.keys()) entries.push_back(Value::array({k, *pack.get(k)}));
        return {{"entries", entries}, {"yaml", pack.to_yaml()}, {"render", loc_meta(pack.render(str(c, "key"), str_list(c, "args")))}};
    }
    if (op == "hash_ms") return miaospeed::hash_ms(str(c, "build_token"), str(c, "token"), input);
    return run_types_case(op, input, c);
}

// Messages that embed a third-party parser's diagnostics (serde_yaml /
// serde_json in Rust, libyaml / nlohmann in C++) only need to agree up to
// the first colon; the rest is library-specific wording.
bool error_matches(const std::string& expected, const std::string& actual) {
    for (const char* loose : {"Invalid YAML content:", "invalid vmess json:", "Error executing command: Invalid YAML",
                              "invalid metrics:"}) {
        const std::string prefix(loose);
        if (expected.rfind(prefix, 0) == 0) return actual.rfind(prefix, 0) == 0;
    }
    return expected == actual;
}

// Round-trip through text so integer/float representations compare by value.
Value normalize(const Value& v) { return koipy::load_json(koipy::to_json_string(v, false)); }

class GoldenTest : public ::testing::TestWithParam<std::string> {};

TEST_P(GoldenTest, MatchesRustOracle) {
    const auto path = std::filesystem::path(KOIPY_GOLDEN_DIR) / (GetParam() + ".json");
    std::ifstream in(path);
    ASSERT_TRUE(in) << path;
    std::stringstream buffer;
    buffer << in.rdbuf();
    const Value cases = koipy::load_json(buffer.str());
    ASSERT_TRUE(cases.is_array());
    int index = 0;
    for (const auto& c : cases) {
        SCOPED_TRACE("case #" + std::to_string(index++) + " op=" + str(c, "op") + " input=" + str(c, "input").substr(0, 120));
        const auto& expected = c.at("expected");
        // A known, documented divergence from upstream (see README): the case
        // stays in the corpus as a record but is not compared.
        if (c.contains("divergence")) continue;
        if (expected.contains("err")) {
            const bool yaml_parse_error = str(c, "op") == "yaml_dump";
            try {
                auto actual = run_case(c);
                ADD_FAILURE() << "expected error '" << expected["err"].get<std::string>() << "' but got "
                              << koipy::to_json_string(actual, false);
            } catch (const std::exception& e) {
                if (!yaml_parse_error) {
                    EXPECT_TRUE(error_matches(expected["err"].get<std::string>(), e.what()))
                        << "expected error: " << expected["err"].get<std::string>() << "\n  actual error: " << e.what();
                }
            }
            continue;
        }
        try {
            auto actual = normalize(run_case(c));
            const auto& want = expected.at("ok");
            EXPECT_EQ(actual, want) << "expected: " << koipy::to_json_string(want, true)
                                    << "\n  actual: " << koipy::to_json_string(actual, true);
        } catch (const std::exception& e) {
            ADD_FAILURE() << "unexpected error: " << e.what();
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Upstream, GoldenTest,
                         ::testing::Values("subconvert_parse_line", "subconvert_subscription", "subconvert_convert",
                                           "subconvert_util", "yaml_dump", "parser", "cleaner", "safe", "yaml",
                                           "config", "localization", "types", "miaospeed", "transport", "reverse", "bot_base", "bot_cmd",
                                           "cleaner_result", "cleaner_clash", "bot_request", "bot_task_types", "bot_task_builder", "bot_router", "bot_selector", "bot_pipeline", "bot_views", "bot_progress", "export_logo", "export_draw", "export_metrics", "export_anime", "export_result"));

}  // namespace
