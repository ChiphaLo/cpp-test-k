// String helpers with Rust std / Python semantics.
#include "koipy/strutil.hpp"

#include <locale.h>
#include <wctype.h>

#include <array>
#include <charconv>
#include <cstdio>

namespace koipy {

std::string ascii_lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string ascii_upper(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return out;
}

bool is_unicode_whitespace(char32_t cp) {
    switch (cp) {
        case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x20:
        case 0x85: case 0xA0: case 0x1680:
        case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
            return true;
        default:
            return cp >= 0x2000 && cp <= 0x200A;
    }
}

namespace {

// Decodes one code point at `i`; returns length consumed, or 0 for invalid.
std::size_t decode_one(std::string_view s, std::size_t i, char32_t& cp) {
    auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) {
        cp = b0;
        return 1;
    }
    std::size_t need = 0;
    unsigned char lo = 0x80, hi = 0xBF;
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        need = 1;
        cp = b0 & 0x1F;
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
        need = 2;
        cp = b0 & 0x0F;
        if (b0 == 0xE0) lo = 0xA0;
        if (b0 == 0xED) hi = 0x9F;
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
        need = 3;
        cp = b0 & 0x07;
        if (b0 == 0xF0) lo = 0x90;
        if (b0 == 0xF4) hi = 0x8F;
    } else {
        return 0;
    }
    std::size_t j = i + 1;
    for (std::size_t k = 0; k < need; ++k, ++j) {
        if (j >= s.size()) return 0;
        auto b = static_cast<unsigned char>(s[j]);
        unsigned char l = k == 0 ? lo : 0x80;
        unsigned char h = k == 0 ? hi : 0xBF;
        if (b < l || b > h) return 0;
        cp = (cp << 6) | (b & 0x3F);
    }
    return need + 1;
}

// Length of the maximal invalid prefix (Rust/WHATWG "maximal subpart").
std::size_t invalid_len(std::string_view s, std::size_t i) {
    auto b0 = static_cast<unsigned char>(s[i]);
    std::size_t need = 0;
    unsigned char lo = 0x80, hi = 0xBF;
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        need = 1;
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
        need = 2;
        if (b0 == 0xE0) lo = 0xA0;
        if (b0 == 0xED) hi = 0x9F;
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
        need = 3;
        if (b0 == 0xF0) lo = 0x90;
        if (b0 == 0xF4) hi = 0x8F;
    } else {
        return 1;
    }
    std::size_t j = i + 1;
    for (std::size_t k = 0; k < need; ++k, ++j) {
        if (j >= s.size()) return j - i;
        auto b = static_cast<unsigned char>(s[j]);
        unsigned char l = k == 0 ? lo : 0x80;
        unsigned char h = k == 0 ? hi : 0xBF;
        if (b < l || b > h) return j - i;
    }
    return j - i;
}

}  // namespace

std::size_t utf8_decode_at(std::string_view text, std::size_t i, char32_t& cp) { return decode_one(text, i, cp); }

std::u32string utf8_decode(std::string_view text) {
    std::u32string out;
    utf8_decode_into(out, text);
    return out;
}

void utf8_decode_into(std::u32string& out, std::string_view text) {
    out.reserve(out.size() + text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        char32_t cp = 0;
        std::size_t n = decode_one(text, i, cp);
        if (n == 0) {
            out.push_back(0xFFFD);
            i += invalid_len(text, i);
        } else {
            out.push_back(cp);
            i += n;
        }
    }
}

void utf8_append(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string utf8_encode(std::u32string_view text) {
    std::string out;
    for (char32_t cp : text) utf8_append(out, cp);
    return out;
}

std::string utf8_lossy(std::string_view bytes) {
    if (is_valid_utf8(bytes)) return std::string(bytes);
    return utf8_encode(utf8_decode(bytes));
}

std::string rust_debug_str(std::string_view text) {
    std::string out = "\"";
    for (char32_t cp : utf8_decode(text)) {
        switch (cp) {
            case U'"': out += "\\\""; continue;
            case U'\\': out += "\\\\"; continue;
            case U'\t': out += "\\t"; continue;
            case U'\r': out += "\\r"; continue;
            case U'\n': out += "\\n"; continue;
            case U'\0': out += "\\0"; continue;
            default: break;
        }
        if (cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) || cp == 0xad || (cp >= 0x200b && cp <= 0x200f) ||
            (cp >= 0x2028 && cp <= 0x202e) || cp == 0xfeff) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "\\u{%x}", static_cast<unsigned>(cp));
            out += buf;
        } else {
            out += utf8_encode(std::u32string(1, cp));
        }
    }
    out += "\"";
    return out;
}

