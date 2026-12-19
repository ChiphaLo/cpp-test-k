// Tests for guest queries (bot/src/command/impls/guest.rs), ported from
// upstream's unit tests.
#include <gtest/gtest.h>

#include "koipy/bot/command.hpp"
#include "koipy/bot/guest.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"

namespace bot = koipy::bot;
using koipy::Value;
using koipy::config::KoiConfig;
using Kind = bot::GuestCallbackOutcome::Kind;

namespace {

std::set<std::string> allowed() { return bot::allowed_guest_commands(KoiConfig{}); }

std::optional<bot::TaskInvocation> inv(const std::string& text, const std::string& username) {
    return bot::parse_guest_invocation(text, {username}, 1, std::nullopt, std::nullopt, allowed());
}

koipy::config::Command command(std::string name, std::optional<std::string> rule, bool enable = true) {
    koipy::config::Command c;
    c.name = std::move(name);
    c.rule = std::move(rule);
    c.enable = enable;
    return c;
}

KoiConfig config_with_slave() {
    return KoiConfig::from_yaml_str(
        "slaveConfig:\n  slaves:\n    - type: miaospeed\n      id: s1\n      address: 1.2.3.4:8765\n      comment: c1\n");
}

std::vector<std::string> script_options() { return {"TEST_PING_RTT", "TEST_PING_CONN"}; }

bot::GuestSession session(const std::string& state) {
    bot::GuestSession s;
    s.state = state;
    return s;
}

bot::GuestRoute route(bot::GuestRouteKind kind) {
    bot::GuestRoute r;
    r.kind = kind;
    return r;
}

struct Callback {
    KoiConfig config = config_with_slave();
    koipy::localization::LanguagePack lang = bot::builtin_language();
    bot::GuestCallbackOutcome operator()(bot::GuestSession& s, const bot::GuestRoute& r, bot::TaskRequest& request) {
        return bot::handle_guest_callback(s, r, request, script_options(), bot::builtin_rule_item(), config, false,
                                          lang);
    }
};

bot::GuestCallbackOutcome stay(bot::GuestStage stage) { return {Kind::Stay, stage, ""}; }
bot::GuestCallbackOutcome advance(bot::GuestStage stage) { return {Kind::AdvanceTo, stage, ""}; }

}  // namespace

TEST(GuestCommands, HandlerListFromEmptyConfigIsBuiltin) {
    const auto set = bot::task_handler_list(KoiConfig{});
    const std::set<std::string> expected(std::begin(bot::TASK_HANDLERS), std::end(bot::TASK_HANDLERS));
    EXPECT_EQ(set, expected);
}

TEST(GuestCommands, HandlerListAddsRuleCommandsAndSkipsEmpty) {
    KoiConfig config;
    config.bot.commands = {command("maxhttp", "x"), command("foo", ""), command("", "x")};
    const auto set = bot::task_handler_list(config);
    EXPECT_TRUE(set.contains("maxhttp"));
    EXPECT_FALSE(set.contains("foo"));
}

TEST(GuestCommands, DisablingAnAliasRemovesTheWholeGroup) {
    KoiConfig config;
    config.bot.commands = {command("/topo", std::nullopt, false)};
    const auto set = bot::task_handler_list(config);
    EXPECT_FALSE(set.contains("analyze"));
    EXPECT_FALSE(set.contains("topo"));
    EXPECT_TRUE(set.contains("test"));
}

TEST(GuestCommands, AllowedCommandsLeaveOutInvite) {
    const auto set = allowed();
    EXPECT_FALSE(set.contains("invite"));
    EXPECT_TRUE(set.contains("test"));
    EXPECT_TRUE(set.contains("analyze"));
}

TEST(GuestInvocation, AcceptsOnlyCompleteMentionsFromTheProfile) {
    const std::vector<std::string> usernames{"primary_bot", "alias_bot"};
    auto parse = [&](const std::string& text) {
        return bot::parse_guest_invocation(text, usernames, 1, std::nullopt, std::nullopt, allowed());
    };
    const auto invocation = parse("@Alias_Bot /test @primary_bot https://example.invalid/sub");
    ASSERT_TRUE(invocation);
    EXPECT_EQ(invocation->arguments, std::vector<std::string>{"https://example.invalid/sub"});
    EXPECT_FALSE(parse("/test @alias_bot_other"));
    EXPECT_FALSE(parse("/test @inactive_bot"));
}

TEST(GuestInvocation, RequiresAStandaloneMention) {
    EXPECT_FALSE(inv("/test https://a.b/sub", "bot"));
    const auto parsed = inv("@bot /test https://a.b/sub", "bot");
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->command, "test");
    EXPECT_EQ(parsed->arguments, std::vector<std::string>{"https://a.b/sub"});
    EXPECT_EQ(parsed->actor_id, 1);
    ASSERT_TRUE(inv("@BOT /test", "bot"));
    EXPECT_EQ(inv("@BOT /test", "bot")->command, "test");
}

