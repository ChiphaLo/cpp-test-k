// Port of bot/src/telegram/{mod.rs (parse modes),ops.rs}: text formatting for
// outgoing messages and the MessageOps used by the cron queues.
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "koipy/bot/command.hpp"
#include "koipy/bot/queue.hpp"
#include "koipy/config/model.hpp"
#include "koipy/telegram/transport.hpp"

namespace koipy::telegram {

enum class ParseMode {
    Default,   // Markdown and HTML (koipy Markdown, non-strict)
    Markdown,  // koipy's default: strict koipy Markdown
    Html,
    Disabled,
};

// bot.parseMode: "" -> Markdown, DEFAULT/MARKDOWN/HTML/DISABLED, anything else -> Default.
ParseMode resolve_parse_mode(const config::KoiConfig& config);

class TelegramOps : public bot::MessageOps {
public:
    TelegramOps(Transport& transport, ParseMode mode) : transport_(transport), mode_(mode) {}

    Transport& transport() { return transport_; }
    ParseMode parse_mode() const { return mode_; }
    void set_parse_mode(ParseMode mode) { mode_ = mode; }

    // Plain text formatted by the configured parse mode (upstream parse_plain).
    FormattedText parse_plain(std::string_view text);
    // Text with an explicit format (upstream build_input).
    FormattedText build_input(std::string_view text, bot::Format format);

    SentMessage send_text(std::int64_t chat_id, std::optional<std::int32_t> reply_to, std::string_view text,
                          bot::Format format, const bot::Keyboard* buttons, bool protect_content = false);

    // bot::MessageOps
    std::optional<std::int64_t> message_date(std::int64_t chat_id, std::int32_t msg_id) override;
    void edit_message_text(std::int64_t chat_id, std::int32_t msg_id, const std::string& text,
                           const bot::Keyboard* reply_markup) override;
    void delete_message(std::int64_t chat_id, std::int32_t msg_id, bool revoke) override;

private:
    Transport& transport_;
    ParseMode mode_;
};

}  // namespace koipy::telegram
