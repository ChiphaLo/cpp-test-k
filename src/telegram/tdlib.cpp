// TDLib JSON transport. See include/koipy/telegram/tdlib.hpp.

#include "koipy/telegram/tdlib.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>

#include "koipy/error.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::telegram {

namespace fs = std::filesystem;

// --- library loading ---

TdJsonApi TdJsonApi::load(const std::string& path) {
    std::vector<std::string> candidates;
    if (!path.empty()) {
        candidates.push_back(path);
    } else if (const char* env = std::getenv("KOIPY_TDJSON"); env && *env) {
        candidates.emplace_back(env);
    } else {
        candidates = {"libtdjson.so", "libtdjson.so.1.8", "libtdjson.dylib"};
    }
    void* handle = nullptr;
    std::string errors;
    for (const auto& name : candidates) {
        handle = ::dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle) break;
        if (const char* e = ::dlerror()) errors += std::string(e) + "; ";
    }
    if (!handle) {
        throw Error::transport("无法加载 TDLib (libtdjson)，可用 KOIPY_TDJSON 指定路径: " + errors);
    }
    auto sym = [&](const char* name) {
        void* p = ::dlsym(handle, name);
        if (!p) throw Error::transport(std::string("libtdjson 缺少符号 ") + name);
        return p;
    };
    auto create = reinterpret_cast<int (*)()>(sym("td_create_client_id"));
    auto send = reinterpret_cast<void (*)(int, const char*)>(sym("td_send"));
    auto receive = reinterpret_cast<const char* (*)(double)>(sym("td_receive"));
    auto execute = reinterpret_cast<const char* (*)(const char*)>(sym("td_execute"));
    // The library stays loaded for the life of the process.
    return TdJsonApi{create, send, receive, execute};
}

// --- pure conversions ---

std::int64_t td_message_id(std::int32_t server_id) { return static_cast<std::int64_t>(server_id) << 20; }

std::int32_t server_message_id(std::int64_t td_id) { return static_cast<std::int32_t>(td_id >> 20); }

namespace {
constexpr std::int64_t kChannelOffset = 1000000000000LL;

std::int64_t get_i64(const Value& v, const char* key, std::int64_t fallback = 0) {
    if (!v.is_object() || !v.contains(key)) return fallback;
    const Value& x = v.at(key);
    if (x.is_number_integer()) return x.get<std::int64_t>();
    if (x.is_string()) {
        try {
            return std::stoll(x.get<std::string>());
        } catch (const std::exception&) {
            return fallback;
        }
    }
    return fallback;
}

std::string get_str(const Value& v, const char* key) {
    if (v.is_object() && v.contains(key) && v.at(key).is_string()) return v.at(key).get<std::string>();
    return {};
}

std::string type_of(const Value& v) { return get_str(v, "@type"); }

const Value& child(const Value& v, const char* key) {
    static const Value null_value;
    if (v.is_object() && v.contains(key)) return v.at(key);
    return null_value;
}
}  // namespace

std::int64_t bare_peer_id(std::int64_t chat_id) {
    if (chat_id >= 0) return chat_id;
    if (chat_id <= -kChannelOffset) return -chat_id - kChannelOffset;
    return -chat_id;
}

bot::ChatKind chat_kind_of(std::int64_t chat_id) {
    if (chat_id > 0) return bot::ChatKind::Private;
    if (chat_id > -kChannelOffset) return bot::ChatKind::Group;
    return bot::ChatKind::Channel;
}

Value to_td_formatted_text(const FormattedText& text) {
    using T = localization::EntityKind::Type;
    Value entities = Value::array();
    for (const auto& e : text.entities) {
        Value type;
        switch (e.kind.type) {
            case T::Bold: type = {{"@type", "textEntityTypeBold"}}; break;
            case T::Italic: type = {{"@type", "textEntityTypeItalic"}}; break;
            case T::Underline: type = {{"@type", "textEntityTypeUnderline"}}; break;
            case T::Strike: type = {{"@type", "textEntityTypeStrikethrough"}}; break;
            case T::Spoiler: type = {{"@type", "textEntityTypeSpoiler"}}; break;
            case T::Code: type = {{"@type", "textEntityTypeCode"}}; break;
            case T::Pre:
                type = e.kind.language.empty() ? Value{{"@type", "textEntityTypePre"}}
                                               : Value{{"@type", "textEntityTypePreCode"}, {"language", e.kind.language}};
                break;
            case T::Blockquote:
                type = {{"@type", e.kind.collapsed ? "textEntityTypeExpandableBlockQuote" : "textEntityTypeBlockQuote"}};
                break;
            case T::TextUrl: type = {{"@type", "textEntityTypeTextUrl"}, {"url", e.kind.url}}; break;
            case T::MentionName: type = {{"@type", "textEntityTypeMentionName"}, {"user_id", e.kind.user_id}}; break;
        }
        entities.push_back({{"@type", "textEntity"}, {"offset", e.offset}, {"length", e.length}, {"type", type}});
    }
    return {{"@type", "formattedText"}, {"text", text.text}, {"entities", entities}};
}

