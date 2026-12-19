// PyYAML compatible block-style emitter. Mirrors utils/src/subconvet/yaml_dump.rs.
#include "koipy/subconvert/yaml_dump.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

struct ScalarAnalysis {
    bool empty = false;
    bool multiline = false;
    bool allow_flow_plain = false;
    bool allow_block_plain = false;
    bool allow_single_quoted = false;
};

ScalarAnalysis analyze_scalar(const std::string& scalar, bool allow_unicode) {
    if (scalar.empty()) return {true, false, false, true, true};
    std::u32string chars = utf8_decode(scalar);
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

char choose_scalar_style(const std::string& text, const ScalarAnalysis& analysis, bool simple_key_context,
                         bool is_str) {
    bool implicit0 = !is_str || resolve_implicit_tag(text) == "str";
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

    void write_indicator(const std::string& indicator, bool need_whitespace, bool whitespace, bool indention) {
        if (whitespace_ || !need_whitespace) {
            out_ += indicator;
            column_ += char_count(indicator);
        } else {
            out_ += " " + indicator;
            column_ += char_count(indicator) + 1;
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
        std::vector<std::pair<std::string, const Value*>> items;
        for (auto it = map.begin(); it != map.end(); ++it) items.emplace_back(it.key(), &it.value());
        if (sort_keys_) {
            std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        }
        for (const auto& [key, value] : items) {
            write_indent();
            Value key_value(key);
            ScalarAnalysis analysis = analyze_scalar(key, allow_unicode_);
            bool simple = char_count(key) < 128 && !analysis.empty && !analysis.multiline;
            if (simple) {
                emit_scalar(key_value, true, false);
                write_indicator(":", false, false, false);
            } else {
                write_indicator("?", true, false, true);
                emit_scalar(key_value, false, false);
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
        increase_indent(true, false);
        std::string text = scalar_text(value);
        ScalarAnalysis analysis = analyze_scalar(text, allow_unicode_);
        char style = choose_scalar_style(text, analysis, simple_key, value.is_string());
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

    void write_run(const std::u32string& chars, std::size_t start, std::size_t end) {
        std::u32string run = chars.substr(start, end - start);
        column_ += run.size();
        out_ += utf8_encode(run);
    }

    void write_breaks(const std::u32string& chars, std::size_t start, std::size_t end) {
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

    void write_plain(const std::string& text, bool split_lines, bool /*root*/) {
        if (text.empty()) return;
        if (!whitespace_) {
            out_.push_back(' ');
            column_ += 1;
        }
        whitespace_ = false;
        indention_ = false;
        std::u32string chars = utf8_decode(text);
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

    void write_single_quoted(const std::string& text, bool split_lines) {
        write_indicator("'", true, false, false);
        std::u32string chars = utf8_decode(text);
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

    void write_double_quoted(const std::string& text, bool split_lines) {
        write_indicator("\"", true, false, false);
        std::u32string chars = utf8_decode(text);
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
                    column_ += char_count(data);
                    out_ += data;
                    start = end + 1;
                }
            }
            if (0 < end && end < chars.size() - 1 && (ch == U' ' || start >= end)) {
                std::size_t run_len = end > start ? end - start : 0;
                if (column_ + run_len > kBestWidth && split_lines) {
                    std::u32string data = start < end ? chars.substr(start, end - start) : std::u32string();
                    out_ += utf8_encode(data);
                    out_.push_back('\\');
                    column_ += data.size() + 1;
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

std::string resolve_implicit_tag(const std::string& text) {
    static const Regex bool_re(
        R"(^(?:yes|Yes|YES|no|No|NO|true|True|TRUE|false|False|FALSE|on|On|ON|off|Off|OFF)$)");
    static const Regex float_re(
        R"(^(?:[-+]?(?:[0-9][0-9_]*)\.[0-9_]*(?:[eE][-+][0-9]+)?|\.[0-9][0-9_]*(?:[eE][-+][0-9]+)?|[-+]?[0-9][0-9_]*(?::[0-5]?[0-9])+\.[0-9_]*|[-+]?\.(?:inf|Inf|INF)|\.(?:nan|NaN|NAN))$)");
    static const Regex int_re(
        R"(^(?:[-+]?0b[0-1_]+|[-+]?0[0-7_]+|[-+]?(?:0|[1-9][0-9_]*)|[-+]?0x[0-9a-fA-F_]+|[-+]?[1-9][0-9_]*(?::[0-5]?[0-9])+)$)");
    static const Regex null_re(R"(^(?:~|null|Null|NULL| )$)");
    static const Regex ts_re(
        R"(^(?:[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]|[0-9][0-9][0-9][0-9]-[0-9][0-9]?-[0-9][0-9]?(?:[Tt]|[ \t]+)[0-9][0-9]?:[0-9][0-9]:[0-9][0-9](?:\.[0-9]*)?(?:[ \t]*(?:Z|[-+][0-9][0-9]?(?::[0-9][0-9])?))?)$)");
    if (text.empty()) return "null";
    if (bool_re.is_match(text)) return "bool";
    if (float_re.is_match(text)) return "float";
    if (int_re.is_match(text)) return "int";
    if (text == "<<") return "merge";
    if (null_re.is_match(text)) return "null";
    if (ts_re.is_match(text)) return "timestamp";
    if (text == "=") return "value";
    return "str";
}

std::string yaml_dump(const Value& value, YamlDumpOptions options) {
    Emitter emitter(options);
    return emitter.finish(value);
}

}  // namespace koipy::subconvert
