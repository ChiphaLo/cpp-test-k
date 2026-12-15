#include "koipy/localization/markdown.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <map>
#include <optional>
#include <set>
#include <string_view>

#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"

namespace koipy::localization {

namespace {

constexpr std::string_view BOLD_DELIM = "**";
constexpr std::string_view ITALIC_DELIM = "__";
constexpr std::string_view UNDERLINE_DELIM = "--";
constexpr std::string_view STRIKE_DELIM = "~~";
constexpr std::string_view SPOILER_DELIM = "||";
constexpr std::string_view CODE_DELIM = "`";
constexpr std::string_view PRE_DELIM = "```";
constexpr std::string_view BLOCKQUOTE_DELIM = ">";
constexpr std::string_view BLOCKQUOTE_EXPANDABLE_DELIM = "**>";
constexpr std::string_view BLOCKQUOTE_EXPANDABLE_END_DELIM = "||";

// The order the delimiters are tried in (the branch order of MARKDOWN_RE).
constexpr std::string_view kDelims[] = {PRE_DELIM,       CODE_DELIM, STRIKE_DELIM, UNDERLINE_DELIM,
                                        ITALIC_DELIM,    BOLD_DELIM, SPOILER_DELIM};

bool is_fixed_width_delim(std::string_view delim) { return delim == CODE_DELIM || delim == PRE_DELIM; }

bool starts_with(std::string_view text, std::string_view prefix) { return text.substr(0, prefix.size()) == prefix; }
bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

std::vector<std::string> split_lines(std::string_view text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        auto nl = text.find('\n', start);
        if (nl == std::string_view::npos) {
            out.emplace_back(text.substr(start));
            return out;
        }
        out.emplace_back(text.substr(start, nl - start));
        start = nl + 1;
    }
}

std::string html_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        switch (ch) {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            case '"':
                out += "&quot;";
                break;
            case '\'':
                out += "&#x27;";
                break;
            default:
                out += ch;
        }
    }
    return out;
}

std::string maybe_escape(std::string text, bool strict) { return strict ? html_escape(text) : text; }

// Strips a leading "<delim> " or "<delim>".
std::string strip_line_delim(std::string_view line, std::string_view delim) {
    std::string with_space = std::string(delim) + " ";
    if (starts_with(line, with_space)) return std::string(line.substr(with_space.size()));
    if (starts_with(line, delim)) return std::string(line.substr(delim.size()));
    return std::string(line);
}

using Lines = std::vector<std::optional<std::string>>;
using Quote = std::vector<std::pair<std::size_t, std::string>>;

void create_blockquote(Lines& lines, Quote& to_quote, bool expandable) {
    if (to_quote.empty()) return;
    std::string joined;
    for (std::size_t i = 0; i < to_quote.size(); ++i) {
        if (i) joined += "\n";
        joined += to_quote[i].second;
    }
    std::size_t first = to_quote[0].first;
    lines[first] = std::string(expandable ? "<blockquote expandable>" : "<blockquote>") + joined + "</blockquote>";
    for (std::size_t i = 1; i < to_quote.size(); ++i) lines[to_quote[i].first].reset();
    to_quote.clear();
}