TEST(GuestInvocation, RejectsNonCommandsAndDisallowed) {
    EXPECT_FALSE(inv("@bot test", "bot"));
    EXPECT_FALSE(inv("@bot /invite", "bot"));
    EXPECT_FALSE(inv("@bot /ping", "bot"));
    EXPECT_FALSE(inv("@bot /foo", "bot"));
    EXPECT_FALSE(inv("@bot /test@otherbot", "bot"));
}

TEST(GuestInvocation, SplitsCommandAndOptions) {
    auto parsed = inv("@bot /test?include=US", "bot");
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->command, "test");
    EXPECT_TRUE(parsed->arguments.empty());
    EXPECT_EQ(parsed->options.value("include", Value()), Value("US"));

    parsed = inv("@bot /test a b", "bot");
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->arguments, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(parsed->text, "@bot /test a b");
}

TEST(GuestInvocation, PassesThroughReplyAndDocument) {
    bot::TaskDocument doc{"FILE", std::nullopt};
    const auto parsed = bot::parse_guest_invocation("@bot /test", {"bot"}, 7, "https://r.b/sub", doc, allowed());
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->reply_text, "https://r.b/sub");
    ASSERT_TRUE(parsed->document);
    EXPECT_EQ(parsed->document->file_id, "FILE");
    EXPECT_FALSE(parsed->document->file_unique_id);
    EXPECT_EQ(parsed->actor_id, 7);
}

TEST(GuestInvocation, UsesConfiguredRuleCommands) {
    KoiConfig config;
    config.bot.commands = {command("maxhttp", "x")};
    const auto set = bot::allowed_guest_commands(config);
    const auto parsed = bot::parse_guest_invocation("@bot /maxhttp", {"bot"}, 1, std::nullopt, std::nullopt, set);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->command, "maxhttp");
}

TEST(GuestRealtime, OnlyBooleanTrueCounts) {
    EXPECT_TRUE(bot::command_realtime_requested(Value::parse(R"({"realtime": true})")));
    EXPECT_FALSE(bot::command_realtime_requested(Value::parse(R"({"realtime": false})")));
    EXPECT_FALSE(bot::command_realtime_requested(Value::parse(R"({"realtime": 1})")));
    EXPECT_FALSE(bot::command_realtime_requested(Value::parse(R"({"realtime": "true"})")));
    EXPECT_FALSE(bot::command_realtime_requested(Value::object()));
}

TEST(GuestRealtime, OptionOrRuntimeAsksForIt) {
    bot::TaskRequest request;
    EXPECT_FALSE(bot::realtime_requested(Value::object(), request));
    request.runtime.realtime = true;
    EXPECT_TRUE(bot::realtime_requested(Value::object(), request));
    request.runtime.realtime = false;
    EXPECT_TRUE(bot::realtime_requested(Value::parse(R"({"realtime": true})"), request));
}

TEST(GuestState, InitialStateProgressesLikePython) {
    bot::TaskRequest request;
    EXPECT_EQ(bot::initial_context_state(request), "selecting_slave");
    request.slaves.emplace_back();
    EXPECT_EQ(bot::initial_context_state(request), "selecting_sort");
    request.runtime.sort = "";
    EXPECT_EQ(bot::initial_context_state(request), "selecting_sort");
    request.runtime.sort = "订阅原序";
    EXPECT_EQ(bot::initial_context_state(request), "selecting_script");
    request.items.push_back(koipy::types::ItemType::base());
    EXPECT_EQ(bot::initial_context_state(request), "ready");
}

TEST(GuestState, ScheduleGuardBlocksInFlightStates) {
    EXPECT_FALSE(bot::can_schedule_execution("preparing"));
    EXPECT_FALSE(bot::can_schedule_execution("running"));
    EXPECT_FALSE(bot::can_schedule_execution("completed"));
    EXPECT_TRUE(bot::can_schedule_execution("ready"));
    EXPECT_TRUE(bot::can_schedule_execution("selecting_slave"));
    EXPECT_TRUE(bot::can_schedule_execution("failed"));
}

TEST(GuestLog, DisplayNameFallsBackToTitleThenDash) {
    EXPECT_EQ(bot::resolve_actor_display_name("Alice", "Chan"), "Alice");
    EXPECT_EQ(bot::resolve_actor_display_name(std::nullopt, "Chan"), "Chan");
    EXPECT_EQ(bot::resolve_actor_display_name("", "Chan"), "Chan");
    EXPECT_EQ(bot::resolve_actor_display_name(std::nullopt, std::nullopt), "-");
}

