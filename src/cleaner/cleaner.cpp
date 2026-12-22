#include "koipy/cleaner/cleaner.hpp"
#include "koipy/subconvert/parsers.hpp"

#include <openssl/sha.h>

#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/producers.hpp"
#include "koipy/subconvert/util.hpp"

namespace koipy::cleaner {

using config::SubConverterCfg;

namespace {

std::vector<std::string> split_nonempty(std::string_view text, std::string_view sep) {
    std::vector<std::string> out;
    for (auto& part : split(text, sep)) {
        if (!part.empty()) {
            out.push_back(std::move(part));
        }
    }
    return out;
}

bool ascii_ieq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        unsigned char x = static_cast<unsigned char>(a[i]);
        unsigned char y = static_cast<unsigned char>(b[i]);
        if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x + 32);
        if (y >= 'A' && y <= 'Z') y = static_cast<unsigned char>(y + 32);
        if (x != y) {
            return false;
        }
    }
    return true;
}

const Regex& url_pattern() {
    static const Regex re(R"(https?://(?:[a-zA-Z]|\d|[$-_@.&+]|[!*,]|[\w\x{4e00}-\x{9fa5}])+)");
    return re;
}

std::string sha1_hex(std::string_view data) {
    unsigned char digest[SHA_DIGEST_LENGTH];
    SHA1(reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest);
    return hex_encode(std::string_view(reinterpret_cast<const char*>(digest), sizeof digest));
}

std::string protocol_link_of(std::string_view text) {
    auto args = ArgCleaner::getarg(text, " ");
    if (args.size() > 1) {
        return args[1];
    }
    if (text.empty() || text.front() != '/') {
        return std::string(trim(text));
    }
    return {};
}

// First character upper/lower-cased; the rest unchanged. ASCII case mapping
// (Rust maps the first char with full Unicode rules).
std::string capitalize(std::string_view s) {
    std::string out(s);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 32);
    return out;
}

std::string uncapitalize(std::string_view s) {
    std::string out(s);
    if (!out.empty() && out[0] >= 'A' && out[0] <= 'Z') out[0] = static_cast<char>(out[0] + 32);
    return out;
}

Value defaults_of(const SubConverterCfg& cfg) {
    return cfg.defaults.is_object() ? cfg.defaults : Value::object();
}

Value pick_default(const Value& defaults, std::string_view key, std::string_view fallback) {
    const std::string candidates[] = {std::string(key), ascii_lower(key), ascii_upper(key), capitalize(key),
                                      uncapitalize(key)};
    for (const auto& candidate : candidates) {
        auto it = defaults.find(candidate);
        if (it == defaults.end()) {
            continue;
        }
        if (it->is_null() || (it->is_string() && it->get_ref<const std::string&>().empty())) {
            continue;
        }
        return *it;
    }
    return Value(std::string(fallback));
}

std::string resolve_mode(const SubConverterCfg& cfg) {
    auto mode = trim(cfg.mode);
    if (!mode.empty()) {
        return ascii_lower(mode);
    }
    return "subconverter";
}

std::pair<std::string, std::string> resolve_host_port(const SubConverterCfg& cfg, const Value& defaults) {
    auto mode = resolve_mode(cfg);
    std::string default_port = mode == "substore" ? "3000" : "25500";
    if (mode != "substore" && contains(cfg.template_.backend, "/download/sub")) {
        default_port = "3000";
    }
    return {subconvert::py_str(pick_default(defaults, "host", "127.0.0.1")),
            subconvert::py_str(pick_default(defaults, "port", default_port))};
}

std::string resolve_scheme(const SubConverterCfg& cfg, const Value& defaults) {
    auto parsed = subconvert::urlsplit(cfg.template_.backend);
    if (!parsed.scheme.empty()) {
        return parsed.scheme;
    }
    return subconvert::py_str(pick_default(defaults, "scheme", "http"));
}

std::string resolve_target(const SubConverterCfg& cfg, const Value& defaults) {
    auto mode = resolve_mode(cfg);
    bool meta = cfg.islocal() || mode == "substore" || contains(cfg.template_.backend, "/download/sub");
    return subconvert::py_str(pick_default(defaults, "target", meta ? "ClashMeta" : "clash"));
}

std::string percent_encode_utf8(std::string_view value) { return percent_encode(value, "-_.~/"); }