FormattedText from_td_formatted_text(const Value& object) {
    using K = localization::EntityKind;
    using T = K::Type;
    FormattedText out;
    out.text = get_str(object, "text");
    for (const auto& e : child(object, "entities")) {
        const Value& type = child(e, "type");
        const std::string t = type_of(type);
        K kind;
        if (t == "textEntityTypeBold") kind = K::simple(T::Bold);
        else if (t == "textEntityTypeItalic") kind = K::simple(T::Italic);
        else if (t == "textEntityTypeUnderline") kind = K::simple(T::Underline);
        else if (t == "textEntityTypeStrikethrough") kind = K::simple(T::Strike);
        else if (t == "textEntityTypeSpoiler") kind = K::simple(T::Spoiler);
        else if (t == "textEntityTypeCode") kind = K::simple(T::Code);
        else if (t == "textEntityTypePre") kind = K::simple(T::Pre);
        else if (t == "textEntityTypePreCode") {
            kind = K::simple(T::Pre);
            kind.language = get_str(type, "language");
        } else if (t == "textEntityTypeBlockQuote") kind = K::simple(T::Blockquote);
        else if (t == "textEntityTypeExpandableBlockQuote") {
            kind = K::simple(T::Blockquote);
            kind.collapsed = true;
        } else if (t == "textEntityTypeTextUrl") {
            kind = K::simple(T::TextUrl);
            kind.url = get_str(type, "url");
        } else if (t == "textEntityTypeMentionName") {
            kind = K::simple(T::MentionName);
            kind.user_id = get_i64(type, "user_id");
        } else {
            continue;  // mentions, hashtags, plain URLs: Telegram detects these itself
        }
        out.entities.push_back(TextEntity{kind, static_cast<std::size_t>(get_i64(e, "offset")),
                                          static_cast<std::size_t>(get_i64(e, "length"))});
    }
    return out;
}

Value to_td_inline_keyboard(const bot::Keyboard& keyboard) {
    Value rows = Value::array();
    for (const auto& row : keyboard) {
        Value buttons = Value::array();
        for (const auto& b : row) {
            Value type = b.url ? Value{{"@type", "inlineKeyboardButtonTypeUrl"}, {"url", *b.url}}
                               : Value{{"@type", "inlineKeyboardButtonTypeCallback"},
                                       {"data", base64_encode(b.callback_data)}};
            buttons.push_back({{"@type", "inlineKeyboardButton"}, {"text", b.text}, {"type", type}});
        }
        rows.push_back(buttons);
    }
    return {{"@type", "replyMarkupInlineKeyboard"}, {"rows", rows}};
}

std::optional<Value> td_add_proxy_request(std::string_view proxy_raw) {
    const std::string proxy(trim(proxy_raw));
    std::string scheme, rest;
    if (auto pos = proxy.find("://"); pos != std::string::npos) {
        scheme = proxy.substr(0, pos);
        rest = proxy.substr(pos + 3);
    } else {
        return std::nullopt;
    }
    if (auto slash = rest.find('/'); slash != std::string::npos) rest = rest.substr(0, slash);
    std::string user, pass;
    if (auto at = rest.rfind('@'); at != std::string::npos) {
        const std::string auth = rest.substr(0, at);
        rest = rest.substr(at + 1);
        if (auto colon = auth.find(':'); colon != std::string::npos) {
            user = percent_decode(auth.substr(0, colon));
            pass = percent_decode(auth.substr(colon + 1));
        } else {
            user = percent_decode(auth);
        }
    }
    std::string host = rest;
    int port = 0;
    if (!rest.empty() && rest.front() == '[') {  // [ipv6]:port
        auto close = rest.find(']');
        if (close == std::string::npos) return std::nullopt;
        host = rest.substr(1, close - 1);
        if (close + 1 < rest.size() && rest[close + 1] == ':') port = std::atoi(rest.c_str() + close + 2);
    } else if (auto colon = rest.rfind(':'); colon != std::string::npos) {
        host = rest.substr(0, colon);
        port = std::atoi(rest.c_str() + colon + 1);
    }
    Value type;
    if (scheme == "socks5") {
        if (port == 0) port = 1080;
        type = {{"@type", "proxyTypeSocks5"}, {"username", user}, {"password", pass}};
    } else if (scheme == "http" || scheme == "https") {
        if (port == 0) port = scheme == "https" ? 443 : 80;
        type = {{"@type", "proxyTypeHttp"}, {"username", user}, {"password", pass}, {"http_only", false}};
    } else {
        return std::nullopt;
    }
    if (host.empty() || port <= 0 || port > 65535) return std::nullopt;
    return Value{{"@type", "addProxy"}, {"server", host}, {"port", port}, {"enable", true}, {"type", type}};
}

