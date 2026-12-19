// JSONPath-like access to nested YAML values (port of parser/yaml_path.rs).
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/value.hpp"

namespace koipy::parser {

class PathError : public std::runtime_error {
public:
    enum class Kind { Syntax, NotFound, InvalidDataType, Validation };
    PathError(Kind kind, const std::string& message) : std::runtime_error(message), kind_(kind) {}
    Kind kind() const { return kind_; }
    // "path_syntax", "path_not_found", "invalid_data_type", "validation".
    std::string kind_name() const;

private:
    Kind kind_;
};

struct PathComponent {
    std::optional<std::string> key;
    std::optional<std::size_t> index;
    bool is_array_access = false;
    std::string to_string() const;
};

std::vector<PathComponent> validate_path(std::string_view path);

class YamlPathHandler {
public:
    static constexpr const char* ROOT_PATH = "$.";
    static YamlPathHandler from_value(Value data);
    static YamlPathHandler from_yaml(std::string_view content);

    const Value& data() const { return data_; }
    Value& data_mut() { return data_; }

    const Value& get_value(std::string_view path) const;
    void set_value(std::string_view path, Value value);
    void del_value(std::string_view path);
    std::vector<std::string> get_all_paths(const std::string& prefix) const;

private:
    explicit YamlPathHandler(Value data) : data_(std::move(data)) {}
    Value data_;
};

}  // namespace koipy::parser