std::string escape_and_create_quotes(std::string_view text, bool strict) {
    Lines lines;
    for (auto& line : split_lines(text)) lines.emplace_back(std::move(line));
    std::vector<bool> html_escaped(lines.size(), false);
    Quote to_quote;

    // Expandable quote: a line starting with "**>" up to a line ending in "||".
    bool inside_blockquote = false;
    for (std::size_t index = 0; index < lines.size(); ++index) {
        std::string line = lines[index].value_or("");
        if (starts_with(line, BLOCKQUOTE_EXPANDABLE_DELIM) && !inside_blockquote) {
            to_quote.emplace_back(index, maybe_escape(strip_line_delim(line, BLOCKQUOTE_EXPANDABLE_DELIM), strict));
            html_escaped[index] = true;
            inside_blockquote = true;
            continue;
        } else if (ends_with(line, BLOCKQUOTE_EXPANDABLE_END_DELIM) && inside_blockquote) {
            std::string stripped = starts_with(line, BLOCKQUOTE_DELIM) ? strip_line_delim(line, BLOCKQUOTE_DELIM) : line;
            std::string parsed = stripped.substr(0, stripped.size() - BLOCKQUOTE_EXPANDABLE_END_DELIM.size());
            to_quote.emplace_back(index, maybe_escape(parsed, strict));
            html_escaped[index] = true;
            inside_blockquote = false;
            create_blockquote(lines, to_quote, true);
        }
        if (inside_blockquote) {
            to_quote.emplace_back(index, maybe_escape(strip_line_delim(line, BLOCKQUOTE_DELIM), strict));
            html_escaped[index] = true;
        }
    }

    // Single-line and consecutive quotes: lines starting with ">".
    for (std::size_t index = 0; index < lines.size(); ++index) {
        if (!lines[index]) continue;
        std::string line = *lines[index];
        if (starts_with(line, BLOCKQUOTE_DELIM)) {
            to_quote.emplace_back(index, maybe_escape(strip_line_delim(line, BLOCKQUOTE_DELIM), strict));
            html_escaped[index] = true;
        } else if (!to_quote.empty()) {
            create_blockquote(lines, to_quote, false);
        }
    }
    create_blockquote(lines, to_quote, false);

    if (strict) {
        for (std::size_t index = 0; index < lines.size(); ++index) {
            if (html_escaped[index] || !lines[index]) continue;
            lines[index] = html_escape(*lines[index]);
        }
    }

    std::string out;
    bool first = true;
    for (const auto& line : lines) {
        if (!line) continue;
        if (!first) out += "\n";
        out += *line;
        first = false;
    }
    return out;
}

struct Link {
    bool emoji_like = false;
    std::u32string text_url;
    std::u32string url;
};

struct DelimMatch {
    std::size_t start = 0;
    std::optional<std::string_view> delim;
    std::optional<Link> link;
};

bool chars_start_with(const std::u32string& chars, std::size_t at, std::string_view needle) {
    // All delimiters are ASCII.
    for (char ch : needle) {
        if (at >= chars.size() || chars[at] != static_cast<char32_t>(ch)) return false;
        ++at;
    }
    return true;
}

// Matches `(!?)\[(.+?)\]\((.+?)\)` at `at` ('.' excludes newline; lazy with backtracking).
std::optional<std::pair<std::size_t, Link>> try_link(const std::u32string& chars, std::size_t at) {
    std::size_t i = at;
    Link link;
    if (i < chars.size() && chars[i] == U'!') {
        link.emoji_like = true;
        ++i;
    }
    if (i >= chars.size() || chars[i] != U'[') return std::nullopt;
    ++i;
    std::optional<std::u32string> text_url;
    std::size_t after = 0;
    for (std::size_t j = i; j < chars.size(); ++j) {
        char32_t ch = chars[j];
        if (ch == U'\n') break;
        if (ch == U']' && j > i && j + 1 < chars.size() && chars[j + 1] == U'(') {
            text_url = chars.substr(i, j - i);
            after = j + 2;
            break;
        }
    }
    if (!text_url) return std::nullopt;
    link.text_url = *text_url;
    for (std::size_t k = after; k < chars.size(); ++k) {
        char32_t ch = chars[k];
        if (ch == U'\n') return std::nullopt;
        if (ch == U')' && !link.url.empty()) return std::make_pair(k + 1 - at, link);
        link.url.push_back(ch);
    }
    return std::nullopt;
}

std::vector<DelimMatch> find_delim_matches(const std::u32string& chars) {
    std::vector<DelimMatch> out;
    std::size_t i = 0;
    while (i < chars.size()) {
        std::optional<std::string_view> hit;
        for (auto delim : kDelims) {
            if (chars_start_with(chars, i, delim)) {
                hit = delim;
                break;
            }
        }
        if (hit) {
            out.push_back({i, hit, std::nullopt});
            i += hit->size();
            continue;
        }
        if (auto link = try_link(chars, i)) {
            out.push_back({i, std::nullopt, link->second});
            i += link->first;
            continue;
        }
        ++i;
    }
    return out;
}

// Replaces the first occurrence of `old` at or after char index `start`.
std::u32string replace_once(const std::u32string& chars, const std::u32string& old, const std::u32string& repl,
                            std::size_t start) {
    start = std::min(start, chars.size());
    std::u32string out = chars.substr(0, start);
    std::size_t found = std::u32string::npos;
    if (!old.empty() && old.size() <= chars.size() - start) found = chars.find(old, start);
    if (found == std::u32string::npos) {
        out += chars.substr(start);
    } else {
        out += chars.substr(start, found - start);
        out += repl;
        out += chars.substr(found + old.size());
    }
    return out;
}