std::optional<std::string> td_primary_username(const Value& user) {
    const Value& names = child(user, "usernames");
    if (std::string editable = get_str(names, "editable_username"); !editable.empty()) return editable;
    for (const auto& n : child(names, "active_usernames")) {
        if (n.is_string() && !n.get<std::string>().empty()) return n.get<std::string>();
    }
    return std::nullopt;
}

namespace {
std::string content_text(const Value& content) {
    if (const Value& t = child(content, "text"); t.is_object()) return get_str(t, "text");
    if (const Value& c = child(content, "caption"); c.is_object()) return get_str(c, "text");
    return {};
}
}  // namespace

IncomingMessage parse_td_message(const Value& message, const TdUserCache& users) {
    IncomingMessage out;
    bot::MessageContext& ctx = out.ctx;
    ctx.chat_id = get_i64(message, "chat_id");
    ctx.chat_kind = chat_kind_of(ctx.chat_id);
    ctx.message_id = server_message_id(get_i64(message, "id"));
    const Value& sender = child(message, "sender_id");
    if (type_of(sender) == "messageSenderUser") {
        const std::int64_t uid = get_i64(sender, "user_id");
        ctx.sender_id = uid;
        if (auto it = users.find(uid); it != users.end()) ctx.sender_username = it->second;
    } else if (type_of(sender) == "messageSenderChat") {
        ctx.sender_id = bare_peer_id(get_i64(sender, "chat_id"));
    }
    const Value& content = child(message, "content");
    ctx.text = content_text(content);
    const Value& reply = child(message, "reply_to");
    if (type_of(reply) == "messageReplyToMessage" && get_i64(reply, "message_id") != 0) {
        ctx.reply_to_message_id = server_message_id(get_i64(reply, "message_id"));
    } else if (get_i64(message, "reply_to_message_id") != 0) {  // TDLib before 1.8.21
        ctx.reply_to_message_id = server_message_id(get_i64(message, "reply_to_message_id"));
    }
    out.outgoing = child(message, "is_outgoing").is_boolean() && child(message, "is_outgoing").get<bool>();
    if (child(message, "is_topic_message").is_boolean() && child(message, "is_topic_message").get<bool>()) {
        out.topic_id = server_message_id(get_i64(message, "message_thread_id"));
    }
    if (type_of(content) == "messageChatAddMembers" || type_of(content) == "messageBasicGroupChatCreate") {
        for (const auto& id : child(content, "member_user_ids"))
            if (id.is_number_integer()) out.added_user_ids.push_back(id.get<std::int64_t>());
    }
    if (type_of(content) == "messageDocument") {
        const Value& doc = child(content, "document");
        const Value& file = child(doc, "document");
        IncomingDocument d;
        d.file_id = std::to_string(get_i64(file, "id"));
        if (std::string name = get_str(doc, "file_name"); !name.empty()) d.name = name;
        if (const std::int64_t size = get_i64(file, "size", -1); size >= 0) d.size = size;
        out.document = d;
    }
    return out;
}

std::optional<CallbackQuery> parse_td_callback(const Value& update, const TdUserCache& users) {
    const Value& payload = child(update, "payload");
    if (type_of(payload) != "callbackQueryPayloadData") return std::nullopt;
    CallbackQuery q;
    q.query_id = std::to_string(get_i64(update, "id"));
    q.chat_id = get_i64(update, "chat_id");
    q.message_id = server_message_id(get_i64(update, "message_id"));
    q.sender_id = get_i64(update, "sender_user_id");
    if (auto it = users.find(q.sender_id); it != users.end()) q.sender_username = it->second;
    q.data = base64_decode(get_str(payload, "data")).value_or("");
    return q;
}

std::optional<CallbackQuery> parse_td_inline_callback(const Value& update, const TdUserCache& users) {
    const Value& payload = child(update, "payload");
    if (type_of(payload) != "callbackQueryPayloadData") return std::nullopt;
    CallbackQuery q;
    q.query_id = std::to_string(get_i64(update, "id"));
    q.sender_id = get_i64(update, "sender_user_id");
    if (auto it = users.find(q.sender_id); it != users.end()) q.sender_username = it->second;
    q.data = base64_decode(get_str(payload, "data")).value_or("");
    q.inline_message_id = get_str(update, "inline_message_id");
    return q;
}

GuestQuery parse_td_guest_query(const Value& update, const TdUserCache& users) {
    GuestQuery q;
    q.query_id = get_i64(update, "id");
    q.message = parse_td_message(child(update, "message"), users);
    if (const Value& refs = child(update, "reference_messages"); refs.is_array())
        for (const auto& m : refs) q.references.push_back(parse_td_message(m, users));
    return q;
}

