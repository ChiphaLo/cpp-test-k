// Tests for the TDLib JSON transport against a scripted stand-in for libtdjson.
#include <gtest/gtest.h>

#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <unistd.h>

#include "koipy/bot/command.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/error.hpp"
#include "koipy/strutil.hpp"
#include "koipy/telegram/runner.hpp"
#include "koipy/telegram/tdlib.hpp"

namespace bot = koipy::bot;
namespace tg = koipy::telegram;
namespace fs = std::filesystem;
using koipy::Value;

namespace {

// Answers td_send requests the way TDLib does: a response tagged with the
// request's @extra, plus the updates TDLib would emit.
struct FakeTd {
    std::vector<Value> sent;
    std::deque<std::string> outbox;
    std::string last_received, last_executed;
    std::string bad_token = "bad";
    std::int64_t next_temp = 1;
    std::int32_t next_server = 7;
    std::string download_path;
    // Late delivery: the answer to the next request, or the next send result, is
    // held back and only delivered when a later request comes in.
    bool hold_next_answer = false;
    bool hold_send_results = false;
    std::deque<std::string> held;
    bool holding = false;

    void push(Value v) {
        v["@client_id"] = 1;
        (holding ? held : outbox).push_back(v.dump());
    }
    void answer(const Value& q, Value v) {
        if (q.contains("@extra")) v["@extra"] = q.at("@extra");
        push(std::move(v));
    }
    void ok(const Value& q) { answer(q, {{"@type", "ok"}}); }
    void auth(const std::string& state) {
        push({{"@type", "updateAuthorizationState"}, {"authorization_state", {{"@type", state}}}});
    }

    void on_send(const Value& q) {
        sent.push_back(q);
        outbox.insert(outbox.end(), held.begin(), held.end());
        held.clear();
        const bool hold_answer = hold_next_answer;
        hold_next_answer = false;
        holding = hold_answer;
        on_request(q);
        holding = false;
    }

    void on_request(const Value& q) {
        const std::string t = q.at("@type");
        if (t == "getAuthorizationState") {
            auth("authorizationStateWaitTdlibParameters");
            ok(q);
        } else if (t == "setTdlibParameters") {
            ok(q);
            auth("authorizationStateWaitPhoneNumber");
        } else if (t == "checkAuthenticationBotToken") {
            if (q.at("token") == bad_token) {
                answer(q, {{"@type", "error"}, {"code", 401}, {"message", "ACCESS_TOKEN_INVALID"}});
            } else {
                ok(q);
                auth("authorizationStateReady");
            }
        } else if (t == "getMe") {
            answer(q, {{"@type", "user"},
                       {"id", 777},
                       {"first_name", "Koi"},
                       {"last_name", ""},
                       {"usernames",
                        {{"@type", "usernames"},
                         {"active_usernames", {"KoiBot", "koi_alias"}},
                         {"editable_username", "KoiBot"}}}});
        } else if (t == "sendMessage") {
            const std::int64_t temp = next_temp++;
            const std::int64_t chat = q.at("chat_id");
            answer(q, {{"@type", "message"},
                       {"id", temp},
                       {"chat_id", chat},
                       {"date", 0},
                       {"sending_state", {{"@type", "messageSendingStatePending"}}}});
            holding = holding || hold_send_results;
            if (chat == 666) {
                push({{"@type", "updateMessageSendFailed"},
                      {"old_message_id", temp},
                      {"error", {{"@type", "error"}, {"code", 403}, {"message", "bot was blocked by the user"}}},
                      {"message", {{"@type", "message"}, {"id", temp}, {"chat_id", chat}}}});
            } else {
                push({{"@type", "updateMessageSendSucceeded"},
                      {"old_message_id", temp},
                      {"message",
                       {{"@type", "message"},
                        {"id", static_cast<std::int64_t>(next_server++) << 20},
                        {"chat_id", chat},
                        {"date", 1234}}}});
            }
        } else if (t == "getMessage") {
            if (q.at("message_id") == (static_cast<std::int64_t>(50) << 20)) {
                answer(q, {{"@type", "message"}, {"id", q.at("message_id")}, {"chat_id", q.at("chat_id")}, {"date", 99}});
            } else {
                answer(q, {{"@type", "error"}, {"code", 404}, {"message", "Not Found"}});
            }
        } else if (t == "getRepliedMessage") {
            answer(q, {{"@type", "message"},
                       {"id", static_cast<std::int64_t>(4) << 20},
                       {"chat_id", q.at("chat_id")},
                       {"sender_id", {{"@type", "messageSenderUser"}, {"user_id", 777}}},
                       {"content", {{"@type", "messageText"}, {"text", {{"@type", "formattedText"}, {"text", "quoted"}}}}}});
        } else if (t == "answerGuestQuery") {
            answer(q, {{"@type", "inlineMessageId"}, {"id", "IMID-" + std::to_string(q.at("guest_query_id").get<std::int64_t>())}});
        } else if (t == "downloadFile") {
            answer(q, {{"@type", "file"}, {"local", {{"@type", "localFile"}, {"path", download_path}}}});
        } else if (t == "close") {
            ok(q);
            auth("authorizationStateClosed");
        } else {
            ok(q);
        }
    }

