// Transport implementation on TDLib, Telegram's official client library, through
// its JSON interface (td_json_client.h). libtdjson is loaded at run time with
// dlopen, so building koipy needs no TDLib headers or libraries.
//
// Upstream koipy uses grammers (MTProto, bot token sign-in). TDLib speaks the
// same protocol and signs in with the same api_id/api_hash/bot token.
// Written against the TDLib 1.8 JSON API (setTdlibParameters with flat fields,
// reply_to/inputMessageReplyToMessage, link_preview_options).
#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "koipy/config/loader.hpp"
#include "koipy/telegram/transport.hpp"
#include "koipy/value.hpp"

namespace koipy::telegram {

// The four functions of td_json_client.h. Tests substitute a scripted fake.
struct TdJsonApi {
    std::function<int()> create_client_id;
    std::function<void(int, const char*)> send;
    std::function<const char*(double)> receive;
    std::function<const char*(const char*)> execute;

    // dlopen()s libtdjson: `path` when set, else $KOIPY_TDJSON, else the default
    // library names. Throws koipy::Error (Kind::Transport) when it is missing.
    static TdJsonApi load(const std::string& path = "");
};

struct TdOptions {
    config::BotCredentials credentials;
    std::string database_dir;            // TDLib session and file cache
    std::optional<std::string> proxy;    // bot.proxy: socks5://, http:// or https://
    bool ipv6 = false;                   // bot.ipv6
    std::chrono::milliseconds request_timeout{60000};
    std::string application_version = "3.0.0";
    // Unix time in seconds; empty means the system clock. Tests substitute a fake.
    std::function<std::int64_t()> now;
};

// TDLib message ids are server message ids shifted left by 20 bits.
std::int64_t td_message_id(std::int32_t server_id);
std::int32_t server_message_id(std::int64_t td_id);
// Bot API chat id of a sender chat to the bare peer id upstream reports.
std::int64_t bare_peer_id(std::int64_t chat_id);
// Bot API chat id ranges: user > 0, basic group, supergroup/channel <= -10^12.
bot::ChatKind chat_kind_of(std::int64_t chat_id);

// Conversions between koipy types and TDLib JSON objects.
Value to_td_formatted_text(const FormattedText& text);
FormattedText from_td_formatted_text(const Value& object);
Value to_td_inline_keyboard(const bot::Keyboard& keyboard);
// "socks5://user:pass@host:port" etc. to an addProxy request; nullopt when unsupported.
std::optional<Value> td_add_proxy_request(std::string_view proxy);

// Usernames learnt from updateUser, for sender_username.
using TdUserCache = std::map<std::int64_t, std::optional<std::string>>;
// Primary username of a TDLib user object.
std::optional<std::string> td_primary_username(const Value& user);
// updateNewMessage's message / updateNewCallbackQuery to koipy updates.
IncomingMessage parse_td_message(const Value& message, const TdUserCache& users);
std::optional<CallbackQuery> parse_td_callback(const Value& update, const TdUserCache& users);
// updateNewInlineCallbackQuery: chat_id and message_id stay 0.
std::optional<CallbackQuery> parse_td_inline_callback(const Value& update, const TdUserCache& users);
GuestQuery parse_td_guest_query(const Value& update, const TdUserCache& users);

class TdClient : public Transport {
public:
    TdClient(TdJsonApi api, TdOptions options);
    ~TdClient() override;
    TdClient(const TdClient&) = delete;
    TdClient& operator=(const TdClient&) = delete;

    // Sets parameters, applies the proxy and signs in with the bot token.
    // Returns once TDLib reports authorizationStateReady; throws on failure.
    void authorize();
    // Sends close and waits (bounded) for authorizationStateClosed.
    void close();

