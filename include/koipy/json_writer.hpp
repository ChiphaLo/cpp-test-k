// JSON text output matching serde_json, and float formatting helpers.
#pragma once

#include <string>

#include "koipy/value.hpp"

namespace koipy {

// Shortest round-trip digits and decimal exponent of the first digit.
struct FloatDigits {
    bool negative = false;
    std::string digits;  // e.g. "15" for 1.5e3
    int exponent = 0;    // power of ten of the first digit
};

FloatDigits float_digits(double value);

// Formats a finite float like the Rust `ryu` crate (serde_json / serde_yaml output).
std::string ryu_format(double value);

// Formats a finite float like the Rust `zmij` crate, which serde_json uses
// since 1.0.146: ryu's digits, but exponents carry a sign ("1e+21").
std::string zmij_format(double value);

// Formats a finite float like Rust's `{}` Display (never scientific).
std::string rust_display_float(double value);

// Formats a finite float like Rust's `{:e}`.
std::string rust_exp_float(double value);

// serde_json::to_string / to_string_pretty equivalent.
std::string to_json_string(const Value& value, bool pretty);
// Pretty output with a custom indent width (serde_json PrettyFormatter::with_indent).
std::string to_json_string_indent(const Value& value, int width);

// Escapes a string as a JSON literal with quotes.
std::string json_quote(const std::string& text);

}  // namespace koipy