bool is_valid_utf8(std::string_view bytes) {
    std::size_t i = 0;
    while (i < bytes.size()) {
        char32_t cp = 0;
        std::size_t n = decode_one(bytes, i, cp);
        if (n == 0) return false;
        i += n;
    }
    return true;
}

std::string_view trim_start(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        auto first = static_cast<unsigned char>(text[i]);
        if (first < 0x80) {
            if (!is_unicode_whitespace(first)) break;
            ++i;
            continue;
        }
        char32_t cp = 0;
        std::size_t n = decode_one(text, i, cp);
        if (n == 0 || !is_unicode_whitespace(cp)) break;
        i += n;
    }
    return text.substr(i);
}

std::string_view trim_end(std::string_view text) {
    std::size_t end = text.size();
    while (end > 0) {
        auto last = static_cast<unsigned char>(text[end - 1]);
        if (last < 0x80) {
            if (!is_unicode_whitespace(last)) break;
            --end;
            continue;
        }
        std::size_t start = end - 1;
        while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80 && end - start < 4) --start;
        char32_t cp = 0;
        std::size_t n = decode_one(text, start, cp);
        if (n != end - start || !is_unicode_whitespace(cp)) break;
        end = start;
    }
    return text.substr(0, end);
}

std::string_view trim(std::string_view text) { return trim_end(trim_start(text)); }

std::string take_chars(std::string_view text, std::size_t count) {
    std::u32string cps = utf8_decode(text);
    if (cps.size() > count) cps.resize(count);
    return utf8_encode(cps);
}

std::size_t char_count(std::string_view text) {
    // utf8_decode(text).size() without building the code points.
    std::size_t count = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        if (static_cast<unsigned char>(text[i]) < 0x80) {
            ++i;
        } else {
            char32_t cp = 0;
            std::size_t n = decode_one(text, i, cp);
            i += n ? n : invalid_len(text, i);
        }
        ++count;
    }
    return count;
}

namespace {
int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
}  // namespace

std::string percent_decode_bytes(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            int h = hex_val(text[i + 1]);
            int l = hex_val(text[i + 2]);
            if (h >= 0 && l >= 0) {
                out.push_back(static_cast<char>(h * 16 + l));
                i += 2;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

std::string percent_decode(std::string_view text) { return utf8_lossy(percent_decode_bytes(text)); }

std::string percent_encode(std::string_view text, std::string_view keep) {
    static const char* digits = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (alnum || (c < 0x80 && keep.find(static_cast<char>(c)) != std::string_view::npos)) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 0xF]);
        }
    }
    return out;
}

namespace {

constexpr const char* kStd = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr const char* kUrl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string encode_with(std::string_view bytes, const char* table, bool pad) {
    const std::size_t full = bytes.size() / 3, rem = bytes.size() % 3;
    const std::size_t len = full * 4 + (rem == 0 ? 0 : pad ? 4 : rem + 1);
    std::string out(len, '\0');
    const auto* in = reinterpret_cast<const unsigned char*>(bytes.data());
    char* o = out.data();
    for (std::size_t g = 0; g < full; ++g, in += 3, o += 4) {
        std::uint32_t n = (std::uint32_t(in[0]) << 16) | (std::uint32_t(in[1]) << 8) | in[2];
        o[0] = table[(n >> 18) & 63];
        o[1] = table[(n >> 12) & 63];
        o[2] = table[(n >> 6) & 63];
        o[3] = table[n & 63];
    }
    if (rem == 1) {
        std::uint32_t n = std::uint32_t(in[0]) << 16;
        o[0] = table[(n >> 18) & 63];
        o[1] = table[(n >> 12) & 63];
        if (pad) o[2] = o[3] = '=';
    } else if (rem == 2) {
        std::uint32_t n = (std::uint32_t(in[0]) << 16) | (std::uint32_t(in[1]) << 8);
        o[0] = table[(n >> 18) & 63];
        o[1] = table[(n >> 12) & 63];
        o[2] = table[(n >> 6) & 63];
        if (pad) o[3] = '=';
    }
    return out;
}

// Strict decoder: canonical padding required when `pad`, zero trailing bits.
std::optional<std::string> decode_with(std::string_view text, const char* table, bool pad) {
    std::array<int, 256> rev{};
    rev.fill(-1);
    for (int i = 0; i < 64; ++i) rev[static_cast<unsigned char>(table[i])] = i;
    std::size_t len = text.size();
    std::size_t pads = 0;
    if (pad) {
        if (len % 4 != 0) return std::nullopt;
        while (pads < 2 && len > pads && text[len - 1 - pads] == '=') ++pads;
    }
    std::string_view body = text.substr(0, len - pads);
    if (!pad && body.size() % 4 == 1) return std::nullopt;
    if (pad && pads > 0 && body.size() % 4 == 0) return std::nullopt;
    std::string out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (char c : body) {
        int v = rev[static_cast<unsigned char>(c)];
        if (v < 0) return std::nullopt;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    if (bits >= 6) return std::nullopt;
    if (bits > 0 && (acc & ((1u << bits) - 1)) != 0) return std::nullopt;
    return out;
}

}  // namespace

std::string base64_encode(std::string_view bytes) { return encode_with(bytes, kStd, true); }
std::optional<std::string> base64_decode(std::string_view text) { return decode_with(text, kStd, true); }
std::string base64url_encode_nopad(std::string_view bytes) { return encode_with(bytes, kUrl, false); }
std::optional<std::string> base64url_decode(std::string_view text) { return decode_with(text, kUrl, true); }

std::vector<std::string> split(std::string_view text, std::string_view delim) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        std::size_t idx = text.find(delim, start);
        if (idx == std::string_view::npos) {
            out.emplace_back(text.substr(start));
            break;
        }
        out.emplace_back(text.substr(start, idx - start));
        start = idx + delim.size();
    }
    return out;
}

