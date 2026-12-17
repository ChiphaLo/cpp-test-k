// Ported from bot/src/command/impls/sub.rs tests (/subinfo and
// /checkslave(s)), plus the runner side: the worker thread, the notice and
// the delivered report.
#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include <chrono>
#include <filesystem>
#include <thread>

#include "koipy/bot/command.hpp"
#include "koipy/bot/languages.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/bot/sub.hpp"
#include "koipy/config/model.hpp"

namespace bot = koipy::bot;
namespace config = koipy::config;
using koipy::types::NetworkMetrics;

namespace {

bot::MessageContext ctx(std::int64_t sender, std::string text) {
    bot::MessageContext c;
    c.chat_id = 1;
    c.sender_id = sender;
    c.message_id = 3;
    c.text = std::move(text);
    return c;
}

bot::AppState state_with(const std::string& yaml) {
    return bot::AppState(config::KoiConfig::from_yaml_str(yaml), bot::builtin_language());
}

std::vector<std::string> reply_texts(const std::vector<bot::Action>& actions) {
    std::vector<std::string> out;
    for (const auto& a : actions)
        if (const auto* r = std::get_if<bot::action::Reply>(&a)) out.push_back(r->text);
    return out;
}

std::string only_text(const std::vector<bot::Action>& actions) {
    EXPECT_EQ(actions.size(), 1u);
    auto texts = reply_texts(actions);
    return texts.empty() ? std::string() : texts.front();
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// The health cache and the check slot are process-wide.
std::unique_lock<std::mutex> checkslaves_guard() {
    static std::mutex serial;
    std::unique_lock lock(serial);
    std::vector<NetworkMetrics> none;
    bot::health_cache().record(none, 0);
    return lock;
}

bot::TaskJobEnv env_of(const bot::AppState& state) {
    bot::TaskJobEnv env;
    env.config = state.config();
    env.lang = state.language();
    env.invoker = state.default_invoker();
    env.data_dir = state.data_dir();
    env.resources_dir = state.resources_dir();
    return env;
}

std::vector<bot::Action> run_job(const bot::AppState& state, const std::vector<bot::Action>& actions) {
    for (const auto& a : actions)
        if (const auto* job = std::get_if<bot::action::CheckSlaves>(&a))
            return bot::run_check_with_progress(env_of(state), *job, {});
    ADD_FAILURE() << "应产出 CheckSlaves 任务";
    return {};
}

const char* TWO_LOCAL_SLAVES =
    "user: [2]\nslaveConfig:\n  slaves:\n"
    "    - {id: s1, type: miaospeed, comment: US-01, address: '127.0.0.1:1'}\n"
    "    - {id: s2, type: miaospeed, comment: HK-01, address: '127.0.0.1:2'}\n";

// One canned HTTP response on a local port.
class OneShotServer {
public:
    explicit OneShotServer(std::string reply)
        : acceptor_(io_, {boost::asio::ip::make_address("127.0.0.1"), 0}), reply_(std::move(reply)) {
        thread_ = std::thread([this] {
            boost::asio::ip::tcp::socket socket(io_);
            acceptor_.accept(socket);
            boost::asio::streambuf request;
            boost::system::error_code ec;
            boost::asio::read_until(socket, request, "\r\n\r\n", ec);
            boost::asio::write(socket, boost::asio::buffer(reply_), ec);
            socket.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
        });
    }
    ~OneShotServer() { thread_.join(); }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + "/sub"; }

private:
    boost::asio::io_context io_;
    boost::asio::ip::tcp::acceptor acceptor_;
    std::string reply_;
    std::thread thread_;
};

}  // namespace

// --- /subinfo ---

TEST(SubInfo, DeniesGuestWithoutProxy) {
    auto st = state_with("user: [2]\n");
    EXPECT_TRUE(contains(only_text(bot::handlers::subinfo(ctx(99, "/subinfo https://a.b/sub"), st)), "游客暂时无法查看"));
}

TEST(SubInfo, AllowsGuestWhenProxyConfigured) {
    auto st = state_with("user: []\nnetwork:\n  httpProxy: http://127.0.0.1:7890\n");
    const auto actions = bot::handlers::subinfo(ctx(99, "/subinfo https://a.b/sub"), st);
    ASSERT_EQ(actions.size(), 2u) << "先提示再查询";
    EXPECT_EQ(reply_texts(actions), std::vector<std::string>{"正在查询流量信息..."});
    EXPECT_TRUE(std::holds_alternative<bot::action::DeferredReplies>(actions[1]));
}

TEST(SubInfo, WithoutArgsRepliesUsage) {
    auto st = state_with("user: [2]\n");
    EXPECT_TRUE(contains(only_text(bot::handlers::subinfo(ctx(2, "/subinfo"), st)), "使用方法"));
}

TEST(SubInfo, UnknownRuleRepliesParseError) {
    auto st = state_with("user: [2]\n");
    const auto texts = reply_texts(bot::handlers::subinfo(ctx(2, "/subinfo nosuchrule"), st));
    ASSERT_EQ(texts.size(), 2u);
    EXPECT_TRUE(contains(texts[1], "无法从消息")) << texts[1];
}