    tg::TdJsonApi api() {
        return tg::TdJsonApi{
            [] { return 1; },
            [this](int, const char* json) { on_send(Value::parse(json)); },
            [this](double) -> const char* {
                if (outbox.empty()) return nullptr;
                last_received = outbox.front();
                outbox.pop_front();
                return last_received.c_str();
            },
            [this](const char* json) -> const char* {
                const Value q = Value::parse(json);
                if (q.at("@type") == "parseTextEntities") {
                    const std::string text = q.at("text");
                    if (text == "<b>x</b>") {
                        last_executed = R"({"@type":"formattedText","text":"x","entities":[{"@type":"textEntity","offset":0,"length":1,"type":{"@type":"textEntityTypeBold"}},{"@type":"textEntity","offset":0,"length":1,"type":{"@type":"textEntityTypeHashtag"}}]})";
                    } else {
                        last_executed = R"({"@type":"error","code":400,"message":"Can't parse entities"})";
                    }
                } else {
                    last_executed = R"({"@type":"ok"})";
                }
                return last_executed.c_str();
            }};
    }

    std::vector<Value> of(const std::string& type) const {
        std::vector<Value> out;
        for (const auto& q : sent) {
            if (q.at("@type") == type) out.push_back(q);
        }
        return out;
    }
};

std::string temp_dir() {
    const fs::path p = fs::temp_directory_path() / ("koipy_td_test_" + std::to_string(::getpid()));
    fs::create_directories(p);
    return p.string();
}

tg::TdOptions options(std::string token = "123:abc") {
    tg::TdOptions o;
    o.credentials = koipy::config::BotCredentials{42, "hash", std::move(token)};
    o.database_dir = temp_dir();
    o.request_timeout = std::chrono::milliseconds(2000);
    return o;
}

// options() with a clock the test moves by hand.
tg::TdOptions options_at(const std::shared_ptr<std::int64_t>& clock) {
    tg::TdOptions o = options();
    o.now = [clock] { return *clock; };
    return o;
}

Value new_message(std::int64_t chat, std::int32_t server_id, std::string text, std::int64_t sender = 42) {
    return {{"@type", "updateNewMessage"},
            {"message",
             {{"@type", "message"},
              {"id", static_cast<std::int64_t>(server_id) << 20},
              {"chat_id", chat},
              {"sender_id", {{"@type", "messageSenderUser"}, {"user_id", sender}}},
              {"is_outgoing", false},
              {"date", 1000},
              {"content", {{"@type", "messageText"}, {"text", {{"@type", "formattedText"}, {"text", text}}}}}}}};
}

}  // namespace

TEST(TdLib, IdsAndChatKinds) {
    EXPECT_EQ(tg::td_message_id(5), 5LL << 20);
    EXPECT_EQ(tg::server_message_id(5LL << 20), 5);
    EXPECT_EQ(tg::chat_kind_of(42), bot::ChatKind::Private);
    EXPECT_EQ(tg::chat_kind_of(-4242), bot::ChatKind::Group);
    EXPECT_EQ(tg::chat_kind_of(-1001234567890), bot::ChatKind::Channel);
    EXPECT_EQ(tg::bare_peer_id(-1001234567890), 1234567890);
    EXPECT_EQ(tg::bare_peer_id(-4242), 4242);
}

