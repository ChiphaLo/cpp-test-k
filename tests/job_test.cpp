// Ports of bot/src/miaospeed/job.rs tests.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/job.hpp"
#include "koipy/bot/state.hpp"
#include "support/canned_server.hpp"

using namespace koipy;
using namespace koipy::bot;

namespace {

constexpr const char* kClashSub =
    "proxies:\n  - name: HK-01\n    type: ss\n    server: 1.2.3.4\n    port: 8388\n    cipher: aes-256-gcm\n"
    "    password: pw\n";

}  // namespace

TEST(Job, TextFallbackKeepsTaskMessages) {
    EXPECT_TRUE(should_delete_task_messages(PublishOutcome::MediaQueued));
    EXPECT_FALSE(should_delete_task_messages(PublishOutcome::TextFallback));
}

TEST(Job, BackendErrorSkipsImageRendering) {
    TaskResult result;
    result.data["error"] = "后端连接失败";
    EXPECT_EQ(pre_render_fallback_text(builtin_language(), TaskRequest{}, result),
              std::optional<std::string>("❌发生错误: 后端连接失败"));
}

TEST(Job, MetadataOnlyResultReportsInvalidData) {
    TaskResult result;
    result.data["thread"] = Value::array({4});
    EXPECT_EQ(pre_render_fallback_text(builtin_language(), TaskRequest{}, result),
              std::optional<std::string>("❌任务未返回有效的测速结果，请确认测速后端已启动且连接正常"));
}

TEST(Job, ValidResultContinuesToRender) {
    TaskResult result;
    result.data["节点名称"] = Value::array({"HK-01"});
    EXPECT_EQ(pre_render_fallback_text(builtin_language(), TaskRequest{}, result), std::nullopt);
}

// Upstream 32c8e73: task inputs never load local files.
TEST(Job, TaskInputsNeverLoadLocalFiles) {
    const auto dir = std::filesystem::temp_directory_path() / "koipy-job-test";
    std::filesystem::create_directories(dir);
    const auto path = dir / "sub.yaml";
    std::ofstream(path) << kClashSub;
    config::KoiConfig config;
    config.subconverter.enable = true;
    config.subconverter.mode = "builtin";
    EXPECT_THROW(load_proxies(config, path.string()), JobError);
    // A subscription body that names a file is parsed as text, not opened.
    EXPECT_TRUE(cleaner_from_raw(path.string()).get_proxies().empty());
    std::filesystem::remove(path);
}

TEST(Job, InlineLinkNeedsBuiltinConverter) {
    const std::string link = "trojan://demo@example.org:443?sni=example.com#HK-01";
    EXPECT_THROW(load_proxies(config::KoiConfig{}, link), JobError);
    config::KoiConfig config;
    config.subconverter.enable = true;
    config.subconverter.mode = "builtin";
    for (const std::string l : {link, std::string("trojan\xEF\xBC\x9A//demo@example.org:443?sni=example.com#HK-01")}) {
        const auto proxies = load_proxies(config, l);
        ASSERT_EQ(proxies.size(), 1u) << proxies.dump();
        EXPECT_EQ(proxies[0]["type"], "trojan");
        EXPECT_EQ(proxies[0]["name"], "HK-01");
        EXPECT_EQ(proxies[0]["server"], "example.org");
    }
}

TEST(Job, LoadProxiesRejectsEmptyUrl) {
    EXPECT_THROW(load_proxies(config::KoiConfig{}, "  "), JobError);
}

// Regression upstream: a cached subscription must not be fetched again.
TEST(Job, LoadCleanerHitsSubCacheWithoutNetwork) {
    config::KoiConfig config;
    const std::string url = "https://sub-cache-hit.invalid/sub";
    store_sub_raw(url, kClashSub, now_secs());
    EXPECT_EQ(load_cleaner(config, url).get_proxies().size(), 1u);

    auto no_cache = config;
    no_cache.bot.cacheTime = 0;
    EXPECT_THROW(load_cleaner(no_cache, url), JobError);
}

TEST(Job, LoadTaskCleanerReadsTgSubdocFromCache) {
    const std::string url = "tg://unit-subdoc";
    store_sub_raw(url, kClashSub, now_secs());
    TaskRequest request;
    request.task.url = url;
    EXPECT_EQ(load_task_cleaner(config::KoiConfig{}, builtin_language(), request).get_proxies().size(), 1u);
}

TEST(Job, LoadTaskCleanerReadsInviteDocumentFromCache) {
    const std::string url = "invite://unit-subscription.yaml";
    store_sub_raw(url, kClashSub, now_secs());
    TaskRequest request;
    request.task.url = url;
    EXPECT_EQ(load_task_cleaner(config::KoiConfig{}, builtin_language(), request).get_proxies().size(), 1u);
}