TEST(SubInfo, RuleOfAnotherUserIsRefused) {
    auto st = state_with("user: [2, 3]\nrules:\n  - {name: mine, url: 'https://a.b/sub', owner: 3}\n");
    const auto texts = reply_texts(bot::handlers::subinfo(ctx(2, "/subinfo mine"), st));
    ASSERT_EQ(texts.size(), 2u);
    EXPECT_EQ(texts[1], "❌你没有权限应用此规则");
}

TEST(SubInfo, RuleQueryNamesTheRuleAndFetchesItsUrl) {
    OneShotServer server(
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n"
        "subscription-userinfo: upload=1073741824; download=2147483648; total=10737418240; expire=0\r\n\r\nok");
    auto st = state_with("user: [2]\nrules:\n  - {name: mine, url: '" + server.url() + "', owner: 2}\n");
    const auto actions = bot::handlers::subinfo(ctx(2, "/subinfo mine"), st);
    ASSERT_EQ(actions.size(), 2u);
    const auto& deferred = std::get<bot::action::DeferredReplies>(actions[1]);
    const auto replies = deferred.work();
    ASSERT_EQ(replies.size(), 1u);
    EXPECT_TRUE(replies[0].starts_with("☁️订阅名称：mine\n")) << replies[0];
    EXPECT_TRUE(contains(replies[0], "🔍查询时间：")) << replies[0];
}

TEST(SubInfo, UnreachableSubscriptionRepliesSubinfo1) {
    auto st = state_with("user: [2]\n");
    const auto replies = bot::fetch_subinfo_replies(*st.config(), *st.language(), "http://127.0.0.1:1/sub", "");
    EXPECT_EQ(replies, std::vector<std::string>{"❌此订阅无法获取流量信息~"});
}

// --- /checkslave(s) ---

TEST(CheckSlaves, FiltersByIncludeExcludeAndSlaveId) {
    const auto config = config::KoiConfig::from_yaml_str(
        "slaveConfig:\n  slaves:\n"
        "    - {id: s1, type: miaospeed, comment: US-01, address: 'a:1'}\n"
        "    - {id: s2, type: miaospeed, comment: HK-01, address: 'b:2'}\n"
        "    - {id: s3, type: fulltclash, comment: US-02}\n");
    auto select = [&](const char* include, const char* exclude, const char* ids) {
        return bot::resolve_ws_slaves(config.slaveConfig, include, exclude, ids);
    };
    EXPECT_EQ(select("US", "", "").size(), 1u);
    EXPECT_TRUE(select("US", "US-01", "").empty());
    ASSERT_EQ(select("", "US", "").size(), 1u);
    EXPECT_EQ(std::get<config::MiaoSpeedSlave>(select("", "US", "")[0]).id, "s2");
    EXPECT_TRUE(select("US", "", "s2").empty());
    EXPECT_TRUE(select("", "", "unknown").empty());
    EXPECT_ANY_THROW(select("[", "", ""));
    EXPECT_EQ(select("", "", "").size(), 2u);
}

TEST(CheckSlaves, BadPatternAndNoMatchReplies) {
    auto st = state_with(TWO_LOCAL_SLAVES);
    EXPECT_EQ(only_text(bot::handlers::checkslaves(ctx(2, "/checkslave?include=["), st)), "❌筛选表达式无效");
    EXPECT_EQ(only_text(bot::handlers::checkslaves(ctx(2, "/checkslave?include=JP"), st)), "❌没有匹配的后端");
}

TEST(CheckSlaves, OutputTypeDefaultsToImage) {
    EXPECT_EQ(bot::check_output_type(koipy::Value::object()), "image");
    EXPECT_EQ(bot::check_output_type(koipy::Value{{"output", " TEXT "}}), "text");
    EXPECT_EQ(bot::check_output_type(koipy::Value{{"output", "json"}}), "json");
}

TEST(CheckSlaves, HandlerDefersProbingAndReturnsAtOnce) {
    auto guard = checkslaves_guard();
    auto st = state_with(TWO_LOCAL_SLAVES);
    const auto started = std::chrono::steady_clock::now();
    const auto actions = bot::handlers::checkslaves(ctx(2, "/checkslaves"), st);
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(200));
    ASSERT_EQ(actions.size(), 1u);
    const auto& job = std::get<bot::action::CheckSlaves>(actions[0]);
    EXPECT_EQ(job.output, "image");
    EXPECT_EQ(job.slaves.size(), 2u);
}

TEST(CheckSlaves, RejectsConcurrentRunWhileSlotHeld) {
    auto guard = checkslaves_guard();
    auto st = state_with(TWO_LOCAL_SLAVES);
    auto first = bot::handlers::checkslaves(ctx(2, "/checkslaves"), st);
    ASSERT_TRUE(std::holds_alternative<bot::action::CheckSlaves>(first[0]));
    auto copy = first;  // copies share the slot
    first.clear();
    EXPECT_TRUE(contains(only_text(bot::handlers::checkslaves(ctx(2, "/checkslaves"), st)), "正在检查"));
    copy.clear();
    const auto third = bot::handlers::checkslaves(ctx(2, "/checkslaves"), st);
    EXPECT_TRUE(std::holds_alternative<bot::action::CheckSlaves>(third[0])) << "释放后应可再次体检";
}

