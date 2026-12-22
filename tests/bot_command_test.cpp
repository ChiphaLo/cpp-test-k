// Unit tests for the parts of the command layer the golden cases leave out:
// build metadata, the host-dependent panel and about pages, /log, and saving
// commands to a config file on disk.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>
#include <unistd.h>

#include "koipy/bot/command.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/languages.hpp"
#include "koipy/bot/ops.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/config/loader.hpp"
#include "koipy/version.hpp"

namespace bot = koipy::bot;
namespace fs = std::filesystem;

namespace {

bot::MessageContext ctx(std::string text, std::int64_t sender = 1) {
    bot::MessageContext c;
    c.chat_id = sender;
    c.sender_id = sender;
    c.message_id = 3;
    c.text = std::move(text);
    return c;
}

std::string only_text(const std::vector<bot::Action>& actions) {
    EXPECT_EQ(actions.size(), 1u);
    if (actions.empty()) return {};
    if (auto* r = std::get_if<bot::action::Reply>(&actions[0])) return r->text;
    if (auto* r = std::get_if<bot::action::ReplyEphemeral>(&actions[0])) return r->text;
    if (auto* r = std::get_if<bot::action::ReplyKeyboard>(&actions[0])) return r->text;
    ADD_FAILURE() << "not a text reply";
    return {};
}

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() /
               ("koipy_bot_test_" + std::to_string(::getpid()) + "_" +
                std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id())));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_file(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

}  // namespace

TEST(BotCommand, VersionReportsBuildMetadata) {
    bot::AppState state(koipy::config::KoiConfig{}, bot::builtin_language());
    std::string body = only_text(bot::handlers::version(ctx("/version"), state));
    EXPECT_NE(body.find("`3.0.0`"), std::string::npos) << body;
    const std::string short_commit = std::string(koipy::build_commit()).substr(0, 7);
    EXPECT_NE(body.find("提交哈希: `" + short_commit + "`"), std::string::npos) << body;
    EXPECT_NE(body.find("发行版本: `koipy-cpp "), std::string::npos) << body;
    EXPECT_NE(body.find(koipy::build_time()), std::string::npos) << body;
    EXPECT_STRNE(koipy::build_time(), "");
}

TEST(BotCommand, PanelShowsSystemProcessAndButtons) {
    bot::AppState state(koipy::config::KoiConfig{}, bot::builtin_language());
    auto actions = bot::handlers::panel(ctx("/panel"), state);
    ASSERT_EQ(actions.size(), 1u);
    auto* kb = std::get_if<bot::action::ReplyKeyboard>(&actions[0]);
    ASSERT_NE(kb, nullptr);
    EXPECT_NE(kb->text.find("koipy-cpp 3.0.0"), std::string::npos) << kb->text;
    EXPECT_NE(kb->text.find("MiB"), std::string::npos) << kb->text;
    ASSERT_EQ(kb->buttons.size(), 2u);
    EXPECT_EQ(kb->buttons[0][0].callback_data, bot::build_from_api(bot::api::LICENSE_ABOUT, {}));
    EXPECT_EQ(kb->buttons[1][0].callback_data, std::string(bot::api::CFG_PAGE) + "1");
}

TEST(BotCommand, ActiveWorkIsCounted) {
    auto before = bot::ProcessUsage::sample();
    {
        bot::ActiveWorkGuard guard(bot::ActiveWork::Guest);
        EXPECT_EQ(bot::ProcessUsage::sample().guest, before.guest + 1);
    }
    EXPECT_EQ(bot::ProcessUsage::sample().guest, before.guest);
    EXPECT_TRUE(before.cpu_time.has_value());
}

TEST(BotCommand, AboutDescribesTheCppPort) {
    bot::AppState state(koipy::config::KoiConfig{}, bot::builtin_language());
    auto actions = bot::handlers::about(ctx("/about"), state);
    ASSERT_EQ(actions.size(), 1u);
    auto* rich = std::get_if<bot::action::ReplyRich>(&actions[0]);
    ASSERT_NE(rich, nullptr);
    EXPECT_NE(rich->markdown.find("koipy-cpp"), std::string::npos);
    EXPECT_NE(rich->markdown.find("TDLib"), std::string::npos);
    EXPECT_EQ(rich->markdown.find("闭源"), std::string::npos);
    EXPECT_EQ(rich->fallback.find("**"), std::string::npos);
    ASSERT_EQ(rich->buttons.size(), 1u);
    EXPECT_EQ(rich->buttons[0][1].url, std::optional<std::string>("https://github.com/koipy-org/koipy/issues"));
}

