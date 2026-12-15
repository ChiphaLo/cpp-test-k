#include "koipy/config/model.hpp"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>

#include "koipy/config/rename.hpp"
#include "koipy/error.hpp"
#include "koipy/strutil.hpp"

namespace koipy::config {

namespace fs = std::filesystem;

std::optional<std::string_view> sort_alias(std::string_view raw) {
    struct Entry {
        std::string_view key;
        std::string_view value;
    };
    static constexpr Entry kTable[] = {
        {"订阅原序", SORT_ORIGIN},
        {"HTTP升序", SORT_HTTP},
        {"HTTP降序", SORT_HTTP_R},
        {"平均速度升序", SORT_AVERAGE_SPEED},
        {"平均速度降序", SORT_AVERAGE_SPEED_R},
        {"最大速度升序", SORT_MAX_SPEED},
        {"最大速度降序", SORT_MAX_SPEED_R},
        {"RTT升序", SORT_RTT},
        {"RTT降序", SORT_RTT_R},
        {"origin", SORT_ORIGIN},
        {"o", SORT_ORIGIN},
        {"rh", SORT_HTTP_R},
        {"rhttp", SORT_HTTP_R},
        {"h", SORT_HTTP},
        {"http", SORT_HTTP},
        {"as", SORT_AVERAGE_SPEED},
        {"aspeed", SORT_AVERAGE_SPEED},
        {"ras", SORT_AVERAGE_SPEED_R},
        {"arspeed", SORT_AVERAGE_SPEED_R},
        {"raspeed", SORT_AVERAGE_SPEED_R},
        {"ms", SORT_MAX_SPEED},
        {"mspeed", SORT_MAX_SPEED},
        {"rms", SORT_MAX_SPEED_R},
        {"rmspeed", SORT_MAX_SPEED_R},
        {"mrspeed", SORT_MAX_SPEED_R},
        {"rtt", SORT_RTT},
        {"rrtt", SORT_RTT_R},
    };
    for (const auto& entry : kTable) {
        if (entry.key == raw) return entry.value;
    }
    return std::nullopt;
}

std::string_view speed_format_from_str(std::string_view raw) {
    if (raw == SPEED_FORMAT_BYTE_BINARY) return SPEED_FORMAT_BYTE_BINARY;
    if (raw == SPEED_FORMAT_BIT_BINARY) return SPEED_FORMAT_BIT_BINARY;
    if (raw == SPEED_FORMAT_BIT_DECIMAL) return SPEED_FORMAT_BIT_DECIMAL;
    return SPEED_FORMAT_BYTE_DECIMAL;
}

bool is_valid_log_level(std::string_view level) { return log_level_no(level).has_value(); }

std::optional<double> log_level_no(std::string_view level) {
    if (level == LOG_DISABLE) return std::numeric_limits<double>::infinity();
    if (level == LOG_DEBUG) return 10.0;
    if (level == LOG_INFO) return 20.0;
    if (level == LOG_WARNING) return 30.0;
    if (level == LOG_ERROR) return 40.0;
    if (level == LOG_CRITICAL) return 50.0;
    return std::nullopt;
}

bool SubConverterCfg::islocal() const {
    // Rust uses Unicode to_lowercase(); "builtin" is ASCII, so ASCII folding
    // decides the same for every input except the few non-ASCII characters
    // whose lowercase is ASCII (e.g. the Kelvin sign). Documented divergence.
    return ascii_lower(mode) == "builtin";
}

SubConverterCfg SubConverterCfg::from_value(const Value& value) { return serde::from_value<SubConverterCfg>(value); }

std::string AgeCfg::effective_secret_key() const { return std::string(trim(secretKey)); }

namespace {

std::string py_bool(bool value) { return value ? "True" : "False"; }

std::string py_repr_str(const std::string& value) {
    std::string escaped = replace_all(value, "\\", "\\\\");
    if (contains(escaped, "'") && !contains(escaped, "\"")) {
        return "\"" + replace_all(escaped, "\"", "\\\"") + "\"";
    }
    return "'" + replace_all(escaped, "'", "\\'") + "'";
}

std::string py_str_list(const std::vector<std::string>& values) {
    std::string out = "[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out += ", ";
        out += py_repr_str(values[i]);
    }
    return out + "]";
}

}  // namespace