void register_placeholder(std::vector<std::pair<std::string, std::string>>& out, const std::string& key,
                          const Value& value) {
    if (key.empty()) {
        return;
    }
    auto value_str = subconvert::py_str(value);
    std::vector<std::string> variants = {key, ascii_lower(key), ascii_upper(key), capitalize(key),
                                         uncapitalize(key)};
    // Split on runs of '_' / '-' (regex `[_\-]+`), dropping empty parts.
    std::vector<std::string> parts;
    std::string current;
    for (char ch : key) {
        if (ch == '_' || ch == '-') {
            if (!current.empty()) parts.push_back(std::move(current));
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) parts.push_back(std::move(current));
    if (!parts.empty()) {
        std::string pascal;
        for (const auto& part : parts) pascal += capitalize(part);
        variants.push_back(pascal);
        variants.push_back(uncapitalize(pascal));
    }
    std::unordered_set<std::string> seen;
    for (const auto& k : variants) {
        if (seen.insert(k).second) {
            out.emplace_back(k, value_str);
            out.emplace_back("Encoded" + k, percent_encode_utf8(value_str));
        }
    }
}

std::vector<std::pair<std::string, std::string>> build_placeholders(std::string_view suburl,
                                                                    const SubConverterCfg& cfg) {
    auto defaults = defaults_of(cfg);
    auto [host, port] = resolve_host_port(cfg, defaults);
    auto scheme = resolve_scheme(cfg, defaults);
    auto target = resolve_target(cfg, defaults);
    auto mode = resolve_mode(cfg);

    std::vector<std::pair<std::string, std::string>> placeholders;
    register_placeholder(placeholders, "Mode", Value(mode));
    register_placeholder(placeholders, "Scheme", Value(scheme));
    register_placeholder(placeholders, "Host", Value(host));
    register_placeholder(placeholders, "Port", Value(port));
    register_placeholder(placeholders, "Target", Value(target));
    register_placeholder(placeholders, "URL", Value(std::string(suburl)));
    register_placeholder(placeholders, "Content", Value(std::string(suburl)));
    for (const auto& [key, value] : defaults.items()) {
        register_placeholder(placeholders, key, value);
    }

    // dict semantics: a later write replaces the value but keeps the first position.
    std::vector<std::pair<std::string, std::string>> out;
    std::unordered_map<std::string, std::size_t> index;
    for (auto& [k, v] : placeholders) {
        auto it = index.find(k);
        if (it != index.end()) {
            out[it->second].second = std::move(v);
        } else {
            index.emplace(k, out.size());
            out.emplace_back(std::move(k), std::move(v));
        }
    }
    return out;
}

std::string render_backend_template(std::string_view suburl, const SubConverterCfg& cfg) {
    const auto& tmpl = cfg.template_.backend;
    if (trim(tmpl).empty()) {
        return {};
    }
    std::string rendered = tmpl;
    for (const auto& [key, value] : build_placeholders(suburl, cfg)) {
        rendered = replace_all(rendered, "$" + key, value);
    }
    return rendered;
}

bool is_identifier(std::string_view s) {
    static const Regex re(R"(^[\p{Alphabetic}_][\p{Alphabetic}\p{Nd}\p{Nl}\p{No}_]*$)");
    return !s.empty() && re.is_match(s);
}

}  // namespace

std::vector<std::string> ArgCleaner::getarg(std::optional<std::string_view> text, std::string_view sep) {
    if (!text) {
        return {};
    }
    return split_nonempty(trim(*text), sep);
}

std::optional<std::vector<std::string>> ArgCleaner::getall(std::optional<std::string_view> instance_text,
                                                           std::optional<std::string_view> text) {
    auto source = text ? text : instance_text;
    if (!source) {
        return std::nullopt;
    }
    return split_nonempty(trim(*source), " ");
}

std::optional<std::vector<std::string>> ArgCleaner::remove_standalone_mention(
    std::optional<std::string_view> text, std::optional<std::string_view> username) {
    std::vector<std::string> names;
    if (username) {
        names.emplace_back(*username);
    }
    return remove_standalone_mentions(text, names);
}

