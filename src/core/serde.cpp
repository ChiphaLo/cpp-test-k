// serde's Unexpected / Expected texts for the subset of types the config uses.
#include "koipy/serde.hpp"

#include <cmath>

#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"

namespace koipy::serde {

namespace {

// serde's WithDecimalPoint: Rust Display plus ".0" when no '.' was written.
std::string with_decimal_point(double f) {
    if (std::isnan(f)) return "NaN";
    if (std::isinf(f)) return f < 0 ? "-inf" : "inf";
    std::string text = rust_display_float(f);
    if (text.find('.') == std::string::npos) text += ".0";
    return text;
}

}  // namespace

std::string unexpected(const Value& value) {
    switch (value.type()) {
        case Value::value_t::null:
        case Value::value_t::discarded:
            return "unit value";
        case Value::value_t::boolean:
            return std::string("boolean `") + (value.get<bool>() ? "true" : "false") + "`";
        case Value::value_t::number_integer:
            return "integer `" + std::to_string(value.get<std::int64_t>()) + "`";
        case Value::value_t::number_unsigned:
            return "integer `" + std::to_string(value.get<std::uint64_t>()) + "`";
        case Value::value_t::number_float:
            return "floating point `" + with_decimal_point(value.get<double>()) + "`";
        case Value::value_t::string:
            return "string " + rust_debug_str(value.get_ref<const std::string&>());
        case Value::value_t::array:
            return "sequence";
        case Value::value_t::object:
            return "map";
        case Value::value_t::binary:
            return "byte array";
    }
    return "unit value";
}

void invalid_type(const Value& value, std::string_view expected) {
    throw DeError("invalid type: " + unexpected(value) + ", expected " + std::string(expected));
}

void invalid_value(const Value& value, std::string_view expected) {
    throw DeError("invalid value: " + unexpected(value) + ", expected " + std::string(expected));
}

void de(const Value& v, bool& out) {
    if (!v.is_boolean()) invalid_type(v, "a boolean");
    out = v.get<bool>();
}

void de(const Value& v, std::int64_t& out) {
    if (v.is_number_unsigned()) {
        auto u = v.get<std::uint64_t>();
        if (u > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) invalid_value(v, "i64");
        out = static_cast<std::int64_t>(u);
        return;
    }
    if (v.is_number_integer()) {
        out = v.get<std::int64_t>();
        return;
    }
    invalid_type(v, "i64");
}

void de(const Value& v, std::uint32_t& out) {
    if (v.is_number_unsigned()) {
        auto u = v.get<std::uint64_t>();
        if (u > std::numeric_limits<std::uint32_t>::max()) invalid_value(v, "u32");
        out = static_cast<std::uint32_t>(u);
        return;
    }
    if (v.is_number_integer()) {
        auto i = v.get<std::int64_t>();
        if (i < 0 || i > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max())) invalid_value(v, "u32");
        out = static_cast<std::uint32_t>(i);
        return;
    }
    invalid_type(v, "u32");
}

void de(const Value& v, std::int32_t& out) {
    if (v.is_number_unsigned()) {
        auto u = v.get<std::uint64_t>();
        if (u > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) invalid_value(v, "i32");
        out = static_cast<std::int32_t>(u);
        return;
    }
    if (v.is_number_integer()) {
        auto i = v.get<std::int64_t>();
        if (i < std::numeric_limits<std::int32_t>::min() || i > std::numeric_limits<std::int32_t>::max())
            invalid_value(v, "i32");
        out = static_cast<std::int32_t>(i);
        return;
    }
    invalid_type(v, "i32");
}

void de(const Value& v, double& out) {
    if (v.is_number_float()) {
        out = v.get<double>();
    } else if (v.is_number_unsigned()) {
        out = static_cast<double>(v.get<std::uint64_t>());
    } else if (v.is_number_integer()) {
        out = static_cast<double>(v.get<std::int64_t>());
    } else {
        invalid_type(v, "f64");
    }
}

void de(const Value& v, std::string& out) {
    if (!v.is_string()) invalid_type(v, "a string");
    out = v.get<std::string>();
}

void de(const Value& v, std::map<std::string, std::string>& out) {
    if (v.is_null()) {
        out.clear();
        return;
    }
    if (!v.is_object()) invalid_type(v, "a map");
    std::map<std::string, std::string> fresh;
    for (auto it = v.begin(); it != v.end(); ++it) {
        std::string value;
        de(it.value(), value);
        fresh[it.key()] = std::move(value);
    }
    out = std::move(fresh);
}

Value ser(bool v) { return Value(v); }
Value ser(std::int64_t v) { return Value(v); }
Value ser(std::uint32_t v) { return Value(static_cast<std::int64_t>(v)); }
Value ser(std::int32_t v) { return Value(static_cast<std::int64_t>(v)); }
Value ser(double v) { return Value(v); }
Value ser(const std::string& v) { return Value(v); }

Value ser(const std::map<std::string, std::string>& v) {
    Value out = Value::object();
    for (const auto& [k, val] : v) out[k] = val;
    return out;
}

}  // namespace koipy::serde
