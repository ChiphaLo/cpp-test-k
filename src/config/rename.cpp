#include "koipy/config/rename.hpp"

#include <algorithm>
#include <cstdio>
#include <vector>

#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"

namespace koipy::config {

namespace {

std::string rename_key(const std::string& key, bool reverse) {
    char from = reverse ? '_' : '-';
    char to = reverse ? '-' : '_';
    std::string out = key;
    std::replace(out.begin(), out.end(), from, to);
    return out;
}

Value rename_deep(const Value& value, bool reverse, bool keep_none) {
    if (value.is_object()) {
        Value out = Value::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (it.value().is_null() && !keep_none) continue;
            out[rename_key(it.key(), reverse)] = rename_deep(it.value(), reverse, false);
        }
        return out;
    }
    if (value.is_array()) {
        Value out = Value::array();
        for (const auto& item : value) out.push_back(rename_deep(item, reverse, false));
        return out;
    }
    return value;
}

std::optional<Value> remove_none_inner(const Value& value) {
    if (value.is_null()) return std::nullopt;
    if (value.is_object()) {
        Value out = Value::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (auto cleaned = remove_none_inner(it.value())) out[it.key()] = std::move(*cleaned);
        }
        if (out.empty()) return std::nullopt;
        return out;
    }
    if (value.is_array()) {
        Value out = Value::array();
        for (const auto& item : value) {
            if (auto cleaned = remove_none_inner(item)) out.push_back(std::move(*cleaned));
        }
        return out;
    }
    return value;
}

Value sorted(const Value& value) {
    if (value.is_object()) {
        std::vector<std::string> keys;
        for (auto it = value.begin(); it != value.end(); ++it) keys.push_back(it.key());
        std::sort(keys.begin(), keys.end());
        Value out = Value::object();
        for (const auto& k : keys) out[k] = sorted(value.at(k));
        return out;
    }
    if (value.is_array()) {
        Value out = Value::array();
        for (const auto& item : value) out.push_back(sorted(item));
        return out;
    }
    return value;
}

}  // namespace

Value rename_to_obj(const Value& value, bool reverse, bool keep_none) {
    if (!value.is_object()) return value;
    Value out = Value::object();
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (it.value().is_null() && !keep_none) continue;
        out[rename_key(it.key(), reverse)] = rename_to_obj(it.value(), reverse, false);
    }
    return out;
}

Value rename_to_internal(const Value& value) { return rename_to_obj(value, false, false); }
Value rename_to_yaml(const Value& value) { return rename_to_obj(value, true, false); }
Value rename_to_internal_deep(const Value& value) { return rename_deep(value, false, false); }
Value rename_to_yaml_deep(const Value& value) { return rename_deep(value, true, false); }

Value remove_none_values(const Value& value) { return remove_none_inner(value).value_or(Value(nullptr)); }

std::string ensure_ascii_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char32_t cp : utf8_decode(text)) {
        char buf[16];
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0xFFFF) {
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(cp));
            out += buf;
        } else {
            unsigned v = static_cast<unsigned>(cp) - 0x10000;
            std::snprintf(buf, sizeof buf, "\\u%04x\\u%04x", 0xD800 + (v >> 10), 0xDC00 + (v & 0x3FF));
            out += buf;
        }
    }
    return out;
}

std::string to_compact_json(const Value& value) { return ensure_ascii_escape(to_json_string(value, false)); }

std::string to_canonical_json(const Value& value) {
    return ensure_ascii_escape(to_json_string(sorted(value), false));
}

}  // namespace koipy::config
