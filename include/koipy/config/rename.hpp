#pragma once

// Port of utils/src/config/rename.rs: converts between internal field names
// (underscores) and exported configuration keys (dashes).

#include <string>
#include <string_view>

#include "koipy/value.hpp"

namespace koipy::config {

/// Renames one mapping level ('-' → '_' or reversed) and drops null values;
/// nested mappings are renamed too, sequences are left untouched.
Value rename_to_obj(const Value& value, bool reverse, bool keep_none);
Value rename_to_internal(const Value& value);
Value rename_to_yaml(const Value& value);
/// Like rename_to_obj but recursing into sequences as well.
Value rename_to_internal_deep(const Value& value);
Value rename_to_yaml_deep(const Value& value);

/// Drops nulls recursively; empty mappings vanish, empty sequences stay.
Value remove_none_values(const Value& value);

/// Compact JSON with non-ASCII escaped (Python json.dumps(ensure_ascii=True)).
std::string to_compact_json(const Value& value);
/// Deterministic JSON with keys sorted at every level.
std::string to_canonical_json(const Value& value);
/// Escapes every non-ASCII character as \uXXXX (surrogate pairs above U+FFFF).
std::string ensure_ascii_escape(std::string_view text);

}  // namespace koipy::config
