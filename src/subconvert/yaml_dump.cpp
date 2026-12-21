// PyYAML compatible block-style emitter. Mirrors utils/src/subconvet/yaml_dump.rs.
#include "koipy/subconvert/yaml_dump.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <string_view>
#include <vector>

#include "koipy/json_writer.hpp"
#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"

namespace koipy::subconvert {

namespace {

constexpr std::size_t kBestIndent = 2;
constexpr std::size_t kBestWidth = 80;

bool is_break(char32_t ch) { return ch == U'\n' || ch == 0x85 || ch == 0x2028 || ch == 0x2029; }

bool is_ws_like(char32_t c) {
    return c == 0 || c == U' ' || c == U'\t' || c == U'\r' || c == U'\n' || c == 0x85 || c == 0x2028 ||
           c == 0x2029;
}

// The code points of a scalar without allocating for the common case: ASCII
// text is indexed byte by byte, other text is decoded (lossily, as before)
// into a buffer that is reused from scalar to scalar.
class Chars {
public:
    void assign(std::string_view text) {
        text_ = text;
        ascii_ = true;
        for (char c : text) {
            if (static_cast<unsigned char>(c) >= 0x80) {
                ascii_ = false;
                break;
            }
        }
        if (!ascii_) {
            wide_.clear();
            utf8_decode_into(wide_, text);
        }
    }
    std::size_t size() const { return ascii_ ? text_.size() : wide_.size(); }
    char32_t operator[](std::size_t i) const {
        return ascii_ ? char32_t(static_cast<unsigned char>(text_[i])) : wide_[i];
    }
    // Appends code points [start, end) as UTF-8.
    void append(std::string& out, std::size_t start, std::size_t end) const {
        if (ascii_) {
            out.append(text_.data() + start, end - start);
        } else {
            for (std::size_t i = start; i < end; ++i) utf8_append(out, wide_[i]);
        }
    }

private:
    std::string_view text_;
    bool ascii_ = true;
    std::u32string wide_;
};

struct ScalarAnalysis {
    bool empty = false;
    bool multiline = false;
    bool allow_flow_plain = false;
    bool allow_block_plain = false;
    bool allow_single_quoted = false;
};

// ASCII characters that set no flag below anywhere but at index 0: printable,
// not a space, and none of , ? [ ] { } : #.
constexpr bool plain_interior(unsigned char c) {
    if (c < 0x21 || c > 0x7E) return false;
    switch (c) {
        case ',': case '?': case '[': case ']': case '{': case '}': case ':': case '#':
            return false;
        default:
            return true;
    }
}

constexpr bool ascii_alnum(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

ScalarAnalysis analyze_scalar(std::string_view scalar, const Chars& chars, bool allow_unicode) {
    if (scalar.empty()) return {true, false, false, true, true};
    // Common case: a word, host name or similar that starts with a letter or
    // digit and contains nothing the loop below would flag; it allows every
    // style.
    if (ascii_alnum(static_cast<unsigned char>(scalar[0]))) {
        bool simple = true;
        for (std::size_t i = 1; i < scalar.size(); ++i) {
            if (!plain_interior(static_cast<unsigned char>(scalar[i]))) {
                simple = false;
                break;
            }
        }
        if (simple) return {false, false, true, true, true};
    }
    bool block_indicators = false, flow_indicators = false, line_breaks = false, special_characters = false;
    bool leading_space = false, leading_break = false, trailing_space = false, trailing_break = false;
    bool break_space = false, space_break = false;
    if (scalar.rfind("---", 0) == 0 || scalar.rfind("...", 0) == 0) {
        block_indicators = true;
        flow_indicators = true;
    }
    bool preceded_by_whitespace = true;
    bool followed_by_whitespace = chars.size() == 1 || is_ws_like(chars[1]);
    bool previous_space = false, previous_break = false;
    std::size_t len = chars.size();
    for (std::size_t index = 0; index < len; ++index) {
        char32_t ch = chars[index];
        if (index == 0) {
            switch (ch) {
                case U'#': case U',': case U'[': case U']': case U'{': case U'}': case U'&': case U'*':
                case U'!': case U'|': case U'>': case U'\'': case U'"': case U'%': case U'@': case U'`':
                    flow_indicators = true;
                    block_indicators = true;
                    break;
                default:
                    break;
            }
            if (ch == U'?' || ch == U':') {
                flow_indicators = true;
                if (followed_by_whitespace) block_indicators = true;
            }
            if (ch == U'-' && followed_by_whitespace) {
                flow_indicators = true;
                block_indicators = true;
            }
        } else {
            if (ch == U',' || ch == U'?' || ch == U'[' || ch == U']' || ch == U'{' || ch == U'}') {
                flow_indicators = true;
            }
            if (ch == U':') {
                flow_indicators = true;
                if (followed_by_whitespace) block_indicators = true;
            }
            if (ch == U'#' && preceded_by_whitespace) {
                flow_indicators = true;
                block_indicators = true;
            }
        }
        if (is_break(ch)) line_breaks = true;
        if (!(ch == U'\n' || (ch >= 0x20 && ch <= 0x7E))) {
            bool unicode_ok = ch == 0x85 || (ch >= 0xA0 && ch <= 0xD7FF) || (ch >= 0xE000 && ch <= 0xFFFD) ||
                              (ch >= 0x10000 && ch <= 0x10FFFF);
            if (unicode_ok && ch != 0xFEFF) {
                if (!allow_unicode) special_characters = true;
            } else {
                special_characters = true;
            }
        }
        if (ch == U' ') {
            if (index == 0) leading_space = true;
            if (index == len - 1) trailing_space = true;
            if (previous_break) break_space = true;
            previous_space = true;
            previous_break = false;
        } else if (is_break(ch)) {
            if (index == 0) leading_break = true;
            if (index == len - 1) trailing_break = true;
            if (previous_space) space_break = true;
            previous_space = false;
            previous_break = true;
        } else {
            previous_space = false;
            previous_break = false;
        }
        preceded_by_whitespace = is_ws_like(ch);
        // Same look-ahead as the Rust port (one character after the current one).
        followed_by_whitespace = index + 1 >= len ? true : is_ws_like(chars[index + 1]);
    }
    ScalarAnalysis a;
    a.allow_flow_plain = true;
    a.allow_block_plain = true;
    a.allow_single_quoted = true;
    if (leading_space || leading_break || trailing_space || trailing_break) {
        a.allow_flow_plain = a.allow_block_plain = false;
    }
    if (break_space) a.allow_flow_plain = a.allow_block_plain = a.allow_single_quoted = false;
    if (space_break || special_characters) a.allow_flow_plain = a.allow_block_plain = a.allow_single_quoted = false;
    if (line_breaks) a.allow_flow_plain = a.allow_block_plain = false;
    if (flow_indicators) a.allow_flow_plain = false;
    if (block_indicators) a.allow_block_plain = false;
    a.empty = false;
    a.multiline = line_breaks;
    return a;
}

std::string_view implicit_tag(std::string_view text);

char choose_scalar_style(std::string_view text, const ScalarAnalysis& analysis, bool simple_key_context,
                         bool is_str) {
    bool implicit0 = !is_str || implicit_tag(text) == "str";
    if (implicit0 && !(simple_key_context && (analysis.empty || analysis.multiline)) && analysis.allow_block_plain) {
        return ' ';
    }
    if (analysis.allow_single_quoted && !(simple_key_context && analysis.multiline)) return '\'';
    return '"';
}

std::string escape_double_quoted(char32_t ch) {
    const char* simple = "";
    switch (ch) {
        case 0: simple = "0"; break;
        case 7: simple = "a"; break;
        case 8: simple = "b"; break;
        case U'\t': simple = "t"; break;
        case U'\n': simple = "n"; break;
        case 0x0B: simple = "v"; break;
        case 0x0C: simple = "f"; break;
        case U'\r': simple = "r"; break;
        case 0x1B: simple = "e"; break;
        case U'"': simple = "\""; break;
        case U'\\': simple = "\\"; break;
        case 0x85: simple = "N"; break;
        case 0xA0: simple = "_"; break;
        case 0x2028: simple = "L"; break;
        case 0x2029: simple = "P"; break;
        default: break;
    }
    if (*simple) return std::string("\\") + simple;
    char buf[16];
    auto code = static_cast<unsigned>(ch);
    if (code <= 0xFF) {
        std::snprintf(buf, sizeof(buf), "\\x%02X", code);
    } else if (code <= 0xFFFF) {
        std::snprintf(buf, sizeof(buf), "\\u%04X", code);
    } else {
        std::snprintf(buf, sizeof(buf), "\\U%08X", code);
    }
    return buf;
}

class Emitter {
public:
    explicit Emitter(YamlDumpOptions options) : allow_unicode_(options.allow_unicode), sort_keys_(options.sort_keys) {}

    std::string finish(const Value& value) {
        emit_node(value, false, false, false);
        write_indent();
        return out_;
    }

private:
    std::string out_;
    std::size_t column_ = 0;
    std::optional<std::size_t> indent_;
    std::vector<std::optional<std::size_t>> indents_;
    bool whitespace_ = true;
    bool indention_ = true;
    bool allow_unicode_;
    bool sort_keys_;
    Chars chars_;  // the scalar being written

    // Indicators are ASCII, so their length is their width.
    void write_indicator(std::string_view indicator, bool need_whitespace, bool whitespace, bool indention) {
        if (whitespace_ || !need_whitespace) {
            out_ += indicator;
            column_ += indicator.size();
        } else {
            out_.push_back(' ');
            out_ += indicator;
            column_ += indicator.size() + 1;
        }
        whitespace_ = whitespace;
        indention_ = indention_ && indention;
    }

    void write_line_break() {
        out_.push_back('\n');
        whitespace_ = true;
        indention_ = true;
        column_ = 0;
    }

    void write_indent() {
        std::size_t indent = indent_.value_or(0);
        if (!indention_ || column_ > indent || (column_ == indent && !whitespace_)) write_line_break();
        if (column_ < indent) {
            whitespace_ = true;
            out_.append(indent - column_, ' ');
            column_ = indent;
        }
    }

    void increase_indent(bool flow, bool indentless) {
        indents_.push_back(indent_);
        if (!indent_) {
            indent_ = flow ? kBestIndent : 0;
        } else if (!indentless) {
            indent_ = *indent_ + kBestIndent;
        }
    }

    void pop_indent() {
        if (indents_.empty()) {
            indent_.reset();
        } else {
            indent_ = indents_.back();
            indents_.pop_back();
        }
    }

    void emit_node(const Value& value, bool mapping, bool simple_key, bool root) {
        if (value.is_object() && value.empty()) {
            write_indicator("{", true, true, false);
            write_indicator("}", false, false, false);
        } else if (value.is_array() && value.empty()) {
            write_indicator("[", true, true, false);
            write_indicator("]", false, false, false);
        } else if (value.is_object()) {
            emit_block_mapping(value);
        } else if (value.is_array()) {
            bool indentless = mapping && !indention_;
            emit_block_sequence(value, indentless);
        } else {
            emit_scalar(value, simple_key, root);
        }
    }

    void emit_block_mapping(const Value& map) {
        increase_indent(false, false);
        std::vector<std::pair<const std::string*, const Value*>> items;
        items.reserve(map.size());
        for (auto it = map.begin(); it != map.end(); ++it) items.emplace_back(&it.key(), &it.value());
        if (sort_keys_) {
            std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return *a.first < *b.first; });
        }
        for (const auto& [key, value] : items) {
            write_indent();
            chars_.assign(*key);
            ScalarAnalysis analysis = analyze_scalar(*key, chars_, allow_unicode_);
            bool simple = chars_.size() < 128 && !analysis.empty && !analysis.multiline;
            if (simple) {
                emit_scalar_text(*key, true, true, false);
                write_indicator(":", false, false, false);
            } else {
                write_indicator("?", true, false, true);
                emit_scalar_text(*key, true, false, false);
                write_indent();
                write_indicator(":", true, false, true);
            }
            emit_node(*value, true, false, false);
        }
        pop_indent();
    }