std::string RuntimeCfg::to_display(const std::vector<std::string>& masked) const {
    std::vector<std::string> lines;
    auto add = [&](const std::string& name, const std::optional<std::string>& value) {
        if (!value) return;
        bool hide = std::find(masked.begin(), masked.end(), name) != masked.end();
        lines.push_back("\r" + name + "=" + (hide ? std::string("***") : *value));
    };
    auto num = [](const std::optional<std::int64_t>& v) {
        return v ? std::optional<std::string>(std::to_string(*v)) : std::nullopt;
    };
    auto flag = [](const std::optional<bool>& v) { return v ? std::optional<std::string>(py_bool(*v)) : std::nullopt; };
    add("pingURL", pingURL);
    add("speedFiles", speedFiles ? std::optional<std::string>(py_str_list(*speedFiles)) : std::nullopt);
    add("speedNodes", num(speedNodes));
    add("speedThreads", num(speedThreads));
    add("ipstack", flag(ipstack));
    add("duration", num(duration));
    add("entrance", flag(entrance));
    add("includeFilter", includeFilter);
    add("excludeFilter", excludeFilter);
    add("sort", sort);
    add("output", output);
    add("realtime", flag(realtime));
    add("disableSubCvt", flag(disableSubCvt));
    add("protectContent", flag(protectContent));
    add("enableDNSInject", flag(enableDNSInject));
    std::string joined;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i) joined += "\n";
        joined += lines[i];
    }
    return "RuntimeCFG(" + joined + ")";
}

RuntimeCfg RuntimeCfg::null() {
    RuntimeCfg r;
    r.pingURL.reset();
    r.speedFiles.reset();
    r.speedNodes.reset();
    r.speedThreads.reset();
    r.ipstack.reset();
    r.duration.reset();
    r.entrance.reset();
    r.includeFilter.reset();
    r.excludeFilter.reset();
    r.sort.reset();
    r.output.reset();
    r.realtime.reset();
    r.disableSubCvt.reset();
    r.protectContent.reset();
    r.enableDNSInject.reset();
    return r;
}

void de_color_label(const Value& v, double& out) {
    if (v.is_number_float()) {
        out = v.get<double>();
    } else if (v.is_number_unsigned()) {
        out = static_cast<double>(v.get<std::uint64_t>());
    } else if (v.is_number_integer()) {
        out = static_cast<double>(v.get<std::int64_t>());
    } else if (v.is_boolean()) {
        out = v.get<bool>() ? 1.0 : 0.0;
    } else {
        out = 0.0;
    }
}

void de_color_alpha(const Value& v, std::int64_t& out) {
    if (v.is_number_unsigned()) {
        auto u = v.get<std::uint64_t>();
        // Number::as_i64 fails above i64::MAX; as_f64 then saturates the cast.
        out = u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
                  ? std::numeric_limits<std::int64_t>::max()
                  : static_cast<std::int64_t>(u);
    } else if (v.is_number_integer()) {
        out = v.get<std::int64_t>();
    } else if (v.is_number_float()) {
        out = number_as_i64(v).value_or(255);
    } else if (v.is_boolean()) {
        out = v.get<bool>() ? 1 : 0;
    } else {
        out = 255;
    }
}

Pixel Pixel::from_threshold(std::string_view raw) {
    Pixel pixel;
    auto x = raw.find('x');
    if (x == std::string_view::npos) return pixel;
    if (auto w = parse_i64(trim(raw.substr(0, x))); w && *w > 0) pixel.width = *w;
    if (auto h = parse_i64(trim(raw.substr(x + 1))); h && *h > 0) pixel.height = *h;
    return pixel;
}

std::string MiaoSpeedSlave::transport_key() const {
    return std::string(trim(id ? *id : comment));
}

bool MiaoSpeedSlave::is_unsafe() const {
    if (is_reverse()) return !reverseTLS;
    std::string addr = address.value_or("");
    if (contains(addr, "127.0.0.1") || contains(addr, "localhost")) return false;
    return !tls || skipCertVerify;
}

bool MiaoSpeedSlave::ready() const {
    if (is_reverse()) return !transport_key().empty() && token && !token->empty();
    return id && type && address && token;
}