std::vector<std::string> split_whitespace(std::string_view text) {
    std::vector<std::string> out;
    std::u32string cps = utf8_decode(text);
    std::u32string cur;
    for (char32_t cp : cps) {
        if (is_unicode_whitespace(cp)) {
            if (!cur.empty()) out.push_back(utf8_encode(cur));
            cur.clear();
        } else {
            cur.push_back(cp);
        }
    }
    if (!cur.empty()) out.push_back(utf8_encode(cur));
    return out;
}

std::string join(const std::vector<std::string>& parts, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) out += sep;
        out += parts[i];
    }
    return out;
}

std::string replace_all(std::string_view text, std::string_view from, std::string_view to) {
    if (from.empty()) return std::string(text);
    std::string out;
    std::size_t start = 0;
    while (true) {
        std::size_t idx = text.find(from, start);
        if (idx == std::string_view::npos) break;
        out.append(text.substr(start, idx - start));
        out.append(to);
        start = idx + from.size();
    }
    out.append(text.substr(start));
    return out;
}

bool contains(std::string_view text, std::string_view needle) {
    return text.find(needle) != std::string_view::npos;
}

std::vector<std::string> python_splitlines(std::string_view text) {
    std::vector<std::string> out;
    if (is_valid_utf8(text)) {
        // Byte scan: the breaks are \n \r \v \f \x1c-\x1e, U+0085 (C2 85)
        // and U+2028 / U+2029 (E2 80 A8 / A9); slicing keeps the bytes as
        // decoding and re-encoding valid UTF-8 would.
        std::size_t start = 0;
        std::size_t i = 0;
        const std::size_t n = text.size();
        while (i < n) {
            auto c = static_cast<unsigned char>(text[i]);
            std::size_t len = 0;
            if (c == '\n' || c == '\v' || c == '\f' || (c >= 0x1C && c <= 0x1E)) {
                len = 1;
            } else if (c == '\r') {
                len = i + 1 < n && text[i + 1] == '\n' ? 2 : 1;
            } else if (c == 0xC2 && i + 1 < n && static_cast<unsigned char>(text[i + 1]) == 0x85) {
                len = 2;
            } else if (c == 0xE2 && i + 2 < n && static_cast<unsigned char>(text[i + 1]) == 0x80 &&
                       (static_cast<unsigned char>(text[i + 2]) == 0xA8 ||
                        static_cast<unsigned char>(text[i + 2]) == 0xA9)) {
                len = 3;
            }
            if (len == 0) {
                ++i;
                continue;
            }
            out.emplace_back(text.substr(start, i - start));
            i += len;
            start = i;
        }
        if (start < n) out.emplace_back(text.substr(start));
        return out;
    }
    std::u32string cps = utf8_decode(text);
    std::u32string cur;
    for (std::size_t i = 0; i < cps.size(); ++i) {
        char32_t c = cps[i];
        bool brk = c == U'\n' || c == U'\r' || c == 0x0B || c == 0x0C || c == 0x1C || c == 0x1D ||
                   c == 0x1E || c == 0x85 || c == 0x2028 || c == 0x2029;
        if (!brk) {
            cur.push_back(c);
            continue;
        }
        if (c == U'\r' && i + 1 < cps.size() && cps[i + 1] == U'\n') ++i;
        out.push_back(utf8_encode(cur));
        cur.clear();
    }
    if (!cur.empty()) out.push_back(utf8_encode(cur));
    return out;
}

