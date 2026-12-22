// Port of utils/src/cleaner/clash.rs.

#include "koipy/cleaner/clash.hpp"

#include <algorithm>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>

#include "koipy/cleaner/cleaner.hpp"
#include "koipy/log.hpp"
#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/producers.hpp"
#include "koipy/subconvert/yaml_dump.hpp"

namespace koipy::cleaner {

const std::vector<std::string_view> SUPPORT_PROXY_TYPE = {
    "http",   "socks5",    "ss",        "vmess",    "trojan",      "ssr",     "vless",     "snell",      "hysteria",
    "hysteria2", "wireguard", "tuic",   "direct",   "ssh",         "mieru",   "anytls",    "sudoku",     "masque",
    "trusttunnel", "openvpn", "tailscale", "shadowquic", "easytier", "zerotier", "x365", "miu", "ninja",
};

namespace {

constexpr std::size_t MAX_NODE_NAME_LEN = 128;

std::string strip_bom(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    return std::string(text);
}

std::optional<std::string> read_file(std::string_view path) {
    std::ifstream in{std::string(path), std::ios::binary};
    if (!in) return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// compile_pattern: empty -> no filter; throws on an invalid pattern.
// Patterns that Rust's regex crate rejects are invalid here too.
std::unique_ptr<Regex> compile_pattern(std::string_view pattern) {
    if (pattern.empty()) return nullptr;
    if (uses_non_rust_regex_features(pattern)) throw std::invalid_argument("unsupported regex feature");
    return std::make_unique<Regex>(pattern);
}

std::optional<std::string_view> node_name_for_regex(const Value& node) {
    if (!node.is_object()) return std::nullopt;
    auto it = node.find("name");
    if (it == node.end()) return std::string_view();
    if (it->is_string()) return std::string_view(it->get_ref<const std::string&>());
    return std::nullopt;
}

// check_proxy stops without changing anything at the first proxy map that
// lacks a name or a type.
bool has_incomplete_proxy(const Value& items) {
    for (const auto& proxy : items) {
        if (!proxy.is_object()) continue;
        if (!proxy.contains("name") || !proxy.contains("type")) return true;
    }
    return false;
}

}  // namespace

ClashCleaner::ClashCleaner(std::optional<std::string_view> config, bool strict_mode) {
    if (strict_mode) ignore_unsupport_proxy_type = false;
    if (config) load(*config);
    if (!yaml.is_object()) yaml = Value::object();
    if (!yaml.empty()) check();
}

std::string ClashCleaner::notag(std::string_view config) { return replace_all(config, "\t", "  "); }

std::string ClashCleaner::read_raw_text(std::string_view data) {
    if (is_valid_path(data)) {
        auto text = read_file(data);
        return strip_bom(text && is_valid_utf8(*text) ? *text : std::string());
    }
    return strip_bom(data);
}

std::string ClashCleaner::read_raw_bytes(std::string_view data) { return strip_bom(utf8_lossy(data)); }

std::optional<std::string> ClashCleaner::extract_pass_info(std::string_view text) {
    static const Regex pattern(R"((?m)^[ \t]*#!PASS-INFO[ \t]+\S+[ \t]*$)");
    auto m = pattern.find(text);
    if (!m) return std::nullopt;
    return std::string(trim(m->text));
}

Value ClashCleaner::extras() const {
    Value extra = Value::object();
    if (pass_info) extra["ninja"] = Value{{"passInfo", *pass_info}};
    return extra;
}

void ClashCleaner::load(std::string_view data) {
    std::string raw = read_raw_text(data);
    pass_info = extract_pass_info(raw);
    std::optional<Value> parsed;
    if (is_valid_path(data)) {
        auto text = read_file(data);
        if (!text || !is_valid_utf8(*text)) {
            log::error("无法读取文件: " + std::string(data));
        } else {
            try {
                parsed = load_yaml(strip_bom(*text));
            } catch (const std::exception&) {
            }
        }
    } else {
        try {
            parsed = load_yaml(raw);
        } catch (const std::exception&) {
            try {
                parsed = load_yaml(notag(raw));
            } catch (const std::exception& e) {
                log::error(e.what());
            }
        }
    }
    if (parsed) yaml = std::move(*parsed);
}

void ClashCleaner::load_inline(std::string_view data) {
    const std::string raw = strip_bom(data);
    pass_info = extract_pass_info(raw);
    std::optional<Value> parsed;
    try {
        parsed = load_yaml(raw);
    } catch (const std::exception&) {
        try {
            parsed = load_yaml(notag(raw));
        } catch (const std::exception& e) {
            log::error(e.what());
        }
    }
    if (parsed) yaml = std::move(*parsed);
}

void ClashCleaner::check() {
    if (yaml.is_null()) {
        yaml = Value::object();
        return;
    }
    check_proxy();
}

void ClashCleaner::set_proxies(Value proxyinfo) {
    if (yaml.is_object()) yaml["proxies"] = std::move(proxyinfo);
}

void ClashCleaner::check_proxy() {
    if (!yaml.is_object()) return;
    auto entry = yaml.find("proxies");
    Value items = Value::array();
    if (entry == yaml.end()) {
        log::warn("Cannot read proxy information!");
        return;
    }
    if (entry->is_array()) {
        // The list is replaced below, so its entries are moved rather than
        // copied, unless check_proxy is going to stop and leave it as it is.
        if (has_incomplete_proxy(*entry)) {
            items = *entry;
        } else {
            items = std::move(*entry);
        }
    } else if (entry->is_object()) {
        for (auto it = entry->begin(); it != entry->end(); ++it) items.push_back(it.key());
    } else if (entry->is_string()) {
        std::u32string cps = utf8_decode(entry->get_ref<const std::string&>());
        for (char32_t cp : cps) {
            std::string ch;
            utf8_append(ch, cp);
            items.push_back(ch);
        }
    } else {
        log::warn("Cannot read proxy information!");
        return;
    }

    Value newproxies = Value::array();
    for (auto& proxy : items) {
        if (!proxy.is_object()) continue;
        auto name_it = proxy.find("name");
        auto type_it = proxy.find("type");
        if (name_it == proxy.end() || type_it == proxy.end()) {
            log::warn("Cannot read proxy information!");
            return;
        }
        std::string ptype = unicode_lowercase(subconvert::py_str(*type_it));
        bool supported = std::find(SUPPORT_PROXY_TYPE.begin(), SUPPORT_PROXY_TYPE.end(), ptype) !=
                         SUPPORT_PROXY_TYPE.end();
        if (!supported && !ignore_unsupport_proxy_type) continue;

        std::string name;
        if (name_it->is_string()) {
            name = name_it->get_ref<const std::string&>();
        } else {
            name = subconvert::py_str(*name_it);
            proxy["name"] = name;
        }
        if (char_count(name) > MAX_NODE_NAME_LEN) {
            name = take_chars(name, MAX_NODE_NAME_LEN - 4) + "...";
            log::warn("The node name is too long, it will be truncated to 128.");
            proxy["name"] = name;
        }
        newproxies.push_back(std::move(proxy));
    }
    yaml["proxies"] = std::move(newproxies);
}

Value ClashCleaner::dns() const {
    if (yaml.is_object())
        if (auto it = yaml.find("dns"); it != yaml.end()) return *it;
    return Value::object();
}

Value ClashCleaner::hosts() const {
    if (yaml.is_object())
        if (auto it = yaml.find("hosts"); it != yaml.end()) return *it;
    return Value::object();
}

Value ClashCleaner::get_proxies() const {
    if (yaml.is_object()) {
        auto it = yaml.find("proxies");
        if (it == yaml.end()) {
            log::warn("读取节点信息失败！");
            return Value::array();
        }
        if (it->is_array()) return *it;
    }
    return Value::array();
}

std::optional<std::vector<std::string>> ClashCleaner::nodes_name() const {
    if (!yaml.is_object()) return std::nullopt;
    auto it = yaml.find("proxies");
    if (it == yaml.end() || !it->is_array()) return std::nullopt;
    std::vector<std::string> names;
    for (const auto& item : *it) {
        if (!item.is_object()) return std::nullopt;
        auto n = item.find("name");
        if (n == item.end()) return std::nullopt;
        names.push_back(subconvert::py_str(*n));
    }
    return names;
}

std::optional<std::vector<std::string>> ClashCleaner::node_filter(std::string_view include, std::string_view exclude,
                                                                   bool issave) {
    if (!try_node_filter(include, exclude, issave)) {
        log::error("Invalid node filter expression");
        return nodes_name();
    }
    return std::nullopt;
}

bool ClashCleaner::try_node_filter(std::string_view include, std::string_view exclude, bool issave) {
    log::debug("Node filter text>> included: " + std::string(include) + ", excluded: " + std::string(exclude));
    std::unique_ptr<Regex> p1, p2;
    try {
        p1 = compile_pattern(include);
        p2 = compile_pattern(exclude);
    } catch (const std::exception&) {
        return false;
    }
    Value* nodes = nullptr;
    if (yaml.is_object())
        if (auto it = yaml.find("proxies"); it != yaml.end() && it->is_array()) nodes = &*it;
    if (nodes) {
        if (p1 || p2) {
            // Finish all fallible matches and allocations before moving any node.
            std::vector<std::size_t> selected;
            selected.reserve(nodes->size());
            try {
                for (std::size_t i = 0; i < nodes->size(); ++i) {
                    auto name = node_name_for_regex((*nodes)[i]);
                    const bool keep = name ? (!p1 || p1->is_match(*name)) && (!p2 || !p2->is_match(*name)) : !p2;
                    if (keep) selected.push_back(i);
                }
            } catch (const std::runtime_error& e) {
                log::error(e.what());
                return false;
            }
            Value kept = Value::array();
            kept.get_ref<Value::array_t&>().reserve(selected.size());
            for (auto i : selected) kept.push_back(std::move((*nodes)[i]));
            *nodes = std::move(kept);
        }
    } else {
        set_proxies(Value::array());
    }
    if (issave) save("./sub.yaml");
    return true;
}

bool ClashCleaner::save(const std::string& save_path) const {
    std::string content = subconvert::yaml_dump(yaml, {.allow_unicode = false, .sort_keys = true});
    std::ofstream out(save_path, std::ios::binary);
    out << content;
    return static_cast<bool>(out);
}

}  // namespace koipy::cleaner
