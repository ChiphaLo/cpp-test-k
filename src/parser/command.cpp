// Port of utils/src/parser/command.rs.
#include "koipy/parser/command.hpp"

#include <stdexcept>

#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"

namespace koipy::parser {

namespace {

// Minimal re-implementation of chrono's parse_from_str for
// "%Y-%m-%d %H:%M:%S" / "%Y/%m/%d %H:%M:%S" (date-only formats never match upstream,
// because the time is appended as a literal "00:00:00").
struct Cursor {
    std::string_view s;
    void skip_ws() { s = trim_start(s); }
    std::optional<long long> number(std::size_t min, std::size_t max) {
        std::size_t n = 0;
        while (n < s.size() && n < max && s[n] >= '0' && s[n] <= '9') ++n;
        if (n < min) return std::nullopt;
        long long v = 0;
        for (std::size_t i = 0; i < n; ++i) {
            v = v * 10 + (s[i] - '0');
            if (v > 1000000000LL) return std::nullopt;
        }
        s.remove_prefix(n);
        return v;
    }
    bool literal(char c) {
        if (s.empty() || s[0] != c) return false;
        s.remove_prefix(1);
        return true;
    }
};

bool valid_date(long long y, long long m, long long d) {
    if (y < -262143 || y > 262142 || m < 1 || m > 12 || d < 1) return false;
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    int max = days[m - 1] + (m == 2 && leap ? 1 : 0);
    return d <= max;
}

bool parse_with(std::string_view text, char sep) {
    Cursor c{text};
    c.skip_ws();
    std::optional<long long> year;
    if (!c.s.empty() && (c.s[0] == '-' || c.s[0] == '+')) {
        bool neg = c.s[0] == '-';
        c.s.remove_prefix(1);
        auto v = c.number(1, 64);
        if (!v) return false;
        year = neg ? -*v : *v;
    } else {
        year = c.number(1, 4);
    }
    if (!year || !c.literal(sep)) return false;
    c.skip_ws();
    auto month = c.number(1, 2);
    if (!month || !c.literal(sep)) return false;
    c.skip_ws();
    auto day = c.number(1, 2);
    if (!day) return false;
    c.skip_ws();  // the space item matches zero or more whitespace
    c.skip_ws();
    auto hour = c.number(1, 2);
    if (!hour || !c.literal(':')) return false;
    c.skip_ws();
    auto minute = c.number(1, 2);
    if (!minute || !c.literal(':')) return false;
    c.skip_ws();
    auto second = c.number(1, 2);
    if (!second || !c.s.empty()) return false;
    if (*hour > 23 || *minute > 59 || *second > 60) return false;
    return valid_date(*year, *month, *day);
}

bool is_ascii(std::string_view text) {
    for (char c : text)
        if (static_cast<unsigned char>(c) >= 0x80) return false;
    return true;
}

bool is_operation_name(std::string_view op) {
    if (op.empty()) return false;
    // In ASCII the class below is exactly [A-Za-z0-9_].
    if (is_ascii(op)) {
        for (char c : op)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
        return true;
    }
    static const Regex re(R"(^[\p{Alphabetic}\p{Nd}\p{Nl}\p{No}_]+$)");
    return re.is_match(op);
}

const char* kInvalid = "Invalid command format. Expected: /command path <value>";

// str::splitn(3, char::is_whitespace)
std::vector<std::string> splitn3_ws(std::string_view text) {
    std::vector<std::string> parts;
    if (is_ascii(text)) {
        std::size_t start = 0;
        for (std::size_t i = 0; i < text.size() && parts.size() < 2; ++i) {
            if (is_unicode_whitespace(static_cast<unsigned char>(text[i]))) {
                parts.emplace_back(text.substr(start, i - start));
                start = i + 1;
            }
        }
        parts.emplace_back(text.substr(start));
        return parts;
    }
    std::u32string cps = utf8_decode(text);
    std::u32string cur;
    std::size_t i = 0;
    for (; i < cps.size(); ++i) {
        if (parts.size() < 2 && is_unicode_whitespace(cps[i])) {
            parts.push_back(utf8_encode(cur));
            cur.clear();
        } else {
            cur.push_back(cps[i]);
        }
    }
    parts.push_back(utf8_encode(cur));
    return parts;
}

// The first byte of every JSON text that nlohmann (like serde_json) accepts,
// once the leading whitespace that trim() already removed is gone.
bool may_start_json_value(std::string_view text) {
    if (text.empty()) return false;
    char c = text.front();
    return c == '{' || c == '[' || c == '"' || c == '-' || (c >= '0' && c <= '9') || c == 't' || c == 'f' ||
           c == 'n';
}

}  // namespace

std::string value_type_display(ValueType type) {
    switch (type) {
        case ValueType::String: return "string (str)";
        case ValueType::Integer: return "integer (int)";
        case ValueType::Float: return "float";
        case ValueType::Boolean: return "boolean (bool)";
        case ValueType::Null: return "null (None)";
        case ValueType::List: return "list";
        case ValueType::Dict: return "dict";
        case ValueType::Datetime: return "datetime";
    }
    return "string (str)";
}

bool is_datetime(std::string_view text) { return parse_with(text, '-') || parse_with(text, '/'); }

ValueType detect_type(const Value& value) {
    if (value.is_null()) return ValueType::Null;
    if (value.is_boolean()) return ValueType::Boolean;
    if (value.is_number_float()) return ValueType::Float;
    if (value.is_number()) return ValueType::Integer;
    if (value.is_string()) return is_datetime(value.get_ref<const std::string&>()) ? ValueType::Datetime : ValueType::String;
    if (value.is_array()) return ValueType::List;
    if (value.is_object()) return ValueType::Dict;
    return ValueType::String;
}

Value infer_and_parse_value(std::string_view raw) {
    std::string text(trim(raw));
    bool quoted = text.size() >= 2 && ((text.front() == '\'' && text.back() == '\'') ||
                                       (text.front() == '"' && text.back() == '"'));
    if (quoted) return Value(text.substr(1, text.size() - 2));
    std::string lower = ascii_lower(text);
    if (lower == "null") return Value(nullptr);
    if (lower == "true") return Value(true);
    if (lower == "false") return Value(false);
    if (text == "None") return Value(nullptr);
    // serde_json::from_str. Only text that can open a JSON value is parsed, and
    // without exceptions: plain words such as `x` are the common case, and a
    // thrown parse_error costs far more than the parse.
    if (may_start_json_value(text)) {
        Value v = Value::parse(text, nullptr, /*allow_exceptions=*/false);
        if (!v.is_discarded()) return v;
    }
    bool all_digits = !text.empty();
    for (char c : text) {
        if (c < '0' || c > '9') all_digits = false;
    }
    if (all_digits) {
        if (auto i = parse_i64(text)) return Value(*i);
    }
    if (auto f = rust_parse_f64(text)) return Value(*f);
    return Value(text);
}

std::optional<ParsedCommand> try_parse_command(std::string_view command) {
    std::string_view text = trim(command);
    if (text.empty() || text[0] != '/') return std::nullopt;
    auto parts = splitn3_ws(text.substr(1));
    if (!is_operation_name(parts[0])) return std::nullopt;
    if (parts.size() < 2 || parts[1].empty()) return std::nullopt;
    ParsedCommand out;
    out.value = parts.size() >= 3 ? infer_and_parse_value(parts[2]) : Value(nullptr);
    out.operation = std::move(parts[0]);
    out.path = std::move(parts[1]);
    return out;
}

ParsedCommand parse_command(std::string_view command) {
    auto parsed = try_parse_command(command);
    if (!parsed) throw std::invalid_argument(kInvalid);
    return std::move(*parsed);
}

std::string normalize_path(std::string_view path) {
    if (!path.empty() && path[0] == '$') return std::string(path);
    return "$." + std::string(path);
}

CommandResult YamlCommandExecutor::execute(std::string_view command) {
    std::optional<ParsedCommand> parsed = try_parse_command(command);
    if (!parsed) return {false, std::string("Error executing command: ") + kInvalid, std::nullopt};
    std::string path = normalize_path(parsed->path);
    std::string op = ascii_lower(parsed->operation);
    try {
        if (op == "set") {
            handler_.set_value(path, parsed->value);
            return {true, "Successfully set value", std::nullopt};
        }
        if (op == "get") return {true, "Successfully got value", handler_.get_value(path)};
        if (op == "del") {
            handler_.del_value(path);
            return {true, "Successfully deleted value", std::nullopt};
        }
    } catch (const PathError& e) {
        return {false, std::string("Error executing command: ") + e.what(), std::nullopt};
    }
    return {false, "Unknown operation: " + op, std::nullopt};
}

}  // namespace koipy::parser
