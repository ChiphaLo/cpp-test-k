// Ported from bot/src/callbacks.rs tests, plus the hook runner and the HTTP call.
#include <gtest/gtest.h>

#include "koipy/bot/callbacks.hpp"
#include "koipy/bot/state.hpp"
#include "support/canned_server.hpp"

namespace bot = koipy::bot;
using koipy::Value;
using koipy::test::CannedServer;

namespace {

koipy::localization::LanguagePack test_lang() {
    auto lang = bot::builtin_language();
    return lang;
}

std::vector<std::uint8_t> bytes(std::string_view s) { return {s.begin(), s.end()}; }

struct OpsCall {
    std::string kind, text;
    std::int64_t chat_id = 0;
    std::int32_t reply_to = 0;
};

class HookOps final : public bot::TaskJobOps {
public:
    std::vector<OpsCall> calls;
    std::optional<std::int64_t> message_date(std::int64_t, std::int32_t) override { return 0; }
    void edit_message_text(std::int64_t chat, std::int32_t msg, const std::string& text, const bot::Keyboard*) override {
        calls.push_back({"edit", text, chat, msg});
    }
    void delete_message(std::int64_t chat, std::int32_t msg, bool) override { calls.push_back({"delete", "", chat, msg}); }
    void send_plain_text(std::int64_t chat, const std::string& text) override { calls.push_back({"send", text, chat, 0}); }
    void edit_photo(std::int64_t, std::int32_t, const std::vector<std::uint8_t>&, const std::string&,
                    const std::string&) override {}
    void send_reply_text(std::int64_t chat, const std::string& text, std::int32_t reply_to) override {
        calls.push_back({"reply", text, chat, reply_to});
    }
    void send_document_bytes(std::int64_t chat, const std::vector<std::uint8_t>& data, const std::string& name,
                             const std::string& caption) override {
        calls.push_back({"document:" + name, std::string(data.begin(), data.end()) + "|" + caption, chat, 0});
    }
};

struct Env {
    std::shared_ptr<koipy::config::KoiConfig> config = std::make_shared<koipy::config::KoiConfig>();
    std::shared_ptr<const koipy::localization::LanguagePack> lang =
        std::make_shared<koipy::localization::LanguagePack>(test_lang());
    HookOps ops;
    bot::TaskJobEnv env;
    Env() {
        env.config = config;
        env.lang = lang;
        env.hub = std::make_shared<bot::CronHub>();
        env.post = [this](bot::OpsTask task) { task(ops); };
    }
};

bot::TaskRequest sample_request() {
    bot::TaskRequest r;
    r.task.taskID = "t1";
    r.task.url = "https://a.b/sub";
    r.task.creator = 3;
    r.task.addons = Value::object();
    r.task.addons["topic_id"] = 9;
    r.runtime.output = "image";
    r.runtime.includeFilter = "HK";
    koipy::config::MiaoSpeedSlave slave;
    slave.id = "s1";
    slave.comment = "本地";
    r.slaves.push_back(slave);
    r.items.push_back({});
    r.proxies = {Value::object(), Value::object()};
    return r;
}

}  // namespace

// --- callbacks.rs tests ---

TEST(Callbacks, UrlMustBeHttpOrHttps) {
    EXPECT_EQ(bot::parse_hook_url("https://a.b/hook"), std::optional<std::string>("https://a.b/hook"));
    EXPECT_EQ(bot::parse_hook_url(" http://a.b/hook "), std::optional<std::string>("http://a.b/hook"));
    EXPECT_EQ(bot::parse_hook_url("ftp://a.b/hook"), std::nullopt);
    EXPECT_EQ(bot::parse_hook_url(""), std::nullopt);
}

TEST(Callbacks, JsonResponseBecomesPatch) {
    const auto out = bot::interpret_response(200, "application/json", std::nullopt, R"({"a":1})", "https://a.b/h",
                                             test_lang());
    EXPECT_TRUE(out.ok);
    ASSERT_TRUE(out.patch);
    EXPECT_EQ((*out.patch)["a"], Value(1));
}

TEST(Callbacks, EmptyOrBrokenJsonIsSuccessWithoutPatch) {
    for (std::string_view body : {"{}", "", "not json", "[1]"}) {
        const auto out = bot::interpret_response(200, "application/json", std::nullopt, body, "u", test_lang());
        EXPECT_TRUE(out.ok) << body;
        EXPECT_FALSE(out.patch) << body;
    }
}

