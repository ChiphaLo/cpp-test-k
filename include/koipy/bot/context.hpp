// Port of bot/src/command/mod.rs (message view and command parsing).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace koipy::bot {

// Conversation type used for command routing.
enum class ChatKind { Private, Group, Channel };

inline bool is_group_like(ChatKind kind) { return kind == ChatKind::Group || kind == ChatKind::Channel; }

// Transport-independent view of one incoming message.
struct MessageContext {
    std::int64_t chat_id = 0;
    std::optional<std::int64_t> sender_id;
    std::optional<std::string> sender_username;
    std::int32_t message_id = 0;
    std::string text;
    ChatKind chat_kind = ChatKind::Private;
    std::optional<std::int32_t> reply_to_message_id;
    std::optional<std::int64_t> reply_to_sender_id;
    bool replies_to_bot = false;
    std::optional<std::string> reply_text;

    bool operator==(const MessageContext&) const = default;
};

// One parsed command call.
struct Invocation {
    std::string name;                   // lowercased, without '/' and '@target'
    std::optional<std::string> target;  // lowercased bot name after '@'
    std::vector<std::string> args;      // split on Unicode whitespace
    std::string raw_args;               // trimmed, line breaks kept

    bool operator==(const Invocation&) const = default;
};

// Parses "/name@target args"; nullopt when the text is not a command.
std::optional<Invocation> parse_invocation(std::string_view text);

}  // namespace koipy::bot