std::optional<std::string_view> tag_for(std::string_view delim) {
    if (delim == BOLD_DELIM) return "b";
    if (delim == ITALIC_DELIM) return "i";
    if (delim == UNDERLINE_DELIM) return "u";
    if (delim == STRIKE_DELIM) return "s";
    if (delim == CODE_DELIM) return "code";
    if (delim == PRE_DELIM) return "pre";
    if (delim == SPOILER_DELIM) return "spoiler";
    return std::nullopt;
}

std::u32string u32(std::string_view text) { return utf8_decode(text); }

std::string apply_delims(std::string_view text) {
    std::u32string chars = u32(text);
    auto matches = find_delim_matches(chars);
    std::set<std::string_view> open_delims;
    bool is_fixed_width = false;

    for (auto& m : matches) {
        std::size_t start = m.start;
        if (!m.delim) {
            // Links: only plain text links are converted; custom emoji stay as written.
            if (m.link && !m.link->emoji_like) {
                std::u32string full = U"[" + m.link->text_url + U"](" + m.link->url + U")";
                std::u32string markup = U"<a href=\"" + m.link->url + U"\">" + m.link->text_url + U"</a>";
                chars = replace_once(chars, full, markup, start);
            }
            continue;
        }
        std::string_view delim = *m.delim;
        if (is_fixed_width_delim(delim)) is_fixed_width = !is_fixed_width;
        if (is_fixed_width && !is_fixed_width_delim(delim)) continue;
        auto tag = tag_for(delim);
        if (!tag) continue;
        std::string rendered;
        if (open_delims.insert(delim).second) {
            rendered = "<" + std::string(*tag) + ">";
        } else {
            open_delims.erase(delim);
            rendered = "</" + std::string(*tag) + ">";
        }

        if (delim == PRE_DELIM && open_delims.count(PRE_DELIM)) {
            std::string rest = utf8_encode(chars);
            auto from = rest.find(PRE_DELIM);
            if (from == std::string::npos) from = 0;
            std::string_view tail = std::string_view(rest).substr(from);
            std::string_view line = tail.substr(0, tail.find('\n'));
            std::string_view language = starts_with(line, PRE_DELIM) ? line.substr(PRE_DELIM.size()) : line;
            chars = replace_once(chars, u32(line), u32("<pre language=\"" + std::string(language) + "\">"), start);
            continue;
        }
        chars = replace_once(chars, u32(delim), u32(rendered), start);
    }
    return utf8_encode(chars);
}

bool tag_body_char(char32_t c) {
    return unicode_is_alphanumeric(c) || c == U'<' || c == U'>' || c == U'=' || c == U' ' || c == U'"';
}

bool end_tag_char(char32_t c) { return unicode_is_alphanumeric(c) || c == U'<' || c == U'/' || c == U'>'; }

std::string trim_around_tags(std::string_view text) {
    std::string out(text);
    // ^\s*(<[\w<>=\s"]*>)\s*  ->  \1
    std::string_view lead = trim_start(out);
    if (!lead.empty() && lead.front() == '<') {
        std::string_view rest = lead.substr(1);
        auto gt = rest.find('>');
        if (gt != std::string_view::npos) {
            std::u32string body = u32(rest.substr(0, gt));
            if (!body.empty() && std::all_of(body.begin(), body.end(), tag_body_char)) {
                std::string tag = "<" + std::string(rest.substr(0, gt)) + ">";
                std::string after(trim_start(lead.substr(tag.size())));
                out = tag + after;
            }
        }
    }
    // \s*(</[\w</>]*>)\s*$  ->  \1
    std::string_view trimmed_end = trim_end(out);
    if (!trimmed_end.empty() && trimmed_end.back() == '>') {
        auto lt = trimmed_end.rfind("</");
        if (lt != std::string_view::npos) {
            std::string_view tail = trimmed_end.substr(lt + 2);
            if (!tail.empty() && tail.back() == '>') {
                std::u32string inner = u32(tail.substr(0, tail.size() - 1));
                if (std::all_of(inner.begin(), inner.end(), end_tag_char)) {
                    out = std::string(trim_end(trimmed_end.substr(0, lt))) + std::string(trimmed_end.substr(lt));
                }
            }
        }
    }
    return out;
}

