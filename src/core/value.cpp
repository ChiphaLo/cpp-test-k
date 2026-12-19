// Ordered value helpers and YAML loading with serde_yaml scalar rules.
#include "koipy/value.hpp"

#include <yaml-cpp/yaml.h>

#include <charconv>
#include <cmath>
#include <limits>
#include <set>
#include <vector>

#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"

namespace koipy {

namespace {

bool starts_with_sign(std::string_view s) { return !s.empty() && (s[0] == '+' || s[0] == '-'); }

// Leading zeros followed by digits stay strings per YAML 1.2.
bool digits_but_not_number(std::string_view scalar) {
    if (!scalar.empty() && (scalar[0] == '-' || scalar[0] == '+')) scalar.remove_prefix(1);
    if (scalar.size() <= 1 || scalar[0] != '0') return false;
    for (std::size_t i = 1; i < scalar.size(); ++i) {
        if (scalar[i] < '0' || scalar[i] > '9') return false;
    }
    return true;
}

// Rust from_str_radix semantics for unsigned values (optional '+' allowed).
template <typename T>
std::optional<T> from_radix(std::string_view text, int radix) {
    if (text.empty()) return std::nullopt;
    bool negative = false;
    if (text[0] == '+') {
        text.remove_prefix(1);
    } else if (text[0] == '-') {
        if constexpr (std::is_unsigned_v<T>) return std::nullopt;
        negative = true;
        text.remove_prefix(1);
    }
    if (text.empty()) return std::nullopt;
    // Accumulate in unsigned 64-bit and range check afterwards.
    std::uint64_t acc = 0;
    for (char c : text) {
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
        else return std::nullopt;
        if (d >= radix) return std::nullopt;
        if (acc > (std::numeric_limits<std::uint64_t>::max() - static_cast<std::uint64_t>(d)) /
                      static_cast<std::uint64_t>(radix)) {
            return std::nullopt;
        }
        acc = acc * static_cast<std::uint64_t>(radix) + static_cast<std::uint64_t>(d);
    }
    if constexpr (std::is_unsigned_v<T>) {
        return static_cast<T>(acc);
    } else {
        if (negative) {
            if (acc > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1) return std::nullopt;
            if (acc == static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1) {
                return std::numeric_limits<std::int64_t>::min();
            }
            return -static_cast<std::int64_t>(acc);
        }
        if (acc > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return std::nullopt;
        return static_cast<std::int64_t>(acc);
    }
}

std::optional<std::uint64_t> parse_unsigned_int(std::string_view scalar) {
    std::string_view unpositive = scalar;
    if (!unpositive.empty() && unpositive[0] == '+') unpositive.remove_prefix(1);
    for (auto [prefix, radix] : {std::pair{"0x", 16}, std::pair{"0o", 8}, std::pair{"0b", 2}}) {
        if (unpositive.substr(0, 2) == prefix) {
            auto rest = unpositive.substr(2);
            if (starts_with_sign(rest)) return std::nullopt;
            if (auto v = from_radix<std::uint64_t>(rest, radix)) return v;
        }
    }
    if (starts_with_sign(unpositive)) return std::nullopt;
    if (digits_but_not_number(scalar)) return std::nullopt;
    return from_radix<std::uint64_t>(unpositive, 10);
}

std::optional<std::int64_t> parse_negative_int(std::string_view scalar) {
    for (auto [prefix, radix] : {std::pair{"-0x", 16}, std::pair{"-0o", 8}, std::pair{"-0b", 2}}) {
        if (scalar.substr(0, 3) == prefix) {
            std::string negative = "-" + std::string(scalar.substr(3));
            if (auto v = from_radix<std::int64_t>(negative, radix)) return v;
        }
    }
    if (digits_but_not_number(scalar)) return std::nullopt;
    return from_radix<std::int64_t>(scalar, 10);
}

}  // namespace

// Rust f64::from_str grammar for finite decimal numbers (sign handled by caller).
std::optional<double> rust_parse_f64(std::string_view text) {
    std::string_view body = text;
    if (!body.empty() && (body[0] == '+' || body[0] == '-')) body.remove_prefix(1);
    std::size_t i = 0;
    std::size_t int_digits = 0;
    while (i < body.size() && body[i] >= '0' && body[i] <= '9') ++i, ++int_digits;
    std::size_t frac_digits = 0;
    if (i < body.size() && body[i] == '.') {
        ++i;
        while (i < body.size() && body[i] >= '0' && body[i] <= '9') ++i, ++frac_digits;
    }
    if (int_digits + frac_digits == 0) {
        std::string lower = ascii_lower(body);
        if (lower == "inf" || lower == "infinity") return text[0] == '-' ? -INFINITY : INFINITY;
        if (lower == "nan") return NAN;
        return std::nullopt;
    }
    if (i < body.size() && (body[i] == 'e' || body[i] == 'E')) {
        ++i;
        if (i < body.size() && (body[i] == '+' || body[i] == '-')) ++i;
        std::size_t exp_digits = 0;
        while (i < body.size() && body[i] >= '0' && body[i] <= '9') ++i, ++exp_digits;
        if (exp_digits == 0) return std::nullopt;
    }
    if (i != body.size()) return std::nullopt;
    std::string owned(text);
    if (!owned.empty() && owned[0] == '+') owned.erase(0, 1);
    double out = 0;
    auto res = std::from_chars(owned.data(), owned.data() + owned.size(), out);
    if (res.ec == std::errc::result_out_of_range) {
        // from_chars reports overflow/underflow; Rust saturates to inf or 0.
        bool neg = !owned.empty() && owned[0] == '-';
        auto epos = owned.find_first_of("eE");
        bool tiny = epos != std::string::npos && owned.find('-', epos) != std::string::npos;
        if (tiny) return neg ? -0.0 : 0.0;
        return neg ? -INFINITY : INFINITY;
    }
    if (res.ec != std::errc()) return std::nullopt;
    return out;
}

namespace {

std::optional<double> yaml_parse_f64(std::string_view scalar) {
    std::string_view unpositive = scalar;
    if (!unpositive.empty() && unpositive[0] == '+') {
        unpositive.remove_prefix(1);
        if (starts_with_sign(unpositive)) return std::nullopt;
    }
    if (unpositive == ".inf" || unpositive == ".Inf" || unpositive == ".INF") return INFINITY;
    if (scalar == "-.inf" || scalar == "-.Inf" || scalar == "-.INF") return -INFINITY;
    if (scalar == ".nan" || scalar == ".NaN" || scalar == ".NAN") return NAN;
    if (auto f = rust_parse_f64(unpositive); f && std::isfinite(*f)) return f;
    return std::nullopt;
}

Value resolve_plain_scalar(const std::string& v) {
    if (v.empty() || v == "null" || v == "Null" || v == "NULL" || v == "~") return Value(nullptr);
    if (v == "true" || v == "True" || v == "TRUE") return Value(true);
    if (v == "false" || v == "False" || v == "FALSE") return Value(false);
    if (auto u = parse_unsigned_int(v)) {
        if (*u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return Value(static_cast<std::int64_t>(*u));
        }
        return Value(*u);
    }
    if (auto i = parse_negative_int(v)) return Value(*i);
    if (!digits_but_not_number(v)) {
        if (auto f = yaml_parse_f64(v)) return Value(*f);
    }
    return Value(v);
}

std::string key_text(const Value& key) {
    if (key.is_string()) return key.get<std::string>();
    if (key.is_null()) return "null";
    if (key.is_boolean()) return key.get<bool>() ? "true" : "false";
    if (key.is_number()) return number_to_string(key);
    return to_json_string(key, false);
}

Value convert(const YAML::Node& node);

Value convert_scalar(const YAML::Node& node) {
    const std::string& tag = node.Tag();
    const std::string& text = node.Scalar();
    if (tag == "?" || tag.empty()) return resolve_plain_scalar(text);
    if (tag == "!") return Value(text);
    if (tag == "tag:yaml.org,2002:str") return Value(text);
    if (tag == "tag:yaml.org,2002:null") return Value(nullptr);
    if (tag == "tag:yaml.org,2002:bool" || tag == "tag:yaml.org,2002:int" || tag == "tag:yaml.org,2002:float") {
        Value v = resolve_plain_scalar(text);
        return v;
    }
    // Unknown tags keep the scalar payload resolved like a plain scalar.
    return resolve_plain_scalar(text);
}

Value convert(const YAML::Node& node) {
    switch (node.Type()) {
        case YAML::NodeType::Null:
        case YAML::NodeType::Undefined:
            if (node.Tag() == "!") return Value("");
            return Value(nullptr);
        case YAML::NodeType::Scalar:
            return convert_scalar(node);
        case YAML::NodeType::Sequence: {
            Value out = Value::array();
            for (const auto& item : node) out.push_back(convert(item));
            return out;
        }
        case YAML::NodeType::Map: {
            Value out = Value::object();
            for (const auto& kv : node) {
                std::string key = key_text(convert(kv.first));
                if (out.contains(key)) {
                    auto mark = kv.first.Mark();
                    throw YamlError("duplicate entry with key \"" + key + "\"",
                                    mark.is_null() ? std::nullopt : std::optional<std::size_t>(mark.line + 1),
                                    mark.is_null() ? std::nullopt : std::optional<std::size_t>(mark.column + 1));
                }
                out[key] = convert(kv.second);
            }
            return out;
        }
    }
    return Value(nullptr);
}

}  // namespace

Value load_yaml(std::string_view text) {
    std::vector<YAML::Node> docs;
    try {
        docs = YAML::LoadAll(std::string(text));
    } catch (const YAML::ParserException& e) {
        throw YamlError(e.msg, e.mark.is_null() ? std::nullopt : std::optional<std::size_t>(e.mark.line + 1),
                        e.mark.is_null() ? std::nullopt : std::optional<std::size_t>(e.mark.column + 1));
    } catch (const YAML::Exception& e) {
        throw YamlError(e.msg, std::nullopt, std::nullopt);
    }
    if (docs.empty()) return Value(nullptr);
    if (docs.size() > 1) {
        throw YamlError("deserializing from YAML containing more than one document is not supported", std::nullopt,
                        std::nullopt);
    }
    return convert(docs.front());
}

Value load_json(std::string_view text) { return Value::parse(text); }

bool truthy(const Value& value) {
    switch (value.type()) {
        case Value::value_t::null:
        case Value::value_t::discarded:
            return false;
        case Value::value_t::boolean:
            return value.get<bool>();
        case Value::value_t::number_integer:
            return value.get<std::int64_t>() != 0;
        case Value::value_t::number_unsigned:
            return value.get<std::uint64_t>() != 0;
        case Value::value_t::number_float:
            return value.get<double>() != 0.0;
        case Value::value_t::string:
            return !value.get_ref<const std::string&>().empty();
        case Value::value_t::array:
        case Value::value_t::object:
            return !value.empty();
        case Value::value_t::binary:
            return true;
    }
    return false;
}

std::optional<std::string> as_str(const Value& value) {
    if (value.is_string()) return value.get<std::string>();
    return std::nullopt;
}

std::optional<std::int64_t> number_as_i64(const Value& value) {
    if (value.is_number_integer() && !value.is_number_unsigned()) return value.get<std::int64_t>();
    if (value.is_number_unsigned()) {
        auto u = value.get<std::uint64_t>();
        if (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return static_cast<std::int64_t>(u);
        return std::numeric_limits<std::int64_t>::max();
    }
    if (value.is_number_float()) {
        double f = value.get<double>();
        if (std::isnan(f)) return 0;
        if (f >= 9.2233720368547758e18) return std::numeric_limits<std::int64_t>::max();
        if (f <= -9.2233720368547758e18) return std::numeric_limits<std::int64_t>::min();
        return static_cast<std::int64_t>(f);
    }
    return std::nullopt;
}

bool is_integer(const Value& value) { return value.is_number_integer() || value.is_number_unsigned(); }

const Value* get(const Value& object, std::string_view key) {
    if (!object.is_object()) return nullptr;
    auto it = object.find(std::string(key));
    if (it == object.end()) return nullptr;
    return &*it;
}

Value* get_mut(Value& object, std::string_view key) {
    if (!object.is_object()) return nullptr;
    auto it = object.find(std::string(key));
    if (it == object.end()) return nullptr;
    return &*it;
}

std::optional<Value> remove_key(Value& object, std::string_view key) {
    if (!object.is_object()) return std::nullopt;
    auto it = object.find(std::string(key));
    if (it == object.end()) return std::nullopt;
    Value removed = *it;
    object.erase(it);
    return removed;
}

std::optional<Value> swap_remove_key(Value& object, std::string_view key) {
    if (!object.is_object()) return std::nullopt;
    std::vector<std::string> keys;
    std::size_t index = 0;
    bool found = false;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (it.key() == key) {
            index = keys.size();
            found = true;
        }
        keys.push_back(it.key());
    }
    if (!found) return std::nullopt;
    Value removed = object[keys[index]];
    if (index + 1 != keys.size()) keys[index] = keys.back();
    keys.pop_back();
    Value rebuilt = Value::object();
    for (const auto& k : keys) rebuilt[k] = std::move(object[k]);
    object = std::move(rebuilt);
    return removed;
}

std::string shortest_float(double value) { return ryu_format(value); }

std::string number_to_string(const Value& value) {
    if (value.is_number_unsigned()) return std::to_string(value.get<std::uint64_t>());
    if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
    if (value.is_number_float()) {
        double f = value.get<double>();
        if (std::isnan(f)) return ".nan";
        if (std::isinf(f)) return f < 0 ? "-.inf" : ".inf";
        return ryu_format(f);
    }
    return "";
}

std::string py_float_repr_plain(double value) { return ryu_format(value); }

}  // namespace koipy