// --- client ---

TdClient::TdClient(TdJsonApi api, TdOptions options) : api_(std::move(api)), options_(std::move(options)) {
    api_.execute(R"({"@type":"setLogVerbosityLevel","new_verbosity_level":1})");
    client_id_ = api_.create_client_id();
}

TdClient::~TdClient() {
    try {
        close();
    } catch (const std::exception& e) {
        log::warn(std::string("关闭 TDLib 失败: ") + e.what());
    }
    for (const auto& path : temp_files_) {
        std::error_code ec;
        fs::remove(path, ec);
    }
}

std::int64_t TdClient::now_secs() const {
    return options_.now ? options_.now() : static_cast<std::int64_t>(std::time(nullptr));
}

TdClient::MessageMemo& TdClient::memo(const MessageKey& key) {
    const std::int64_t now = now_secs();
    // Amortised: a full sweep only when the map has doubled or an hour has passed.
    if (memos_.size() >= memo_prune_size_ || now - memo_pruned_at_ >= 3600) prune_memos(now);
    MessageMemo& m = memos_[key];
    m.touched = now;
    return m;
}

void TdClient::prune_memos(std::int64_t now) {
    std::erase_if(memos_, [&](const auto& entry) { return now - entry.second.touched > kMessageMemoSeconds; });
    memo_prune_size_ = std::max<std::size_t>(1024, memos_.size() * 2);
    memo_pruned_at_ = now;
}

void TdClient::abandon_send(std::int64_t temp_id) {
    if (send_results_.erase(temp_id) == 0) abandoned_sends_.insert(temp_id);
}

void TdClient::send_raw(Value query) {
    const std::string text = query.dump();
    api_.send(client_id_, text.c_str());
}

bool TdClient::pump(std::chrono::milliseconds timeout) {
    const char* raw = api_.receive(static_cast<double>(timeout.count()) / 1000.0);
    if (!raw) return false;
    Value object;
    try {
        object = Value::parse(raw);
    } catch (const std::exception& e) {
        log::warn(std::string("无法解析 TDLib 返回: ") + e.what());
        return true;
    }
    if (get_i64(object, "@client_id", client_id_) != client_id_) return true;
    dispatch(object);
    return true;
}

void TdClient::dispatch(const Value& object) {
    if (object.contains("@extra")) {
        const std::string extra = object.at("@extra").is_string() ? object.at("@extra").get<std::string>()
                                                                  : object.at("@extra").dump();
        if (extra.rfind("auth-", 0) == 0) {
            if (type_of(object) == "error") auth_error_ = get_str(object, "message");
            return;
        }
        if (abandoned_requests_.erase(extra) > 0) {
            // The caller timed out. A late sendMessage answer still has a send result coming.
            if (type_of(object) == "message" && child(object, "sending_state").is_object())
                abandon_send(get_i64(object, "id"));
            return;
        }
        responses_[extra] = object;
        return;
    }
    const std::string type = type_of(object);
    if (type == "updateAuthorizationState") {
        handle_auth_state(child(object, "authorization_state"));
    } else if (type == "updateNewMessage") {
        IncomingMessage m = parse_td_message(child(object, "message"), users_);
        if (!m.outgoing) updates_.push_back(std::move(m));
    } else if (type == "updateNewCallbackQuery") {
        if (auto q = parse_td_callback(object, users_)) updates_.push_back(std::move(*q));
    } else if (type == "updateNewInlineCallbackQuery") {
        if (auto q = parse_td_inline_callback(object, users_)) updates_.push_back(std::move(*q));
    } else if (type == "updateNewGuestQuery") {
        updates_.push_back(parse_td_guest_query(object, users_));
    } else if (type == "updateUser") {
        const Value& user = child(object, "user");
        users_[get_i64(user, "id")] = td_primary_username(user);
    } else if (type == "updateMessageSendSucceeded" || type == "updateMessageSendFailed") {
        const std::int64_t temp_id = get_i64(object, "old_message_id");
        if (abandoned_sends_.erase(temp_id) == 0) send_results_[temp_id] = object;
    }
}