std::optional<std::int64_t> parse_i64(std::string_view text) {
    if (text.empty()) return std::nullopt;
    bool neg = false;
    std::string_view body = text;
    if (body[0] == '+' || body[0] == '-') {
        neg = body[0] == '-';
        body.remove_prefix(1);
    }
    if (body.empty()) return std::nullopt;
    for (char c : body) {
        if (c < '0' || c > '9') return std::nullopt;
    }
    std::string owned = neg ? "-" + std::string(body) : std::string(body);
    std::int64_t out = 0;
    auto res = std::from_chars(owned.data(), owned.data() + owned.size(), out);
    if (res.ec != std::errc() || res.ptr != owned.data() + owned.size()) return std::nullopt;
    return out;
}

std::optional<std::uint64_t> parse_u64(std::string_view text) {
    if (text.empty()) return std::nullopt;
    std::string_view body = text;
    if (body[0] == '+') body.remove_prefix(1);
    if (body.empty()) return std::nullopt;
    for (char c : body) {
        if (c < '0' || c > '9') return std::nullopt;
    }
    std::uint64_t out = 0;
    auto res = std::from_chars(body.data(), body.data() + body.size(), out);
    if (res.ec != std::errc() || res.ptr != body.data() + body.size()) return std::nullopt;
    return out;
}

std::string hex_encode(std::string_view bytes) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (unsigned char c : bytes) {
        out.push_back(digits[c >> 4]);
        out.push_back(digits[c & 0xF]);
    }
    return out;
}

std::string unicode_uppercase(std::string_view text) {
    bool ascii = true;
    for (unsigned char c : text) ascii = ascii && c < 0x80;
    if (ascii) return ascii_upper(text);
    static locale_t loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", static_cast<locale_t>(nullptr));
    std::u32string out;
    for (char32_t cp : utf8_decode(text)) {
        switch (cp) {
            case 0xDF: out += U"SS"; continue;
            case 0x149: out += U"\u02BCN"; continue;
            case 0xFB00: out += U"FF"; continue;
            case 0xFB01: out += U"FI"; continue;
            case 0xFB02: out += U"FL"; continue;
            case 0xFB03: out += U"FFI"; continue;
            case 0xFB04: out += U"FFL"; continue;
            case 0xFB05:
            case 0xFB06: out += U"ST"; continue;
            default: break;
        }
        if (cp < 0x80) out += (cp >= 'a' && cp <= 'z') ? cp - 32 : cp;
        else out += loc ? static_cast<char32_t>(towupper_l(static_cast<wint_t>(cp), loc)) : cp;
    }
    return utf8_encode(out);
}

std::string unicode_lowercase(std::string_view text) {
    bool ascii = true;
    for (unsigned char c : text) ascii = ascii && c < 0x80;
    if (ascii) return ascii_lower(text);
    static locale_t loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", static_cast<locale_t>(nullptr));
    std::u32string cps = utf8_decode(text);
    auto lower = [&](char32_t cp) -> char32_t {
        if (cp < 0x80) return (cp >= 'A' && cp <= 'Z') ? cp + 32 : cp;
        if (!loc) return cp;
        return static_cast<char32_t>(towlower_l(static_cast<wint_t>(cp), loc));
    };
    auto cased = [&](char32_t cp) {
        if (!loc) return false;
        return iswupper_l(static_cast<wint_t>(cp), loc) || iswlower_l(static_cast<wint_t>(cp), loc);
    };
    std::u32string out;
    out.reserve(cps.size());
    for (std::size_t i = 0; i < cps.size(); ++i) {
        char32_t cp = cps[i];
        if (cp == 0x130) {
            out += U'i';
            out += char32_t{0x307};
        } else if (cp == 0x3A3) {
            bool before = i > 0 && cased(cps[i - 1]);
            bool after = i + 1 < cps.size() && cased(cps[i + 1]);
            out += (before && !after) ? char32_t{0x3C2} : char32_t{0x3C3};
        } else {
            out += lower(cp);
        }
    }
    return utf8_encode(out);
}

}  // namespace koipy
