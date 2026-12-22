// Port of the parse-mode helpers in bot/src/telegram/mod.rs and of bot/src/telegram/ops.rs.

#include "koipy/telegram/ops.hpp"

#include "koipy/localization/markdown.hpp"
#include "koipy/strutil.hpp"

namespace koipy::telegram {

ParseMode resolve_parse_mode(const config::KoiConfig& config) {
    const std::string raw = config.bot.parseMode.value_or("");
    if (raw.empty()) return ParseMode::Markdown;
    if (raw == "DEFAULT") return ParseMode::Default;
    if (raw == "MARKDOWN") return ParseMode::Markdown;
    if (raw == "HTML") return ParseMode::Html;
    if (raw == "DISABLED") return ParseMode::Disabled;
    return ParseMode::Default;
}

FormattedText TelegramOps::parse_plain(std::string_view text) {
    switch (mode_) {
        case ParseMode::Disabled:
            return FormattedText{std::string(koipy::trim(text)), {}};
        case ParseMode::Html:
            return transport_.parse_html(koipy::trim(text));
        case ParseMode::Markdown:
        case ParseMode::Default: {
            auto [plain, entities] = localization::parse_markdown(text, mode_ == ParseMode::Markdown);
            return FormattedText{std::move(plain), std::move(entities)};
        }
    }
    return FormattedText{std::string(text), {}};
}

FormattedText TelegramOps::build_input(std::string_view text, bot::Format format) {
    switch (format) {
        case bot::Format::Html:
            return transport_.parse_html(text);
        case bot::Format::Markdown:
            return transport_.parse_markdown(text);
        case bot::Format::Plain:
            return parse_plain(text);
    }
    return parse_plain(text);
}

SentMessage TelegramOps::send_text(std::int64_t chat_id, std::optional<std::int32_t> reply_to, std::string_view text,
                                   bot::Format format, const bot::Keyboard* buttons, bool protect_content) {
    return transport_.send_text(chat_id, reply_to, build_input(text, format), buttons, protect_content);
}

std::optional<std::int64_t> TelegramOps::message_date(std::int64_t chat_id, std::int32_t msg_id) {
    try {
        return transport_.message_date(chat_id, msg_id);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

void TelegramOps::edit_message_text(std::int64_t chat_id, std::int32_t msg_id, const std::string& text,
                                    const bot::Keyboard* reply_markup) {
    transport_.edit_text(chat_id, msg_id, parse_plain(text), reply_markup);
}

void TelegramOps::delete_message(std::int64_t chat_id, std::int32_t msg_id, bool revoke) {
    transport_.delete_message(chat_id, msg_id, revoke);
}

}  // namespace koipy::telegram