void TdClient::handle_auth_state(const Value& state) {
    auth_state_ = type_of(state);
    if (auth_state_ == "authorizationStateWaitTdlibParameters") {
        const auto& c = options_.credentials;
        send_raw({{"@type", "setTdlibParameters"},
                  {"@extra", "auth-params"},
                  {"use_test_dc", false},
                  {"database_directory", options_.database_dir},
                  {"files_directory", options_.database_dir + "/files"},
                  {"database_encryption_key", ""},
                  {"use_file_database", false},
                  {"use_chat_info_database", true},
                  {"use_message_database", false},
                  {"use_secret_chats", false},
                  {"api_id", c.api_id},
                  {"api_hash", c.api_hash},
                  {"system_language_code", "zh"},
                  {"device_model", "koipy-cpp"},
                  {"system_version", "linux"},
                  {"application_version", options_.application_version}});
        if (options_.proxy && !trim(*options_.proxy).empty()) {
            if (auto add = td_add_proxy_request(*options_.proxy)) {
                (*add)["@extra"] = "auth-proxy";
                send_raw(*add);
                log::info("Telegram 使用代理: " + *options_.proxy);
            } else {
                log::warn("未识别的代理协议，已忽略: " + *options_.proxy);
            }
        }
        if (options_.ipv6) {
            send_raw({{"@type", "setOption"},
                      {"@extra", "auth-ipv6"},
                      {"name", "prefer_ipv6"},
                      {"value", {{"@type", "optionValueBoolean"}, {"value", true}}}});
        }
    } else if (auth_state_ == "authorizationStateWaitPhoneNumber") {
        send_raw({{"@type", "checkAuthenticationBotToken"},
                  {"@extra", "auth-token"},
                  {"token", options_.credentials.bot_token}});
    } else if (auth_state_ == "authorizationStateClosed") {
        closed_ = true;
    }
}

void TdClient::authorize() {
    send_raw({{"@type", "getAuthorizationState"}, {"@extra", "auth-start"}});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    while (auth_state_ != "authorizationStateReady") {
        if (auth_error_) throw Error::transport("Telegram 登录失败: " + *auth_error_);
        if (closed_ || auth_state_ == "authorizationStateClosing") throw Error::transport("TDLib 已关闭");
        if (std::chrono::steady_clock::now() > deadline) throw Error::transport("Telegram 登录超时");
        pump(std::chrono::milliseconds(1000));
    }
}

void TdClient::close() {
    if (closed_) return;
    send_raw({{"@type", "close"}});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!closed_ && std::chrono::steady_clock::now() < deadline) pump(std::chrono::milliseconds(500));
    closed_ = true;
}

Value TdClient::request(Value query) {
    const std::string extra = "q" + std::to_string(next_extra_++);
    const std::string method = type_of(query);
    query["@extra"] = extra;
    send_raw(std::move(query));
    const auto deadline = std::chrono::steady_clock::now() + options_.request_timeout;
    while (true) {
        if (auto it = responses_.find(extra); it != responses_.end()) {
            Value answer = std::move(it->second);
            responses_.erase(it);
            if (type_of(answer) == "error") {
                throw Error::transport(method + ": " + std::to_string(get_i64(answer, "code")) + " " +
                                       get_str(answer, "message"));
            }
            return answer;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            abandoned_requests_.insert(extra);
            throw Error::transport(method + ": 等待 TDLib 响应超时");
        }
        pump(std::min(left, std::chrono::milliseconds(1000)));
    }
}

SentMessage TdClient::await_sent(const Value& message) {
    const std::int64_t chat_id = get_i64(message, "chat_id");
    const std::int64_t temp_id = get_i64(message, "id");
    Value final_message = message;
    if (child(message, "sending_state").is_object()) {
        const auto deadline = std::chrono::steady_clock::now() + options_.request_timeout;
        while (true) {
            if (auto it = send_results_.find(temp_id); it != send_results_.end()) {
                Value result = std::move(it->second);
                send_results_.erase(it);
                if (type_of(result) == "updateMessageSendFailed") {
                    const Value& error = child(result, "error");
                    throw Error::transport("消息发送失败: " + std::to_string(get_i64(error, "code")) + " " +
                                           get_str(error, "message"));
                }
                final_message = child(result, "message");
                break;
            }
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) {
                abandoned_sends_.insert(temp_id);
                throw Error::transport("等待消息发送结果超时");
            }
            pump(std::min(left, std::chrono::milliseconds(1000)));
        }
    }
    SentMessage sent{chat_id, server_message_id(get_i64(final_message, "id"))};
    memo({sent.chat_id, sent.message_id}).date = get_i64(final_message, "date");
    return sent;
}

std::optional<Update> TdClient::poll(std::chrono::milliseconds timeout) {
    if (updates_.empty()) pump(timeout);
    if (updates_.empty()) return std::nullopt;
    Update u = std::move(updates_.front());
    updates_.pop_front();
    return u;
}

BotIdentity TdClient::me() {
    const Value user = request({{"@type", "getMe"}});
    BotIdentity id;
    id.id = get_i64(user, "id");
    id.username = td_primary_username(user);
    for (const auto& n : child(child(user, "usernames"), "active_usernames")) {
        if (n.is_string()) id.active_usernames.push_back(n.get<std::string>());
    }
    id.full_name = trim(get_str(user, "first_name") + " " + get_str(user, "last_name"));
    return id;
}