    void emit_block_sequence(const Value& seq, bool indentless) {
        increase_indent(false, indentless);
        for (const auto& item : seq) {
            write_indent();
            write_indicator("-", true, false, true);
            emit_node(item, false, false, false);
        }
        pop_indent();
    }

    void emit_scalar(const Value& value, bool simple_key, bool root) {
        if (value.is_string()) {
            emit_scalar_text(value.get_ref<const std::string&>(), true, simple_key, root);
        } else {
            std::string text = scalar_text(value);
            emit_scalar_text(text, false, simple_key, root);
        }
    }

    void emit_scalar_text(std::string_view text, bool is_str, bool simple_key, bool root) {
        increase_indent(true, false);
        chars_.assign(text);
        ScalarAnalysis analysis = analyze_scalar(text, chars_, allow_unicode_);
        char style = choose_scalar_style(text, analysis, simple_key, is_str);
        bool split_lines = !simple_key;
        if (style == '\'') {
            write_single_quoted(text, split_lines);
        } else if (style == '"') {
            write_double_quoted(text, split_lines);
        } else {
            write_plain(text, split_lines, root);
        }
        pop_indent();
    }

    void write_run(const Chars& chars, std::size_t start, std::size_t end) {
        column_ += end - start;
        chars.append(out_, start, end);
    }

