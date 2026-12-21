// serde_json compatible JSON writer and Rust float formatting.
#include "koipy/json_writer.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace koipy {

FloatDigits float_digits(double value) {
    FloatDigits out;
    out.negative = std::signbit(value);
    double mag = std::fabs(value);
    if (mag == 0.0) {
        out.digits = "0";
        out.exponent = 0;
        return out;
    }
    std::array<char, 64> buf{};
    auto res = std::to_chars(buf.data(), buf.data() + buf.size(), mag, std::chars_format::scientific);
    std::string text(buf.data(), res.ptr);
    auto epos = text.find('e');
    std::string mantissa = text.substr(0, epos);
    int exponent = std::stoi(text.substr(epos + 1));
    for (char c : mantissa) {
        if (c != '.') out.digits.push_back(c);
    }
    while (out.digits.size() > 1 && out.digits.back() == '0') out.digits.pop_back();
    out.exponent = exponent;
    return out;
}

std::string ryu_format(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value < 0 ? "-inf" : "inf";
    FloatDigits fd = float_digits(value);
    std::string sign = fd.negative ? "-" : "";
    if (value == 0.0) return sign + "0.0";
    const std::string& d = fd.digits;
    int olength = static_cast<int>(d.size());
    int kk = fd.exponent + 1;  // position of decimal point
    int k = kk - olength;      // exponent of last digit
    std::string out = sign;
    if (0 <= k && kk <= 16) {
        out += d;
        out.append(static_cast<std::size_t>(k), '0');
        out += ".0";
    } else if (0 < kk && kk <= 16) {
        out += d.substr(0, static_cast<std::size_t>(kk));
        out += ".";
        out += d.substr(static_cast<std::size_t>(kk));
    } else if (-5 < kk && kk <= 0) {
        out += "0.";
        out.append(static_cast<std::size_t>(-kk), '0');
        out += d;
    } else if (olength == 1) {
        out += d;
        out += "e" + std::to_string(kk - 1);
    } else {
        out += d.substr(0, 1) + "." + d.substr(1);
        out += "e" + std::to_string(kk - 1);
    }
    return out;
}

std::string zmij_format(double value) {
    std::string out = ryu_format(value);
    // zmij uses the same digits and fixed-notation range as ryu (first-digit
    // exponent -5..=15); it only writes the exponent sign explicitly.
    const auto e = out.find('e');
    if (e != std::string::npos && out[e + 1] != '-') out.insert(e + 1, "+");
    return out;
}

std::string rust_display_float(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value < 0 ? "-inf" : "inf";
    FloatDigits fd = float_digits(value);
    std::string sign = fd.negative ? "-" : "";
    if (value == 0.0) return sign + "0";
    const std::string& d = fd.digits;
    int point = fd.exponent + 1;
    std::string out = sign;
    if (point <= 0) {
        out += "0.";
        out.append(static_cast<std::size_t>(-point), '0');
        out += d;
    } else if (point >= static_cast<int>(d.size())) {
        out += d;
        out.append(static_cast<std::size_t>(point - static_cast<int>(d.size())), '0');
    } else {
        out += d.substr(0, static_cast<std::size_t>(point)) + "." + d.substr(static_cast<std::size_t>(point));
    }
    return out;
}

std::string rust_exp_float(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value < 0 ? "-inf" : "inf";
    FloatDigits fd = float_digits(value);
    std::string out = fd.negative ? "-" : "";
    out += fd.digits.substr(0, 1);
    if (fd.digits.size() > 1) out += "." + fd.digits.substr(1);
    out += "e" + std::to_string(value == 0.0 ? 0 : fd.exponent);
    return out;
}

namespace {

// Appends `text` as a JSON string literal, copying runs that need no escape.
void append_json_quoted(std::string& out, std::string_view text) {
    out.push_back('"');
    std::size_t run = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        auto c = static_cast<unsigned char>(text[i]);
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        out.append(text.data() + run, i - run);
        run = i + 1;
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            }
        }
    }
    out.append(text.data() + run, text.size() - run);
    out.push_back('"');
}

template <class Int>
void append_int(std::string& out, Int v) {
    char buf[24];
    auto r = std::to_chars(buf, buf + sizeof buf, v);
    out.append(buf, std::size_t(r.ptr - buf));
}

}  // namespace

std::string json_quote(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 2);
    append_json_quoted(out, text);
    return out;
}

namespace {

void write(const Value& value, bool pretty, int depth, std::string& out, int width) {
    auto indent = [&](int d) {
        if (pretty) out.append(static_cast<std::size_t>(d) * static_cast<std::size_t>(width), ' ');
    };
    switch (value.type()) {
        case Value::value_t::null:
        case Value::value_t::discarded:
            out += "null";
            return;
        case Value::value_t::boolean:
            out += value.get<bool>() ? "true" : "false";
            return;
        case Value::value_t::number_integer:
            append_int(out, value.get<std::int64_t>());
            return;
        case Value::value_t::number_unsigned:
            append_int(out, value.get<std::uint64_t>());
            return;
        case Value::value_t::number_float: {
            double f = value.get<double>();
            out += std::isfinite(f) ? zmij_format(f) : "null";
            return;
        }
        case Value::value_t::string:
            append_json_quoted(out, value.get_ref<const std::string&>());
            return;
        case Value::value_t::binary:
            out += "null";
            return;
        case Value::value_t::array: {
            if (value.empty()) {
                out += "[]";
                return;
            }
            out += "[";
            bool first = true;
            for (const auto& item : value) {
                if (!first) out += ",";
                first = false;
                if (pretty) out += "\n";
                indent(depth + 1);
                write(item, pretty, depth + 1, out, width);
            }
            if (pretty) out += "\n";
            indent(depth);
            out += "]";
            return;
        }
        case Value::value_t::object: {
            if (value.empty()) {
                out += "{}";
                return;
            }
            out += "{";
            bool first = true;
            for (auto it = value.begin(); it != value.end(); ++it) {
                if (!first) out += ",";
                first = false;
                if (pretty) out += "\n";
                indent(depth + 1);
                append_json_quoted(out, it.key());
                out += pretty ? ": " : ":";
                write(it.value(), pretty, depth + 1, out, width);
            }
            if (pretty) out += "\n";
            indent(depth);
            out += "}";
            return;
        }
    }
}

}  // namespace

std::string to_json_string(const Value& value, bool pretty) {
    std::string out;
    write(value, pretty, 0, out, 2);
    return out;
}

std::string to_json_string_indent(const Value& value, int width) {
    std::string out;
    write(value, true, 0, out, width);
    return out;
}

}  // namespace koipy
