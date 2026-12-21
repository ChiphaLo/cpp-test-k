// Port of utils/src/parser/command.rs.
#include "koipy/parser/command.hpp"

#include <stdexcept>

#include "koipy/json_reader.hpp"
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

// str::splitn(3, char::is_whitespace), as views into `text`.
struct Split3 {
    std::string_view part[3];
    std::size_t count = 0;
};

Split3 splitn3_ws_views(std::string_view text) {
    Split3 out;
    std::size_t start = 0;
    std::size_t i = 0;
    while (i < text.size() && out.count < 2) {
        auto b = static_cast<unsigned char>(text[i]);
        char32_t cp = b;
        std::size_t n = 1;
        if (b >= 0x80) n = utf8_decode_at(text, i, cp);
        if (is_unicode_whitespace(cp)) {
            out.part[out.count++] = text.substr(start, i - start);
            start = i + n;
        }
        i += n;
    }
    out.part[out.count++] = text.substr(start);
    return out;
}

// The same split over text that is not valid UTF-8, which is first decoded
// lossily (each bad sequence becomes U+FFFD) as Rust's &str would require.
std::vector<std::string> splitn3_ws_lossy(std::string_view text) {
    std::vector<std::string> parts;
    std::u32string cps = utf8_decode(text);
    std::u32string cur;
    for (std::size_t i = 0; i < cps.size(); ++i) {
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

// ASCII case-insensitive equality with a lower-case literal.
bool ascii_ieq(std::string_view text, std::string_view lower) {
    if (text.size() != lower.size()) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        if (c != lower[i]) return false;
    }
    return true;
}

// A JSON integer of at most 18 digits: optional '-', then 0 or a digit string
// without a leading zero. nlohmann stores non-negative ones as unsigned.
std::optional<Value> short_json_integer(std::string_view text) {
    std::size_t i = !text.empty() && text[0] == '-' ? 1 : 0;
    std::size_t digits = text.size() - i;
    if (digits == 0 || digits > 18) return std::nullopt;
    if (text[i] == '0' && digits > 1) return std::nullopt;
    std::uint64_t v = 0;
    for (std::size_t k = i; k < text.size(); ++k) {
        char c = text[k];
        if (c < '0' || c > '9') return std::nullopt;
        v = v * 10 + std::uint64_t(c - '0');
    }
    if (i == 1) return Value(-static_cast<std::int64_t>(v));
    return Value(v);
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
    std::string_view text = trim(raw);
    bool quoted = text.size() >= 2 && ((text.front() == '\'' && text.back() == '\'') ||
                                       (text.front() == '"' && text.back() == '"'));
    if (quoted) return Value(std::string(text.substr(1, text.size() - 2)));
    if (ascii_ieq(text, "null")) return Value(nullptr);
    if (ascii_ieq(text, "true")) return Value(true);
    if (ascii_ieq(text, "false")) return Value(false);
    if (text == "None") return Value(nullptr);
    // A short JSON integer gives what nlohmann's parser would (unsigned when
    // non-negative) without running it.
    if (auto v = short_json_integer(text)) return *v;
    // serde_json::from_str. Only text that can open a JSON value is parsed, and
    // without exceptions: plain words such as `x` are the common case, and a
    // thrown parse_error costs far more than the parse.
    if (may_start_json_value(text)) {
        if (auto v = parse_json(text)) return std::move(*v);
    }
    bool all_digits = !text.empty();
    for (char c : text) {
        if (c < '0' || c > '9') all_digits = false;
    }
    if (all_digits) {
        if (auto i = parse_i64(text)) return Value(*i);
    }
    if (auto f = rust_parse_f64(text)) return Value(*f);
    return Value(std::string(text));
}

namespace {

std::optional<ParsedCommand> build_command(std::string_view op, std::string_view path, const std::string_view* rest) {
    if (!is_operation_name(op)) return std::nullopt;
    if (path.empty()) return std::nullopt;
    std::optional<ParsedCommand> out(std::in_place);
    out->operation.assign(op);
    out->path.assign(path);
    if (rest) out->value = infer_and_parse_value(*rest);
    return out;
}

}  // namespace

std::optional<ParsedCommand> try_parse_command(std::string_view command) {
    std::string_view text = trim(command);
    if (text.empty() || text[0] != '/') return std::nullopt;
    text.remove_prefix(1);
    if (is_valid_utf8(text)) {
        Split3 parts = splitn3_ws_views(text);
        if (parts.count < 2) return std::nullopt;
        return build_command(parts.part[0], parts.part[1], parts.count >= 3 ? &parts.part[2] : nullptr);
    }
    auto parts = splitn3_ws_lossy(text);
    if (parts.size() < 2) {
        // A lone operation name still has to be checked, as upstream does,
        // but the command is invalid either way.
        return std::nullopt;
    }
    std::string_view rest = parts.size() >= 3 ? std::string_view(parts[2]) : std::string_view();
    return build_command(parts[0], parts[1], parts.size() >= 3 ? &rest : nullptr);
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