TEST(Callbacks, NoContentIsSuccess) {
    const auto out = bot::interpret_response(204, "", std::nullopt, "", "https://a.b/h", test_lang());
    EXPECT_TRUE(out.ok);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(out.reply));
}

TEST(Callbacks, ErrorStatusBlocksWithText) {
    const auto out = bot::interpret_response(403, "text/plain", std::nullopt, "denied", "https://a.b/h", test_lang());
    EXPECT_FALSE(out.ok);
    const auto* text = std::get_if<bot::hook_reply::Text>(&out.reply);
    ASSERT_TRUE(text);
    EXPECT_NE(text->text.find("403"), std::string::npos) << text->text;
    EXPECT_NE(text->text.find("denied"), std::string::npos) << text->text;
}

TEST(Callbacks, TextPlainRepliesText) {
    const auto out = bot::interpret_response(200, "text/plain; charset=utf-8", std::nullopt, " hello ", "u", test_lang());
    EXPECT_TRUE(out.ok);
    EXPECT_EQ(out.reply, bot::HookReply(bot::hook_reply::Text{"hello"}));
    EXPECT_TRUE(std::holds_alternative<std::monostate>(
        bot::interpret_response(200, "text/plain", std::nullopt, "  ", "u", test_lang()).reply));
}

TEST(Callbacks, ImageAndBinaryRepliesCarryName) {
    auto out = bot::interpret_response(200, "image/png", std::string_view("attachment; filename=\"x.png\""),
                                       "\x89PNG", "https://a.b/img", test_lang());
    EXPECT_EQ(out.reply, bot::HookReply(bot::hook_reply::Image{bytes("\x89PNG"), "x.png"}));
    out = bot::interpret_response(200, "application/octet-stream", std::nullopt, "bin", "https://a.b/f.zip",
                                  test_lang());
    EXPECT_EQ(out.reply, bot::HookReply(bot::hook_reply::Document{bytes("bin"), "f.zip"}));
    out = bot::interpret_response(200, "application/zip", std::string_view("inline; filename='y.zip' "), "z",
                                  "https://a.b/", test_lang());
    EXPECT_EQ(out.reply, bot::HookReply(bot::hook_reply::Document{bytes("z"), "y.zip"}));
    out = bot::interpret_response(200, "application/zip", std::nullopt, "z", "https://a.b/", test_lang());
    EXPECT_EQ(out.reply, bot::HookReply(bot::hook_reply::Document{bytes("z"), "callback_file"}));
    // An empty body sends nothing.
    EXPECT_TRUE(std::holds_alternative<std::monostate>(
        bot::interpret_response(200, "image/png", std::nullopt, "", "u", test_lang()).reply));
}

TEST(Callbacks, PayloadHasMessageConfigAndKebabKeys) {
    bot::MessageContext ctx;
    ctx.chat_id = 1;
    ctx.message_id = 2;
    ctx.sender_id = 3;
    ctx.text = "/test";
    ctx.reply_to_message_id = 9;
    const koipy::config::KoiConfig config;
    const auto payload = bot::build_payload(ctx, config, nullptr, nullptr, nullptr);
    EXPECT_EQ(payload["message"]["id"], Value(2));
    EXPECT_EQ(payload["message"]["reply_to_message_id"], Value(9));
    EXPECT_EQ(payload["message"]["from_id"], Value(3));
    ASSERT_TRUE(payload["config"].is_object());
    EXPECT_TRUE(payload["config"].contains("log-level")) << payload["config"].dump().substr(0, 200);
    EXPECT_FALSE(payload.contains("slaveRequest"));
    EXPECT_FALSE(payload.contains("result"));
}

TEST(Callbacks, RequestJsonListsTheExposedFields) {
    const auto json = bot::request_json(sample_request());
    EXPECT_EQ(json["task"]["taskID"], Value("t1"));
    EXPECT_EQ(json["task"]["creator"], Value(3));
    EXPECT_EQ(json["task"]["messageID"], Value(nullptr));
    EXPECT_EQ(json["items"], Value::array({"BASE"}));
    EXPECT_EQ(json["slaves"][0]["id"], Value("s1"));
    EXPECT_EQ(json["slaves"][0]["type"], Value("miaospeed"));
    EXPECT_EQ(json["runtime"]["output"], Value("image"));
    EXPECT_EQ(json["runtime"]["includeFilter"], Value("HK"));
    EXPECT_EQ(json["nodes"], Value(2));
    EXPECT_EQ(json["command"], Value(nullptr));
}

