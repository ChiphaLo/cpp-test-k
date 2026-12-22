// Port of bot/src/webapi/mod.rs: request handling without network I/O.
#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

#include "koipy/bot/webapi.hpp"
#include "koipy/config/loader.hpp"
#include "koipy/config/rename.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/parser/yaml_path.hpp"
#include "koipy/strutil.hpp"
#include "koipy/value.hpp"

namespace koipy::bot::webapi {

namespace {

Value object_of(std::initializer_list<std::pair<const char*, Value>> items) {
    Value out = Value::object();
    for (const auto& [k, v] : items) out[k] = v;
    return out;
}

ApiResponse bad_request(std::string_view message, std::optional<Value> details = std::nullopt) {
    return ApiResponse::json(400, err_response(message, std::move(details)));
}

// serde_json::from_slice: strict JSON text in valid UTF-8.
std::optional<Value> parse_json(const std::string& body) {
    if (body.empty() || !is_valid_utf8(body)) return std::nullopt;
    Value parsed = Value::parse(body, nullptr, false);
    if (parsed.is_discarded()) return std::nullopt;
    return parsed;
}

std::optional<Value> parse_json_body(const ApiRequest& req, ApiResponse& error) {
    auto parsed = parse_json(req.body);
    if (!parsed) error = bad_request("invalid json body");
    return parsed;
}

Value extract_config_candidate(const Value& payload) {
    if (payload.is_object()) {
        if (const auto it = payload.find("config"); it != payload.end()) return *it;
    }
    return payload;
}

// Settings the Web API never hands out in clear text, backend tokens included
// (upstream sends them as they are). A client that read "***" and sends it back keeps the value in
// effect, so a panel can load, edit and save the whole config.
constexpr const char* kMasked = "***";

const std::vector<std::vector<std::string>>& secret_paths() {
    static const auto* const paths = new std::vector<std::vector<std::string>>{
        {"bot", "bot_token"}, {"bot", "api_hash"}, {"subscription", "age", "secretKey"}, {"webapi", "password"}};
    return *paths;
}

// Every spelling a key may take: internal (underscores), exported (dashes),
// and the old "webapp" name that apply_patch still reads.
std::vector<std::string> spellings(const std::string& key) {
    std::vector<std::string> out{key};
    std::string dashed = key;
    std::replace(dashed.begin(), dashed.end(), '_', '-');
    if (dashed != key) out.push_back(std::move(dashed));
    if (key == "webapi") out.emplace_back("webapp");
    return out;
}

template <typename Fn>
void for_each_secret(Value& node, const std::vector<std::string>& path, std::size_t depth, const Fn& fn) {
    if (!node.is_object()) return;
    for (const auto& key : spellings(path[depth])) {
        const auto it = node.find(key);
        if (it == node.end()) continue;
        if (depth + 1 == path.size()) {
            fn(*it);
        } else {
            for_each_secret(*it, path, depth + 1, fn);
        }
    }
}

// Each backend entry under slaveConfig.slaves (backends carry their own token).
template <typename Fn>
void for_each_slave(Value& dict, const Fn& fn) {
    if (!dict.is_object()) return;
    const auto config = dict.find("slaveConfig");
    if (config == dict.end() || !config->is_object()) return;
    const auto slaves = config->find("slaves");
    if (slaves == config->end() || !slaves->is_array()) return;
    for (auto& slave : *slaves) {
        if (slave.is_object()) fn(slave);
    }
}

void mask_value(Value& v) {
    if (v.is_string() && !v.get_ref<const std::string&>().empty()) v = kMasked;
}

void mask_secrets(Value& dict) {
    for (const auto& path : secret_paths()) for_each_secret(dict, path, 0, mask_value);
    for_each_slave(dict, [](Value& slave) {
        if (const auto it = slave.find("token"); it != slave.end()) mask_value(*it);
    });
}

bool is_masked(const Value& v) { return v.is_string() && v.get_ref<const std::string&>() == kMasked; }

// The live token of the backend with the same id and type, or null.
Value live_slave_token(const config::KoiConfig& cfg, const Value& slave) {
    if (!cfg.slaveConfig.slaves) return nullptr;
    const auto field = [](const Value& item, const char* key) {
        const auto it = item.find(key);
        return it == item.end() ? Value(nullptr) : *it;
    };
    for (const auto& live : *cfg.slaveConfig.slaves) {
        if (!live.is_object()) continue;
        if (field(live, "id") == field(slave, "id") && field(live, "type") == field(slave, "type")) {
            return field(live, "token");
        }
    }
    return nullptr;
}

Value current_secret(const config::KoiConfig& cfg, std::size_t index) {
    const auto optional = [](const std::optional<std::string>& v) { return v ? Value(*v) : Value(nullptr); };
    switch (index) {
        case 0: return optional(cfg.bot.bot_token);
        case 1: return optional(cfg.bot.api_hash);
        case 2: return Value(cfg.subscription.age.secretKey);
        default: return Value(cfg.webapi.password);
    }
}

// Puts the live value back wherever `candidate` still holds the mask.
void restore_secrets(Value& candidate, const config::KoiConfig& current) {
    const auto& paths = secret_paths();
    for (std::size_t i = 0; i < paths.size(); ++i) {
        for_each_secret(candidate, paths[i], 0, [&](Value& v) {
            if (is_masked(v)) v = current_secret(current, i);
        });
    }
    for_each_slave(candidate, [&](Value& slave) {
        if (const auto it = slave.find("token"); it != slave.end() && is_masked(*it)) {
            *it = live_slave_token(current, slave);
        }
    });
}

Value masked_cfg(const config::KoiConfig& cfg) {
    Value out = serialize_cfg(cfg);
    mask_secrets(out);
    return out;
}

Value clone_working_dict(const AppState& state) {
    const auto cfg = state.config();
    if (cfg->raw_config) return *cfg->raw_config;
    return serialize_cfg(*cfg);
}

// Applies `candidate` on top of the live configuration (memory only).
std::optional<ApiResponse> apply_patch_live(WebApiState& api, AppState& state, const Value& candidate) {
    std::lock_guard guard(api.lock);
    config::KoiConfig next = *state.config();
    try {
        next.apply_patch(candidate);
    } catch (const std::exception& e) {
        return bad_request("config validation failed", Value(std::string(e.what())));
    }
    state.replace_config(std::move(next));
    return std::nullopt;
}

ApiResponse config_response(const config::KoiConfig& cfg) {
    return ApiResponse::json(200, ok_response(object_of({{"config", masked_cfg(cfg)}})));
}

ApiResponse patch_config_path(WebApiState& api, AppState& state, const ApiRequest& req) {
    ApiResponse error;
    const auto payload = parse_json_body(req, error);
    if (!payload) return error;
    if (!payload->is_object()) return bad_request("payload must be a JSON object");
    std::string op;
    if (const auto it = payload->find("op"); it != payload->end() && it->is_string()) {
        op = std::string(trim(unicode_lowercase(it->get<std::string>())));
    }
    if (op != "get" && op != "set" && op != "del") return bad_request("unsupported op, expected get/set/del");
    std::string normalized;
    try {
        const auto it = payload->find("path");
        normalized = normalize_path(it == payload->end() ? nullptr : &*it);
    } catch (const std::invalid_argument& e) {
        return bad_request(e.what());
    }

    auto path_failed = [](const std::exception& e) {
        return bad_request("path operation failed", Value(std::string(e.what())));
    };
    std::optional<parser::YamlPathHandler> handler;
    try {
        Value dict = clone_working_dict(state);
        if (op == "get") mask_secrets(dict);
        handler.emplace(parser::YamlPathHandler::from_value(std::move(dict)));
    } catch (const std::exception& e) {
        return path_failed(e);
    }

    if (op == "get") {
        try {
            const Value& value = handler->get_value(normalized);
            return ApiResponse::json(200, ok_response(object_of({{"path", normalized}, {"value", value}})));
        } catch (const std::exception& e) {
            return path_failed(e);
        }
    }

    Value echoed;
    try {
        if (op == "set") {
            if (const auto it = payload->find("value"); it != payload->end()) echoed = *it;
            handler->set_value(normalized, echoed);
        } else {
            handler->del_value(normalized);
        }
    } catch (const std::exception& e) {
        return path_failed(e);
    }
    Value working = handler->data();
    restore_secrets(working, *state.config());
    try {
        (void)validate_cfg_obj(working);
    } catch (const std::exception& e) {
        return path_failed(e);
    }
    if (auto failed = apply_patch_live(api, state, working)) return std::move(*failed);
    return ApiResponse::json(200, ok_response(object_of({{"path", normalized}, {"value", echoed}})));
}

ApiResponse apply_config(WebApiState& api, AppState& state, const ApiRequest& req) {
    Value payload = parse_json(req.body).value_or(Value::object());
    std::string mode = "save_reload";
    if (payload.is_object()) {
        if (const auto it = payload.find("mode"); it != payload.end() && it->is_string()) mode = it->get<std::string>();
    }
    mode = unicode_lowercase(trim(mode));

    std::lock_guard guard(api.lock);
    const auto applied = [&] {
        return ApiResponse::json(200, ok_response(object_of({{"mode", mode}, {"applied", true}})));
    };
    if (mode == "memory_only") return applied();
    if (mode == "save") {
        const auto path = state.config_path();
        if (!path) return bad_request("save failed");
        try {
            state.config()->save(*path);
        } catch (const std::exception&) {
            return bad_request("save failed");
        }
        return applied();
    }
    if (mode == "save_reload") {
        try {
            state.commit_config(*state.config());
        } catch (const std::exception&) {
            return bad_request("save+reload failed");
        }
        return applied();
    }
    if (mode == "discard_reload") {
        const auto path = state.config_path();
        if (!path) return bad_request("discard+reload failed");
        try {
            state.replace_config(config::load_file(*path).config);
        } catch (const std::exception&) {
            return bad_request("discard+reload failed");
        }
        return applied();
    }
    return bad_request("unsupported mode, expected memory_only/save/save_reload/discard_reload");
}

ApiResponse dispatch(WebApiState& api, AppState& state, const ApiRequest& req, const config::KoiConfig& cfg) {
    const std::string method = ascii_upper(req.method);
    const std::string& path = req.path;
    if (method == "GET" && path == "/api/health") {
        return ApiResponse::json(200, ok_response(object_of({{"status", "ok"}})));
    }
    if (method == "GET" && path == "/api/config") return config_response(cfg);
    if ((method == "PUT" && path == "/api/config") || (method == "POST" && path == "/api/config/validate")) {
        ApiResponse error;
        const auto payload = parse_json_body(req, error);
        if (!payload) return error;
        Value candidate = extract_config_candidate(*payload);
        restore_secrets(candidate, cfg);
        std::optional<config::KoiConfig> trial;
        try {
            trial.emplace(validate_cfg_obj(candidate));
        } catch (const std::exception& e) {
            return bad_request("config validation failed", Value(std::string(e.what())));
        }
        if (method == "PUT") {
            if (auto failed = apply_patch_live(api, state, candidate)) return std::move(*failed);
        }
        return config_response(*trial);
    }
    if (method == "PATCH" && path == "/api/config/path") return patch_config_path(api, state, req);
    if (method == "GET" && path == "/api/config/paths") {
        const auto it = req.query.find("prefix");
        const std::string prefix = it == req.query.end() ? "$" : it->second;
        std::vector<std::string> paths;
        try {
            paths = parser::YamlPathHandler::from_value(clone_working_dict(state)).get_all_paths(prefix);
        } catch (const std::exception&) {
            return bad_request("failed to list paths");
        }
        Value list = Value::array();
        for (const auto& p : paths) list.push_back(p);
        const auto count = paths.size();
        return ApiResponse::json(200, ok_response(object_of({{"paths", std::move(list)}, {"count", count}})));
    }
    if (method == "POST" && path == "/api/config/apply") return apply_config(api, state, req);
    if (method == "GET" && path == "/api/config/schema") {
        return ApiResponse::json(200, ok_response(object_of({{"schema", schema_of(serialize_cfg(cfg))}})));
    }
    if (method == "GET" && path == "/api/config/export") {
        try {
            Value exported = config::rename_to_yaml(cfg.to_dict_value(true));
            mask_secrets(exported);
            return ApiResponse::yaml(koipy::to_yaml_string(exported));
        } catch (const std::exception&) {
            return ApiResponse::json(500, err_response("failed to serialize config"));
        }
    }
    return ApiResponse::json(404, err_response("not found"));
}

std::string client_address(const std::string& client) {
    if (client.starts_with("[")) {
        if (const auto end = client.find(']'); end != std::string::npos) return client.substr(0, end + 1);
        return client;
    }
    // IPv4 "a.b.c.d:port"; a bare address (one colon at most) is kept whole.
    const auto colon = client.rfind(':');
    if (colon == std::string::npos || client.find(':') != colon) return client;
    return client.substr(0, colon);
}

std::optional<std::string_view> find_header(const auto& headers, std::string_view name) {
    for (const auto& [k, v] : headers) {
        if (ascii_lower(k) == ascii_lower(name)) return std::string_view(v);
    }
    return std::nullopt;
}

}  // namespace

std::optional<std::string_view> ApiRequest::header(std::string_view name) const { return find_header(headers, name); }

std::optional<std::string_view> ApiResponse::header(std::string_view name) const {
    return find_header(extra_headers, name);
}

ApiResponse ApiResponse::json(std::uint16_t status, const Value& value) {
    ApiResponse resp;
    resp.status = status;
    resp.content_type = "application/json";
    try {
        resp.body = to_json_string(value, false);
    } catch (const std::exception&) {
        resp.body = "{}";
    }
    return resp;
}

ApiResponse ApiResponse::yaml(std::string body) {
    ApiResponse resp;
    resp.status = 200;
    resp.content_type = "application/x-yaml";
    resp.body = std::move(body);
    resp.extra_headers.emplace_back("Content-Disposition", "attachment; filename=config.yaml");
    return resp;
}

std::string access_password(const config::KoiConfig& cfg) { return std::string(trim(cfg.webapi.password)); }

std::string normalize_path(const Value* path) {
    if (!path || !path->is_string()) throw std::invalid_argument("path is required");
    const auto& raw = path->get_ref<const std::string&>();
    const auto trimmed = trim(raw);
    if (trimmed.empty()) throw std::invalid_argument("path is required");
    if (trimmed.front() == '$') return std::string(trimmed);
    return "$." + std::string(trimmed);
}

Value serialize_cfg(const config::KoiConfig& cfg) {
    try {
        return config::rename_to_yaml(cfg.to_dict_value(true));
    } catch (const std::exception&) {
        return Value::object();
    }
}

config::KoiConfig validate_cfg_obj(const Value& candidate) {
    if (!candidate.is_object()) throw std::invalid_argument("config payload must be a JSON object");
    config::KoiConfig trial;
    trial.apply_patch(candidate);
    return trial;
}

ApiResponse handle_request(AppState& state, WebApiState& api, const ApiRequest& req, const std::string& client,
                           double now) {
    if (ascii_upper(req.method) == "OPTIONS") {
        ApiResponse resp;
        resp.status = 204;
        return resp;
    }
    const auto cfg = state.config();
    const bool needs_auth = req.path.rfind("/api/", 0) == 0 && req.path != "/api/health";
    if (needs_auth) {
        const std::string password = access_password(*cfg);
        if (password.empty()) {
            return ApiResponse::json(503, err_response("Web API password is required by security policy"));
        }
        const auto input = req.header("X-Access-Password").value_or("");
        AuthOutcome outcome;
        {
            std::lock_guard lock(api.book_mu);
            // Count failures per address: every new connection has a new source port.
            outcome = authorize(api.book, password, input, client_address(client), now);
        }
        if (outcome.kind == AuthOutcome::Kind::Locked) {
            auto resp = ApiResponse::json(
                429, err_response("Too many authentication failures",
                                  Value("retry after " + std::to_string(outcome.retry_after) + "s")));
            resp.extra_headers.emplace_back("Retry-After", std::to_string(outcome.retry_after));
            return resp;
        }
        if (outcome.kind == AuthOutcome::Kind::Unauthorized) {
            return ApiResponse::json(401, err_response("Unauthorized"));
        }
    }
    return dispatch(api, state, req, *cfg);
}

void decorate(ApiResponse& resp, const ApiRequest& req, const config::KoiConfig& cfg) {
    const auto allowed = allowed_origins(cfg.webapi);
    for (auto& h : cors_headers(req.header("Origin"), allowed)) resp.extra_headers.push_back(std::move(h));
    for (auto& [name, value] : security_headers()) {
        bool present = false;
        for (const auto& [k, v] : resp.extra_headers) present = present || k == name;
        if (!present) resp.extra_headers.emplace_back(std::move(name), std::move(value));
    }
}

std::map<std::string, std::string> parse_query(std::string_view query) {
    std::map<std::string, std::string> out;
    std::size_t start = 0;
    while (start <= query.size()) {
        const auto end = std::min(query.find('&', start), query.size());
        const auto pair = query.substr(start, end - start);
        if (const auto eq = pair.find('='); eq != std::string_view::npos) {
            out[std::string(pair.substr(0, eq))] = std::string(pair.substr(eq + 1));
        }
        start = end + 1;
    }
    return out;
}

}  // namespace koipy::bot::webapi
