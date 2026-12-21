#include "koipy/json_reader.hpp"

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>

namespace koipy {

namespace {

class Reader {
public:
    explicit Reader(std::string_view text) : p_(text.data()), end_(text.data() + text.size()) {}

    // nullopt on a syntax error; sets too_deep_ when nesting passes kMaxDepth.
    std::optional<Value> document() {
        skip_ws();
        auto v = value(0);
        if (!v) return std::nullopt;
        skip_ws();
        if (p_ != end_) return std::nullopt;
        return v;
    }
    bool too_deep() const { return too_deep_; }

private:
    static constexpr int kMaxDepth = 512;

    void skip_ws() {
        while (p_ != end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\n' || *p_ == '\r')) ++p_;
    }
    bool literal(std::string_view word) {
        if (std::size_t(end_ - p_) < word.size() || std::string_view(p_, word.size()) != word) return false;
        p_ += word.size();
        return true;
    }

    std::optional<Value> value(int depth) {
        if (p_ == end_) return std::nullopt;
        switch (*p_) {
            case '{':
                return object(depth);
            case '[':
                return array(depth);
            case '"': {
                std::string s;
                if (!string(s)) return std::nullopt;
                return Value(std::move(s));
            }
            case 't':
                if (literal("true")) return Value(true);
                return std::nullopt;
            case 'f':
                if (literal("false")) return Value(false);
                return std::nullopt;
            case 'n':
                if (literal("null")) return Value(nullptr);
                return std::nullopt;
            default:
                return number();
        }
    }

    std::optional<Value> array(int depth) {
        if (depth >= kMaxDepth) {
            too_deep_ = true;
            return std::nullopt;
        }
        ++p_;  // [
        Value out = Value::array();
        skip_ws();
        if (p_ != end_ && *p_ == ']') {
            ++p_;
            return out;
        }
        while (true) {
            skip_ws();
            auto v = value(depth + 1);
            if (!v) return std::nullopt;
            out.push_back(std::move(*v));
            skip_ws();
            if (p_ == end_) return std::nullopt;
            if (*p_ == ',') {
                ++p_;
                continue;
            }
            if (*p_ == ']') {
                ++p_;
                return out;
            }
            return std::nullopt;
        }
    }

    std::optional<Value> object(int depth) {
        if (depth >= kMaxDepth) {
            too_deep_ = true;
            return std::nullopt;
        }
        ++p_;  // {
        Value out = Value::object();
        skip_ws();
        if (p_ != end_ && *p_ == '}') {
            ++p_;
            return out;
        }
        std::string key;
        while (true) {
            skip_ws();
            if (p_ == end_ || *p_ != '"') return std::nullopt;
            key.clear();
            if (!string(key)) return std::nullopt;
            skip_ws();
            if (p_ == end_ || *p_ != ':') return std::nullopt;
            ++p_;
            skip_ws();
            auto v = value(depth + 1);
            if (!v) return std::nullopt;
            // Like nlohmann's DOM parser: a repeated key keeps its first
            // position and takes the last value.
            out[key] = std::move(*v);
            skip_ws();
            if (p_ == end_) return std::nullopt;
            if (*p_ == ',') {
                ++p_;
                continue;
            }
            if (*p_ == '}') {
                ++p_;
                return out;
            }
            return std::nullopt;
        }
    }

    static int hex4(const char* s) {
        int v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s[i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return -1;
        }
        return v;
    }

    static void put_utf8(std::string& out, std::uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(char(cp));
        } else if (cp < 0x800) {
            out.push_back(char(0xC0 | (cp >> 6)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(char(0xE0 | (cp >> 12)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(char(0xF0 | (cp >> 18)));
            out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
    }

    // Length of the well-formed UTF-8 sequence at p (RFC 3629, as nlohmann's
    // lexer checks it), or 0.
    std::size_t utf8_len(const char* p) const {
        auto u = [&](std::size_t i) { return static_cast<unsigned char>(p[i]); };
        const std::size_t left = std::size_t(end_ - p);
        const unsigned char c = u(0);
        auto cont = [&](std::size_t i, unsigned lo, unsigned hi) { return i < left && u(i) >= lo && u(i) <= hi; };
        if (c >= 0xC2 && c <= 0xDF) return cont(1, 0x80, 0xBF) ? 2 : 0;
        if (c == 0xE0) return cont(1, 0xA0, 0xBF) && cont(2, 0x80, 0xBF) ? 3 : 0;
        if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF)
            return cont(1, 0x80, 0xBF) && cont(2, 0x80, 0xBF) ? 3 : 0;
        if (c == 0xED) return cont(1, 0x80, 0x9F) && cont(2, 0x80, 0xBF) ? 3 : 0;
        if (c == 0xF0) return cont(1, 0x90, 0xBF) && cont(2, 0x80, 0xBF) && cont(3, 0x80, 0xBF) ? 4 : 0;
        if (c >= 0xF1 && c <= 0xF3) return cont(1, 0x80, 0xBF) && cont(2, 0x80, 0xBF) && cont(3, 0x80, 0xBF) ? 4 : 0;
        if (c == 0xF4) return cont(1, 0x80, 0x8F) && cont(2, 0x80, 0xBF) && cont(3, 0x80, 0xBF) ? 4 : 0;
        return 0;
    }

    bool string(std::string& out) {
        ++p_;  // opening quote
        while (true) {
            // Copy the run of plain ASCII in one go.
            const char* run = p_;
            while (p_ != end_) {
                unsigned char c = static_cast<unsigned char>(*p_);
                if (c == '"' || c == '\\' || c < 0x20 || c >= 0x80) break;
                ++p_;
            }
            out.append(run, std::size_t(p_ - run));
            if (p_ == end_) return false;
            unsigned char c = static_cast<unsigned char>(*p_);
            if (c == '"') {
                ++p_;
                return true;
            }
            if (c < 0x20) return false;
            if (c >= 0x80) {
                std::size_t n = utf8_len(p_);
                if (n == 0) return false;
                out.append(p_, n);
                p_ += n;
                continue;
            }
            // Escape.
            if (end_ - p_ < 2) return false;
            char e = p_[1];
            p_ += 2;
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (end_ - p_ < 4) return false;
                    int hi = hex4(p_);
                    if (hi < 0) return false;
                    p_ += 4;
                    std::uint32_t cp = std::uint32_t(hi);
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (end_ - p_ < 6 || p_[0] != '\\' || p_[1] != 'u') return false;
                        int lo = hex4(p_ + 2);
                        if (lo < 0xDC00 || lo > 0xDFFF) return false;
                        p_ += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (std::uint32_t(lo) - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return false;
                    }
                    put_utf8(out, cp);
                    break;
                }
                default:
                    return false;
            }
        }
    }

    std::optional<Value> number() {
        const char* start = p_;
        bool neg = false;
        if (p_ != end_ && *p_ == '-') {
            neg = true;
            ++p_;
        }
        if (p_ == end_) return std::nullopt;
        if (*p_ == '0') {
            ++p_;
        } else if (*p_ >= '1' && *p_ <= '9') {
            while (p_ != end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        } else {
            return std::nullopt;
        }
        bool is_float = false;
        if (p_ != end_ && *p_ == '.') {
            is_float = true;
            ++p_;
            if (p_ == end_ || *p_ < '0' || *p_ > '9') return std::nullopt;
            while (p_ != end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        }
        if (p_ != end_ && (*p_ == 'e' || *p_ == 'E')) {
            is_float = true;
            ++p_;
            if (p_ != end_ && (*p_ == '+' || *p_ == '-')) ++p_;
            if (p_ == end_ || *p_ < '0' || *p_ > '9') return std::nullopt;
            while (p_ != end_ && *p_ >= '0' && *p_ <= '9') ++p_;
        }
        const char* stop = p_;
        if (!is_float) {
            // nlohmann: strtoull / strtoll, and a float when out of range.
            if (neg) {
                std::int64_t v = 0;
                auto r = std::from_chars(start, stop, v);
                if (r.ec == std::errc() && r.ptr == stop) return Value(v);
            } else {
                std::uint64_t v = 0;
                auto r = std::from_chars(start, stop, v);
                if (r.ec == std::errc() && r.ptr == stop) return Value(v);
            }
        }
        double d = 0.0;
        auto r = std::from_chars(start, stop, d);
        if (r.ec == std::errc::result_out_of_range) {
            // Underflow is accepted (as strtod does); overflow is not finite.
            std::string tmp(start, stop);
            errno = 0;
            d = std::strtod(tmp.c_str(), nullptr);
        } else if (r.ec != std::errc() || r.ptr != stop) {
            return std::nullopt;
        }
        if (!std::isfinite(d)) return std::nullopt;
        return Value(d);
    }

    const char* p_;
    const char* end_;
    bool too_deep_ = false;
};

}  // namespace

std::optional<Value> parse_json(std::string_view text) {
    Reader reader(text);
    auto v = reader.document();
    if (v) return v;
    if (reader.too_deep()) {
        // Very deep nesting: let nlohmann's iterative parser decide.
        Value parsed = Value::parse(text, nullptr, /*allow_exceptions=*/false);
        if (parsed.is_discarded()) return std::nullopt;
        return parsed;
    }
    return std::nullopt;
}

}  // namespace koipy
