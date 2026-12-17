// Ported from bot/src/background.rs, background_tasks.rs and
// utils/src/collector/blacklist.rs tests, plus the runner's startup jobs.
#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

#include "koipy/bot/background.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/collector/blacklist.hpp"
#include "koipy/config/model.hpp"
#include "koipy/value.hpp"

namespace bot = koipy::bot;
namespace col = koipy::collector;
using namespace std::chrono_literals;

namespace {

void settle() { std::this_thread::sleep_for(20ms); }


koipy::config::Command command(std::string name, bool pin, std::string text = "", bool enable = true) {
    koipy::config::Command c;
    c.name = std::move(name);
    c.pin = pin;
    c.text = std::move(text);
    c.enable = enable;
    return c;
}

// Serves the same canned HTTP response to `count` requests on a local port.
class CannedServer {
public:
    CannedServer(std::string reply, int count)
        : acceptor_(io_, {boost::asio::ip::make_address("127.0.0.1"), 0}), reply_(std::move(reply)) {
        thread_ = std::thread([this, count] {
            for (int i = 0; i < count; ++i) {
                boost::asio::ip::tcp::socket socket(io_);
                acceptor_.accept(socket);
                boost::asio::streambuf request;
                boost::system::error_code ec;
                boost::asio::read_until(socket, request, "\r\n\r\n", ec);
                boost::asio::write(socket, boost::asio::buffer(reply_), ec);
                socket.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
            }
        });
    }
    ~CannedServer() { thread_.join(); }
    std::string url(std::string_view path) const {
        return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + std::string(path);
    }

private:
    boost::asio::io_context io_;
    boost::asio::ip::tcp::acceptor acceptor_;
    std::string reply_;
    std::thread thread_;
};

std::string http_ok(std::string body) {
    return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}

}  // namespace

// --- background.rs ---

TEST(BackgroundTaskManager, CreateTracksAndReapsFinishedTask) {
    bot::BackgroundTaskManager manager;
    EXPECT_TRUE(manager.empty());
    manager.create("quick", [](std::stop_token) {});
    EXPECT_EQ(manager.size(), 1u);
    settle();
    EXPECT_EQ(manager.reap_finished(), 1u);
    EXPECT_TRUE(manager.empty());
}

TEST(BackgroundTaskManager, ReapingAThrowingTaskDoesNotPropagate) {
    bot::BackgroundTaskManager manager;
    manager.create("boom", [](std::stop_token) { throw std::runtime_error("任务内部异常"); });
    settle();
    EXPECT_EQ(manager.reap_finished(), 1u);
    EXPECT_TRUE(manager.empty());
}

TEST(BackgroundTaskManager, CancelAllStopsPendingTaskAndClears) {
    bot::BackgroundTaskManager manager;
    std::atomic<bool> finished{false};
    manager.create("pending", [&finished](std::stop_token stop) {
        if (bot::sleep_or_stop(stop, 60)) return;  // stopped: the body never completes
        finished = true;
    });
    EXPECT_EQ(manager.size(), 1u);
    const auto started = std::chrono::steady_clock::now();
    manager.cancel_all();
    EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
    EXPECT_TRUE(manager.empty()) << "cancel_all 后应清空";
    EXPECT_FALSE(finished) << "被取消的任务不应完成主体";
}

TEST(BackgroundTaskManager, CancelAllAwaitsAlreadyFinishedTask) {
    bot::BackgroundTaskManager manager;
    std::atomic<bool> ran{false};
    manager.create("done", [&ran](std::stop_token) { ran = true; });
    settle();
    manager.cancel_all();
    EXPECT_TRUE(ran);
    EXPECT_TRUE(manager.empty());
}

TEST(BackgroundTaskManager, MultipleTasksAreAllTracked) {
    bot::BackgroundTaskManager manager;
    for (int i = 0; i < 3; ++i) manager.create("loop", [](std::stop_token) {});
    EXPECT_EQ(manager.size(), 3u);
    settle();
    EXPECT_EQ(manager.reap_finished(), 3u);
}