    // Transport
    std::optional<Update> poll(std::chrono::milliseconds timeout) override;
    BotIdentity me() override;
    SentMessage send_text(std::int64_t chat_id, std::optional<std::int32_t> reply_to, const FormattedText& text,
                          const bot::Keyboard* buttons, bool protect_content = false) override;
    void edit_text(std::int64_t chat_id, std::int32_t msg_id, const FormattedText& text,
                   const bot::Keyboard* buttons) override;
    void edit_reply_markup(std::int64_t chat_id, std::int32_t msg_id, const bot::Keyboard* buttons) override;
    SentMessage send_file(std::int64_t chat_id, std::optional<std::int32_t> reply_to,
                          const std::optional<std::string>& path, const std::string& data, const std::string& name,
                          const std::optional<FormattedText>& caption, bool as_document,
                          bool protect_content = false) override;
    void edit_photo(std::int64_t chat_id, std::int32_t msg_id, const std::string& data, const std::string& name,
                    const FormattedText& caption) override;
    void delete_message(std::int64_t chat_id, std::int32_t msg_id, bool revoke) override;
    std::optional<std::int64_t> message_date(std::int64_t chat_id, std::int32_t msg_id) override;
    void send_chat_action(std::int64_t chat_id, bool uploading_document) override;
    void answer_callback(const std::string& query_id, const std::string& text, bool alert) override;
    void leave_chat(std::int64_t chat_id) override;
    std::optional<ReplyInfo> get_reply(std::int64_t chat_id, std::int32_t msg_id) override;
    std::string download(const IncomingDocument& document) override;
    FormattedText parse_html(std::string_view text) override;
    FormattedText parse_markdown(std::string_view text) override;
    std::vector<bot::TgBotCommand> get_commands() override;
    void set_commands(const std::vector<bot::TgBotCommand>& commands) override;
    double ping() override;
    std::optional<std::string> chat_username(std::int64_t chat_id) override;
    std::optional<std::string> message_text(std::int64_t chat_id, std::int32_t msg_id) override;
    std::string answer_guest_query(std::int64_t query_id, const std::string& title, const FormattedText& text,
                                   const bot::Keyboard* buttons) override;
    void edit_inline_text(const std::string& inline_message_id, const FormattedText& text,
                          const bot::Keyboard* buttons) override;
    void edit_inline_media(const std::string& inline_message_id, const std::string& data, const std::string& name,
                           const FormattedText& caption, bool as_document) override;
    std::optional<std::string> user_display_name(std::int64_t user_id) override;

    const std::string& authorization_state() const { return auth_state_; }

    // Messages whose date or photo flag is remembered, and answers held for a
    // caller that has not claimed them yet. For tests and diagnostics: a bot
    // that runs for weeks must keep both bounded.
    std::size_t remembered_messages() const { return memos_.size(); }
    std::size_t unclaimed_answers() const { return responses_.size() + send_results_.size(); }

    // A remembered message is forgotten after this long without use. Bots can
    // only delete messages younger than 48 hours, and the cron queues ask for
    // dates of recent messages; an older one is looked up again with getMessage.
    static constexpr std::int64_t kMessageMemoSeconds = 48 * 3600;

private:
    // Sends `query` and waits for its answer; throws koipy::Error on a TDLib error.
    Value request(Value query);
    void send_raw(Value query);
    // Handles one object from td_receive; false on timeout.
    bool pump(std::chrono::milliseconds timeout);
    void dispatch(const Value& object);
    // Waits for updateMessageSendSucceeded/Failed of a message returned by sendMessage.
    SentMessage await_sent(const Value& message);
    void handle_auth_state(const Value& state);
    FormattedText parse_entities(std::string_view text, Value parse_mode);
    // Writes upload bytes under database_dir/upload; drop_upload removes them.
    std::string stage_upload(const std::string& name, const std::string& data);
    void drop_upload(const std::string& temp);

    TdJsonApi api_;
    TdOptions options_;
    int client_id_ = 0;
    std::uint64_t next_extra_ = 1;
    std::string auth_state_;
    std::optional<std::string> auth_error_;
    std::map<std::string, Value> responses_;
    std::map<std::int64_t, Value> send_results_;  // old (temporary) message id -> final message or error
    std::deque<Update> updates_;
    TdUserCache users_;
    std::set<std::string> temp_files_;

    using MessageKey = std::pair<std::int64_t, std::int32_t>;
    struct MessageMemo {
        std::optional<std::int64_t> date;  // from sendMessage or getMessage
        bool photo = false;  // text replaced by a photo: later text edits go to the caption
        std::int64_t touched = 0;  // last use, unix seconds
    };
    std::int64_t now_secs() const;
    // Finds or adds the memo of a message and marks it used; may first drop stale memos.
    MessageMemo& memo(const MessageKey& key);
    void prune_memos(std::int64_t now);
    std::map<MessageKey, MessageMemo> memos_;
    std::size_t memo_prune_size_ = 1024;
    std::int64_t memo_pruned_at_ = 0;
    // Requests and sends whose caller timed out: their answers are dropped on arrival.
    std::set<std::string> abandoned_requests_;
    std::set<std::int64_t> abandoned_sends_;
    void abandon_send(std::int64_t temp_id);
    bool closed_ = false;
};

}  // namespace koipy::telegram
