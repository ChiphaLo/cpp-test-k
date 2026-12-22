// Ported from bot/src/miaospeed/executor.rs tests.
#include <gtest/gtest.h>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/connections.hpp"
#include "koipy/bot/executor.hpp"
#include "koipy/bot/task_builder.hpp"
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

// Port of reload_keeps_existing_task_settings_and_updates_new_tasks (upstream 55405c7).
TEST(Executor, ReloadKeepsExistingTaskSettingsAndUpdatesNewTasks) {
    AppState state(config_with_local_slave(), builtin_language());
    auto executor = executor_for(state);
    auto build = [&] {
        return executor.build_task_request(state, ctx("/test https://example.org/sub"), "test",
                                           {"/test", "https://example.org/sub"}, Value());
    };
    const auto before = build();
    auto next = *state.config();
    next.slaveConfig.speedScheduling = "sequential";
    next.runtime.speedThreads = 15;
    next.image.speedFormat = "MB/s";
    state.replace_config(next);
    const auto after = build();
    auto registry = std::make_shared<ConnectionRegistry>();
    const auto old_service = task_service(state, registry, nullptr, {}, before.config(state));
    const auto new_service = task_service(state, registry, nullptr, {}, after.config(state));
    EXPECT_EQ(old_service->speed_scheduling, "pipeline");
    EXPECT_EQ(new_service->speed_scheduling, "sequential");
    EXPECT_EQ(before.runtime.speedThreads, 4);
    EXPECT_EQ(after.runtime.speedThreads, 15);
    EXPECT_EQ(after.config(state)->image.speedFormat, "MB/s");
}

// Port of guest_and_chat_apply_nullable_rule_flags_before_options (upstream 55405c7).
TEST(Executor, GuestAndChatApplyNullableRuleFlagsBeforeOptions) {
    auto config = config_with_local_slave();
    config.runtime.speedThreads = 13;
    config.runtime.duration = 42;
    config.runtime.pingURL = "https://example.org/ping";
    config.runtime.output = "json";
    config.runtime.realtime = true;
    config.runtime.disableSubCvt = true;
    config.runtime.protectContent = true;
    Value flags = Value::object();
    for (const char* key : {"pingURL", "speedFiles", "speedNodes", "speedThreads", "duration", "includeFilter",
                            "excludeFilter", "sort", "output", "enableDNSInject"})
        flags[key] = nullptr;
    flags["ipstack"] = false;
    flags["entrance"] = false;
    flags["disableSubCvt"] = false;
    flags["realtime"] = false;
    flags["protectContent"] = false;
    config::Rule rule;
    rule.name = "flags";
    rule.owner = 1;
    rule.url = "https://example.org/sub";
    rule.runtime = flags;
    config.rules = {rule};
    const auto lang = builtin_language();
    TaskInvocation inv;
    inv.actor_id = 1;
    inv.command = "test";
    inv.arguments = {"flags"};
    inv.options = Value::object();
    const TaskRequestBuilder builder(config, lang);
    const auto guest = builder.build_guest(inv);
    const auto chat = builder.build(inv).request;
    EXPECT_EQ(guest.runtime, chat.runtime);
    const auto& rt = guest.runtime;
    EXPECT_EQ(rt.ipstack, false);
    EXPECT_EQ(rt.entrance, false);
    EXPECT_EQ(rt.protectContent, false);
    EXPECT_FALSE(rt.realtime);
    EXPECT_FALSE(rt.disableSubCvt);
    EXPECT_EQ(rt.speedThreads, 13);
    EXPECT_EQ(rt.duration, 42);
    EXPECT_EQ(rt.pingURL, config.runtime.pingURL);
    EXPECT_EQ(rt.output, config.runtime.output);
    inv.options = Value{{"nocvt", true}, {"realtime", true}};
    const auto override_rt = builder.build(inv).request.runtime;
    EXPECT_TRUE(override_rt.realtime);
    EXPECT_TRUE(override_rt.disableSubCvt);
}