TEST(BackgroundTaskManager, ReapLeavesRunningTasks) {
    bot::BackgroundTaskManager manager;
    manager.create("slow", [](std::stop_token stop) { bot::sleep_or_stop(stop, 60); });
    manager.create("quick", [](std::stop_token) {});
    settle();
    EXPECT_EQ(manager.reap_finished(), 1u);
    EXPECT_EQ(manager.size(), 1u);
}

// --- background_tasks.rs ---

TEST(BackgroundTasks, FirstIsUsableMatchesPythonTruthiness) {
    EXPECT_FALSE(bot::first_is_usable({}));
    EXPECT_FALSE(bot::first_is_usable({std::nullopt}));
    EXPECT_FALSE(bot::first_is_usable({std::string()}));
    EXPECT_TRUE(bot::first_is_usable({std::string("a.com")}));
    EXPECT_FALSE(bot::first_is_usable({std::nullopt, std::string("a.com")}));
}

TEST(BackgroundTasks, YamlStringsKeepsOnlyStrings) {
    const auto values = koipy::load_yaml("- a.com\n- 1\n- b.com\n");
    std::vector<koipy::Value> list(values.begin(), values.end());
    EXPECT_EQ(bot::yaml_strings(list), (std::vector<std::string>{"a.com", "b.com"}));
}

TEST(BackgroundTasks, BlacklistUpdateConsumesCollectedUrls) {
    col::BlackList list;
    list.update(std::vector<std::string>{"A.com\nB.com"});
    EXPECT_EQ(list.entries(), (std::vector<std::string>{"a.com", "b.com"}));
}

TEST(BackgroundTasks, PlanSkipsWhenNoCommandsAreConfigured) {
    koipy::config::KoiConfig cfg;
    cfg.bot.commands.clear();
    EXPECT_EQ(bot::plan_bot_commands(cfg, {{"keep", "x"}}), std::nullopt);
}

TEST(BackgroundTasks, PlanPinsAndUnpinsOnTopOfExisting) {
    koipy::config::KoiConfig cfg;
    cfg.bot.commands = {command("/test", true, "测速"), command("start", false, ""), command("help", true, ""),
                        command("off", true, "x", false), command("", true, "empty")};
    const std::vector<bot::TgBotCommand> existing{{"start", "start"}, {"other", "o"}, {"test", "测速"}};
    const auto planned = bot::plan_bot_commands(cfg, existing);
    ASSERT_TRUE(planned);
    // start (unpinned, same description) goes; test is already there; help is added.
    EXPECT_EQ(*planned, (std::vector<bot::TgBotCommand>{{"other", "o"}, {"test", "测速"}, {"help", "help"}}));
}

TEST(BackgroundTasks, PlanStartsEmptyWhenAutoResetAndSortsByName) {
    koipy::config::KoiConfig cfg;
    cfg.bot.autoResetCommands = true;
    cfg.bot.commands = {command("zeta", true, "z"), command("/alpha", true, "a")};
    const auto planned = bot::plan_bot_commands(cfg, {{"old", "old"}});
    ASSERT_TRUE(planned);
    // "/alpha" sorts before "zeta" because sorting uses the configured name.
    EXPECT_EQ(*planned, (std::vector<bot::TgBotCommand>{{"alpha", "a"}, {"zeta", "z"}}));
}

TEST(BackgroundTasks, PlanUnpinOnlyRemovesExactMatch) {
    koipy::config::KoiConfig cfg;
    cfg.bot.commands = {command("start", false, "new text")};
    const auto planned = bot::plan_bot_commands(cfg, {{"start", "old text"}});
    ASSERT_TRUE(planned);
    EXPECT_EQ(planned->size(), 1u);
}