namespace {
Value reply_to_object(std::optional<std::int32_t> reply_to) {
    if (!reply_to) return nullptr;
    return {{"@type", "inputMessageReplyToMessage"}, {"message_id", td_message_id(*reply_to)}};
}
}  // namespace

namespace {
Value send_options(bool protect_content) {
    if (!protect_content) return Value(nullptr);
    return Value{{"@type", "messageSendOptions"}, {"protect_content", true}};
}
}  // namespace

SentMessage TdClient::send_text(std::int64_t chat_id, std::optional<std::int32_t> reply_to, const FormattedText& text,
                                const bot::Keyboard* buttons, bool protect_content) {
    Value query{{"@type", "sendMessage"},
                {"chat_id", chat_id},
                {"reply_to", reply_to_object(reply_to)},
                {"options", send_options(protect_content)},
                {"reply_markup", buttons && !buttons->empty() ? to_td_inline_keyboard(*buttons) : Value(nullptr)},
                {"input_message_content",
                 {{"@type", "inputMessageText"},
                  {"text", to_td_formatted_text(text)},
                  {"link_preview_options", {{"@type", "linkPreviewOptions"}, {"is_disabled", true}}},
                  {"clear_draft", false}}}};
    return await_sent(request(std::move(query)));
}

void TdClient::edit_text(std::int64_t chat_id, std::int32_t msg_id, const FormattedText& text,
                         const bot::Keyboard* buttons) {
    const auto known = memos_.find({chat_id, msg_id});
    if (known != memos_.end() && known->second.photo) {
        known->second.touched = now_secs();
        // MTProto's editMessage edits a media message's caption; TDLib needs the caption call.
        request({{"@type", "editMessageCaption"},
                 {"chat_id", chat_id},
                 {"message_id", td_message_id(msg_id)},
                 {"reply_markup", buttons && !buttons->empty() ? to_td_inline_keyboard(*buttons) : Value(nullptr)},
                 {"caption", to_td_formatted_text(text)},
                 {"show_caption_above_media", false}});
        return;
    }
    request({{"@type", "editMessageText"},
             {"chat_id", chat_id},
             {"message_id", td_message_id(msg_id)},
             {"reply_markup", buttons && !buttons->empty() ? to_td_inline_keyboard(*buttons) : Value(nullptr)},
             {"input_message_content",
              {{"@type", "inputMessageText"},
               {"text", to_td_formatted_text(text)},
               {"link_preview_options", {{"@type", "linkPreviewOptions"}, {"is_disabled", true}}},
               {"clear_draft", false}}}});
}

SentMessage TdClient::send_file(std::int64_t chat_id, std::optional<std::int32_t> reply_to,
                                const std::optional<std::string>& path, const std::string& data,
                                const std::string& name, const std::optional<FormattedText>& caption,
                                bool as_document, bool protect_content) {
    std::string local = path.value_or("");
    std::string temp;
    if (!path) {
        temp = stage_upload(name, data);
        local = temp;
    }
    const Value input_file{{"@type", "inputFileLocal"}, {"path", local}};
    const Value cap = caption ? to_td_formatted_text(*caption) : Value(nullptr);
    Value content = as_document ? Value{{"@type", "inputMessageDocument"},
                                        {"document", input_file},
                                        {"caption", cap},
                                        {"disable_content_type_detection", false}}
                                : Value{{"@type", "inputMessagePhoto"}, {"photo", input_file}, {"caption", cap}};
    SentMessage sent;
    try {
        sent = await_sent(request({{"@type", "sendMessage"},
                                   {"chat_id", chat_id},
                                   {"reply_to", reply_to_object(reply_to)},
                                   {"options", send_options(protect_content)},
                                   {"input_message_content", content}}));
    } catch (...) {
        if (!temp.empty()) drop_upload(temp);
        throw;
    }
    if (!temp.empty()) drop_upload(temp);
    return sent;
}