    void write_breaks(const Chars& chars, std::size_t start, std::size_t end) {
        if (chars[start] == U'\n') write_line_break();
        for (std::size_t i = start; i < end; ++i) {
            if (chars[i] == U'\n') {
                write_line_break();
            } else {
                utf8_append(out_, chars[i]);
                whitespace_ = true;
                indention_ = true;
                column_ = 0;
            }
        }
        write_indent();
    }

    void write_plain(std::string_view text, bool split_lines, bool /*root*/) {
        if (text.empty()) return;
        if (!whitespace_) {
            out_.push_back(' ');
            column_ += 1;
        }
        whitespace_ = false;
        indention_ = false;
        const Chars& chars = chars_;
        // Without spaces or line breaks the loop below writes one run.
        bool one_run = true;
        for (std::size_t i = 0; i < chars.size(); ++i) {
            if (chars[i] == U' ' || is_break(chars[i])) {
                one_run = false;
                break;
            }
        }
        if (one_run) {
            write_run(chars, 0, chars.size());
            return;
        }
        std::size_t start = 0, end = 0;
        bool spaces = false, breaks = false;
        while (end <= chars.size()) {
            std::optional<char32_t> ch;
            if (end < chars.size()) ch = chars[end];
            if (spaces) {
                if (ch != U' ') {
                    if (start + 1 == end && column_ > kBestWidth && split_lines) {
                        write_indent();
                        whitespace_ = false;
                        indention_ = false;
                    } else {
                        write_run(chars, start, end);
                    }
                    start = end;
                }
            } else if (breaks) {
                if (!ch || !is_break(*ch)) {
                    write_breaks(chars, start, end);
                    whitespace_ = false;
                    indention_ = false;
                    start = end;
                }
            } else if (!ch || *ch == U' ' || is_break(*ch)) {
                write_run(chars, start, end);
                start = end;
            }
            if (ch) {
                spaces = *ch == U' ';
                breaks = is_break(*ch);
            }
            ++end;
        }
    }