namespace {

std::string type_of(const Value& item) {
    if (const Value* t = get(item, "type"); t && t->is_string()) return t->get<std::string>();
    return "";
}

Value id_of(const Value& item) {
    if (const Value* t = get(item, "id")) return *t;
    return Value(nullptr);
}

void merge_patch(Value& base, const Value& patch);

// Merges backend entries by id and type; incoming fields take precedence.
void merge_slave_entries(std::vector<Value>& existing, const std::vector<Value>& incoming) {
    for (const auto& item : incoming) {
        if (!item.is_object()) continue;
        std::string slave_type = type_of(item);
        if (slave_type != "miaospeed" && slave_type != "fulltclash") continue;
        Value slave_id = id_of(item);
        auto position = std::find_if(existing.begin(), existing.end(), [&](const Value& candidate) {
            return candidate.is_object() && id_of(candidate) == slave_id && type_of(candidate) == slave_type;
        });
        if (position != existing.end()) {
            merge_patch(*position, item);
        } else {
            existing.push_back(item);
        }
    }
}

std::optional<ParsedSlave> parse_slave(const Value& item) {
    if (!item.is_object()) return std::nullopt;
    std::string slave_type = type_of(item);
    try {
        if (slave_type == "miaospeed") return serde::from_value<MiaoSpeedSlave>(item);
        if (slave_type == "fulltclash") {
            auto slave = serde::from_value<AiohttpWsSlave>(item);
            slave.option = Value::object();
            return slave;
        }
    } catch (const serde::DeError&) {
    }
    return std::nullopt;
}

void merge_entry(Value& base_map, const std::string& key, const Value& patch_value) {
    if ((key == "allowOrigins" || key == "dnsServer") && patch_value.is_array() && patch_value.empty()) return;
    if (Value* existing = get_mut(base_map, key)) {
        merge_patch(*existing, patch_value);
    } else {
        base_map[key] = patch_value;
    }
}

void merge_slaves(Value& slave_base, const Value& patch_value) {
    if (!patch_value.is_array()) return;
    if (!get(slave_base, "slaves")) slave_base["slaves"] = Value::array();
    Value& slot = slave_base["slaves"];
    if (!slot.is_array()) return;
    std::vector<Value> existing(slot.begin(), slot.end());
    std::vector<Value> incoming(patch_value.begin(), patch_value.end());
    merge_slave_entries(existing, incoming);
    slot = Value(existing);
}

void merge_slave_config(Value& base_map, const Value& patch_value) {
    if (!patch_value.is_object()) {
        base_map["slaveConfig"] = patch_value;
        return;
    }
    if (!get(base_map, "slaveConfig")) base_map["slaveConfig"] = Value::object();
    Value& slave_base = base_map["slaveConfig"];
    if (!slave_base.is_object()) return;
    for (auto it = patch_value.begin(); it != patch_value.end(); ++it) {
        if (it.key() == "slaves") {
            merge_slaves(slave_base, it.value());
        } else {
            merge_entry(slave_base, it.key(), it.value());
        }
    }
}

// Deep merge for apply_patch: mappings merge level by level, anything else is replaced.
void merge_patch(Value& base, const Value& patch) {
    if (!base.is_object() || !patch.is_object()) {
        base = patch;
        return;
    }
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        if (it.key() == "slaveConfig") {
            merge_slave_config(base, it.value());
        } else {
            merge_entry(base, it.key(), it.value());
        }
    }
}

Value merge_runtime(const Value& rt) {
    Value merged = serde::ser(RuntimeCfg::null());
    for (auto it = rt.begin(); it != rt.end(); ++it) merged[it.key()] = it.value();
    return merged;
}

const char* python_type_name(const Value& value) {
    switch (value.type()) {
        case Value::value_t::null:
            return "NoneType";
        case Value::value_t::boolean:
            return "bool";
        case Value::value_t::number_integer:
        case Value::value_t::number_unsigned:
            return "int";
        case Value::value_t::number_float:
            return "float";
        case Value::value_t::string:
            return "str";
        case Value::value_t::array:
            return "list";
        case Value::value_t::object:
            return "dict";
        default:
            return "tagged";
    }
}

// str::lines(): split on '\n', strip a trailing '\r', no final empty line.
std::vector<std::string> rust_lines(std::string_view content) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < content.size()) {
        std::size_t nl = content.find('\n', start);
        std::string_view line =
            nl == std::string_view::npos ? content.substr(start) : content.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        out.emplace_back(line);
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return out;
}

