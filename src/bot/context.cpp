// Port of parse_invocation from bot/src/command/mod.rs.
#include "koipy/bot/context.hpp"

#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

std::optional<Invocation> parse_invocation(std::string_view text) {
    std::string_view trimmed = trim_start(text);
    if (trimmed.empty() || trimmed.front() != '/') return std::nullopt;
    std::string_view rest = trimmed.substr(1);

    // First Unicode whitespace ends the head.
    std::size_t end = rest.size();
    {
        std::size_t i = 0;
        while (i < rest.size()) {
            std::size_t start = i;
            unsigned char c = static_cast<unsigned char>(rest[i]);
            std::size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
            std::u32string cp = utf8_decode(rest.substr(start, len));
            if (!cp.empty() && is_unicode_whitespace(cp[0])) {
                end = start;
                break;
            }
            i += len;
        }
    }
    std::string_view head = rest.substr(0, end);
    if (head.empty()) return std::nullopt;

    std::string_view name_and_target = head.substr(0, head.find('?'));
    std::string_view name = name_and_target;
    std::optional<std::string> target;
    if (std::size_t at = name_and_target.find('@'); at != std::string_view::npos) {
        name = name_and_target.substr(0, at);
        target = ascii_lower(name_and_target.substr(at + 1));
    }
    if (name.empty()) return std::nullopt;
    for (char32_t c : utf8_decode(name)) {
        if (!(unicode_is_alphanumeric(c) || c == U'_')) return std::nullopt;
    }

    Invocation inv;
    inv.name = ascii_lower(name);
    inv.target = std::move(target);
    inv.raw_args = std::string(trim(rest.substr(end)));
    inv.args = split_whitespace(inv.raw_args);
    return inv;
}

}  // namespace koipy::bot