std::optional<std::vector<std::string>> ArgCleaner::remove_standalone_mentions(
    std::optional<std::string_view> text, const std::vector<std::string>& usernames) {
    std::vector<std::string_view> names;
    for (const auto& raw : usernames) {
        std::string_view name = raw;
        while (!name.empty() && name.front() == '@') name.remove_prefix(1);
        if (!name.empty()) names.push_back(name);
    }
    bool matched = false;
    std::vector<std::string> remaining;
    for (auto& token : split_whitespace(text.value_or(""))) {
        if (!token.empty() && token.front() == '@') {
            std::string_view target = std::string_view(token).substr(1);
            bool hit = false;
            for (auto name : names) {
                if (ascii_ieq(name, target)) {
                    hit = true;
                    break;
                }
            }
            if (hit) {
                matched = true;
                continue;
            }
        }
        remaining.push_back(std::move(token));
    }
    if (!matched) {
        return std::nullopt;
    }
    return remaining;
}

std::optional<std::string> parse_url(std::string_view text, const SubConverterCfg* cfg) {
    if (text.empty()) {
        return std::nullopt;
    }
    if (cfg != nullptr && cfg->enable && cfg->islocal()) {
        // A local converter takes proxy links as they are, with or without a command in front.
        auto words = split_whitespace(text);
        if (words.empty()) return std::nullopt;
        std::string source = words[0];
        if (!source.empty() && source[0] == '/') source = words.size() > 1 ? words[1] : std::string();
        if (subconvert::is_proxy_link(source)) return source;
    }
    if (auto m = url_pattern().find(text)) {
        return m->text;
    }
    auto link = protocol_link_of(text);
    if (cfg != nullptr && cfg->enable) {
        if (cfg->islocal()) {
            return link;
        }
        auto joined = protocol_join(link, *cfg);
        if (joined.empty()) {
            return std::nullopt;
        }
        return joined;
    }
    return std::nullopt;
}

std::string netloc_of(std::string_view url) {
    std::string_view rest = url;
    if (auto idx = url.find("://"); idx != std::string_view::npos) {
        rest = url.substr(idx + 3);
    }
    auto end = rest.find_first_of("/?#");
    return std::string(rest.substr(0, end == std::string_view::npos ? rest.size() : end));
}

std::string parse_site(std::string_view suburl) {
    if (suburl.empty()) {
        return {};
    }
    auto m = url_pattern().find(suburl);
    if (!m) {
        return "ID-" + sha1_hex(protocol_link_of(suburl)).substr(0, 8);
    }
    auto netloc = netloc_of(m->text);
    auto labels = split(netloc, ".");
    if (labels.size() > 1) {
        std::string site;
        for (std::size_t i = 0; i + 1 < labels.size(); ++i) site += "*.";
        site += labels.back();
        return site;
    }
    static const Regex bracketed(R"(^\[.*\]:\d+$)");
    if (bracketed.is_match(netloc)) {
        return "ID-" + sha1_hex(netloc).substr(0, 8);
    }
    return {};
}

Value parse_command_option(std::string_view command) {
    static const std::unordered_set<std::string_view> kMatchOption = {
        "s",      "slave",  "r",        "rule",   "sort",  "thread", "t",      "include", "exclude",
        "duration", "d",    "script",   "output", "realtime", "nocvt", "slaves", "sg"};

    std::string_view option_str;
    if (auto idx = command.find('?'); idx != std::string_view::npos) {
        option_str = command.substr(idx + 1);
    }
    Value options = Value::object();
    std::vector<std::string> slave_ids;

    for (const auto& c : split(option_str, "&")) {
        auto parts = split(c, "=");
        if (parts.size() != 2) {
            continue;
        }
        const auto& key = parts[0];
        const auto& value = parts[1];
        if (key == "s" || key == "slave" || key == "slaves" || key == "sg") {
            for (const auto& v : split(value, ",")) {
                auto sid = trim(v);
                if (!sid.empty()) slave_ids.emplace_back(sid);
            }
        } else if (key == "r") {
            options["rule"] = value;
        } else if (key == "thread" || key == "t") {
            if (auto n = parse_i64(value)) options["thread"] = *n;
        } else if (key == "duration" || key == "d") {
            if (auto n = parse_i64(value); n && *n > 0 && *n <= 60) options["duration"] = *n;
        } else if (key == "realtime" || key == "nocvt") {
            auto lower = ascii_lower(value);
            if (lower == "true") options[key] = true;
            if (lower == "false") options[key] = false;
        } else if (key == "script") {
            Value scripts = Value::array();
            for (const auto& s : split(value, ",")) scripts.push_back(s);
            options["script"] = std::move(scripts);
        } else if (key == "sort") {
            if (auto alias = config::sort_alias(ascii_lower(value))) {
                options["sort"] = std::string(*alias);
            } else {
                options["sort"] = value;
            }
        } else if (kMatchOption.count(key) != 0) {
            options[key] = value;
        }
    }

    if (!slave_ids.empty()) {
        std::unordered_set<std::string> seen;
        Value slaves = Value::array();
        for (const auto& id : slave_ids) {
            if (seen.insert(id).second) slaves.push_back(id);
        }
        Value first = slaves[0];
        options["slaves"] = std::move(slaves);
        options["slave"] = std::move(first);
    }
    return options;
}