TEST(Job, LoadTaskCleanerMissReportsSubgetError) {
    TaskRequest request;
    request.task.url = "tg://never-stored";
    try {
        load_task_cleaner(config::KoiConfig{}, builtin_language(), request);
        FAIL() << "expected JobError";
    } catch (const JobError& e) {
        EXPECT_EQ(std::string(e.what()), builtin_language().get_or("subget_err", "❌获取订阅失败，出错域名:"));
    }
}

TEST(Job, CleanerFromRawConvertsShareLinks) {
    const auto cleaner = cleaner_from_raw("ss://YWVzLTI1Ni1nY206cHc@1.2.3.4:8388#HK-01\n");
    const auto proxies = cleaner.get_proxies();
    ASSERT_EQ(proxies.size(), 1u) << proxies.dump();
    EXPECT_EQ(proxies[0]["name"], "HK-01");
}

// ---- The task pipeline (run_task_job / run_selected_task_job) ----

namespace {

struct OpsCall {
    std::string kind;
    std::int64_t chat_id = 0;
    std::int32_t msg_id = 0;
    std::string text;
};

class RecordingOps final : public TaskJobOps {
public:
    std::vector<OpsCall> calls;
    bool fail_edits = false;
    std::optional<std::int64_t> message_date(std::int64_t, std::int32_t) override { return 0; }
    void edit_message_text(std::int64_t chat, std::int32_t msg, const std::string& text, const Keyboard*) override {
        if (fail_edits) throw std::runtime_error("message to edit not found");
        calls.push_back({"edit", chat, msg, text});
    }
    void delete_message(std::int64_t chat, std::int32_t msg, bool) override { calls.push_back({"delete", chat, msg, ""}); }
    void send_plain_text(std::int64_t chat, const std::string& text) override { calls.push_back({"send", chat, 0, text}); }
    void edit_photo(std::int64_t chat, std::int32_t msg, const std::vector<std::uint8_t>&, const std::string& name,
                    const std::string& caption) override {
        calls.push_back({"photo:" + name, chat, msg, caption});
    }
};

class FixedExecutor final : public TaskExecutor {
public:
    TaskResult result;
    bool fail = false;
    mutable int runs = 0;
    mutable std::size_t proxies_seen = 0;
    TaskPlan plan(const MessageContext&, const AppState&, std::string_view, const std::vector<std::string>&,
                  const Value&) const override {
        throw std::runtime_error("unused");
    }
    TaskResult execute(TaskRequest& request, std::string_view, std::string_view) const override {
        ++runs;
        proxies_seen = request.proxies.size();
        if (fail) throw std::runtime_error("backend refused");
        return result;
    }
};

struct Pipeline {
    std::filesystem::path sub;
    std::string url;  // served from the subscription cache: tasks never read local files
    std::shared_ptr<config::KoiConfig> config = std::make_shared<config::KoiConfig>();
    std::shared_ptr<FixedExecutor> executor = std::make_shared<FixedExecutor>();
    RecordingOps ops;
    TaskJobEnv env;

    explicit Pipeline(const std::string& tag) {
        const auto dir = std::filesystem::temp_directory_path() / ("koipy-job-pipeline-" + tag);
        std::filesystem::create_directories(dir);
        sub = dir / "sub.yaml";
        std::ofstream(sub) << kClashSub;
        url = "https://koipy-job-pipeline-" + tag + ".invalid/sub";
        store_sub_raw(url, kClashSub, now_secs());
        executor->result.data["节点名称"] = Value::array({"HK-01"});
        env.config = config;
        env.lang = std::make_shared<localization::LanguagePack>(builtin_language());
        env.executor = executor;
        env.hub = std::make_shared<CronHub>();
        env.invoker = "test";
        // Run each hand-off at once, as the runner's drain would.
        env.post = [this](OpsTask task) { task(ops); };
    }
    ~Pipeline() {
        std::error_code ec;
        std::filesystem::remove_all(sub.parent_path(), ec);
    }

    TaskRequest request(std::string output) const {
        TaskRequest r;
        config::MiaoSpeedSlave slave;
        slave.id = "local";
        slave.address = "127.0.0.1:8765";
        slave.token = "t";
        slave.comment = "本地";
        r.slave = slave;
        r.merge_items({"TEST_PING_RTT"}, *config);
        r.task.taskID = new_task_id();
        r.task.url = url;
        r.task.site = "local";
        r.task.creator = 2;
        r.task.messageID = 7;
        r.runtime.output = std::move(output);
        return r;
    }
};

}  // namespace