TEST(TdLib, ProxyRequests) {
    auto socks = tg::td_add_proxy_request("socks5://u%40x:p@127.0.0.1:7890");
    ASSERT_TRUE(socks);
    EXPECT_EQ((*socks)["server"], "127.0.0.1");
    EXPECT_EQ((*socks)["port"], 7890);
    EXPECT_EQ((*socks)["type"]["@type"], "proxyTypeSocks5");
    EXPECT_EQ((*socks)["type"]["username"], "u@x");
    EXPECT_EQ((*socks)["type"]["password"], "p");

    auto http = tg::td_add_proxy_request(" http://[::1]:8080/ ");
    ASSERT_TRUE(http);
    EXPECT_EQ((*http)["server"], "::1");
    EXPECT_EQ((*http)["port"], 8080);
    EXPECT_EQ((*http)["type"]["@type"], "proxyTypeHttp");
    EXPECT_EQ((*tg::td_add_proxy_request("https://proxy.example"))["port"], 443);

    EXPECT_FALSE(tg::td_add_proxy_request("mtproto://x:1"));
    EXPECT_FALSE(tg::td_add_proxy_request("127.0.0.1:1080"));
}

TEST(TdLib, FormattedTextRoundTrip) {
    using K = koipy::localization::EntityKind;
    tg::FormattedText text{"hello world", {}};
    K pre = K::simple(K::Type::Pre);
    pre.language = "cpp";
    K link = K::simple(K::Type::TextUrl);
    link.url = "https://example.com";
    K quote = K::simple(K::Type::Blockquote);
    quote.collapsed = true;
    text.entities = {{K::simple(K::Type::Bold), 0, 5}, {pre, 6, 5}, {link, 0, 11}, {quote, 0, 11},
                     {K::simple(K::Type::Strike), 1, 2}};
    const Value td = tg::to_td_formatted_text(text);
    EXPECT_EQ(td["entities"][1]["type"]["@type"], "textEntityTypePreCode");
    EXPECT_EQ(td["entities"][3]["type"]["@type"], "textEntityTypeExpandableBlockQuote");
    EXPECT_EQ(tg::from_td_formatted_text(td), text);
}

TEST(TdLib, InlineKeyboardEncodesCallbackData) {
    bot::Keyboard kb{{bot::InlineButton{"关闭", "/api/close", std::nullopt},
                      bot::InlineButton{"site", "", std::string("https://example.com")}}};
    const Value td = tg::to_td_inline_keyboard(kb);
    EXPECT_EQ(td["rows"][0][0]["type"]["data"], koipy::base64_encode("/api/close"));
    EXPECT_EQ(td["rows"][0][1]["type"]["@type"], "inlineKeyboardButtonTypeUrl");
}

TEST(TdLib, AuthorizeSendsParametersProxyAndToken) {
    FakeTd td;
    auto o = options();
    o.proxy = "socks5://127.0.0.1:1080";
    o.ipv6 = true;
    tg::TdClient client(td.api(), o);
    client.authorize();
    EXPECT_EQ(client.authorization_state(), "authorizationStateReady");
    auto params = td.of("setTdlibParameters");
    ASSERT_EQ(params.size(), 1u);
    EXPECT_EQ(params[0]["api_id"], 42);
    EXPECT_EQ(params[0]["api_hash"], "hash");
    EXPECT_EQ(params[0]["database_directory"], o.database_dir);
    ASSERT_EQ(td.of("addProxy").size(), 1u);
    EXPECT_EQ(td.of("addProxy")[0]["port"], 1080);
    ASSERT_EQ(td.of("setOption").size(), 1u);
    EXPECT_EQ(td.of("checkAuthenticationBotToken")[0]["token"], "123:abc");

    const tg::BotIdentity me = client.me();
    EXPECT_EQ(me.id, 777);
    EXPECT_EQ(me.username, "KoiBot");
    EXPECT_EQ(me.active_usernames, (std::vector<std::string>{"KoiBot", "koi_alias"}));
    EXPECT_EQ(me.full_name, "Koi");
}

TEST(TdLib, AuthorizeReportsBadToken) {
    FakeTd td;
    tg::TdClient client(td.api(), options("bad"));
    try {
        client.authorize();
        FAIL() << "expected an error";
    } catch (const koipy::Error& e) {
        EXPECT_NE(std::string(e.what()).find("ACCESS_TOKEN_INVALID"), std::string::npos) << e.what();
    }
}

