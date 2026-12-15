// Port of utils/src/localization/markdown.rs: koipy's Markdown dialect
// (Pyrogram style) to plain text plus Telegram message entities.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace koipy::localization {

struct EntityKind {
    enum class Type { Bold, Italic, Underline, Strike, Spoiler, Code, Pre, Blockquote, TextUrl, MentionName };
    Type type = Type::Bold;
    std::string language;     // Pre
    bool collapsed = false;   // Blockquote
    std::string url;          // TextUrl
    std::int64_t user_id = 0; // MentionName

    static EntityKind simple(Type t) { return {t, {}, false, {}, 0}; }
    bool operator==(const EntityKind&) const = default;
};

// A formatting range; offset and length count UTF-16 code units.
struct TextEntity {
    EntityKind kind;
    std::size_t offset = 0;
    std::size_t length = 0;
    bool operator==(const TextEntity&) const = default;
};

std::pair<std::string, std::vector<TextEntity>> parse_markdown(std::string_view text, bool strict);

}  // namespace koipy::localization
