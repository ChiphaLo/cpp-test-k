// Dynamic ordered value shared by every module, plus YAML loading.
#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace koipy {

// Insertion-ordered dynamic value, mirrors serde_yaml::Value / serde_json::Value.
using Value = nlohmann::ordered_json;

// Error raised when YAML text cannot be parsed; what() is serde_yaml's Display text.
// what() is the full serde_yaml Display text (with " at line L column C" when known).
class YamlError : public std::runtime_error {
public:
    YamlError(const std::string& message, std::optional<std::size_t> line, std::optional<std::size_t> column)
        : std::runtime_error(message), line_(line), column_(column) {}
    std::optional<std::size_t> line() const { return line_; }
    std::optional<std::size_t> column() const { return column_; }

private:
    std::optional<std::size_t> line_;
    std::optional<std::size_t> column_;
};

// Parses YAML like serde_yaml::from_str::<Value> (libyaml parser, serde_yaml
// 0.9 scalar resolution). Errors carry serde_yaml's message text.
Value load_yaml(std::string_view text);

// serde_yaml::to_string for a Value (libyaml emitter, serde_yaml scalar styles).
std::string to_yaml_string(const Value& value);

// Resolves an untagged plain YAML scalar like serde_yaml (null/bool/int/float/string).
Value yaml_resolve_plain_scalar(const std::string& text);
Value yaml_resolve_plain_scalar(std::string&& text);

// Leading zeros followed by digits stay strings (YAML 1.2), e.g. "007".
bool yaml_digits_but_not_number(std::string_view scalar);

// Parses JSON keeping key order; throws nlohmann::json::exception on failure.
Value load_json(std::string_view text);

// Python-style truthiness.
bool truthy(const Value& value);

// Returns the string payload when the value is a string.
std::optional<std::string> as_str(const Value& value);

// Integer view: integers and floats truncated, like serde Number::as_i64 + as_f64 fallback.
std::optional<std::int64_t> number_as_i64(const Value& value);

// True when the value is an integer (signed or unsigned).
bool is_integer(const Value& value);

// Looks up a key in an object, returning nullptr when missing or not an object.
const Value* get(const Value& object, std::string_view key);
Value* get_mut(Value& object, std::string_view key);

// Removes a key from an ordered object and returns the removed value.
std::optional<Value> remove_key(Value& object, std::string_view key);

// Removes a key like indexmap's swap_remove (serde_yaml / serde_json Map::remove):
// the last entry takes the removed entry's position.
std::optional<Value> swap_remove_key(Value& object, std::string_view key);

// Formats a number the way serde_yaml displays it.
std::string number_to_string(const Value& value);

// Shortest round-trip float text with Python repr rules ("1.0", "1e+30" -> "1e+30").
std::string shortest_float(double value);

// Python repr of a float ("1.0", "1e-05", "inf").
std::string py_float_repr_plain(double value);

}  // namespace koipy