TEST(TdLib, SendTextWaitsForTheServerMessageId) {
    FakeTd td;
    tg::TdClient client(td.api(), options());
    client.authorize();
    using K = koipy::localization::EntityKind;
    bot::Keyboard kb{{bot::InlineButton{"ok", "/api/close", std::nullopt}}};
    const tg::SentMessage sent =
        client.send_text(42, 5, tg::FormattedText{"hi", {{K::simple(K::Type::Bold), 0, 2}}}, &kb);
    EXPECT_EQ(sent, (tg::SentMessage{42, 7}));
    const Value q = td.of("sendMessage")[0];
    EXPECT_EQ(q["reply_to"]["message_id"], 5LL << 20);
    EXPECT_EQ(q["input_message_content"]["link_preview_options"]["is_disabled"], true);
    EXPECT_EQ(q["input_message_content"]["text"]["entities"][0]["type"]["@type"], "textEntityTypeBold");
    EXPECT_EQ(q["reply_markup"]["@type"], "replyMarkupInlineKeyboard");
    // The date comes from the sent message, with no extra request.
    EXPECT_EQ(client.message_date(42, 7), 1234);
    EXPECT_TRUE(td.of("getMessage").empty());
    EXPECT_EQ(client.message_date(42, 50), 99);
    EXPECT_EQ(client.message_date(42, 51), std::nullopt);
}

TEST(TdLib, SendFailureThrows) {
    FakeTd td;
    tg::TdClient client(td.api(), options());
    client.authorize();
    EXPECT_THROW(client.send_text(666, std::nullopt, tg::FormattedText{"hi", {}}, nullptr), koipy::Error);
}

TEST(TdLib, EditDeleteAndOtherCalls) {
    FakeTd td;
    tg::TdClient client(td.api(), options());
    client.authorize();
    client.edit_text(42, 9, tg::FormattedText{"new", {}}, nullptr);
    client.delete_message(42, 9, true);
    client.answer_callback("12345", "done", true);
    client.leave_chat(-100123);
    client.send_chat_action(42, true);
    EXPECT_EQ(td.of("editMessageText")[0]["message_id"], 9LL << 20);
    EXPECT_TRUE(td.of("editMessageText")[0]["reply_markup"].is_null());
    EXPECT_EQ(td.of("deleteMessages")[0]["message_ids"][0], 9LL << 20);
    EXPECT_EQ(td.of("deleteMessages")[0]["revoke"], true);
    EXPECT_EQ(td.of("answerCallbackQuery")[0]["callback_query_id"], "12345");
    EXPECT_EQ(td.of("answerCallbackQuery")[0]["show_alert"], true);
    EXPECT_EQ(td.of("leaveChat")[0]["chat_id"], -100123);
    EXPECT_EQ(td.of("sendChatAction")[0]["action"]["@type"], "chatActionUploadingDocument");

    auto reply = client.get_reply(42, 5);
    ASSERT_TRUE(reply);
    EXPECT_EQ(reply->sender_id, 777);
    EXPECT_EQ(reply->text, "quoted");
}

