// Port of bot/src/cache_invite.rs and the parts of bot/src/telegram/invite.rs
// that do not talk to Telegram: invitation sessions, the invitee's input and
// the task request built from it. BotRunner (src/telegram/invite.cpp) drives
// the Telegram side.
//
// Upstream waits for the invitee's subscription inside a tokio task (an mpsc
// channel with a 60 s timeout). Here the wait is state on the session: the
// runner finishes the invitation when the input arrives and its cron pass
// cancels it once the deadline is past, so no thread blocks on the invitee.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/context.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"

namespace koipy::bot {

// Seconds the invitee has to send a subscription.
inline constexpr std::int64_t INVITE_WAITING_SECS = 60;
// Largest subscription file an invitee may upload (telegram/mod.rs SUB_SIZE_LIMIT).
inline constexpr std::int64_t INVITE_DOCUMENT_LIMIT = 10 * 1024 * 1024;

// Private for id > 0, basic group down to -10^12, channel or supergroup below.
ChatKind chat_kind_from_id(std::int64_t chat_id);

// Where the invitation came from: the target message, the command message
// (key of the selector cache), the topic and the chat's public username.
struct InviteOrigin {
    std::int64_t chat_id = 0;
    std::int32_t message_id = 0;
    std::int32_t command_message_id = 0;
    ChatKind chat_kind = ChatKind::Private;
    std::optional<std::string> chat_username;
    std::optional<std::int32_t> topic_id;

    // Fallback for a session saved without an origin.
    static InviteOrigin from_handle(MessageHandle handle);
    // The id in t.me/c/<id>/... links (supergroups and channels only).
    std::optional<std::int64_t> internal_channel_id() const;
    std::optional<std::string> message_link() const;
    // The "back to the chat" button's link.
    std::optional<std::string> back_url() const;
    bool operator==(const InviteOrigin&) const = default;
};

struct InviteDocumentInput {
    std::string bytes;
    bool operator==(const InviteDocumentInput&) const = default;
};

// What the invitee sent: an uploaded file or the subscription URLs in a text.
struct InviteInput {
    std::variant<InviteDocumentInput, std::vector<std::string>> data;
    std::string include;
    std::string exclude;
    std::string raw;  // the file name, or the whole text
    bool operator==(const InviteInput&) const = default;
};

// The state invite_pass prepared before waiting for the invitee.
struct InvitePass {
    std::string params;     // the /start payload
    std::string task_type;  // second part of the payload
    std::string msg_key;    // selector cache key of the /invite command
    SelectionCache entry;
    TaskRequest request;
    std::set<std::string> selected;
    MessageHandle bot_msg;
    InviteOrigin origin;
    std::int32_t start_message_id = 0;  // the invitee's /start message
    std::int64_t deadline = 0;          // unix seconds
};

struct InviteSession {
    std::string user_id;
    std::string invite_key;
    std::optional<MessageHandle> source_msg;
    std::optional<InviteOrigin> origin;
    std::optional<MessageHandle> bot_msg;
    std::optional<MessageHandle> success_msg;
    std::optional<InvitePass> pass;  // upstream's input queue
    std::string state = "pending";   // pending, waiting, closed
    double created_at = 0.0;

    InviteSession(std::string user, std::string key);
    // Drops the handles and the pending pass; the state becomes "closed".
    void cleanup();
};
using InviteSessionPtr = std::shared_ptr<InviteSession>;

// Expired entries removed from (invite, bot_message, invite_session).
std::tuple<std::size_t, std::size_t, std::size_t> cleanup_invite_caches();
void put_invite_context(const std::string& cache_key, const std::string& invite_key, MessageHandle source_msg,
                        MessageHandle bot_msg);
std::pair<std::optional<MessageHandle>, std::optional<MessageHandle>> pop_invite_context(
    const std::string& cache_key, const std::string& invite_key);
// Stores the session; a different session stored for the same user is closed.
InviteSessionPtr put_invite_session(const std::string& user_id, InviteSessionPtr session);
InviteSessionPtr get_invite_session(const std::string& user_id);
// Removes the session and closes it.
InviteSessionPtr pop_invite_session(const std::string& user_id);
// Removes the session only when it is still the one stored for the user.
InviteSessionPtr pop_invite_session_if_current(const std::string& user_id, const InviteSessionPtr& session);
// Waiting sessions whose deadline is at or before `now`.
std::vector<std::pair<std::string, InviteSessionPtr>> expired_invite_passes(std::int64_t now);

// Whether this private chat's next message belongs to an invitation.
bool invite_waiting_for(std::int64_t chat_id);

// Rule.name / script / slaveid / runtime, with the test URLs masked.
std::string invite_rule_print(const config::Rule& rule);
// The rule's items, runtime and known backends go into the selection and request.
void apply_invite_rule(SelectionCache& entry, TaskRequest& request, const config::Rule& rule,
                       const config::KoiConfig& config);
// Python's urlparse(url).netloc, lowercased; empty without a scheme.
std::string invite_url_domain(std::string_view url);
// Whether the URL or its domain is on the subscription blocklists.
bool invite_url_blacklisted(std::string_view url);

struct InviteDocument {
    std::string name;
    std::string bytes;
};

enum class InviteDeliveryKind { NotInvite, Delivered, Reply };
struct InviteDelivery {
    InviteDeliveryKind kind = InviteDeliveryKind::NotInvite;
    std::string reply_key;  // language key for Reply
    std::optional<InviteInput> input;
    InviteSessionPtr session;
};

// Reads the invitee's text or uploaded file for a waiting session.
InviteDelivery deliver_invite_input(const config::KoiConfig& config, std::int64_t chat_id, std::string_view text,
                                    std::optional<InviteDocument> document);

// The task request of a finished invitation: filters, selections, the
// subscription (an uploaded file is stored under invite://<key>/<name>), the
// start parameters and the origin chat. Removes the selector cache entry.
TaskRequest build_invite_request(const InvitePass& pass, const std::string& invite_key, const InviteInput& input,
                                 const config::KoiConfig& config);

}  // namespace koipy::bot