    void write_single_quoted(std::string_view /*text*/, bool split_lines) {
        write_indicator("'", true, false, false);
        const Chars& chars = chars_;
        std::size_t start = 0, end = 0;
        bool spaces = false, breaks = false;
        while (end <= chars.size()) {
            std::optional<char32_t> ch;
            if (end < chars.size()) ch = chars[end];
            if (spaces) {
                if (ch != U' ') {
                    if (start + 1 == end && column_ > kBestWidth && split_lines && start != 0 && end != chars.size()) {
                        write_indent();
                    } else {
                        write_run(chars, start, end);
                    }
                    start = end;
                }
            } else if (breaks) {
                if (!ch || !is_break(*ch)) {
                    write_breaks(chars, start, end);
                    start = end;
                }
            } else if ((!ch || *ch == U' ' || is_break(*ch) || *ch == U'\'') && start < end) {
                write_run(chars, start, end);
                start = end;
            }
            if (ch == U'\'') {
                out_ += "''";
                column_ += 2;
                start = end + 1;
            }
            if (ch) {
                spaces = *ch == U' ';
                breaks = is_break(*ch);
            }
            ++end;
        }
        write_indicator("'", false, false, false);
    }

    void write_double_quoted(std::string_view /*text*/, bool split_lines) {
        write_indicator("\"", true, false, false);
        const Chars& chars = chars_;
        std::size_t start = 0, end = 0;
        while (end <= chars.size()) {
            std::optional<char32_t> ch;
            if (end < chars.size()) ch = chars[end];
            bool needs_escape = true;
            if (ch) {
                char32_t c = *ch;
                bool printable = (c >= 0x20 && c <= 0x7E) ||
                                 (allow_unicode_ && ((c >= 0xA0 && c <= 0xD7FF) || (c >= 0xE000 && c <= 0xFFFD)));
                needs_escape = c == U'"' || c == U'\\' || c == 0x85 || c == 0x2028 || c == 0x2029 || c == 0xFEFF ||
                               !printable;
            }
            if (needs_escape) {
                if (start < end) {
                    write_run(chars, start, end);
                    start = end;
                }
                if (ch) {
                    std::string data = escape_double_quoted(*ch);
                    column_ += data.size();  // escapes are ASCII
                    out_ += data;
                    start = end + 1;
                }
            }
            if (0 < end && end < chars.size() - 1 && (ch == U' ' || start >= end)) {
                std::size_t run_len = end > start ? end - start : 0;
                if (column_ + run_len > kBestWidth && split_lines) {
                    std::size_t data_len = start < end ? end - start : 0;
                    if (data_len) chars.append(out_, start, end);
                    out_.push_back('\\');
                    column_ += data_len + 1;
                    if (start < end) start = end;
                    write_indent();
                    whitespace_ = false;
                    indention_ = false;
                    if (start < chars.size() && chars[start] == U' ') {
                        out_.push_back('\\');
                        column_ += 1;
                    }
                }
            }
            ++end;
        }
        write_indicator("\"", false, false, false);
    }
};

}  // namespace

