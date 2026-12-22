// The Telegram client seen by the bot. Upstream talks to grammers (MTProto)
// directly; here everything the bot needs from Telegram goes through this
// interface so the update handling can be tested with a fake client.
// The production implementation is koipy::telegram::TdClient (TDLib JSON).
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "koipy/bot/background.hpp"
#include "koipy/bot/context.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/error.hpp"
#include "koipy/localization/markdown.hpp"

namespace koipy::telegram {

using localization::TextEntity;

// Text plus formatting entities (offsets in UTF-16 code units).
struct FormattedText {
    std::string text;
    std::vector<TextEntity> entities;
    bool operator==(const FormattedText&) const = default;
};

// A document attached to an incoming message.
struct IncomingDocument {
    std::string file_id;  // transport-specific handle for download()
    std::optional<std::string> name;
    std::optional<std::int64_t> size;
    bool operator==(const IncomingDocument&) const = default;
};

struct IncomingMessage {
    bot::MessageContext ctx;  // reply_to_sender_id / replies_to_bot / reply_text left empty
    bool outgoing = false;
    std::optional<IncomingDocument> document;
    std::optional<std::int32_t> topic_id;
    // Users this service message added to the chat (member additions and group creation).
    std::vector<std::int64_t> added_user_ids;
    bool operator==(const IncomingMessage&) const = default;
};

struct CallbackQuery {
    std::string query_id;
    std::int64_t chat_id = 0;
    std::int32_t message_id = 0;  // the bot message that carries the keyboard
    std::int64_t sender_id = 0;
    std::optional<std::string> sender_username;
    std::string data;
    // Set for a button on an inline message (a guest result); chat_id and
    // message_id are then 0.
    std::optional<std::string> inline_message_id;
    bool operator==(const CallbackQuery&) const = default;
};

// updateNewGuestQuery: someone in a chat the bot is not in mentioned it.
// references are the messages the query points at (the replied message).
struct GuestQuery {
    std::int64_t query_id = 0;
    IncomingMessage message;
    std::vector<IncomingMessage> references;
    bool operator==(const GuestQuery&) const = default;
};

using Update = std::variant<IncomingMessage, CallbackQuery, GuestQuery>;

struct SentMessage {
    std::int64_t chat_id = 0;
    std::int32_t message_id = 0;
    bool operator==(const SentMessage&) const = default;
};

// The message a command replied to.
struct ReplyInfo {
    std::optional<std::int64_t> sender_id;
    std::string text;
    std::int32_t message_id = 0;
};

struct BotIdentity {
    std::int64_t id = 0;
    std::optional<std::string> username;   // main username
    std::vector<std::string> active_usernames;  // every active alias, main one included
    std::string full_name;
};

// Every call throws koipy::Error (Kind::Transport) on failure.
class Transport {
public:
    virtual ~Transport() = default;

    // Waits up to `timeout` for the next update.
    virtual std::optional<Update> poll(std::chrono::milliseconds timeout) = 0;
    virtual BotIdentity me() = 0;

    // protect_content stops the message from being forwarded or saved.
    virtual SentMessage send_text(std::int64_t chat_id, std::optional<std::int32_t> reply_to,
                                  const FormattedText& text, const bot::Keyboard* buttons,
                                  bool protect_content = false) = 0;
    virtual void edit_text(std::int64_t chat_id, std::int32_t msg_id, const FormattedText& text,
                           const bot::Keyboard* buttons) = 0;
    // Replaces only the keyboard; null or empty removes it.
    virtual void edit_reply_markup(std::int64_t chat_id, std::int32_t msg_id, const bot::Keyboard* buttons) = 0;
    // A photo, or a document when as_document is set. Either `path` or `data`+`name` is used.
    virtual SentMessage send_file(std::int64_t chat_id, std::optional<std::int32_t> reply_to,
                                  const std::optional<std::string>& path, const std::string& data,
                                  const std::string& name, const std::optional<FormattedText>& caption,
                                  bool as_document, bool protect_content = false) = 0;
    // Replaces a message's content with a photo (live progress images). The
    // keyboard goes away; later edit_text calls on that message edit its caption.
    virtual void edit_photo(std::int64_t chat_id, std::int32_t msg_id, const std::string& data,
                            const std::string& name, const FormattedText& caption) = 0;
    virtual void delete_message(std::int64_t chat_id, std::int32_t msg_id, bool revoke) = 0;
    // Unix seconds; nullopt when the message is unknown or deleted.
    virtual std::optional<std::int64_t> message_date(std::int64_t chat_id, std::int32_t msg_id) = 0;
    virtual void send_chat_action(std::int64_t chat_id, bool uploading_document) = 0;
    virtual void answer_callback(const std::string& query_id, const std::string& text, bool alert) = 0;
    virtual void leave_chat(std::int64_t chat_id) = 0;
    virtual std::optional<ReplyInfo> get_reply(std::int64_t chat_id, std::int32_t msg_id) = 0;
    virtual std::string download(const IncomingDocument& document) = 0;

    // Telegram's own HTML and Markdown parsers (Format::Html / Format::Markdown).
    virtual FormattedText parse_html(std::string_view text) = 0;
    virtual FormattedText parse_markdown(std::string_view text) = 0;

    // The default-scope bot command list (getCommands / setCommands).
    virtual std::vector<bot::TgBotCommand> get_commands() = 0;
    virtual void set_commands(const std::vector<bot::TgBotCommand>& commands) = 0;
    // Round trip to a Telegram server, in seconds.
    virtual double ping() = 0;

    // The public username of a group, channel or user (invitation links).
    virtual std::optional<std::string> chat_username(std::int64_t chat_id) {
        (void)chat_id;
        return std::nullopt;
    }
    // A user's full name, else @username (upstream format_sender_display).
    virtual std::optional<std::string> user_display_name(std::int64_t user_id) {
        (void)user_id;
        return std::nullopt;
    }
    // Guest queries: one article result, whose sent message can then be
    // edited by its inline message id (answerGuestQuery / editInlineMessage*).
    virtual std::string answer_guest_query(std::int64_t query_id, const std::string& title, const FormattedText& text,
                                           const bot::Keyboard* buttons) {
        (void)query_id, (void)title, (void)text, (void)buttons;
        throw Error::transport("guest queries are not supported");
    }
    virtual void edit_inline_text(const std::string& inline_message_id, const FormattedText& text,
                                  const bot::Keyboard* buttons) {
        (void)inline_message_id, (void)text, (void)buttons;
        throw Error::transport("inline messages are not supported");
    }
    virtual void edit_inline_media(const std::string& inline_message_id, const std::string& data,
                                   const std::string& name, const FormattedText& caption, bool as_document) {
        (void)inline_message_id, (void)data, (void)name, (void)caption, (void)as_document;
        throw Error::transport("inline messages are not supported");
    }
    // The plain text of one of the chat's messages (the config editor reads its path from it).
    virtual std::optional<std::string> message_text(std::int64_t chat_id, std::int32_t msg_id) {
        (void)chat_id;
        (void)msg_id;
        return std::nullopt;
    }
};

}  // namespace koipy::telegram