TEST(TdLib, UpdatesBecomeMessagesAndCallbacks) {
    FakeTd td;
    tg::TdClient client(td.api(), options());
    client.authorize();
    td.push({{"@type", "updateUser"},
             {"user", {{"@type", "user"}, {"id", 42}, {"usernames", {{"active_usernames", {"alice"}}, {"editable_username", ""}}}}}});
    Value m = new_message(-1001234567890, 11, "/start@KoiBot");
    m["message"]["reply_to"] = {{"@type", "messageReplyToMessage"}, {"chat_id", -1001234567890}, {"message_id", 10LL << 20}};
    m["message"]["is_topic_message"] = true;
    m["message"]["message_thread_id"] = 3LL << 20;
    td.push(m);
    Value outgoing = new_message(42, 12, "mine");
    outgoing["message"]["is_outgoing"] = true;
    td.push(outgoing);
    td.push(Value::parse(R"({"@type":"updateNewMessage","message":{"@type":"message","id":13631488,"chat_id":42,
        "sender_id":{"@type":"messageSenderUser","user_id":42},
        "content":{"@type":"messageDocument",
          "document":{"file_name":"config.yaml","document":{"id":31,"size":120}},
          "caption":{"@type":"formattedText","text":"#koipy_config_update"}}}})"));
    td.push({{"@type", "updateNewCallbackQuery"},
             {"id", "9876543210123"},
             {"sender_user_id", 42},
             {"chat_id", 42},
             {"message_id", 14LL << 20},
             {"payload", {{"@type", "callbackQueryPayloadData"}, {"data", koipy::base64_encode("/api/close")}}}});

    std::vector<tg::Update> got;
    for (int i = 0; i < 10; ++i) {
        if (auto u = client.poll(std::chrono::milliseconds(1))) got.push_back(*u);
    }
    ASSERT_EQ(got.size(), 3u);
    const auto& first = std::get<tg::IncomingMessage>(got[0]);
    EXPECT_EQ(first.ctx.chat_kind, bot::ChatKind::Channel);
    EXPECT_EQ(first.ctx.message_id, 11);
    EXPECT_EQ(first.ctx.sender_id, 42);
    EXPECT_EQ(first.ctx.sender_username, "alice");
    EXPECT_EQ(first.ctx.reply_to_message_id, 10);
    EXPECT_EQ(first.topic_id, 3);
    const auto& doc = std::get<tg::IncomingMessage>(got[1]);
    EXPECT_EQ(doc.ctx.text, "#koipy_config_update");
    ASSERT_TRUE(doc.document);
    EXPECT_EQ(doc.document->file_id, "31");
    EXPECT_EQ(doc.document->name, "config.yaml");
    EXPECT_EQ(doc.document->size, 120);
    const auto& cb = std::get<tg::CallbackQuery>(got[2]);
    EXPECT_EQ(cb.query_id, "9876543210123");
    EXPECT_EQ(cb.data, "/api/close");
    EXPECT_EQ(cb.message_id, 14);
    EXPECT_EQ(cb.sender_username, "alice");
}

TEST(TdLib, ParseHtmlUsesTdExecuteAndFallsBack) {
    FakeTd td;
    tg::TdClient client(td.api(), options());
    const tg::FormattedText bold = client.parse_html("<b>x</b>");
    EXPECT_EQ(bold.text, "x");
    ASSERT_EQ(bold.entities.size(), 1u);  // the hashtag entity is left to Telegram
    const tg::FormattedText broken = client.parse_html("<b>x");
    EXPECT_EQ(broken.text, "<b>x");
    EXPECT_TRUE(broken.entities.empty());
}

TEST(TdLib, SendFileFromMemoryUsesATemporaryFile) {
    FakeTd td;
    auto o = options();
    tg::TdClient client(td.api(), o);
    client.authorize();
    const tg::SentMessage sent = client.send_file(42, std::nullopt, std::nullopt, "log text", "koipy.log",
                                                  tg::FormattedText{"cap", {}}, true);
    EXPECT_EQ(sent.message_id, 7);
    const Value q = td.of("sendMessage")[0];
    EXPECT_EQ(q["input_message_content"]["@type"], "inputMessageDocument");
    EXPECT_EQ(q["input_message_content"]["caption"]["text"], "cap");
    const std::string path = q["input_message_content"]["document"]["path"];
    EXPECT_NE(path.find("koipy.log"), std::string::npos);
    EXPECT_FALSE(fs::exists(path));  // removed once Telegram has it
}

TEST(TdLib, EditPhotoTurnsLaterTextEditsIntoCaptionEdits) {
    FakeTd td;
    tg::TdClient client(td.api(), options());
    client.authorize();
    client.edit_text(42, 9, tg::FormattedText{"before", {}}, nullptr);
    client.edit_photo(42, 9, std::string("\x89PNG", 4), "koipy-realtime.png", tg::FormattedText{"50%", {}});
    const Value q = td.of("editMessageMedia")[0];
    EXPECT_EQ(q["message_id"], 9LL << 20);
    EXPECT_TRUE(q["reply_markup"].is_null());
    EXPECT_EQ(q["input_message_content"]["@type"], "inputMessagePhoto");
    EXPECT_EQ(q["input_message_content"]["caption"]["text"], "50%");
    const std::string path = q["input_message_content"]["photo"]["path"];
    EXPECT_NE(path.find("koipy-realtime.png"), std::string::npos);
    EXPECT_FALSE(fs::exists(path));

    bot::Keyboard kb{{bot::InlineButton{"stop", "/api/stop", std::nullopt}}};
    client.edit_text(42, 9, tg::FormattedText{"60%", {}}, &kb);
    client.edit_text(42, 10, tg::FormattedText{"other", {}}, nullptr);
    ASSERT_EQ(td.of("editMessageCaption").size(), 1u);
    EXPECT_EQ(td.of("editMessageCaption")[0]["caption"]["text"], "60%");
    EXPECT_EQ(td.of("editMessageCaption")[0]["reply_markup"]["@type"], "replyMarkupInlineKeyboard");
    EXPECT_EQ(td.of("editMessageText").size(), 2u);

    // A deleted message forgets that it held a photo.
    client.delete_message(42, 9, true);
    client.edit_text(42, 9, tg::FormattedText{"again", {}}, nullptr);
    EXPECT_EQ(td.of("editMessageText").size(), 3u);
}