std::string py_float_repr(double f) {
    if (std::isnan(f)) return ".nan";
    if (std::isinf(f)) return f > 0 ? ".inf" : "-.inf";
    if (f == 0.0) return std::signbit(f) ? "-0.0" : "0.0";
    double a = std::fabs(f);
    if (!(a >= 1e-4 && a < 1e16)) {
        std::string s = rust_exp_float(f);
        auto e = s.find('e');
        std::string mantissa = s.substr(0, e);
        long long ei = std::stoll(s.substr(e + 1));
        if (mantissa.find('.') == std::string::npos) mantissa += ".0";
        char buf[32];
        std::snprintf(buf, sizeof(buf), "e%c%02lld", ei < 0 ? '-' : '+', ei < 0 ? -ei : ei);
        return mantissa + buf;
    }
    std::string s = rust_display_float(f);
    if (s.find('.') == std::string::npos) s += ".0";
    return s;
}

std::string scalar_text(const Value& value) {
    switch (value.type()) {
        case Value::value_t::null: return "null";
        case Value::value_t::boolean: return value.get<bool>() ? "true" : "false";
        case Value::value_t::number_integer: return std::to_string(value.get<std::int64_t>());
        case Value::value_t::number_unsigned: return std::to_string(value.get<std::uint64_t>());
        case Value::value_t::number_float: return py_float_repr(value.get<double>());
        case Value::value_t::string: return value.get<std::string>();
        default: {
            std::string s = yaml_dump(value, {});
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
            return s;
        }
    }
}

