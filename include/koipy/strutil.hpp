// String helpers that follow Rust std / Python semantics used by koipy.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace koipy {

std::string ascii_lower(std::string_view text);
std::string ascii_upper(std::string_view text);
// Rust str::to_lowercase: Unicode simple case mapping (C.UTF-8 towlower) plus
// the two special cases Rust applies (U+0130 and word-final sigma).
std::string unicode_lowercase(std::string_view text);
// Rust str::to_uppercase: simple mapping (C.UTF-8 towupper) plus the common
// one-to-many cases (ß, ﬀ-ﬆ ligatures, ŉ).
std::string unicode_uppercase(std::string_view text);

// Unicode White_Space aware trimming, like Rust str::trim.
std::string_view trim(std::string_view text);
std::string_view trim_start(std::string_view text);
std::string_view trim_end(std::string_view text);
bool is_unicode_whitespace(char32_t cp);

// Decodes UTF-8 into code points, replacing invalid sequences with U+FFFD.
std::u32string utf8_decode(std::string_view text);
// As utf8_decode, appending to `out`.
void utf8_decode_into(std::u32string& out, std::string_view text);
std::string utf8_encode(std::u32string_view text);
void utf8_append(std::string& out, char32_t cp);
// Decodes the well-formed code point at byte `i` into `cp` and returns its
// length, or returns 0 when the bytes there are not well-formed UTF-8.
std::size_t utf8_decode_at(std::string_view text, std::size_t i, char32_t& cp);

// String::from_utf8_lossy.
std::string utf8_lossy(std::string_view bytes);
bool is_valid_utf8(std::string_view bytes);

// Rust `{:?}` of a str: quoted, with \\ \" \t \r \n \0 and control chars escaped.
std::string rust_debug_str(std::string_view text);

// First `count` characters (code points) of a UTF-8 string.
std::string take_chars(std::string_view text, std::size_t count);
std::size_t char_count(std::string_view text);

// percent_decode_str(..).decode_utf8_lossy().
std::string percent_decode(std::string_view text);
std::string percent_decode_bytes(std::string_view text);
// Percent-encodes every byte except ASCII alphanumerics and the bytes in `keep`.
std::string percent_encode(std::string_view text, std::string_view keep);

// Standard base64 (with padding). decode is strict like the Rust base64 crate STANDARD engine.
std::string base64_encode(std::string_view bytes);
std::optional<std::string> base64_decode(std::string_view text);
std::string base64url_encode_nopad(std::string_view bytes);
std::optional<std::string> base64url_decode(std::string_view text);

std::vector<std::string> split(std::string_view text, std::string_view delim);
std::vector<std::string> split_whitespace(std::string_view text);
std::string join(const std::vector<std::string>& parts, std::string_view sep);
std::string replace_all(std::string_view text, std::string_view from, std::string_view to);
bool contains(std::string_view text, std::string_view needle);

// Python str.splitlines() (without keepends).
std::vector<std::string> python_splitlines(std::string_view text);

// Rust i64 / u64 / u16 parsers (optional leading '+' or '-', digits only).
std::optional<std::int64_t> parse_i64(std::string_view text);
std::optional<std::uint64_t> parse_u64(std::string_view text);
// Rust f64::from_str (accepts inf/infinity/nan, saturates on overflow).
std::optional<double> rust_parse_f64(std::string_view text);

std::string hex_encode(std::string_view bytes);

}  // namespace koipy
