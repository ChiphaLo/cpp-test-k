// Port of utils/src/subconvet/producers.rs and converter.rs.
#include <type_traits>
#include "koipy/subconvert/producers.hpp"

#include <algorithm>

#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/yaml_dump.hpp"

namespace koipy::subconvert {

const std::vector<std::string> CLASHMETA_TARGETS = {"clash", "clashmeta", "clash.meta", "meta", "mihomo", "stash"};
const std::vector<std::string> JSON_TARGETS = {"json", "plain json", "plainjson"};

std::string normalize_target(const std::optional<std::string>& target) {
    return std::string(trim(target.value_or("ClashMeta")));
}

namespace {

bool target_matches(const std::vector<std::string>& targets, const std::optional<std::string>& target) {
    std::string lowered = ascii_lower(normalize_target(target));
    return std::find(targets.begin(), targets.end(), lowered) != targets.end();
}

std::optional<std::int64_t> python_int(const Value& value) {
    if (value.is_boolean()) return value.get<bool>() ? 1 : 0;
    if (value.is_number()) return number_as_i64(value);
    if (value.is_string()) return parse_i64(trim(value.get_ref<const std::string&>()));
    return std::nullopt;
}

std::string py_repr(const Value& value) {
    if (value.is_string()) {
        const auto& s = value.get_ref<const std::string&>();
        if (s.find('\'') != std::string::npos && s.find('"') == std::string::npos) return "\"" + s + "\"";
        return "'" + s + "'";
    }
    return py_str(value);
}

bool is_compact_falsy(const Value& v) {
    return v.is_null() || (v.is_string() && v.get_ref<const std::string&>().empty()) ||
           ((v.is_array() || v.is_object()) && v.empty());
}

// Moves what it keeps out of `value`. Object keys are already unique, so
// entries are appended without operator[]'s lookup.
Value compact(Value&& value) {
    if (value.is_object()) {
        Value out = Value::object();
        auto& entries = out.get_ref<Value::object_t&>();
        entries.reserve(value.size());
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (is_compact_falsy(it.value())) continue;
            entries.emplace_back(it.key(), compact(std::move(it.value())));
        }
        return out;
    }
    if (value.is_array()) {
        Value out = Value::array();
        auto& items = out.get_ref<Value::array_t&>();
        items.reserve(value.size());
        for (auto& v : value) {
            if (v.is_null() || (v.is_string() && v.get_ref<const std::string&>().empty())) continue;
            items.push_back(compact(std::move(v)));
        }
        return out;
    }
    return std::move(value);
}

std::vector<std::string> comment_lines(const Value& value) {
    std::vector<std::string> out;
    if (value.is_array()) {
        for (const auto& v : value) out.push_back(py_str(v));
    } else if (value.is_string()) {
        for (char32_t c : utf8_decode(value.get<std::string>())) out.push_back(utf8_encode(std::u32string(1, c)));
    } else if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it) out.push_back(it.key());
    }
    return out;
}

}  // namespace

std::string py_str(const Value& value) {
    switch (value.type()) {
        case Value::value_t::string: return value.get<std::string>();
        case Value::value_t::boolean: return value.get<bool>() ? "True" : "False";
        case Value::value_t::number_integer: return std::to_string(value.get<std::int64_t>());
        case Value::value_t::number_unsigned: return std::to_string(value.get<std::uint64_t>());
        case Value::value_t::number_float: return py_float_repr(value.get<double>());
        case Value::value_t::array: {
            std::vector<std::string> inner;
            for (const auto& v : value) inner.push_back(py_repr(v));
            return "[" + join(inner, ", ") + "]";
        }
        case Value::value_t::object: {
            std::vector<std::string> inner;
            for (auto it = value.begin(); it != value.end(); ++it) {
                inner.push_back(py_repr(Value(it.key())) + ": " + py_repr(it.value()));
            }
            return "{" + join(inner, ", ") + "}";
        }
        default: return "None";
    }
}

Proxy producer_normalize_proxy(const Proxy& proxy) { return producer_normalize_proxy(Proxy(proxy)); }