namespace {

bool one_of(std::string_view text, std::initializer_list<std::string_view> words) {
    for (auto w : words)
        if (text == w) return true;
    return false;
}

// The patterns are anchored at both ends (the regexes use DOLLAR_ENDONLY),
// so bool, null, merge and value are exact word lists, and float, int and
// timestamp all start with a sign, a dot or a digit.
std::string_view implicit_tag(std::string_view text) {
    static const Regex float_re(
        R"(^(?:[-+]?(?:[0-9][0-9_]*)\.[0-9_]*(?:[eE][-+][0-9]+)?|\.[0-9][0-9_]*(?:[eE][-+][0-9]+)?|[-+]?[0-9][0-9_]*(?::[0-5]?[0-9])+\.[0-9_]*|[-+]?\.(?:inf|Inf|INF)|\.(?:nan|NaN|NAN))$)");
    static const Regex int_re(
        R"(^(?:[-+]?0b[0-1_]+|[-+]?0[0-7_]+|[-+]?(?:0|[1-9][0-9_]*)|[-+]?0x[0-9a-fA-F_]+|[-+]?[1-9][0-9_]*(?::[0-5]?[0-9])+)$)");
    static const Regex ts_re(
        R"(^(?:[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]|[0-9][0-9][0-9][0-9]-[0-9][0-9]?-[0-9][0-9]?(?:[Tt]|[ \t]+)[0-9][0-9]?:[0-9][0-9]:[0-9][0-9](?:\.[0-9]*)?(?:[ \t]*(?:Z|[-+][0-9][0-9]?(?::[0-9][0-9])?))?)$)");
    if (text.empty()) return "null";
    char c = text[0];
    bool word_start = c == 'y' || c == 'Y' || c == 'n' || c == 'N' || c == 't' || c == 'T' || c == 'f' || c == 'F' ||
                      c == 'o' || c == 'O';
    if (word_start && text.size() <= 5 && one_of(text, {"yes", "Yes", "YES", "no", "No", "NO", "true", "True", "TRUE", "false", "False", "FALSE", "on",
                      "On", "ON", "off", "Off", "OFF"})) {
        return "bool";
    }
    bool numeric_start = c == '-' || c == '+' || c == '.' || (c >= '0' && c <= '9');
    if (numeric_start && float_re.is_match(text)) return "float";
    if (numeric_start && int_re.is_match(text)) return "int";
    if (text == "<<") return "merge";
    if ((c == '~' || c == 'n' || c == 'N' || c == ' ') && one_of(text, {"~", "null", "Null", "NULL", " "})) {
        return "null";
    }
    if (c >= '0' && c <= '9' && ts_re.is_match(text)) return "timestamp";
    if (text == "=") return "value";
    return "str";
}

}  // namespace

std::string resolve_implicit_tag(const std::string& text) { return std::string(implicit_tag(text)); }

std::string yaml_dump(const Value& value, YamlDumpOptions options) {
    Emitter emitter(options);
    return emitter.finish(value);
}

}  // namespace koipy::subconvert