std::string yaml_snippet(std::string_view content, std::size_t line, std::size_t column, std::size_t radius) {
    std::vector<std::string> lines = rust_lines(content);
    if (lines.empty()) lines.emplace_back();
    std::size_t line_index = std::min(line, lines.size() - 1);
    std::size_t start = line_index >= radius ? line_index - radius : 0;
    std::size_t end = std::min(line_index + radius + 1, lines.size());
    std::size_t width = std::to_string(end).size();
    std::vector<std::string> out;
    for (std::size_t index = start; index < end; ++index) {
        std::string number = std::to_string(index + 1);
        std::string padded = std::string(width > number.size() ? width - number.size() : 0, ' ') + number;
        out.push_back(std::string(index == line_index ? ">" : " ") + " " + padded + " | " + lines[index]);
        if (index == line_index) {
            out.push_back("  " + std::string(width, ' ') + " | " + std::string(column, ' ') + "^");
        }
    }
    std::string joined;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i) joined += "\n";
        joined += out[i];
    }
    return joined;
}

ConfigParseError yaml_parse_error(const YamlError& err, const std::string& source, std::string_view content) {
    std::string full = err.what();
    auto cut = full.find(" at line ");
    ConfigParseError out;
    out.message = cut == std::string::npos ? full : full.substr(0, cut);
    out.source = source;
    if (err.line() && err.column()) {
        out.line = err.line();
        out.column = err.column();
        std::size_t line = *err.line() > 0 ? *err.line() - 1 : 0;
        std::size_t column = *err.column() > 0 ? *err.column() - 1 : 0;
        out.snippet = yaml_snippet(content, line, column, 1);
    }
    return out;
}

std::string absolute_posix(const fs::path& path) {
    fs::path base = path.is_absolute() ? fs::path("/") : fs::current_path();
    for (const auto& part : path.relative_path()) {
        if (part == "." || part.empty()) continue;
        base /= part;
    }
    return replace_all(base.string(), "\\", "/");
}

}  // namespace

std::vector<ParsedSlave> SlaveConfig::parsed_slaves() const {
    std::vector<Value> merged;
    if (slaves) merge_slave_entries(merged, *slaves);
    std::vector<ParsedSlave> out;
    for (const auto& item : merged) {
        if (auto parsed = parse_slave(item)) out.push_back(std::move(*parsed));
    }
    return out;
}

void ImageCfg::apply_font_fallback(const Value& normalized) {
    const Value* image = get(normalized, "image");
    const Value* raw = image ? get(*image, "font") : nullptr;
    if (!raw || !raw->is_string()) return;
    std::string text = raw->get<std::string>();
    fs::path path(text);
    std::error_code ec;
    if (fs::exists(path, ec)) {
        font = text;
        return;
    }
    // Path::extension: none for hidden files like ".ttf".
    std::string stem = path.stem().string();
    std::string ext = path.has_extension() && !stem.empty() ? ascii_lower(path.extension().string().substr(1)) : "";
    fs::path alternative = path;
    if (ext == "ttf") {
        alternative.replace_extension("otf");
    } else if (ext == "otf") {
        alternative.replace_extension("ttf");
    } else {
        font = std::string(DEFAULT_FONT_PATH);
        return;
    }
    font = fs::exists(alternative, ec) ? absolute_posix(alternative) : std::string(DEFAULT_FONT_PATH);
}

void WebApiCfg::apply_legacy_keys(const Value& normalized) {
    const Value* map = get(normalized, "webapi");
    if (!map || !map->is_object()) return;
    const Value* old_host = get(*map, "host");
    const Value* old_port = get(*map, "port");
    if (old_host || old_port) {
        std::string host = "127.0.0.1";
        if (old_host && old_host->is_string()) {
            std::string trimmed(trim(old_host->get<std::string>()));
            if (!trimmed.empty()) host = trimmed;
        }
        std::int64_t port = 8899;
        if (old_port && old_port->is_number()) {
            if (old_port->is_number_unsigned()) {
                auto u = old_port->get<std::uint64_t>();
                if (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                    port = static_cast<std::int64_t>(u);
                }
            } else if (old_port->is_number_integer()) {
                port = old_port->get<std::int64_t>();
            }
        } else if (old_port && old_port->is_string()) {
            std::string_view trimmed = trim(old_port->get_ref<const std::string&>());
            bool digits = std::all_of(trimmed.begin(), trimmed.end(), [](char c) { return c >= '0' && c <= '9'; });
            if (digits) {
                if (auto p = parse_i64(trimmed)) port = *p;
            }
        }
        if (port <= 0) port = 8899;
        address = host + ":" + std::to_string(port);
    }
    if (const Value* token = get(*map, "authToken"); token && token->is_string() && !token->get<std::string>().empty()) {
        password = token->get<std::string>();
    }
    if (!get(*map, "tls")) {
        if (const Value* https = get(*map, "https"); https && https->is_boolean()) tls = https->get<bool>();
    }
    if (!get(*map, "tlsCertFile")) {
        if (const Value* cert = get(*map, "certFile"); cert && cert->is_string() && !cert->get<std::string>().empty()) {
            tlsCertFile = cert->get<std::string>();
        }
    }
    if (!get(*map, "tlsKeyFile")) {
        if (const Value* key = get(*map, "keyFile"); key && key->is_string() && !key->get<std::string>().empty()) {
            tlsKeyFile = key->get<std::string>();
        }
    }
    if (trim(address).empty()) address = "127.0.0.1:8899";
    address = std::string(trim(address));
    tlsCertFile = std::string(trim(tlsCertFile));
    tlsKeyFile = std::string(trim(tlsKeyFile));
}