TEST(JobPipeline, ImageOutputFallsBackToTextAndKeepsMessages) {
    Pipeline p("image");
    // No drawing assets: the image cannot be drawn and the report falls back to text.
    p.env.resources_dir = (std::filesystem::temp_directory_path() / "koipy-no-resources").string();
    run_task_job(p.env, MessageContext{}, -100, 50, TaskPlan{p.request("image"), ""});
    EXPECT_EQ(p.executor->runs, 1);
    EXPECT_EQ(p.executor->proxies_seen, 1u);
    ASSERT_EQ(p.ops.calls.size(), 1u);
    EXPECT_EQ(p.ops.calls[0].kind, "edit");
    EXPECT_EQ(p.ops.calls[0].msg_id, 50);
    EXPECT_TRUE(p.ops.calls[0].text.starts_with("⚠️结果图生成失败，已改为文本结果。\n原因：字体加载失败: "))
        << p.ops.calls[0].text;
    EXPECT_NE(p.ops.calls[0].text.find("1. HK-01"), std::string::npos) << p.ops.calls[0].text;
    EXPECT_TRUE(p.env.hub->image_queue->is_empty());
    // The request is kept for /re.
    auto cached = load_slave_request(2);
    ASSERT_TRUE(cached);
    EXPECT_EQ(cached->task.botMsgID, std::optional<std::int64_t>(50));
}

TEST(JobPipeline, ImageOutputQueuesAPngAndDeletesMessages) {
    Pipeline p("image-png");
    p.env.resources_dir = KOIPY_RESOURCES_DIR;
    run_task_job(p.env, MessageContext{}, -100, 52, TaskPlan{p.request("image"), ""});
    auto item = p.env.hub->image_queue->pop();
    ASSERT_TRUE(item);
    const auto* png = std::get_if<std::vector<std::uint8_t>>(&item->image_data);
    ASSERT_TRUE(png);
    ASSERT_GT(png->size(), 8u);
    EXPECT_EQ(std::string(png->begin(), png->begin() + 8), "\x89PNG\r\n\x1a\n");
    EXPECT_FALSE(item->force_document);
    ASSERT_TRUE(item->image_name);
    EXPECT_TRUE(item->image_name->ends_with("-local.png")) << *item->image_name;
    EXPECT_TRUE(item->caption.starts_with("⏱️测试耗时=")) << item->caption;
    EXPECT_EQ(item->reply_to_msg_id, 7);
    ASSERT_EQ(p.ops.calls.size(), 2u);
    EXPECT_EQ(p.ops.calls[0].kind, "delete");
    EXPECT_EQ(p.ops.calls[0].msg_id, 52);
}

TEST(JobPipeline, JsonOutputQueuesDocumentAndDeletesMessages) {
    Pipeline p("json");
    auto req = p.request("json");
    req.task.addons["topic_id"] = 9;
    run_task_job(p.env, MessageContext{}, -100, 51, TaskPlan{req, ""});
    auto item = p.env.hub->image_queue->pop();
    ASSERT_TRUE(item);
    EXPECT_TRUE(item->force_document);
    EXPECT_EQ(item->chat_id, -100);
    EXPECT_EQ(item->reply_to_msg_id, 7);
    EXPECT_EQ(item->message_thread_id, std::optional<std::int32_t>(9));
    EXPECT_EQ(item->priority, ImageSendPriority::High);
    ASSERT_TRUE(item->image_name);
    EXPECT_NE(item->image_name->find(".json"), std::string::npos) << *item->image_name;
    // Receipt and, in a group, the command message.
    ASSERT_EQ(p.ops.calls.size(), 2u);
    EXPECT_EQ(p.ops.calls[0].kind, "delete");
    EXPECT_EQ(p.ops.calls[0].msg_id, 51);
    EXPECT_EQ(p.ops.calls[1].msg_id, 7);
}

TEST(JobPipeline, PrivateChatKeepsTheCommandMessage) {
    RecordingOps ops;
    delete_task_messages(ops, 42, 51, 7);
    ASSERT_EQ(ops.calls.size(), 1u);
    EXPECT_EQ(ops.calls[0].msg_id, 51);
}

TEST(JobPipeline, ExecutorFailureIsReported) {
    Pipeline p("fail");
    p.executor->fail = true;
    run_task_job(p.env, MessageContext{}, 42, 52, TaskPlan{p.request("image"), ""});
    ASSERT_EQ(p.ops.calls.size(), 1u);
    EXPECT_EQ(p.ops.calls[0].text, "❌任务执行失败：backend refused");
}

