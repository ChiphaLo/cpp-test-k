// PCRE2 backed regular expressions.
#define PCRE2_CODE_UNIT_WIDTH 8
#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"

#include <pcre2.h>

#include <optional>
#include <stdexcept>

namespace koipy {

struct Regex::Impl {
    pcre2_code* code = nullptr;
    pcre2_code* anchored = nullptr;
    ~Impl() {
        if (code) pcre2_code_free(code);
        if (anchored) pcre2_code_free(anchored);
    }
};

namespace {

pcre2_code* compile(std::string_view pattern, bool ci) {
    int err = 0;
    PCRE2_SIZE offset = 0;
    std::uint32_t flags = PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF | PCRE2_DOLLAR_ENDONLY;
    if (ci) flags |= PCRE2_CASELESS;
    pcre2_code* code = pcre2_compile(reinterpret_cast<PCRE2_SPTR>(pattern.data()), pattern.size(), flags,
                                     &err, &offset, nullptr);
    if (!code) {
        PCRE2_UCHAR buf[256];
        pcre2_get_error_message(err, buf, sizeof(buf));
        throw std::invalid_argument("invalid regex: " + std::string(reinterpret_cast<char*>(buf)));
    }
    // Prefer the interpreter: generated JIT code can branch on undefined
    // values under Memcheck. Keep the native fast path opt-in.
#ifdef KOIPY_PCRE2_JIT
    pcre2_jit_compile(code, PCRE2_JIT_COMPLETE);
#endif
    return code;
}

bool matched(int rc) {
    if (rc >= 0) return true;  // 0: the fast path truncated captures
    if (rc == PCRE2_ERROR_NOMATCH) return false;
    if (rc == PCRE2_ERROR_NOMEMORY) throw std::bad_alloc();
    PCRE2_UCHAR message[256]{};
    pcre2_get_error_message(rc, message, sizeof(message));
    throw std::runtime_error("PCRE2 match failed (" + std::to_string(rc) + "): " +
                             reinterpret_cast<const char*>(message));
}

std::optional<RegexMatch> run(pcre2_code* code, std::string_view subject, std::size_t offset) {
    std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)> data(
        pcre2_match_data_create_from_pattern(code, nullptr), &pcre2_match_data_free);
    auto* md = data.get();
    if (!md) throw std::bad_alloc();
    int rc = pcre2_match(code, reinterpret_cast<PCRE2_SPTR>(subject.data()), subject.size(), offset, 0, md,
                         nullptr);
    if (!matched(rc)) return std::nullopt;
    PCRE2_SIZE* ov = pcre2_get_ovector_pointer(md);
    std::uint32_t count = pcre2_get_ovector_count(md);
    RegexMatch m;
    m.start = ov[0];
    m.end = ov[1];
    m.text = std::string(subject.substr(m.start, m.end - m.start));
    for (std::uint32_t i = 1; i < count; ++i) {
        if (static_cast<int>(i) >= rc || ov[2 * i] == PCRE2_UNSET) {
            m.groups.emplace_back(std::nullopt);
        } else {
            m.groups.emplace_back(std::string(subject.substr(ov[2 * i], ov[2 * i + 1] - ov[2 * i])));
        }
    }
    return m;
}

// Start of the first match, for callers that need nothing else: no capture
// groups, no copies. One reusable one-pair match block per thread; with a
// too-small ovector pcre2_match returns 0 but still fills the whole match.
std::optional<std::size_t> match_start(pcre2_code* code, std::string_view subject) {
    struct Block {
        pcre2_match_data* md = pcre2_match_data_create(1, nullptr);
        ~Block() { pcre2_match_data_free(md); }
    };
    thread_local Block block;
    if (!block.md) {
        auto m = run(code, subject, 0);
        if (!m) return std::nullopt;
        return m->start;
    }
    int rc = pcre2_match(code, reinterpret_cast<PCRE2_SPTR>(subject.data()), subject.size(), 0, 0, block.md, nullptr);
    if (!matched(rc)) return std::nullopt;
    return pcre2_get_ovector_pointer(block.md)[0];
}

}  // namespace

Regex::Regex(std::string_view pattern, bool case_insensitive) : impl_(std::make_unique<Impl>()) {
    impl_->code = compile(pattern, case_insensitive);
    impl_->anchored = compile("(?:" + std::string(pattern) + ")\\z", case_insensitive);
}

Regex::~Regex() = default;
Regex::Regex(Regex&&) noexcept = default;
Regex& Regex::operator=(Regex&&) noexcept = default;

bool Regex::is_match(std::string_view subject) const { return match_start(impl_->code, subject).has_value(); }

bool Regex::full_match(std::string_view subject) const {
    auto start = match_start(impl_->anchored, subject);
    return start && *start == 0;
}

std::optional<RegexMatch> Regex::find(std::string_view subject, std::size_t offset) const {
    return run(impl_->code, subject, offset);
}

std::vector<RegexMatch> Regex::find_all(std::string_view subject) const {
    std::vector<RegexMatch> out;
    std::size_t offset = 0;
    while (offset <= subject.size()) {
        auto m = run(impl_->code, subject, offset);
        if (!m) break;
        std::size_t next = m->end;
        if (m->end == m->start) {
            next = m->end + 1;
            while (next < subject.size() && (static_cast<unsigned char>(subject[next]) & 0xC0) == 0x80) ++next;
        }
        out.push_back(std::move(*m));
        offset = next;
    }
    return out;
}

std::string Regex::replace_all(std::string_view subject, std::string_view replacement) const {
    std::string out;
    std::size_t last = 0;
    for (const auto& m : find_all(subject)) {
        out.append(subject.substr(last, m.start - last));
        out.append(replacement);
        last = m.end;
    }
    out.append(subject.substr(last));
    return out;
}

bool unicode_is_alphanumeric(char32_t cp) {
    if (cp < 0x80) {
        return (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
    }
    static const Regex kAlnum(R"(^[\p{Alphabetic}\p{N}]$)");
    std::string text;
    utf8_append(text, cp);
    return kAlnum.is_match(text);
}

bool unicode_is_alphabetic(char32_t cp) {
    if (cp < 0x80) return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
    static const Regex kAlpha(R"(^\p{Alphabetic}$)");
    std::string text;
    utf8_append(text, cp);
    return kAlpha.is_match(text);
}

bool uses_non_rust_regex_features(std::string_view pattern) {
    bool in_class = false;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        const char c = pattern[i];
        if (c == '\\') {
            if (i + 1 >= pattern.size()) return false;
            const char next = pattern[i + 1];
            // Backreferences: \1-\9, \k<name>, \g{n}.
            if ((next >= '1' && next <= '9') || next == 'k' || next == 'g') return true;
            ++i;
            continue;
        }
        if (in_class) {
            if (c == ']') in_class = false;
            continue;
        }
        if (c == '[') {
            in_class = true;
            // A leading ']' (or '^]') is a literal inside the class.
            if (i + 1 < pattern.size() && pattern[i + 1] == '^') ++i;
            if (i + 1 < pattern.size() && pattern[i + 1] == ']') ++i;
            continue;
        }
        if (c == '(' && i + 2 < pattern.size() && pattern[i + 1] == '?') {
            const char kind = pattern[i + 2];
            if (kind == '=' || kind == '!' || kind == '>') return true;
            if (kind == '<' && i + 3 < pattern.size() && (pattern[i + 3] == '=' || pattern[i + 3] == '!')) return true;
        }
    }
    return false;
}

}  // namespace koipy