KoiConfig KoiConfig::from_yaml_str(std::string_view text) { return from_yaml_str_named(text, "<memory>"); }

KoiConfig KoiConfig::from_yaml_str_named(std::string_view text, const std::string& source) {
    Value raw;
    try {
        raw = load_yaml(text);
    } catch (const YamlError& err) {
        throw yaml_parse_error(err, source, text).into_error();
    }
    return from_raw_value(raw);
}

KoiConfig KoiConfig::from_raw_value(const Value& raw) {
    if (raw.is_null()) return KoiConfig{};
    if (!raw.is_object()) {
        throw Error::config(std::string("配置文件格式错误 (<memory>): 配置根节点必须是键值映射，实际类型为 ") +
                            python_type_name(raw));
    }
    Value normalized = rename_to_internal_deep(raw);
    if (normalized.is_object() && !normalized.contains("webapi") && normalized.contains("webapp")) {
        normalized["webapi"] = normalized["webapp"];
    }
    KoiConfig config;
    try {
        config = serde::from_value<KoiConfig>(normalized);
    } catch (const serde::DeError& err) {
        throw Error::yaml(err.what());
    }
    const HealtCheckCfg& h = config.slaveConfig.healthCheck;
    struct Limit {
        const char* field;
        std::int64_t value;
        std::int64_t min;
        std::int64_t max;
    };
    const Limit limits[] = {
        {"numSamples", h.numSamples, 1, 1000},
        {"concurrency", h.concurrency, 1, 128},
        {"sampleInterval", h.sampleInterval, 0, 60000},
        {"connectTimeout", h.connectTimeout, 1, 300000},
        {"pingTimeout", h.pingTimeout, 1, 300000},
        {"pingRetries", h.pingRetries, 0, 5},
        {"maxConsecutiveFailures", h.maxConsecutiveFailures, 1, 1000},
        {"cacheTime", h.cacheTime, 0, 86400},
        {"failureThreshold", h.failureThreshold, 1, 1000},
    };
    for (const auto& limit : limits) {
        if (limit.value < limit.min || limit.value > limit.max) {
            throw Error::config(std::string("slaveConfig.healthCheck.") + limit.field + ": " +
                                std::to_string(limit.min) + ".." + std::to_string(limit.max));
        }
    }
    config.post_load(normalized);
    config.raw_config = raw;
    return config;
}

const std::vector<Script>& KoiConfig::scripts() const {
    static const std::vector<Script> kEmpty;
    return scriptConfig ? scriptConfig->scripts : kEmpty;
}

void KoiConfig::post_load(const Value& normalized) {
    if (!std::isnan(bot.echoLimit)) {
        bot.echoLimit = std::clamp(bot.echoLimit, std::numeric_limits<double>::lowest(),
                                   std::numeric_limits<double>::max());
    }
    if (runtime.speedFiles) {
        auto& files = *runtime.speedFiles;
        files.erase(std::remove_if(files.begin(), files.end(),
                                   [](const std::string& f) { return f.rfind("http", 0) != 0; }),
                    files.end());
    }
    if (scriptConfig) {
        std::stable_sort(scriptConfig->scripts.begin(), scriptConfig->scripts.end(),
                         [](const Script& a, const Script& b) { return a.rank < b.rank; });
    }
    if (const Value* rules_raw = get(normalized, "rules"); rules_raw && rules_raw->is_array()) {
        std::size_t idx = 0;
        for (const auto& rule_raw : *rules_raw) {
            if (idx >= rules.size()) break;
            Rule& rule = rules[idx++];
            rule.script.erase(std::remove_if(rule.script.begin(), rule.script.end(),
                                             [](const std::string& s) { return s.empty(); }),
                              rule.script.end());
            std::set<std::string> seen;
            rule.slaveid.erase(std::remove_if(rule.slaveid.begin(), rule.slaveid.end(),
                                              [&](const std::string& id) { return !seen.insert(id).second; }),
                               rule.slaveid.end());
            if (const Value* rt = get(rule_raw, "runtime"); rt && rt->is_object()) rule.runtime = merge_runtime(*rt);
        }
    }
    webapi.apply_legacy_keys(normalized);
    image.apply_font_fallback(normalized);
}