Proxy producer_normalize_proxy(Proxy&& proxy) {
    Value item = std::move(proxy);
    if (Value* t = get_mut(item, "type"); t && t->is_string()) {
        auto& text = t->get_ref<std::string&>();
        for (char& c : text)
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    if (Value* p = get_mut(item, "port")) {
        if (auto converted = python_int(*p)) *p = *converted;
    }
    const Value* n = get(item, "name");
    bool name_empty = !n || n->is_null() || (n->is_string() && n->get_ref<const std::string&>().empty());
    if (name_empty) {
        const Value* s = get(item, "server");
        const Value* p = get(item, "port");
        const Value* t = get(item, "type");
        std::string text = (t ? py_str(*t) : "proxy") + " " + (s ? py_str(*s) : "proxy") + ":" + (p ? py_str(*p) : "");
        while (!text.empty() && text.back() == ':') text.pop_back();
        item["name"] = text;
    }
    return compact(std::move(item));
}

namespace {

template <class Proxies>
Value normalized_list(Proxies&& proxies) {
    Value list = Value::array();
    auto& items = list.get_ref<Value::array_t&>();
    items.reserve(proxies.size());
    for (auto& p : proxies) {
        if constexpr (std::is_const_v<std::remove_reference_t<decltype(p)>>) {
            items.push_back(producer_normalize_proxy(p));
        } else {
            items.push_back(producer_normalize_proxy(std::move(p)));
        }
    }
    return list;
}

// Clash Meta output drops or adjusts a few node shapes (producers.rs clash_node).
std::optional<Value> clash_node(Value node) {
    const Value* t = get(node, "type");
    std::string type = t && t->is_string() ? t->get<std::string>() : std::string();
    auto bool_at = [](const Value& map, std::string_view key) -> std::optional<bool> {
        const Value* v = get(map, key);
        if (v && v->is_boolean()) return v->get<bool>();
        return std::nullopt;
    };
    if (type == "masque-surge") return std::nullopt;
    if (type == "anytls") {
        if (bool_at(node, "reuse") == false) {
            swap_remove_key(node, "reuse");
            node["disable-reuse"] = true;
        }
    } else if (type == "snell") {
        std::int64_t version = 1;
        if (const Value* v = get(node, "version")) version = python_int(*v).value_or(1);
        if (node.contains("version")) node["version"] = version;
        if (version < 3) swap_remove_key(node, "udp");
        if (version < 6) swap_remove_key(node, "mode");
        const Value* plugin = get(node, "plugin");
        if (plugin && plugin->is_string() && plugin->get_ref<const std::string&>() == "shadow-tls") {
            const Value* opts_now = get(node, "plugin-opts");
            if (opts_now && opts_now->is_object()) {
                Value opts = *swap_remove_key(node, "plugin-opts");
                swap_remove_key(node, "plugin");
                opts["mode"] = "shadow-tls";
                node["obfs-opts"] = std::move(opts);
            }
        }
    } else if (type == "vless") {
        const Value* network = get(node, "network");
        if (network && network->is_string() && network->get_ref<const std::string&>() == "xhttp") {
            bool upstream_reality = node.contains("reality-opts") && bool_at(node, "tls") == true;
            Value* xopts = get_mut(node, "xhttp-opts");
            Value* down = xopts && xopts->is_object() ? get_mut(*xopts, "download-settings") : nullptr;
            if (down && down->is_object()) {
                if (const Value* ro = get(*down, "reality-opts")) {
                    const Value* key = ro->is_object() ? get(*ro, "public-key") : nullptr;
                    if (!key || !key->is_string() || key->get_ref<const std::string&>().empty()) return std::nullopt;
                }
                if (upstream_reality && bool_at(*down, "tls") == true && !down->contains("reality-opts")) {
                    // Explicitly prevent TLS downloads from inheriting upstream REALITY.
                    Value none = Value::object();
                    none["public-key"] = "";
                    (*down)["reality-opts"] = std::move(none);
                }
            }
        }
    }
    return node;
}

Value clash_list(Value list) {
    Value out = Value::array();
    auto& items = out.get_ref<Value::array_t&>();
    items.reserve(list.size());
    for (auto& node : list) {
        if (auto kept = clash_node(std::move(node))) items.push_back(std::move(*kept));
    }
    return out;
}

std::string clashmeta_from(Value list, const Value* metadata) {
    list = clash_list(std::move(list));
    Value payload = metadata && metadata->is_object() ? *metadata : Value::object();
    std::optional<Value> comments = swap_remove_key(payload, "_comments");
    payload["proxies"] = std::move(list);
    std::string text = yaml_dump(payload, {true, false});
    std::vector<std::string> lines = comments ? comment_lines(*comments) : std::vector<std::string>{};
    if (lines.empty()) return text;
    return join(lines, "\n") + "\n" + text;
}

}  // namespace

std::string produce_clashmeta(const std::vector<Proxy>& proxies, const Value* metadata) {
    return clashmeta_from(normalized_list(proxies), metadata);
}

std::string produce_clashmeta(std::vector<Proxy>&& proxies, const Value* metadata) {
    return clashmeta_from(normalized_list(proxies), metadata);
}

std::string produce_json(const std::vector<Proxy>& proxies) { return to_json_string(normalized_list(proxies), true); }

std::string produce_json(std::vector<Proxy>&& proxies) { return to_json_string(normalized_list(proxies), true); }

std::string produce(const std::vector<Proxy>& proxies, const std::optional<std::string>& target,
                    const Value* metadata) {
    std::string normalized = normalize_target(target);
    if (target_matches(CLASHMETA_TARGETS, target)) return produce_clashmeta(proxies, metadata);
    if (target_matches(JSON_TARGETS, target)) return produce_json(proxies);
    throw SubConvertError(SubConvertError::Kind::UnsupportedTarget, "Unsupported target platform: " + normalized);
}

std::string SubscriptionConverter::produce(const std::vector<Proxy>& proxies, const Value* metadata) const {
    return subconvert::produce(proxies, target_, metadata);
}

std::string SubscriptionConverter::convert(std::string_view raw) const {
    SubscriptionDocument document = parser_.parse_document(raw);
    if (document.proxies.empty()) {
        throw SubConvertError(SubConvertError::Kind::Parse, "No valid proxy found in subscription content");
    }
    Value metadata = std::move(document.metadata);
    if (!document.comments.empty()) {
        Value list = Value::array();
        for (const auto& c : document.comments) list.push_back(c);
        metadata["_comments"] = list;
    }
    // The document is not used again, so its proxies are consumed.
    if (target_matches(CLASHMETA_TARGETS, target_)) return produce_clashmeta(std::move(document.proxies), &metadata);
    if (target_matches(JSON_TARGETS, target_)) return produce_json(std::move(document.proxies));
    return produce(document.proxies, &metadata);
}

std::string convert(std::string_view raw, const std::string& target, bool strict) {
    return SubscriptionConverter(target, strict).convert(raw);
}

std::string ensure_text(std::string_view raw) {
    std::string text = utf8_lossy(raw);
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
    return text;
}

}  // namespace koipy::subconvert
