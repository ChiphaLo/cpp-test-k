#include "koipy/localization/parser.hpp"

#include <algorithm>
#include <charconv>

#include "koipy/localization/color.hpp"
#include "koipy/strutil.hpp"

namespace koipy::localization {

namespace {

constexpr std::string_view kSemanticColors[] = {"default", "danger", "info", "primary", "secondary", "success", "warn"};

using ColorStack = std::vector<std::optional<LocColor>>;

std::optional<LocColor> top(const ColorStack& stack) { return stack.empty() ? std::nullopt : stack.back(); }

// Rust lowercases tag names with Unicode rules; ASCII folding gives the same
// answer for every tag that can match ("c", "color", "tg_e").
bool is_color_tag(std::string_view tag) {
    auto colon = tag.find(':');
    if (colon == std::string_view::npos) return false;
    std::string name = ascii_lower(trim(tag.substr(0, colon)));
    return name == "c" || name == "color";
}

std::optional<LocColor> parse_color_tag(std::string_view tag) {
    auto colon = tag.find(':');
    if (colon == std::string_view::npos) return std::nullopt;
    std::string value = ascii_lower(trim(tag.substr(colon + 1)));
    if (value.empty()) return std::nullopt;
    if (auto normalized = color::parse(value)) return LocColor{*normalized, ColorKind::Rgb};
    if (std::find(std::begin(kSemanticColors), std::end(kSemanticColors), value) != std::end(kSemanticColors)) {
        return LocColor{value, ColorKind::Semantic};
    }
    return std::nullopt;
}

void append_raw_text(std::vector<LocSpan>& spans, const std::string& text, const std::optional<LocColor>& color) {
    if (text.empty()) return;
    if (!spans.empty() && !spans.back().emoji_id && spans.back().color == color) {
        spans.back().text += text;
        return;
    }
    spans.push_back({text, color, std::nullopt});
}

void append_text(std::vector<LocSpan>& spans, const std::string& text, const std::optional<LocColor>& color,
                 const std::vector<std::string>& args) {
    if (text.empty()) return;
    append_raw_text(spans, format_args(text, args), color);
}

}  // namespace

std::optional<std::string> LocMetadata::semantic_color() const {
    for (const auto& span : spans) {
        if (span.color && span.color->is_semantic()) return span.color->value;
    }
    return std::nullopt;
}

LocParser::LocParser(std::string_view raw) : chars_(utf8_decode(raw)) {}

std::string LocParser::slice(std::size_t start, std::size_t end) const {
    start = std::min(start, chars_.size());
    end = std::min(end, chars_.size());
    if (end <= start) return {};
    return utf8_encode(std::u32string_view(chars_).substr(start, end - start));
}

std::optional<std::size_t> LocParser::find_char(char32_t needle, std::size_t from) const {
    for (std::size_t i = from; i < chars_.size(); ++i) {
        if (chars_[i] == needle) return i;
    }
    return std::nullopt;
}

std::optional<std::pair<std::size_t, std::size_t>> LocParser::find_next_close(std::size_t start) const {
    std::size_t index = start;
    while (index < chars_.size()) {
        auto tag_start = find_char(U'{', index);
        if (!tag_start) return std::nullopt;
        auto tag_end = find_char(U'}', *tag_start + 1);
        if (!tag_end) return std::nullopt;
        if (trim(slice(*tag_start + 1, *tag_end)).empty()) return std::make_pair(*tag_start, *tag_end + 1);
        index = *tag_end + 1;
    }
    return std::nullopt;
}

LocMetadata LocParser::parse(const std::vector<std::string>& args) const {
    std::vector<LocSpan> spans;
    ColorStack color_stack{std::nullopt};
    std::size_t index = 0;
    const std::size_t total = chars_.size();

    while (index < total) {
        auto tag_start = find_char(U'{', index);
        if (!tag_start) {
            append_text(spans, slice(index, total), top(color_stack), args);
            break;
        }
        auto tag_end = find_char(U'}', *tag_start + 1);
        if (!tag_end) {
            append_text(spans, slice(index, total), top(color_stack), args);
            break;
        }
        append_text(spans, slice(index, *tag_start), top(color_stack), args);

        std::string raw_tag = slice(*tag_start, *tag_end + 1);
        std::string tag(trim(slice(*tag_start + 1, *tag_end)));
        index = *tag_end + 1;

        if (tag.empty()) {
            if (color_stack.size() > 1) {
                color_stack.pop_back();
            } else {
                append_raw_text(spans, raw_tag, top(color_stack));
            }
            continue;
        }

        if (is_color_tag(tag)) {
            if (auto parsed = parse_color_tag(tag)) {
                color_stack.push_back(std::move(parsed));
            } else if (auto close = find_next_close(index)) {
                append_raw_text(spans, slice(*tag_start, close->second), top(color_stack));
                index = close->second;
            } else {
                append_raw_text(spans, raw_tag, top(color_stack));
            }
            continue;
        }

        if (ascii_lower(tag) == "tg_e") {
            if (auto close = find_next_close(index)) {
                std::string payload(trim(format_args(slice(index, close->first), args)));
                bool numeric = !payload.empty() &&
                               std::all_of(payload.begin(), payload.end(), [](char c) { return c >= '0' && c <= '9'; });
                if (numeric) {
                    std::int64_t id = 0;
                    auto [ptr, ec] = std::from_chars(payload.data(), payload.data() + payload.size(), id);
                    std::optional<std::int64_t> emoji;
                    if (ec == std::errc() && ptr == payload.data() + payload.size()) emoji = id;
                    spans.push_back({std::string(), top(color_stack), emoji});
                } else {
                    append_raw_text(spans, slice(*tag_start, close->second), top(color_stack));
                }
                index = close->second;
            } else {
                append_raw_text(spans, raw_tag, top(color_stack));
            }
            continue;
        }

        append_raw_text(spans, raw_tag, top(color_stack));
    }

    LocMetadata meta;
    for (const auto& span : spans) meta.text += span.text;
    meta.spans = std::move(spans);
    return meta;
}

std::string format_args(std::string_view text, const std::vector<std::string>& args) {
    std::u32string chars = utf8_decode(text);
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < chars.size()) {
        if (chars[i] != U'%') {
            utf8_append(out, chars[i]);
            ++i;
            continue;
        }
        if (i + 1 < chars.size() && chars[i + 1] == U'%') {
            out += '%';
            i += 2;
            continue;
        }
        std::size_t j = i + 1;
        if (j < chars.size() && chars[j] >= U'1' && chars[j] <= U'9') {
            ++j;
            while (j < chars.size() && chars[j] >= U'0' && chars[j] <= U'9') ++j;
            std::string token = utf8_encode(std::u32string_view(chars).substr(i, j - i));
            // `parse::<usize>().unwrap_or(0)`: overflow gives 0.
            std::size_t idx = 0;
            auto [ptr, ec] = std::from_chars(token.data() + 1, token.data() + token.size(), idx);
            if (ec != std::errc() || ptr != token.data() + token.size()) idx = 0;
            if (idx >= 1 && idx <= args.size()) {
                out += args[idx - 1];
            } else {
                out += token;
            }
            i = j;
            continue;
        }
        out += '%';
        ++i;
    }
    return out;
}

LocMetadata parse_loc(std::string_view raw, const std::vector<std::string>& args) { return LocParser(raw).parse(args); }

std::string loc_text(std::string_view raw, const std::vector<std::string>& args) { return parse_loc(raw, args).text; }

std::pair<std::string, std::optional<std::string>> loc_button(std::string_view raw,
                                                              const std::vector<std::string>& args) {
    auto meta = parse_loc(raw, args);
    auto style = meta.button_style();
    return {meta.text, style};
}

}  // namespace koipy::localization
