// Ported from bot/src/miaospeed/executor.rs tests.
#include <gtest/gtest.h>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/connections.hpp"
#include "koipy/bot/executor.hpp"
#include "koipy/cleaner/cleaner.hpp"

using namespace koipy;
using namespace koipy::bot;

namespace {

MessageContext ctx(const std::string& text) {
    MessageContext c;
    c.chat_id = 1;
    c.sender_id = 2;
    c.message_id = 3;
    c.text = text;
    return c;
}

config::KoiConfig config_with_local_slave() {
    config::KoiConfig config;
    config.slaveConfig.slaves = std::vector<Value>{
        Value{{"type", "miaospeed"}, {"address", "127.0.0.1:8765"}, {"comment", "local"}}};
    return config;
}

MiaoSpeedTaskExecutor executor_for(const AppState& state) {
    return MiaoSpeedTaskExecutor(
        std::make_shared<MiaoSpeedTaskService>(std::make_shared<ConnectionRegistry>(), state.language()));
}

}  // namespace

TEST(Executor, TaskUrlUsesFirstArgumentNotCommandToken) {
    AppState state(config_with_local_slave(), builtin_language());
    auto executor = executor_for(state);
    auto request = executor.build_task_request(state, ctx("/test https://example.com/sub"), "test",
                                               {"/test?thread=4", "https://example.com/sub"}, Value());
    EXPECT_EQ(request.task.url, "https://example.com/sub");
    EXPECT_NE(request.task.site, "/test");
}

TEST(Executor, MissingUrlIsRejected) {
    AppState state(config_with_local_slave(), builtin_language());
    auto executor = executor_for(state);
    EXPECT_THROW(executor.build_task_request(state, ctx("/test"), "test", {"/test"}, Value()), TaskExecutorError);
}

TEST(Executor, PositionalFiltersLandInRuntime) {
    AppState state(config_with_local_slave(), builtin_language());
    auto executor = executor_for(state);
    auto request = executor.build_task_request(state, ctx("/test https://example.com/sub HK JP"), "test",
                                               {"/test", "https://example.com/sub", "HK", "JP"}, Value());
    EXPECT_EQ(request.task.url, "https://example.com/sub");
    EXPECT_EQ(request.runtime.includeFilter, "HK");
    EXPECT_EQ(request.runtime.excludeFilter, "JP");
}

TEST(Executor, OptionFiltersLandInRuntime) {
    AppState state(config_with_local_slave(), builtin_language());
    auto executor = executor_for(state);
    auto options = cleaner::parse_command_option("/test?include=US&exclude=CN");
    auto request = executor.build_task_request(state, ctx("/test https://example.com/sub"), "test",
                                               {"/test?include=US&exclude=CN", "https://example.com/sub"}, options);
    EXPECT_EQ(request.runtime.includeFilter, "US");
    EXPECT_EQ(request.runtime.excludeFilter, "CN");
}

TEST(Executor, FillsTaskIdsAndDefaultBackends) {
    AppState state(config_with_local_slave(), builtin_language());
    auto executor = executor_for(state);
    auto c = ctx("/test https://example.com/sub");
    c.reply_to_message_id = 9;
    auto plan = executor.plan(c, state, "test", {"/test", "https://example.com/sub"}, Value());
    EXPECT_EQ(plan.reply_text, "⏳任务已提交");
    const auto& r = plan.request;
    EXPECT_FALSE(r.task.taskID.empty());
    EXPECT_EQ(r.task.messageID, std::optional<std::int64_t>(9));
    EXPECT_EQ(r.task.botMsgID, std::optional<std::int64_t>(3));
    EXPECT_EQ(r.task.chatID, std::optional<std::int64_t>(1));
    ASSERT_EQ(r.slaves.size(), 1u);
    EXPECT_EQ(r.slaves[0].comment, "local");
    ASSERT_TRUE(r.slave);
    EXPECT_FALSE(r.items.empty());
}

TEST(Executor, NoMiaoSpeedBackendIsAnError) {
    AppState state(config::KoiConfig{}, builtin_language());
    auto executor = executor_for(state);
    try {
        executor.build_task_request(state, ctx("/test https://example.com/sub"), "test",
                                    {"/test", "https://example.com/sub"}, Value());
        FAIL() << "expected an error";
    } catch (const TaskExecutorError& e) {
        EXPECT_STREQ(e.what(), "❌没有可用的 miaospeed 后端");
    }
}