std::string protocol_join(std::string_view link, const SubConverterCfg& cfg) {
    if (link.empty() || !cfg.enable) {
        return {};
    }
    if (cfg.islocal()) {
        return std::string(link);
    }
    auto parts = split(link, "://");
    if (parts.size() != 2 || parts[0].empty()) {
        return {};
    }
    return render_backend_template(link, cfg);
}

std::string sub_convert(std::string_view suburl, const SubConverterCfg& cfg) {
    if (suburl.empty() || !cfg.enable) {
        return {};
    }
    if (cfg.islocal()) {
        return std::string(suburl);
    }
    auto parsed = subconvert::urlsplit(suburl);
    if (parsed.scheme != "http" && parsed.scheme != "https") {
        return protocol_join(suburl, cfg);
    }
    return render_backend_template(suburl, cfg);
}

std::string hide_sensitive_address(std::string_view text) {
    static const Regex ipv4(
        R"(\b(?:(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\.){3}(?:25[0-5]|2[0-4][0-9]|[01]?[0-9][0-9]?)\b)");
    static const Regex ipv6(
        R"((?:(?:[0-9a-fA-F]{1,4}:){7,7}[0-9a-fA-F]{1,4}|(?:[0-9a-fA-F]{1,4}:){1,7}:|(?:[0-9a-fA-F]{1,4}:){1,6}:[0-9a-fA-F]{1,4}|(?:[0-9a-fA-F]{1,4}:){1,5}(?::[0-9a-fA-F]{1,4}){1,2}|(?:[0-9a-fA-F]{1,4}:){1,4}(?::[0-9a-fA-F]{1,4}){1,3}|(?:[0-9a-fA-F]{1,4}:){1,3}(?::[0-9a-fA-F]{1,4}){1,4}|(?:[0-9a-fA-F]{1,4}:){1,2}(?::[0-9a-fA-F]{1,4}){1,5}|[0-9a-fA-F]{1,4}:(?:(?::[0-9a-fA-F]{1,4}){1,6})|:(?:(?::[0-9a-fA-F]{1,4}){1,7}|:)|fe80:(?::[0-9a-fA-F]{0,4}){0,4}%[0-9a-zA-Z]{1,}|::(?:ffff(?::0{1,4}){0,1}:){0,1}(?:(?:25[0-5]|(?:2[0-4]|1{0,1}[0-9]){0,1}[0-9])\.){3,3}(?:25[0-5]|(?:2[0-4]|1{0,1}[0-9]){0,1}[0-9])|(?:[0-9a-fA-F]{1,4}:){1,4}:(?:(?:25[0-5]|(?:2[0-4]|1{0,1}[0-9]){0,1}[0-9])\.){3,3}(?:25[0-5]|(?:2[0-4]|1{0,1}[0-9]){0,1}[0-9])))");
    static const Regex domain(R"(\b(?:[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?\.)+[a-zA-Z]{2,}\b)");
    auto out = ipv4.replace_all(text, "***");
    out = ipv6.replace_all(out, "***");
    return domain.replace_all(out, "***");
}

bool is_valid_path(std::string_view path) {
    if (!path.empty() && path.front() == '/') {
        return true;
    }
    // std::path::Path::components() skips empty segments and interior ".".
    for (const auto& part : split(path, "/")) {
        if (part.empty() || part == "." || part == "..") {
            continue;
        }
        if (!is_identifier(part)) {
            return false;
        }
    }
    return true;
}

}  // namespace koipy::cleaner
