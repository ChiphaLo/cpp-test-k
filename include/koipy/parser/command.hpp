// "/set $.path value" style configuration commands (port of parser/command.rs).
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <tuple>

#include "koipy/parser/yaml_path.hpp"

namespace koipy::parser {

enum class ValueType { String, Integer, Float, Boolean, Null, List, Dict, Datetime };

std::string value_type_display(ValueType type);
ValueType detect_type(const Value& value);
// True when text matches one of the supported datetime formats.
bool is_datetime(std::string_view text);
Value infer_and_parse_value(std::string_view raw);

struct ParsedCommand {
    std::string operation;
    std::string path;
    Value value;
};

// Throws std::invalid_argument with the upstream message on bad input.
ParsedCommand parse_command(std::string_view command);
// As parse_command, but returns nullopt on bad input instead of throwing.
std::optional<ParsedCommand> try_parse_command(std::string_view command);
std::string normalize_path(std::string_view path);

struct CommandResult {
    bool ok = false;
    std::string message;
    std::optional<Value> value;
};

class YamlCommandExecutor {
public:
    explicit YamlCommandExecutor(YamlPathHandler& handler) : handler_(handler) {}
    CommandResult execute(std::string_view command);

private:
    YamlPathHandler& handler_;
};

}  // namespace koipy::parser