std::string TdClient::stage_upload(const std::string& name, const std::string& data) {
    const fs::path dir = fs::path(options_.database_dir) / "upload";
    fs::create_directories(dir);
    std::random_device rd;
    const std::string base = fs::path(name.empty() ? std::string("file") : name).filename().string();
    std::string temp = (dir / (std::to_string(rd()) + "-" + base)).string();
    std::ofstream(temp, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
    temp_files_.insert(temp);
    return temp;
}

void TdClient::drop_upload(const std::string& temp) {
    std::error_code ec;
    fs::remove(temp, ec);
    temp_files_.erase(temp);
}

void TdClient::edit_photo(std::int64_t chat_id, std::int32_t msg_id, const std::string& data,
                          const std::string& name, const FormattedText& caption) {
    const std::string temp = stage_upload(name, data);
    // editMessageMedia answers once the edit is done, so the file can go right after.
    try {
        request({{"@type", "editMessageMedia"},
                 {"chat_id", chat_id},
                 {"message_id", td_message_id(msg_id)},
                 {"reply_markup", Value(nullptr)},
                 {"input_message_content",
                  {{"@type", "inputMessagePhoto"},
                   {"photo", {{"@type", "inputFileLocal"}, {"path", temp}}},
                   {"caption", to_td_formatted_text(caption)}}}});
    } catch (...) {
        drop_upload(temp);
        throw;
    }
    drop_upload(temp);
    memo({chat_id, msg_id}).photo = true;
}

namespace {
Value text_content(const FormattedText& text) {
    return {{"@type", "inputMessageText"},
            {"text", to_td_formatted_text(text)},
            {"link_preview_options", {{"@type", "linkPreviewOptions"}, {"is_disabled", true}}},
            {"clear_draft", false}};
}
}  // namespace

std::string TdClient::answer_guest_query(std::int64_t query_id, const std::string& title, const FormattedText& text,
                                         const bot::Keyboard* buttons) {
    const Value answered =
        request({{"@type", "answerGuestQuery"},
                 {"guest_query_id", query_id},
                 {"result",
                  {{"@type", "inputInlineQueryResultArticle"},
                   {"id", "0"},
                   {"url", ""},
                   {"title", title},
                   {"description", ""},
                   {"thumbnail_url", ""},
                   {"thumbnail_width", 0},
                   {"thumbnail_height", 0},
                   {"reply_markup", buttons && !buttons->empty() ? to_td_inline_keyboard(*buttons) : Value(nullptr)},
                   {"input_message_content", text_content(text)}}}});
    std::string id = get_str(answered, "id");
    if (id.empty()) throw Error::transport("answerGuestQuery returned no inline message id");
    return id;
}

void TdClient::edit_inline_text(const std::string& inline_message_id, const FormattedText& text,
                                const bot::Keyboard* buttons) {
    request({{"@type", "editInlineMessageText"},
             {"inline_message_id", inline_message_id},
             {"reply_markup", buttons && !buttons->empty() ? to_td_inline_keyboard(*buttons) : Value(nullptr)},
             {"input_message_content", text_content(text)}});
}

void TdClient::edit_inline_media(const std::string& inline_message_id, const std::string& data,
                                 const std::string& name, const FormattedText& caption, bool as_document) {
    const std::string temp = stage_upload(name, data);
    const Value file{{"@type", "inputFileLocal"}, {"path", temp}};
    Value content = as_document ? Value{{"@type", "inputMessageDocument"},
                                        {"document", file},
                                        {"caption", to_td_formatted_text(caption)},
                                        {"disable_content_type_detection", false}}
                                : Value{{"@type", "inputMessagePhoto"},
                                        {"photo", file},
                                        {"caption", to_td_formatted_text(caption)}};
    try {
        request({{"@type", "editInlineMessageMedia"},
                 {"inline_message_id", inline_message_id},
                 {"reply_markup", Value(nullptr)},
                 {"input_message_content", content}});
    } catch (...) {
        drop_upload(temp);
        throw;
    }
    drop_upload(temp);
}

void TdClient::delete_message(std::int64_t chat_id, std::int32_t msg_id, bool revoke) {
    memos_.erase({chat_id, msg_id});
    request({{"@type", "deleteMessages"},
             {"chat_id", chat_id},
             {"message_ids", Value::array({td_message_id(msg_id)})},
             {"revoke", revoke}});
}

void TdClient::edit_reply_markup(std::int64_t chat_id, std::int32_t msg_id, const bot::Keyboard* buttons) {
    request({{"@type", "editMessageReplyMarkup"},
             {"chat_id", chat_id},
             {"message_id", td_message_id(msg_id)},
             {"reply_markup", buttons && !buttons->empty() ? to_td_inline_keyboard(*buttons) : Value(nullptr)}});
}

std::optional<std::int64_t> TdClient::message_date(std::int64_t chat_id, std::int32_t msg_id) {
    if (auto it = memos_.find({chat_id, msg_id}); it != memos_.end() && it->second.date) {
        it->second.touched = now_secs();
        return it->second.date;
    }
    try {
        const Value m = request({{"@type", "getMessage"}, {"chat_id", chat_id}, {"message_id", td_message_id(msg_id)}});
        const std::int64_t date = get_i64(m, "date");
        memo({chat_id, msg_id}).date = date;
        return date;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

void TdClient::send_chat_action(std::int64_t chat_id, bool uploading_document) {
    request({{"@type", "sendChatAction"},
             {"chat_id", chat_id},
             {"action", {{"@type", uploading_document ? "chatActionUploadingDocument" : "chatActionUploadingPhoto"},
                         {"progress", 0}}}});
}

void TdClient::answer_callback(const std::string& query_id, const std::string& text, bool alert) {
    request({{"@type", "answerCallbackQuery"},
             {"callback_query_id", query_id},
             {"text", text},
             {"show_alert", alert},
             {"url", ""},
             {"cache_time", 0}});
}

std::vector<bot::TgBotCommand> TdClient::get_commands() {
    const Value answer = request({{"@type", "getCommands"},
                                  {"scope", {{"@type", "botCommandScopeDefault"}}},
                                  {"language_code", ""}});
    std::vector<bot::TgBotCommand> out;
    if (const auto it = answer.find("commands"); it != answer.end() && it->is_array())
        for (const auto& item : *it)
            out.push_back({item.value("command", std::string()), item.value("description", std::string())});
    return out;
}

void TdClient::set_commands(const std::vector<bot::TgBotCommand>& commands) {
    Value list = Value::array();
    for (const auto& c : commands)
        list.push_back({{"@type", "botCommand"}, {"command", c.command}, {"description", c.description}});
    request({{"@type", "setCommands"},
             {"scope", {{"@type", "botCommandScopeDefault"}}},
             {"language_code", ""},
             {"commands", std::move(list)}});
}

// pingProxy with proxy_id 0 measures the direct connection (TDLib's stand-in for MTProto Ping).
double TdClient::ping() { return request({{"@type", "pingProxy"}, {"proxy_id", 0}}).value("seconds", 0.0); }

std::optional<std::string> TdClient::chat_username(std::int64_t chat_id) {
    const Value chat = request({{"@type", "getChat"}, {"chat_id", chat_id}});
    const Value& type = child(chat, "type");
    const std::string kind = type_of(type);
    if (kind == "chatTypeSupergroup") {
        return td_primary_username(
            request({{"@type", "getSupergroup"}, {"supergroup_id", get_i64(type, "supergroup_id")}}));
    }
    if (kind == "chatTypePrivate") {
        return td_primary_username(request({{"@type", "getUser"}, {"user_id", get_i64(type, "user_id")}}));
    }
    return std::nullopt;  // basic groups have no username
}

std::optional<std::string> TdClient::user_display_name(std::int64_t user_id) {
    const Value user = request({{"@type", "getUser"}, {"user_id", user_id}});
    const std::string full = get_str(user, "first_name") + " " + get_str(user, "last_name");
    if (const std::string name(trim(full)); !name.empty()) return name;
    if (auto username = td_primary_username(user)) return "@" + *username;
    return std::nullopt;
}

void TdClient::leave_chat(std::int64_t chat_id) { request({{"@type", "leaveChat"}, {"chat_id", chat_id}}); }

std::optional<ReplyInfo> TdClient::get_reply(std::int64_t chat_id, std::int32_t msg_id) {
    const Value m =
        request({{"@type", "getRepliedMessage"}, {"chat_id", chat_id}, {"message_id", td_message_id(msg_id)}});
    const IncomingMessage parsed = parse_td_message(m, users_);
    return ReplyInfo{parsed.ctx.sender_id, parsed.ctx.text, parsed.ctx.message_id};
}

std::optional<std::string> TdClient::message_text(std::int64_t chat_id, std::int32_t msg_id) {
    const Value m = request({{"@type", "getMessage"}, {"chat_id", chat_id}, {"message_id", td_message_id(msg_id)}});
    return parse_td_message(m, users_).ctx.text;
}

std::string TdClient::download(const IncomingDocument& document) {
    const Value file = request({{"@type", "downloadFile"},
                                {"file_id", std::stoll(document.file_id)},
                                {"priority", 1},
                                {"offset", 0},
                                {"limit", 0},
                                {"synchronous", true}});
    const std::string path = get_str(child(file, "local"), "path");
    std::ifstream in(path, std::ios::binary);
    if (path.empty() || !in) throw Error::transport("下载的文件不可读: " + path);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

FormattedText TdClient::parse_entities(std::string_view text, Value parse_mode) {
    const Value query{{"@type", "parseTextEntities"}, {"text", std::string(text)}, {"parse_mode", parse_mode}};
    const std::string q = query.dump();
    const char* raw = api_.execute(q.c_str());
    if (raw) {
        try {
            const Value answer = Value::parse(raw);
            if (type_of(answer) == "formattedText") return from_td_formatted_text(answer);
            log::debug("TDLib 无法解析格式，按纯文本发送: " + get_str(answer, "message"));
        } catch (const std::exception&) {
        }
    }
    return FormattedText{std::string(text), {}};
}

FormattedText TdClient::parse_html(std::string_view text) {
    return parse_entities(text, {{"@type", "textParseModeHTML"}});
}

FormattedText TdClient::parse_markdown(std::string_view text) {
    return parse_entities(text, {{"@type", "textParseModeMarkdown"}, {"version", 2}});
}

}  // namespace koipy::telegram