TEST(TdLib, RememberedMessagesAreForgottenAfterTwoIdleDays) {
    FakeTd td;
    auto clock = std::make_shared<std::int64_t>(1'000'000);
    tg::TdClient client(td.api(), options_at(clock));
    client.authorize();
    const tg::FormattedText text{"hi", {}};
    for (int i = 0; i < 3000; ++i) client.send_text(42, std::nullopt, text, nullptr);
    client.edit_photo(42, 7, std::string("\x89PNG", 4), "a.png", text);
    // Still fresh: nothing is swept, and lookups need no request.
    EXPECT_EQ(client.remembered_messages(), 3000u);
    EXPECT_EQ(client.message_date(42, 8), 1234);
    EXPECT_TRUE(td.of("getMessage").empty());

    // A live image keeps its photo flag while it is edited.
    *clock += tg::TdClient::kMessageMemoSeconds - 10;
    client.edit_text(42, 7, text, nullptr);
    *clock += 20;
    client.send_text(42, std::nullopt, text, nullptr);  // the hourly sweep runs here
    EXPECT_EQ(client.remembered_messages(), 2u);  // message 7 and the new one
    client.edit_text(42, 7, text, nullptr);
    EXPECT_EQ(td.of("editMessageCaption").size(), 2u);

    // A forgotten date is asked for again.
    EXPECT_EQ(client.message_date(42, 50), 99);
    EXPECT_EQ(td.of("getMessage").size(), 1u);
}

TEST(TdLib, LateAnswersOfTimedOutRequestsAreDropped) {
    FakeTd td;
    auto o = options();
    o.request_timeout = std::chrono::milliseconds(200);  // held answers time out; prompt ones do not
    tg::TdClient client(td.api(), o);
    client.authorize();
    const tg::FormattedText text{"hi", {}};
    for (int i = 0; i < 5; ++i) {
        td.hold_next_answer = true;
        EXPECT_THROW(client.edit_text(42, 9, text, nullptr), koipy::Error);
    }
    // A timed-out sendMessage: its late answer and its send result both arrive later.
    td.hold_next_answer = true;
    EXPECT_THROW(client.send_text(42, std::nullopt, text, nullptr), koipy::Error);
    // A sendMessage whose send result is late.
    td.hold_send_results = true;
    EXPECT_THROW(client.send_text(42, std::nullopt, text, nullptr), koipy::Error);
    td.hold_send_results = false;
    // Delivers everything held back; none of it has a caller any more.
    client.edit_text(42, 9, text, nullptr);
    EXPECT_EQ(client.unclaimed_answers(), 0u);
    EXPECT_EQ(client.send_text(42, std::nullopt, text, nullptr).chat_id, 42);
    EXPECT_EQ(client.unclaimed_answers(), 0u);
}

TEST(TdLib, DownloadReadsTheLocalFile) {
    FakeTd td;
    auto o = options();
    td.download_path = o.database_dir + "/dl.yaml";
    std::ofstream(td.download_path) << "admin: [1]\n";
    tg::TdClient client(td.api(), o);
    client.authorize();
    EXPECT_EQ(client.download(tg::IncomingDocument{"31", std::nullopt, std::nullopt}), "admin: [1]\n");
    EXPECT_EQ(td.of("downloadFile")[0]["file_id"], 31);
}

TEST(TdLib, LoadReportsAMissingLibrary) {
    EXPECT_THROW(tg::TdJsonApi::load("/nonexistent/libtdjson.so"), koipy::Error);
}