TEST(JobPipeline, SubscriptionFailureStopsBeforeExecuting) {
    Pipeline p("nosub");
    auto req = p.request("image");
    req.task.url = (p.sub.parent_path() / "missing.yaml").string();
    run_task_job(p.env, MessageContext{}, 42, 53, TaskPlan{req, ""});
    EXPECT_EQ(p.executor->runs, 0);
    ASSERT_EQ(p.ops.calls.size(), 1u);
    EXPECT_EQ(p.ops.calls[0].text.rfind("❌订阅获取失败：", 0), 0u) << p.ops.calls[0].text;
}

TEST(JobPipeline, EmptyFilterResultStopsBeforeExecuting) {
    Pipeline p("filter");
    auto req = p.request("image");
    req.runtime.includeFilter = "JP";
    run_selected_task_job(p.env, 42, 54, req);
    EXPECT_EQ(p.executor->runs, 0);
    ASSERT_EQ(p.ops.calls.size(), 1u);
    EXPECT_NE(p.ops.calls[0].text.find("节点数量为空"), std::string::npos) << p.ops.calls[0].text;
}

TEST(JobPipeline, MissingExecutorIsReported) {
    Pipeline p("noexec");
    p.env.executor = nullptr;
    run_selected_task_job(p.env, 42, 55, p.request("image"));
    ASSERT_EQ(p.ops.calls.size(), 1u);
    EXPECT_EQ(p.ops.calls[0].text, "❌任务执行链路尚未接入");
}

TEST(JobPipeline, FailedEditIsSentAsNewMessage) {
    CronHub hub;
    RecordingOps ops;
    ops.fail_edits = true;
    submit_fallback(hub, ops, 42, 56, "结果");
    ASSERT_EQ(ops.calls.size(), 1u);
    EXPECT_EQ(ops.calls[0].kind, "send");
    EXPECT_EQ(ops.calls[0].text, "结果");
}

TEST(JobPipeline, BlockingOnMessageHookStopsBeforeExecuting) {
    koipy::test::CannedServer hook(koipy::test::CannedServer::response("403 Forbidden", "text/plain", "额度已用完"), 1);
    Pipeline p("hook-block");
    p.config->callbacks.onMessage = hook.url("/msg");
    run_selected_task_job(p.env, 42, 57, p.request("json"));
    EXPECT_EQ(p.executor->runs, 0);
    ASSERT_EQ(p.ops.calls.size(), 1u);
    EXPECT_EQ(p.ops.calls[0].kind, "send");
    EXPECT_NE(p.ops.calls[0].text.find("额度已用完"), std::string::npos) << p.ops.calls[0].text;
    const auto requests = hook.requests();
    ASSERT_EQ(requests.size(), 1u);
    // Started from buttons: the hook sees the command message and its sender.
    const auto body = Value::parse(requests[0].substr(requests[0].find("\r\n\r\n") + 4));
    EXPECT_EQ(body["message"]["id"], Value(7));
    EXPECT_EQ(body["message"]["from_id"], Value(2));
    EXPECT_EQ(body["slaveRequest"]["nodes"], Value(1));
}

TEST(JobPipeline, OnResultHookPatchesThePublishedResult) {
    koipy::test::CannedServer hook(koipy::test::CannedServer::response("200 OK", "application/json", R"({"备注":"已审核"})"),
                                   1);
    Pipeline p("hook-result");
    p.config->callbacks.onResult = hook.url("/res");
    run_task_job(p.env, MessageContext{}, -100, 58, TaskPlan{p.request("json"), ""});
    EXPECT_EQ(p.executor->runs, 1);
    auto item = p.env.hub->image_queue->pop();
    ASSERT_TRUE(item);
    const auto* json = std::get_if<std::vector<std::uint8_t>>(&item->image_data);
    ASSERT_TRUE(json);
    EXPECT_NE(std::string(json->begin(), json->end()).find("已审核"), std::string::npos);
}

// Port of strict_and_conversion_flags_apply_to_subscription_content (upstream b2e88b4).
TEST(JobSubscription, StrictAndConversionFlagsApplyToSubscriptionContent) {
    const std::string raw = "proxies: [{name: test, type: unsupported, server: example.org, port: 443}]";
    EXPECT_EQ(koipy::bot::parse_subscription(raw, false, true).get_proxies().size(), 1u);
    EXPECT_TRUE(koipy::bot::parse_subscription(raw, true, true).get_proxies().empty());
    const std::string link = "trojan://test@example.org:443#test";
    EXPECT_EQ(koipy::bot::parse_subscription(link, true, false).get_proxies().size(), 1u);
    EXPECT_TRUE(koipy::bot::parse_subscription(link, false, true).get_proxies().empty());
}
