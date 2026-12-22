// Thin PCRE2 wrapper used where the Rust code relies on the `regex` crate.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace koipy {

struct RegexMatch {
    std::size_t start = 0;
    std::size_t end = 0;
    // Capture groups; std::nullopt when a group did not participate.
    std::vector<std::optional<std::string>> groups;
    std::string text;
};

class Regex {
public:
    // Compiles with UTF + UCP so \w and \d follow Unicode like Rust's regex crate.
    explicit Regex(std::string_view pattern, bool case_insensitive = false);
    ~Regex();
    Regex(Regex&&) noexcept;
    Regex& operator=(Regex&&) noexcept;
    Regex(const Regex&) = delete;
    Regex& operator=(const Regex&) = delete;

    bool is_match(std::string_view subject) const;
    // Anchored full-string match.
    bool full_match(std::string_view subject) const;
    std::optional<RegexMatch> find(std::string_view subject, std::size_t offset = 0) const;
    std::vector<RegexMatch> find_all(std::string_view subject) const;
    std::string replace_all(std::string_view subject, std::string_view replacement) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// True when the pattern uses lookaround, atomic groups or backreferences,
// which Rust's regex crate rejects.
bool uses_non_rust_regex_features(std::string_view pattern);

// Rust char::is_alphanumeric (Unicode Alphabetic or Numeric), via PCRE2.
bool unicode_is_alphanumeric(char32_t cp);
// Rust char::is_alphabetic (Unicode Alphabetic), via PCRE2.
bool unicode_is_alphabetic(char32_t cp);

}  // namespace koipy
