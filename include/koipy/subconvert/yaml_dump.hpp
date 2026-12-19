// PyYAML compatible block-style YAML emitter (port of subconvet/yaml_dump.rs).
#pragma once

#include <string>

#include "koipy/value.hpp"

namespace koipy::subconvert {

struct YamlDumpOptions {
    bool allow_unicode = true;
    bool sort_keys = false;
};

std::string yaml_dump(const Value& value, YamlDumpOptions options = {});

// Scalar text as written by the emitter.
std::string scalar_text(const Value& value);

// Python float repr used for YAML output (".inf", "1.0e+30", "0.5").
std::string py_float_repr(double value);

// YAML 1.1 implicit tag of a plain scalar ("str", "int", "bool", ...).
std::string resolve_implicit_tag(const std::string& text);

}  // namespace koipy::subconvert