TEST(BotCommand, LogSendsLatestFileOrItsTail) {
    TempDir dir;
    bot::AppState state(koipy::config::KoiConfig{}, bot::builtin_language());
    EXPECT_TRUE(bot::handlers::log(ctx("/log"), state).empty());  // no data dir
    state.set_data_dir(dir.path.string());
    EXPECT_TRUE(bot::handlers::log(ctx("/log"), state).empty());  // no logs yet

    write_file(dir.path / "logs" / "old.log", "old\n");
    write_file(dir.path / "logs" / "new.log", "a\r\nb\nc\n");
    fs::last_write_time(dir.path / "logs" / "old.log", fs::file_time_type::clock::now() - std::chrono::hours(1));

    auto whole = bot::handlers::log(ctx("/log"), state);
    ASSERT_EQ(whole.size(), 1u);
    auto& doc = std::get<bot::action::SendDocument>(whole[0]);
    EXPECT_EQ(doc.source.path, (dir.path / "logs" / "new.log").string());
    EXPECT_FALSE(doc.caption.has_value());

    auto tail = bot::handlers::log(ctx("/log 2"), state);
    auto& part = std::get<bot::action::SendDocument>(tail[0]);
    EXPECT_EQ(part.source.data, "b\nc");
    EXPECT_EQ(part.source.name, "logs-2.txt");
    EXPECT_EQ(part.delete_after_secs, std::optional<std::uint64_t>(10));
    EXPECT_EQ(part.caption, std::optional<std::string>("已输出日志文件的最后2行"));

    auto zero = bot::handlers::log(ctx("/log 0"), state);
    EXPECT_TRUE(std::get<bot::action::SendDocument>(zero[0]).source.path.has_value());
}

TEST(BotCommand, SetAntiGroupAndGrantSaveToDisk) {
    TempDir dir;
    fs::path cfg = dir.path / "config.yaml";
    write_file(cfg, "admin: [1]\nuser: [5]\nbot:\n  antiGroup: false\n");
    auto loaded = koipy::config::load_file(cfg.string());
    bot::AppState state(loaded.config, bot::builtin_language());
    state.set_config_path(cfg.string());
    int reloads = 0;
    auto hook = std::make_shared<const std::function<void()>>([&] { ++reloads; });
    state.on_reload(hook);

    std::string body = only_text(bot::handlers::leave(ctx("/setantigroup"), state));
    EXPECT_TRUE(state.config()->bot.antiGroup);
    EXPECT_FALSE(body.empty());
    EXPECT_EQ(reloads, 1);

    only_text(bot::handlers::grant(ctx("/grant 7"), state));
    auto reread = koipy::config::load_file(cfg.string());
    EXPECT_TRUE(reread.config.bot.antiGroup);
    ASSERT_EQ(reread.config.user.size(), 2u);
    EXPECT_EQ(reread.config.user[1], 7);
}

TEST(BotCommand, SaveFailureIsReported) {
    bot::AppState state(koipy::config::KoiConfig{}, bot::builtin_language());
    state.set_config_path("/nonexistent-koipy-dir/sub/config.yaml");
    std::string body = only_text(bot::handlers::grant(ctx("/grant 7"), state));
    EXPECT_EQ(body.find("被加入"), std::string::npos) << body;
    EXPECT_TRUE(state.config()->user.empty());
}

TEST(BotCommand, LanguagesAndRefresh) {
    TempDir dir;
    write_file(dir.path / "resources/localization/en-us.yml", "bye: Bye~\n");
    write_file(dir.path / "lang/fr.yml", "bye: Au revoir\n");
    koipy::config::KoiConfig config;
    config.translation.resources["fr"] = "lang/fr.yml";
    config.translation.resources["bad"] = "lang/missing.yml";
    bot::AppState state(config, bot::builtin_language());
    state.set_data_dir(dir.path.string());

    auto langs = bot::available_languages(*state.config(), bot::language_base_dir(state));
    std::vector<std::string> codes;
    for (auto& [code, path] : langs) codes.push_back(code);
    EXPECT_EQ(codes, (std::vector<std::string>{"bad", "en_us", "fr", "zh_CN"}));

    EXPECT_TRUE(bot::refresh_language(state, "fr"));
    EXPECT_EQ(state.language()->get_or("bye", ""), "Au revoir");
    EXPECT_FALSE(bot::refresh_language(state, "bad"));
    EXPECT_EQ(state.language()->get_or("bye", ""), "Au revoir");
    EXPECT_FALSE(bot::refresh_language(state, "nope"));
    EXPECT_TRUE(bot::refresh_language(state, "en_us"));
    EXPECT_EQ(state.language()->get_or("bye", ""), "Bye~");
    EXPECT_TRUE(bot::refresh_language(state, "zh_CN"));
    EXPECT_EQ(state.language()->get_or("bye", ""), "再见~");
}

TEST(BotCommand, RegistryNamesAndTaskHandler) {
    auto registry = bot::Registry::with_all();
    EXPECT_FALSE(registry.is_task_handler("test"));
    EXPECT_TRUE(registry.get("re").has_value());
    EXPECT_EQ(bot::Registry::with_builtins().len(), 4u);
    bot::AppState state(koipy::config::KoiConfig{}, bot::builtin_language());
    auto actions = bot::handlers::task_stub(ctx("/test x"), state);
    EXPECT_EQ(only_text(actions), bot::TASK_NOT_INTEGRATED);
}

TEST(BotCommand, FloodLimiterForgetsChatsPastTheLimit) {
    bot::FloodLimiter limiter;
    auto now = bot::FloodLimiter::Clock::now();
    // One message each from 100000 private chats, 10 ms apart, with a 1 s limit.
    for (std::int64_t chat = 1; chat <= 100000; ++chat) {
        now += std::chrono::milliseconds(10);
        EXPECT_FALSE(limiter.check_at(chat, 1.0, now));
    }
    EXPECT_LT(limiter.tracked_chats(), 2048u);
    // A chat seen within the limit is still remembered and flooded.
    EXPECT_TRUE(limiter.check_at(100000, 1.0, now + std::chrono::milliseconds(500)));
    EXPECT_FALSE(limiter.check_at(1, 1.0, now + std::chrono::milliseconds(500)));
}