TEST(CheckSlaves, TextReportsZeroAlive) {
    auto guard = checkslaves_guard();
    auto st = state_with(TWO_LOCAL_SLAVES);
    const auto texts = reply_texts(run_job(st, bot::handlers::checkslaves(ctx(2, "/checkslaves?output=text"), st)));
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_TRUE(contains(texts[0], "✅存活后端 0个")) << texts[0];
    EXPECT_TRUE(contains(texts[0], "❌离线后端 2个")) << texts[0];
    EXPECT_TRUE(contains(texts[0], "✅ 0/2")) << texts[0];
}

TEST(CheckSlaves, TextAnswersFromTheCacheWhenEveryBackendIsFresh) {
    auto guard = checkslaves_guard();
    auto st = state_with(TWO_LOCAL_SLAVES);
    std::vector<NetworkMetrics> cached(2);
    cached[0].id = "s1";
    cached[0].name = "US-01";
    cached[0].url_test = 12.0;
    cached[0].status = "🟩";
    cached[1].id = "s2";
    cached[1].name = "HK-01";
    cached[1].url_test = 30.0;
    cached[1].status = "🟩";
    bot::health_cache().record(cached, 60);
    const auto actions = bot::handlers::checkslaves(ctx(2, "/checkslaves?output=text"), st);
    const auto text = only_text(actions);
    EXPECT_TRUE(contains(text, "✅存活后端 2个")) << text;
    EXPECT_TRUE(contains(text, "`s1`")) << text;
    // Only one backend cached: a real check is scheduled.
    std::vector<NetworkMetrics> none;
    bot::health_cache().record(none, 0);
    bot::health_cache().record(cached[0], 60);
    const auto partial = bot::handlers::checkslaves(ctx(2, "/checkslaves?output=text"), st);
    EXPECT_TRUE(std::holds_alternative<bot::action::CheckSlaves>(partial[0]));
}

TEST(CheckSlaves, SingleSlaveOptionWithJsonOutput) {
    auto guard = checkslaves_guard();
    auto st = state_with(TWO_LOCAL_SLAVES);
    const auto actions = run_job(st, bot::handlers::checkslaves(ctx(2, "/checkslaves?slave=s2&output=json"), st));
    ASSERT_EQ(actions.size(), 1u);
    const auto& doc = std::get<bot::action::SendDocument>(actions[0]);
    EXPECT_EQ(doc.source.name, "checkslaves_results.json");
    ASSERT_TRUE(doc.caption);
    EXPECT_TRUE(doc.caption->starts_with("后端连通性测试\n✅ 0/1")) << *doc.caption;
    const auto json = koipy::Value::parse(doc.source.data);
    ASSERT_EQ(json["slaves"].size(), 1u);
    EXPECT_EQ(json["slaves"][0]["id"], "s2");
    EXPECT_EQ(json["slaves"][0].begin().key(), "id");  // preserve_order: id, then comment
}

TEST(CheckSlaves, DefaultsToPngWithResources) {
    auto guard = checkslaves_guard();
    auto st = state_with(TWO_LOCAL_SLAVES);
    st.set_resources_dir(KOIPY_RESOURCES_DIR);
    const auto actions = run_job(st, bot::handlers::checkslaves(ctx(2, "/checkslave"), st));
    ASSERT_EQ(actions.size(), 1u);
    const auto& image = std::get<bot::action::SendImage>(actions[0]);
    EXPECT_TRUE(image.data.starts_with("\x89PNG\r\n\x1a\n"));
    EXPECT_EQ(image.name, "checkslaves.png");
}

TEST(CheckSlaves, MissingResourcesFallBackToText) {
    auto guard = checkslaves_guard();
    auto st = state_with(TWO_LOCAL_SLAVES);
    st.set_resources_dir("/nonexistent-koipy-resources");
    const auto texts = reply_texts(run_job(st, bot::handlers::checkslaves(ctx(2, "/checkslave"), st)));
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_TRUE(contains(texts[0], "✅存活后端 0个")) << texts[0];
}

TEST(CheckSlaves, TextRunUpdatesSelectorVisibility) {
    auto guard = checkslaves_guard();
    auto st = state_with(
        "slaveConfig:\n  healthCheck:\n    autoHideOnFailure: true\n    failureThreshold: 1\n  slaves:\n"
        "    - {id: text-check, type: miaospeed, address: 'localhost:1', token: t, comment: Test}\n");
    const auto config = st.config();
    EXPECT_EQ(bot::visible_slaves(*config).size(), 1u);
    run_job(st, bot::handlers::checkslaves(ctx(2, "/checkslave?output=text"), st));
    EXPECT_TRUE(bot::visible_slaves(*config).empty());
    NetworkMetrics success;
    success.id = "text-check";
    success.url_test = 12.0;
    bot::health_cache().record(success, 60);
    EXPECT_EQ(bot::visible_slaves(*config).size(), 1u);
}