Value KoiConfig::to_dict_value(bool retain_raw) const {
    Value value = serde::ser(*this);
    if (slaveConfig.slaves) {
        Value parsed = Value::array();
        for (const auto& slave : slaveConfig.parsed_slaves()) {
            parsed.push_back(std::visit([](const auto& s) { return serde::ser(s); }, slave));
        }
        value["slaveConfig"]["slaves"] = parsed;
    }
    if (retain_raw && raw_config && raw_config->is_object()) {
        for (auto it = raw_config->begin(); it != raw_config->end(); ++it) {
            if (!value.contains(it.key())) value[it.key()] = it.value();
        }
    }
    return value;
}

std::string KoiConfig::to_yaml_string_with(bool retain_raw, bool remove_none) const {
    Value value = rename_to_yaml(to_dict_value(retain_raw));
    if (remove_none) value = remove_none_values(value);
    return koipy::to_yaml_string(value);
}

std::string KoiConfig::to_json_string_with(bool retain_raw, bool remove_none) const {
    Value value = rename_to_yaml(to_dict_value(retain_raw));
    if (remove_none) value = remove_none_values(value);
    return to_compact_json(value);
}

void KoiConfig::apply_patch(const Value& patch) {
    Value normalized = rename_to_internal_deep(patch);
    if (normalized.is_object() && !normalized.contains("webapi") && normalized.contains("webapp")) {
        normalized["webapi"] = normalized["webapp"];
    }
    Value base = to_dict_value(false);
    merge_patch(base, normalized);
    KoiConfig next = from_raw_value(base);
    Value dict = next.to_dict_value(false);
    next.raw_config = dict.is_object() ? std::optional<Value>(dict) : std::nullopt;
    *this = std::move(next);
}

KoiConfig KoiConfig::safe_copy() const {
    KoiConfig copy = *this;
    copy.bot.bot_token = "***";
    copy.bot.api_id = 0;
    copy.bot.api_hash = "***";
    copy.subscription.age.secretKey = "***";
    copy.rules.clear();
    copy.scriptConfig.reset();
    copy.slaveConfig.slaves.reset();
    copy.image.color.reset();
    return copy;
}

void KoiConfig::save(const std::string& path_text) const {
    fs::path path(path_text);
    std::string text = to_yaml_string();
    fs::path parent = path.has_parent_path() ? path.parent_path() : fs::path(".");
    std::string name = path.has_filename() ? path.filename().string() : "config.yaml";
    fs::path tmp = parent / ("." + name + ".tmp-" + std::to_string(::getpid()));
    auto fail = [&](const fs::path& where, int err) {
        std::error_code ignored;
        fs::remove(tmp, ignored);
        throw Error::io(where.string(), err);
    };
    FILE* file = std::fopen(tmp.c_str(), "wb");
    if (!file) fail(tmp, errno);
    if (std::fwrite(text.data(), 1, text.size(), file) != text.size() || std::fflush(file) != 0 ||
        ::fsync(::fileno(file)) != 0) {
        int err = errno;
        std::fclose(file);
        fail(tmp, err);
    }
    std::fclose(file);
    std::error_code ec;
    if (fs::exists(path, ec)) {
        std::string backup = path.string() + ".backup";
        fs::copy_file(path, backup, fs::copy_options::overwrite_existing, ec);
        if (ec) fail(backup, ec.value());
    }
    fs::rename(tmp, path, ec);
    if (ec) fail(path, ec.value());
}

std::vector<std::string> admin_ids(const std::vector<Value>& values) {
    std::vector<std::string> out;
    for (const auto& v : values) {
        if (v.is_string()) {
            out.push_back(v.get<std::string>());
        } else if (v.is_number()) {
            out.push_back(number_to_string(v));
        }
    }
    return out;
}

}  // namespace koipy::config