TEST(TdLib, RunnerOverTdClientRepliesToCommands) {
    FakeTd td;
    tg::TdClient client(td.api(), options());
    client.authorize();
    koipy::config::KoiConfig config;
    config.admin = {Value(42)};
    bot::AppState state(std::move(config), bot::builtin_language());
    bot::PermissiveGate gate;
    bot::SystemClock clock;
    tg::BotRunner runner(client, state, bot::Registry::with_all(), gate, clock);
    runner.start();
    EXPECT_EQ(state.bot_id(), 777);

    td.push(new_message(42, 20, "/version"));
    auto update = client.poll(std::chrono::milliseconds(1));
    ASSERT_TRUE(update);
    EXPECT_FALSE(runner.handle_update(*update));
    auto sends = td.of("sendMessage");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_EQ(sends[0]["chat_id"], 42);
    EXPECT_EQ(sends[0]["reply_to"]["message_id"], 20LL << 20);
    const std::string text = sends[0]["input_message_content"]["text"]["text"];
    EXPECT_NE(text.find("3.0.0"), std::string::npos);
}

TEST(TdLib, GuestQueriesAndInlineButtons) {
    FakeTd td;
    tg::TdClient client(td.api(), options());
    client.authorize();
    Value guest = Value::parse(R"({"@type":"updateNewGuestQuery","id":88})");
    guest["message"] = new_message(-100777, 21, "@KoiBot /test")["message"];
    guest["message"]["reply_to"] = {{"@type", "messageReplyToMessage"}, {"chat_id", -100777}, {"message_id", 20LL << 20}};
    guest["reference_messages"] = Value::array({new_message(-100777, 20, "https://a.b/sub")["message"]});
    td.push(guest);
    td.push({{"@type", "updateNewInlineCallbackQuery"},
             {"id", "5555"},
             {"sender_user_id", 42},
             {"inline_message_id", "IMID-88"},
             {"chat_instance", "1"},
             {"payload", {{"@type", "callbackQueryPayloadData"}, {"data", koipy::base64_encode("/api/g/ok")}}}});

    std::vector<tg::Update> got;
    for (int i = 0; i < 10; ++i) {
        if (auto u = client.poll(std::chrono::milliseconds(1))) got.push_back(*u);
    }
    ASSERT_EQ(got.size(), 2u);
    const auto& query = std::get<tg::GuestQuery>(got[0]);
    EXPECT_EQ(query.query_id, 88);
    EXPECT_EQ(query.message.ctx.text, "@KoiBot /test");
    EXPECT_EQ(query.message.ctx.reply_to_message_id, 20);
    ASSERT_EQ(query.references.size(), 1u);
    EXPECT_EQ(query.references[0].ctx.message_id, 20);
    EXPECT_EQ(query.references[0].ctx.text, "https://a.b/sub");
    const auto& press = std::get<tg::CallbackQuery>(got[1]);
    EXPECT_EQ(press.query_id, "5555");
    EXPECT_EQ(press.data, "/api/g/ok");
    EXPECT_EQ(press.inline_message_id, "IMID-88");
    EXPECT_EQ(press.chat_id, 0);
    EXPECT_EQ(press.message_id, 0);

    bot::Keyboard keyboard{{bot::InlineButton::localized("OK", "/api/g/ok")}};
    EXPECT_EQ(client.answer_guest_query(88, "测试", tg::FormattedText{"pick", {}}, &keyboard), "IMID-88");
    const auto answered = td.of("answerGuestQuery").at(0);
    EXPECT_EQ(answered["guest_query_id"], 88);
    EXPECT_EQ(answered["result"]["@type"], "inputInlineQueryResultArticle");
    EXPECT_EQ(answered["result"]["title"], "测试");
    EXPECT_EQ(answered["result"]["input_message_content"]["text"]["text"], "pick");
    EXPECT_EQ(answered["result"]["reply_markup"]["@type"], "replyMarkupInlineKeyboard");

    client.edit_inline_text("IMID-88", tg::FormattedText{"done", {}}, nullptr);
    const auto edited = td.of("editInlineMessageText").at(0);
    EXPECT_EQ(edited["inline_message_id"], "IMID-88");
    EXPECT_TRUE(edited["reply_markup"].is_null());
    EXPECT_EQ(edited["input_message_content"]["text"]["text"], "done");

    client.edit_inline_media("IMID-88", "PNGDATA", "koipy-result.png", tg::FormattedText{"cap", {}}, false);
    const auto media = td.of("editInlineMessageMedia").at(0);
    EXPECT_EQ(media["inline_message_id"], "IMID-88");
    EXPECT_EQ(media["input_message_content"]["@type"], "inputMessagePhoto");
    EXPECT_EQ(media["input_message_content"]["caption"]["text"], "cap");
}