TEST(GuestLog, LineMatchesPythonFormat) {
    EXPECT_EQ(bot::format_guest_task_log(1, "alice", "Alice", -100, "abc", "*.b", "test"),
              "[guest] task submitted: actor=1 username=alice display_name=Alice chat=-100 task_id=abc site=*.b "
              "command=test");
    EXPECT_EQ(bot::format_guest_task_log(1, std::nullopt, "-", std::nullopt, "abc", "", std::nullopt),
              "[guest] task submitted: actor=1 username=- display_name=- chat=- task_id=abc site=- command=-");
}

TEST(GuestCallback, AlertsWhenNotSelecting) {
    Callback cb;
    auto s = session("ready");
    bot::TaskRequest request;
    EXPECT_EQ(cb(s, route(bot::GuestRouteKind::Ok), request).kind, Kind::Alert);
}

TEST(GuestCallback, CancelWorksInAnyStage) {
    Callback cb;
    auto s = session("selecting_script");
    bot::TaskRequest request;
    EXPECT_EQ(cb(s, route(bot::GuestRouteKind::Cancel), request).kind, Kind::Cancelled);
    EXPECT_EQ(s.state, "cancelled");
}

TEST(GuestCallback, SlaveToggleThenOkAdvancesToSort) {
    Callback cb;
    auto s = session("selecting_slave");
    s.selection.slave_options = {"s1"};
    bot::TaskRequest request;
    auto toggle = route(bot::GuestRouteKind::SlaveToggle);
    toggle.index = 0;
    EXPECT_EQ(cb(s, toggle, request), stay(bot::GuestStage::Slave));
    EXPECT_EQ(s.selection.slaves, std::vector<std::string>{"s1"});

    EXPECT_EQ(cb(s, route(bot::GuestRouteKind::Ok), request), advance(bot::GuestStage::Sort));
    ASSERT_EQ(request.slaves.size(), 1u);
    EXPECT_EQ(request.slaves[0].id, "s1");
    EXPECT_EQ(s.state, "selecting_sort");
}

TEST(GuestCallback, SlaveOkWithNothingPickedAlerts) {
    Callback cb;
    auto s = session("selecting_slave");
    bot::TaskRequest request;
    const auto out = cb(s, route(bot::GuestRouteKind::Ok), request);
    EXPECT_EQ(out.kind, Kind::Alert);
    EXPECT_NE(out.text.find("节点数量为空"), std::string::npos) << out.text;
}

TEST(GuestCallback, SortSelectionAdvancesToScript) {
    Callback cb;
    auto s = session("selecting_sort");
    bot::TaskRequest request;
    request.slaves.emplace_back();
    auto sort = route(bot::GuestRouteKind::Sort);
    sort.text = "rtt";
    EXPECT_EQ(cb(s, sort, request), advance(bot::GuestStage::Script));
    EXPECT_EQ(request.runtime.sort, "RTT升序");
    EXPECT_EQ(s.state, "selecting_script");
}

TEST(GuestCallback, ScriptToggleAndOkIsReady) {
    Callback cb;
    auto s = session("selecting_script");
    bot::TaskRequest request;
    request.slaves.emplace_back();
    request.runtime.sort = "RTT升序";
    auto toggle = route(bot::GuestRouteKind::ScriptToggle);
    toggle.index = 0;
    EXPECT_EQ(cb(s, toggle, request), stay(bot::GuestStage::Script));
    EXPECT_TRUE(s.selection.selected.contains("TEST_PING_RTT"));

    EXPECT_EQ(cb(s, route(bot::GuestRouteKind::Ok), request).kind, Kind::Ready);
    EXPECT_EQ(s.state, "ready");
    EXPECT_FALSE(request.items.empty());
}

TEST(GuestCallback, ScriptOkWithNothingPickedAlerts) {
    Callback cb;
    auto s = session("selecting_script");
    bot::TaskRequest request;
    const auto out = cb(s, route(bot::GuestRouteKind::Ok), request);
    EXPECT_EQ(out.kind, Kind::Alert);
    EXPECT_NE(out.text.find("任务提交失败"), std::string::npos) << out.text;
}

TEST(GuestCallback, QuickAllIsReady) {
    Callback cb;
    auto s = session("selecting_script");
    bot::TaskRequest request;
    request.slaves.emplace_back();
    request.runtime.sort = "RTT升序";
    auto quick = route(bot::GuestRouteKind::Quick);
    quick.text = "all";
    EXPECT_EQ(cb(s, quick, request).kind, Kind::Ready);
    EXPECT_FALSE(request.items.empty());
}

TEST(GuestCallback, ScriptPageStays) {
    Callback cb;
    auto s = session("selecting_script");
    bot::TaskRequest request;
    auto page = route(bot::GuestRouteKind::ScriptPage);
    page.page = 3;
    EXPECT_EQ(cb(s, page, request), stay(bot::GuestStage::Script));
    EXPECT_EQ(s.selection.script_page, 3);
}
