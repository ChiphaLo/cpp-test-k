// Port of bot/src/text_utils.rs.
#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/keyboard.hpp"

namespace koipy::bot {

// Display text "Failed to parse proxy address".
struct ParseProxyError : std::runtime_error {
    ParseProxyError() : std::runtime_error("Failed to parse proxy address") {}
};

struct ProxyConfig {
    std::string scheme;
    std::string hostname;
    std::int64_t port = 0;
    std::optional<std::string> username;
    std::optional<std::string> password;
    bool operator==(const ProxyConfig&) const = default;
};

// nullopt for a missing address, a missing or unsupported scheme (logged);
// throws ParseProxyError for a malformed one.
std::optional<ProxyConfig> parse_proxy(std::optional<std::string_view> url);

struct GuessTextReply {
    std::optional<std::string> text;
    bool same_id = false;
    bool empty = false;
};

struct GuessTextInput {
    std::optional<std::string> text;
    std::optional<std::string> quote_text;
    std::optional<GuessTextReply> reply;
};

std::string guess_text(const GuessTextInput& input);
std::int64_t get_telegram_id_from_message(std::optional<std::int64_t> from_user_id,
                                          std::optional<std::int64_t> sender_chat_id);
inline std::int64_t get_tgid(std::optional<std::int64_t> from_user_id, std::optional<std::int64_t> sender_chat_id) {
    return get_telegram_id_from_message(from_user_id, sender_chat_id);
}
std::uint32_t get_current_page_with_keyboard(const std::vector<std::vector<InlineButton>>* keyboard);
std::string generate_random_string(std::size_t length);

}  // namespace koipy::bot