// u32::from_str_radix: optional '+', then digits of the radix; no overflow.
std::optional<std::uint32_t> parse_u32_radix(std::string_view text, int radix) {
    if (!text.empty() && text.front() == '+') text.remove_prefix(1);
    if (text.empty()) return std::nullopt;
    std::uint32_t value = 0;
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value, radix);
    if (ec != std::errc() || ptr != text.data() + text.size()) return std::nullopt;
    return value;
}

std::optional<char32_t> char_from_u32(std::optional<std::uint32_t> v) {
    if (!v || *v > 0x10FFFF || (*v >= 0xD800 && *v <= 0xDFFF)) return std::nullopt;
    return static_cast<char32_t>(*v);
}

std::optional<char32_t> decode_entity(std::string_view name) {
    if (name == "amp") return U'&';
    if (name == "lt") return U'<';
    if (name == "gt") return U'>';
    if (name == "quot") return U'"';
    if (name == "apos") return U'\'';
    if (name == "nbsp") return U' ';
    if (starts_with(name, "#x") || starts_with(name, "#X")) return char_from_u32(parse_u32_radix(name.substr(2), 16));
    if (starts_with(name, "#")) return char_from_u32(parse_u32_radix(name.substr(1), 10));
    return std::nullopt;
}

// A small html.unescape: common named entities and numeric references.
std::string unescape(std::string_view text) {
    if (text.find('&') == std::string_view::npos) return std::string(text);
    std::u32string chars = u32(text);
    std::string out;
    std::size_t i = 0;
    while (i < chars.size()) {
        if (chars[i] == U'&') {
            auto semi = chars.find(U';', i);
            if (semi != std::u32string::npos) {
                if (auto ch = decode_entity(utf8_encode(chars.substr(i + 1, semi - i - 1)))) {
                    utf8_append(out, *ch);
                    i = semi + 1;
                    continue;
                }
            }
        }
        utf8_append(out, chars[i]);
        ++i;
    }
    return out;
}

bool ascii_alnum(char32_t c) { return c < 0x80 && std::isalnum(static_cast<int>(c)); }

std::pair<std::string, std::map<std::string, std::string>> parse_start_tag(const std::u32string& body) {
    std::size_t p = 0;
    std::string name;
    while (p < body.size() && (ascii_alnum(body[p]) || body[p] == U'-' || body[p] == U'_' || body[p] == U':')) {
        name += static_cast<char>(body[p]);
        ++p;
    }
    std::u32string rest = body.substr(p);
    std::map<std::string, std::string> attrs;
    std::size_t i = 0;
    auto ws = [](char32_t c) { return is_unicode_whitespace(c); };
    while (i < rest.size()) {
        while (i < rest.size() && (ws(rest[i]) || rest[i] == U'/')) ++i;
        std::u32string key;
        while (i < rest.size() && rest[i] != U'=' && !ws(rest[i])) key.push_back(rest[i++]);
        if (key.empty()) break;
        while (i < rest.size() && ws(rest[i])) ++i;
        std::u32string value;
        if (i < rest.size() && rest[i] == U'=') {
            ++i;
            while (i < rest.size() && ws(rest[i])) ++i;
            if (i < rest.size() && (rest[i] == U'"' || rest[i] == U'\'')) {
                char32_t quote = rest[i++];
                while (i < rest.size() && rest[i] != quote) value.push_back(rest[i++]);
                ++i;
            } else {
                while (i < rest.size() && !ws(rest[i])) value.push_back(rest[i++]);
            }
        }
        attrs[ascii_lower(utf8_encode(key))] = unescape(utf8_encode(value));
    }
    return {ascii_lower(name), attrs};
}

std::optional<std::int64_t> parse_mention(std::string_view url) {
    constexpr std::string_view prefix = "tg://user?id=";
    if (!starts_with(url, prefix)) return std::nullopt;
    std::string_view rest = url.substr(prefix.size());
    std::size_t n = 0;
    while (n < rest.size() && rest[n] >= '0' && rest[n] <= '9') ++n;
    if (n == 0) return std::nullopt;
    std::int64_t id = 0;
    auto [ptr, ec] = std::from_chars(rest.data(), rest.data() + n, id);
    if (ec != std::errc()) return std::nullopt;
    return id;
}

