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

bool is_operation_name(std::string_view op) {
    static const Regex re(R"(^[\p{Alphabetic}\p{Nd}\p{Nl}\p{No}_]+$)");
    return !op.empty() && re.is_match(op);
}

const char* kInvalid = "Invalid command format. Expected: /command path <value>";

// str::splitn(3, char::is_whitespace)
std::vector<std::string> splitn3_ws(std::string_view text) {
    std::vector<std::string> parts;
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
    try {
        Value v = Value::parse(text);
        if (!v.is_discarded()) return v;
    } catch (const std::exception&) {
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

ParsedCommand parse_command(std::string_view command) {
    std::string_view text = trim(command);
    if (text.empty() || text[0] != '/') throw std::invalid_argument(kInvalid);
    auto parts = splitn3_ws(text.substr(1));
    const std::string& operation = parts[0];
    if (!is_operation_name(operation)) throw std::invalid_argument(kInvalid);
    if (parts.size() < 2 || parts[1].empty()) throw std::invalid_argument(kInvalid);
    ParsedCommand out;
    out.operation = operation;
    out.path = parts[1];
    out.value = parts.size() >= 3 ? infer_and_parse_value(parts[2]) : Value(nullptr);
    return out;
}

std::string normalize_path(std::string_view path) {
    if (!path.empty() && path[0] == '$') return std::string(path);
    return "$." + std::string(path);
}

CommandResult YamlCommandExecutor::execute(std::string_view command) {
    ParsedCommand parsed;
    try {
        parsed = parse_command(command);
    } catch (const std::exception& e) {
        return {false, std::string("Error executing command: ") + e.what(), std::nullopt};
    }
    std::string path = normalize_path(parsed.path);
    std::string op = ascii_lower(parsed.operation);
    try {
        if (op == "set") {
            handler_.set_value(path, parsed.value);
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