TEST(Callbacks, RequestPatchOnlyTouchesRuntimeFields) {
    auto request = sample_request();
    bot::apply_request_patch(request, Value::parse(R"({"runtime":{"output":"json","sort":"订阅原序",
        "speedNodes":5,"speedThreads":2.5,"includeFilter":"JP","excludeFilter":"x","realtime":true},
        "task":{"taskID":"evil"}})"));
    EXPECT_EQ(request.runtime.output, std::optional<std::string>("json"));
    EXPECT_EQ(request.runtime.sort, std::optional<std::string>("订阅原序"));
    EXPECT_EQ(request.runtime.speedNodes, std::optional<std::int64_t>(5));
    EXPECT_EQ(request.runtime.speedThreads, std::nullopt);  // a float is not an i64
    EXPECT_EQ(request.runtime.includeFilter, "JP");
    EXPECT_EQ(request.runtime.excludeFilter, "x");
    EXPECT_FALSE(request.runtime.realtime);
    EXPECT_EQ(request.task.taskID, "t1");
    bot::apply_request_patch(request, Value::parse(R"({"runtime":"json"})"));
    EXPECT_EQ(request.runtime.output, std::optional<std::string>("json"));
}

TEST(Callbacks, ResultPatchMergesKeys) {
    bot::TaskResult result;
    result.data["a"] = 1;
    result.data["b"] = 2;
    bot::merge_result_patch(result, Value::parse(R"({"b":3,"c":4})"));
    EXPECT_EQ(result.data, Value::parse(R"({"a":1,"b":3,"c":4})"));
}

// --- HookRunner ---

TEST(HookRunner, AbsentWithoutUrls) {
    Env e;
    EXPECT_FALSE(bot::HookRunner::create(e.config, e.lang));
    e.config->callbacks.onResult = "  ";
    EXPECT_FALSE(bot::HookRunner::create(e.config, e.lang));
}

TEST(HookRunner, BlockedOnMessageRepliesAndStops) {
    Env e;
    e.config->callbacks.onMessage = "https://hook.example/msg";
    std::vector<std::string> posted;
    auto hooks = bot::HookRunner::create(e.config, e.lang, [&](const std::string& url, const Value&) {
        posted.push_back(url);
        return bot::HookOutcome::blocked(bot::hook_reply::Text{"不许测"});
    });
    ASSERT_TRUE(hooks);
    auto request = sample_request();
    EXPECT_FALSE(hooks->on_message(e.env, {}, request, -100, 50));
    EXPECT_TRUE(hooks->on_pre_send(e.env, {}, request, -100, 50)) << "未配置的钩子直接放行";
    EXPECT_EQ(posted, std::vector<std::string>{"https://hook.example/msg"});
    ASSERT_EQ(e.ops.calls.size(), 1u);
    EXPECT_EQ(e.ops.calls[0].kind, "reply");
    EXPECT_EQ(e.ops.calls[0].text, "不许测");
    EXPECT_EQ(e.ops.calls[0].reply_to, 50);
}

TEST(HookRunner, PreSendMovesAddonsAndAppliesThePatch) {
    Env e;
    e.config->callbacks.onPreSend = "https://hook.example/pre";
    Value seen;
    auto hooks = bot::HookRunner::create(e.config, e.lang, [&](const std::string&, const Value& payload) {
        seen = payload;
        return bot::HookOutcome{true, std::monostate{}, Value::parse(R"({"runtime":{"output":"json"}})")};
    });
    auto request = sample_request();
    EXPECT_TRUE(hooks->on_pre_send(e.env, {}, request, -100, 50));
    EXPECT_EQ(seen["addons"]["task"]["topic_id"], Value(9));
    EXPECT_EQ(seen["slaveRequest"]["task"]["addons"], Value::object()) << "addons 先被清空再发送";
    EXPECT_TRUE(request.task.addons.empty());
    EXPECT_EQ(request.runtime.output, std::optional<std::string>("json"));
    EXPECT_TRUE(e.ops.calls.empty());
}

