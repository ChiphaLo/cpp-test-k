// Strict JSON text to Value, for hot paths that parse many small documents.
#pragma once

#include <optional>
#include <string_view>

#include "koipy/value.hpp"

namespace koipy {

// The same result as Value::parse(text, nullptr, /*allow_exceptions=*/false)
// with nullopt for a discarded value: RFC 8259 text with optional surrounding
// whitespace, UTF-8 validated, integers kept as unsigned (non-negative) or
// signed when they fit, other numbers as double. It skips nlohmann's lexer,
// token buffer and SAX callbacks, which dominate on short inputs.
std::optional<Value> parse_json(std::string_view text);

}  // namespace koipy