std::optional<EntityKind> entity_for_start_tag(const std::string& tag, const std::map<std::string, std::string>& attrs) {
    using T = EntityKind::Type;
    if (tag == "b" || tag == "strong") return EntityKind::simple(T::Bold);
    if (tag == "i" || tag == "em") return EntityKind::simple(T::Italic);
    if (tag == "u" || tag == "ins") return EntityKind::simple(T::Underline);
    if (tag == "s" || tag == "del" || tag == "strike") return EntityKind::simple(T::Strike);
    if (tag == "blockquote") {
        auto kind = EntityKind::simple(T::Blockquote);
        kind.collapsed = attrs.count("expandable") > 0;
        return kind;
    }
    if (tag == "code") return EntityKind::simple(T::Code);
    if (tag == "pre") {
        auto kind = EntityKind::simple(T::Pre);
        if (auto it = attrs.find("language"); it != attrs.end()) kind.language = it->second;
        return kind;
    }
    if (tag == "spoiler" || tag == "tg-spoiler") return EntityKind::simple(T::Spoiler);
    if (tag == "a") {
        std::string url;
        if (auto it = attrs.find("href"); it != attrs.end()) url = it->second;
        if (auto user_id = parse_mention(url)) {
            auto kind = EntityKind::simple(T::MentionName);
            kind.user_id = *user_id;
            return kind;
        }
        if (starts_with(url, "mailto:")) return std::nullopt;
        auto kind = EntityKind::simple(T::TextUrl);
        kind.url = url;
        return kind;
    }
    return std::nullopt;
}

std::size_t utf16_len(std::string_view text) {
    std::size_t n = 0;
    for (char32_t cp : u32(text)) n += cp > 0xFFFF ? 2 : 1;
    return n;
}

struct Output {
    std::string text;
    std::size_t units = 0;
    void push_data(std::string_view data) {
        if (data.empty()) return;
        std::string twice = unescape(unescape(data));
        units += utf16_len(twice);
        text += twice;
    }
};

std::pair<std::string, std::vector<TextEntity>> html_to_entities(std::string_view html_in) {
    std::u32string chars = u32(trim_around_tags(html_in));
    Output out;
    std::vector<TextEntity> entities;
    std::map<std::string, std::vector<std::pair<EntityKind, std::size_t>>> open;
    std::size_t i = 0;
    while (i < chars.size()) {
        if (chars[i] == U'<') {
            bool is_end = i + 1 < chars.size() && chars[i + 1] == U'/';
            std::size_t name_start = is_end ? i + 2 : i + 1;
            bool is_tag = name_start < chars.size() && chars[name_start] < 0x80 &&
                          std::isalpha(static_cast<int>(chars[name_start]));
            if (!is_tag) {
                out.push_data("<");
                ++i;
                continue;
            }
            auto gt = chars.find(U'>', i);
            if (gt == std::u32string::npos) {
                out.push_data(utf8_encode(chars.substr(i)));
                break;
            }
            std::u32string body = chars.substr(name_start, gt - name_start);
            if (is_end) {
                std::string name = ascii_lower(trim(utf8_encode(body)));
                auto it = open.find(name);
                if (it != open.end() && !it->second.empty()) {
                    auto [kind, offset] = it->second.back();
                    it->second.pop_back();
                    entities.push_back({kind, offset, out.units - offset});
                    if (it->second.empty()) open.erase(it);
                }
            } else {
                auto [name, attrs] = parse_start_tag(body);
                if (auto kind = entity_for_start_tag(name, attrs)) open[name].emplace_back(*kind, out.units);
            }
            i = gt + 1;
            continue;
        }
        std::size_t start = i;
        while (i < chars.size() && chars[i] != U'<') ++i;
        out.push_data(utf8_encode(chars.substr(start, i - start)));
    }
    entities.erase(std::remove_if(entities.begin(), entities.end(), [](const TextEntity& e) { return e.length == 0; }),
                   entities.end());
    std::stable_sort(entities.begin(), entities.end(),
                     [](const TextEntity& a, const TextEntity& b) { return a.offset < b.offset; });
    return {out.text, entities};
}

}  // namespace

std::pair<std::string, std::vector<TextEntity>> parse_markdown(std::string_view text, bool strict) {
    std::string quoted = escape_and_create_quotes(trim(text), strict);
    std::string html = apply_delims(quoted);
    return html_to_entities(html);
}

}  // namespace koipy::localization