TEST(BackgroundTasks, ApplySubBlacklistUpdatesUsableLists) {
    col::sub_url_black_list().clear();
    col::sub_domain_black_list().clear();
    const col::BlacklistCollector collector;
    const auto lang = bot::builtin_language();
    auto updated = bot::apply_sub_blacklist({std::string("Bad.example/sub\n"), std::nullopt}, {std::nullopt},
                                            collector, lang);
    EXPECT_TRUE(updated.first);
    EXPECT_FALSE(updated.second);
    EXPECT_TRUE(col::sub_url_black_list().contains("bad.example/sub"));
    EXPECT_EQ(col::sub_domain_black_list().size(), 0u);

    updated = bot::apply_sub_blacklist({}, {std::string("evil.com")}, collector, lang);
    EXPECT_FALSE(updated.first);
    EXPECT_TRUE(updated.second);
    EXPECT_TRUE(col::sub_domain_black_list().contains("EVIL.com"));
    col::sub_url_black_list().clear();
    col::sub_domain_black_list().clear();
}

// --- utils/src/collector/blacklist.rs ---

TEST(BlackList, UpdateSplitsStripsLowercasesAndSkipsEmpty) {
    col::BlackList list;
    list.update({"A.com\nB.COM", "\n", "  c.com  "});
    EXPECT_EQ(list.entries(), (std::vector<std::string>{"a.com", "b.com", "c.com"}));
}

TEST(BlackList, UpdateIsChainableAndAccumulates) {
    col::BlackList list;
    list.update({"one"}).update({"two"});
    EXPECT_EQ(list.size(), 2u);
    EXPECT_TRUE(list.contains("ONE"));
    EXPECT_FALSE(list.contains("three"));
}

TEST(BlackList, DefaultListsAreNotTrivial) {
    EXPECT_EQ(col::BlacklistCollector().remote_url,
              std::vector<std::string>{"https://raw.githubusercontent.com/koipy-org/koihub/master/proxypool_url.txt"});
    EXPECT_EQ(
        col::BlacklistCollector().remote_url2,
        std::vector<std::string>{"https://raw.githubusercontent.com/koipy-org/koihub/master/proxypool_domain.txt"});
}

TEST(BlackList, NewOverridesListsOnlyWhenGiven) {
    const col::BlacklistCollector collector(std::nullopt, std::vector<std::string>{"d.com"}, std::nullopt);
    EXPECT_EQ(collector.remote_url.size(), 1u);
    EXPECT_EQ(collector.remote_url2, std::vector<std::string>{"d.com"});
}

TEST(BlackList, GlobalsAreSharedSingletons) {
    col::sub_url_black_list().update({"shared.com"});
    EXPECT_TRUE(col::sub_url_black_list().contains("shared.com"));
    EXPECT_FALSE(col::sub_domain_black_list().contains("shared.com"));
    col::sub_url_black_list().clear();
}

TEST(BlackList, CollectFetchesEverySourceAndDropsFailures) {
    CannedServer server(http_ok("a.com\nb.com"), 2);
    const col::BlacklistCollector collector(std::vector<std::string>{server.url("/url"), "http://127.0.0.1:1/down"},
                                            std::vector<std::string>{server.url("/domain")}, std::nullopt);
    const auto [urls, domains] = collector.collect();
    ASSERT_EQ(urls.size(), 2u);
    EXPECT_EQ(urls[0], std::optional<std::string>("a.com\nb.com"));
    EXPECT_EQ(urls[1], std::nullopt);
    ASSERT_EQ(domains.size(), 1u);
    EXPECT_EQ(domains[0], std::optional<std::string>("a.com\nb.com"));
}

TEST(BlackList, CollectTreatsNon200AsMissing) {
    CannedServer server("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", 1);
    const col::BlacklistCollector collector(std::vector<std::string>{server.url("/url")}, std::vector<std::string>{},
                                            std::nullopt);
    const auto [urls, domains] = collector.collect();
    ASSERT_EQ(urls.size(), 1u);
    EXPECT_EQ(urls[0], std::nullopt);
    EXPECT_TRUE(domains.empty());
}