TEST(HookRunner, ResultPatchAndRepliesGoOut) {
    Env e;
    e.config->callbacks.onResult = "https://hook.example/res";
    Value seen;
    int round = 0;
    auto hooks = bot::HookRunner::create(e.config, e.lang, [&](const std::string&, const Value& payload) {
        seen = payload;
        ++round;
        if (round == 1) return bot::HookOutcome{true, std::monostate{}, Value::parse(R"({"extra":true})")};
        if (round == 2) return bot::HookOutcome{true, bot::hook_reply::Image{bytes("png"), "a.png"}, std::nullopt};
        return bot::HookOutcome{true, bot::hook_reply::Document{bytes("doc"), "a.zip"}, std::nullopt};
    });
    const auto request = sample_request();
    bot::TaskResult result;
    result.data["节点名称"] = Value::array({"HK"});
    EXPECT_TRUE(hooks->on_result(e.env, {}, request, result, -100, 50));
    EXPECT_EQ(seen["result"]["节点名称"], Value::array({"HK"}));
    EXPECT_EQ(seen["addons"]["task"]["topic_id"], Value(9));
    EXPECT_EQ(result.data["extra"], Value(true));

    EXPECT_TRUE(hooks->on_result(e.env, {}, request, result, -100, 50));
    auto item = e.env.hub->image_queue->pop();
    ASSERT_TRUE(item);
    EXPECT_EQ(item->caption, "callback result");
    EXPECT_EQ(item->image_name, std::optional<std::string>("a.png"));
    EXPECT_EQ(item->reply_to_msg_id, 50);
    EXPECT_EQ(item->priority, bot::ImageSendPriority::High);

    EXPECT_TRUE(hooks->on_result(e.env, {}, request, result, -100, 50));
    ASSERT_EQ(e.ops.calls.size(), 1u);
    EXPECT_EQ(e.ops.calls[0].kind, "document:a.zip");
    EXPECT_EQ(e.ops.calls[0].text, "doc|callback result");
}

// --- post_callback over HTTP ---

TEST(PostCallback, SendsJsonAndReadsThePatch) {
    CannedServer server(CannedServer::response("200 OK", "application/json", R"({"ok":1})"), 1);
    koipy::config::KoiConfig config;
    config.network.userAgent = " koipy-hook-test ";
    const auto out = bot::post_callback(config, server.url("/hook"), Value::parse(R"({"x":"值"})"), test_lang());
    EXPECT_TRUE(out.ok);
    ASSERT_TRUE(out.patch);
    EXPECT_EQ((*out.patch)["ok"], Value(1));
    const auto requests = server.requests();
    ASSERT_EQ(requests.size(), 1u);
    EXPECT_TRUE(requests[0].starts_with("POST /hook ")) << requests[0];
    EXPECT_NE(requests[0].find("Content-Type: application/json"), std::string::npos) << requests[0];
    EXPECT_NE(requests[0].find("User-Agent: koipy-hook-test\r\n"), std::string::npos) << requests[0];
    EXPECT_TRUE(requests[0].ends_with(R"({"x":"值"})")) << requests[0];
}

TEST(PostCallback, ErrorStatusAndAttachmentName) {
    {
        CannedServer server(CannedServer::response("403 Forbidden", "text/plain", "nope"), 1);
        const auto out = bot::post_callback({}, server.url("/hook"), Value::object(), test_lang());
        EXPECT_FALSE(out.ok);
        const auto* text = std::get_if<bot::hook_reply::Text>(&out.reply);
        ASSERT_TRUE(text);
        EXPECT_NE(text->text.find("403"), std::string::npos);
        EXPECT_NE(text->text.find("nope"), std::string::npos);
    }
    {
        CannedServer server(
            CannedServer::response("200 OK", "image/jpeg", "jpg", "Content-Disposition: attachment; filename=r.jpg\r\n"),
            1);
        const auto out = bot::post_callback({}, server.url("/img"), Value::object(), test_lang());
        EXPECT_EQ(out.reply, bot::HookReply(bot::hook_reply::Image{bytes("jpg"), "r.jpg"}));
    }
}

TEST(PostCallback, BadUrlAndUnreachableHostBlock) {
    auto out = bot::post_callback({}, "ftp://a.b/hook", Value::object(), test_lang());
    EXPECT_FALSE(out.ok);
    ASSERT_TRUE(std::holds_alternative<bot::hook_reply::Text>(out.reply));
    out = bot::post_callback({}, "http://127.0.0.1:1/hook", Value::object(), test_lang());
    EXPECT_FALSE(out.ok);
    const auto* text = std::get_if<bot::hook_reply::Text>(&out.reply);
    ASSERT_TRUE(text);
    EXPECT_NE(text->text.find("`"), std::string::npos) << text->text;
}
