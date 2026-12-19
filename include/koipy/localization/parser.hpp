// Port of utils/src/localization/parser.rs: color tags, custom-emoji tags and
// %N placeholders in language-pack strings.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace koipy::localization {

enum class ColorKind { Rgb, Semantic };

struct LocColor {
    std::string value;
    ColorKind kind = ColorKind::Rgb;
    bool is_rgb() const { return kind == ColorKind::Rgb; }
    bool is_semantic() const { return kind == ColorKind::Semantic; }
    bool operator==(const LocColor&) const = default;
};

struct LocSpan {
    std::string text;
    std::optional<LocColor> color;
    std::optional<std::int64_t> emoji_id;
    bool operator==(const LocSpan&) const = default;
};

struct LocMetadata {
    std::string text;
    std::vector<LocSpan> spans;

    const std::string& plain_text() const { return text; }
    // The first semantic color among the spans (also the button style).
    std::optional<std::string> semantic_color() const;
    std::optional<std::string> button_style() const { return semantic_color(); }
    bool operator==(const LocMetadata&) const = default;
};

class LocParser {
public:
    explicit LocParser(std::string_view raw);
    LocMetadata parse(const std::vector<std::string>& args) const;

private:
    std::string slice(std::size_t start, std::size_t end) const;
    std::optional<std::size_t> find_char(char32_t needle, std::size_t from) const;
    std::optional<std::pair<std::size_t, std::size_t>> find_next_close(std::size_t start) const;

    std::u32string chars_;
};

// Replaces %1..%N with args, "%%" with "%"; out-of-range tokens stay as written.
std::string format_args(std::string_view text, const std::vector<std::string>& args);
LocMetadata parse_loc(std::string_view raw, const std::vector<std::string>& args);
std::string loc_text(std::string_view raw, const std::vector<std::string>& args);
// (text, button style)
std::pair<std::string, std::optional<std::string>> loc_button(std::string_view raw,
                                                              const std::vector<std::string>& args);

}  // namespace koipy::localization
