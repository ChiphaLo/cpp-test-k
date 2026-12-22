// A small stand-in for serde + serde_yaml::Value (de)serialization.
//
// Structs opt in with
//     static constexpr const char* serde_name = "BotCfg";
//     template <class V> void serde_fields(V& v) { v("cacheTime", cacheTime); ... }
// and get `#[serde(default)]` semantics: missing keys keep the default, unknown
// keys are ignored, and type mismatches raise serde's own error texts
// ("invalid type: string \"x\", expected i64").
#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "koipy/value.hpp"

namespace koipy::serde {

// A serde_yaml deserialization error; what() is the serde message.
class DeError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// serde's Unexpected Display for a value ("integer `5`", "string \"x\"", "map").
std::string unexpected(const Value& value);

[[noreturn]] void invalid_type(const Value& value, std::string_view expected);
[[noreturn]] void invalid_value(const Value& value, std::string_view expected);

void de(const Value& v, bool& out);
void de(const Value& v, std::int64_t& out);
void de(const Value& v, std::uint32_t& out);
void de(const Value& v, std::int32_t& out);
void de(const Value& v, double& out);
void de(const Value& v, std::string& out);
inline void de(const Value& v, Value& out) { out = v; }

Value ser(bool v);
Value ser(std::int64_t v);
Value ser(std::uint32_t v);
Value ser(std::int32_t v);
Value ser(double v);
Value ser(const std::string& v);
inline Value ser(const Value& v) { return v; }

template <class T>
concept SerdeStruct = requires(T& t) {
    { T::serde_name } -> std::convertible_to<const char*>;
};

template <class T>
void de(const Value& v, std::optional<T>& out);
template <class T>
void de(const Value& v, std::vector<T>& out);
void de(const Value& v, std::map<std::string, std::string>& out);
template <SerdeStruct T>
void de(const Value& v, T& out);

template <class T>
Value ser(const std::optional<T>& v);
template <class T>
Value ser(const std::vector<T>& v);
Value ser(const std::map<std::string, std::string>& v);
template <SerdeStruct T>
Value ser(const T& v);

// Field visitor that deserializes the one field named `key`.
struct FieldDe {
    std::string_view key;
    const Value& value;
    bool found = false;

    template <class T>
    void operator()(std::string_view name, T& field) {
        if (!found && name == key) {
            found = true;
            de(value, field);
        }
    }
    template <class T, class F>
    void custom(std::string_view name, T& field, F&& deserialize) {
        if (!found && name == key) {
            found = true;
            deserialize(value, field);
        }
    }
    template <class T>
    void skip_if_false(std::string_view name, T& field) {
        (*this)(name, field);
    }
    template <class T>
    void skip_if_zero(std::string_view name, T& field) {
        (*this)(name, field);
    }
};

// Field visitor that serializes every field in declaration order.
struct FieldSer {
    Value& out;

    template <class T>
    void operator()(std::string_view name, const T& field) {
        out[std::string(name)] = ser(field);
    }
    template <class T, class F>
    void custom(std::string_view name, const T& field, F&&) {
        out[std::string(name)] = ser(field);
    }
    // #[serde(skip_serializing_if = "Not::not")]
    void skip_if_false(std::string_view name, const bool& field) {
        if (field) out[std::string(name)] = ser(field);
    }
    // #[serde(skip_serializing_if = "zero_offset")]
    template <class T>
    void skip_if_zero(std::string_view name, const T& field) {
        if (field != 0) out[std::string(name)] = ser(field);
    }
};

template <class T>
void de(const Value& v, std::optional<T>& out) {
    if (v.is_null()) {
        out.reset();
        return;
    }
    T inner{};
    de(v, inner);
    out = std::move(inner);
}

template <class T>
void de(const Value& v, std::vector<T>& out) {
    if (v.is_null()) {
        out.clear();
        return;
    }
    if (!v.is_array()) invalid_type(v, "a sequence");
    std::vector<T> items;
    items.reserve(v.size());
    for (const auto& item : v) {
        T element{};
        de(item, element);
        items.push_back(std::move(element));
    }
    out = std::move(items);
}

template <SerdeStruct T>
void de(const Value& v, T& out) {
    T fresh{};
    if (v.is_null()) {
        out = std::move(fresh);
        return;
    }
    if (!v.is_object()) invalid_type(v, std::string("struct ") + T::serde_name);
    for (auto it = v.begin(); it != v.end(); ++it) {
        FieldDe visitor{it.key(), it.value()};
        fresh.serde_fields(visitor);
    }
    out = std::move(fresh);
}

template <class T>
Value ser(const std::optional<T>& v) {
    return v ? ser(*v) : Value(nullptr);
}

template <class T>
Value ser(const std::vector<T>& v) {
    Value out = Value::array();
    for (const auto& item : v) out.push_back(ser(item));
    return out;
}

template <SerdeStruct T>
Value ser(const T& v) {
    Value out = Value::object();
    FieldSer visitor{out};
    const_cast<T&>(v).serde_fields(visitor);
    return out;
}

// serde_yaml::from_value::<T>(value)
template <class T>
T from_value(const Value& value) {
    T out{};
    de(value, out);
    return out;
}

}  // namespace koipy::serde
