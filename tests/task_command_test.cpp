// Tests for the task commands (bot/src/command/impls/task.rs): task_stub's
// four-stage flow (backend, sort, test items, submit), invitations, replied
// documents and /re.
#include <gtest/gtest.h>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/command.hpp"
#include "koipy/bot/executor.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/languages.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"
#include "koipy/value.hpp"

namespace bot = koipy::bot;
using koipy::config::KoiConfig;

namespace {

// Only lets task_stub take its real branches, as upstream's Noop does.
class Noop final : public bot::TaskExecutor {
public:
    bot::TaskPlan plan(const bot::MessageContext&, const bot::AppState&, std::string_view,
                       const std::vector<std::string>&, const koipy::Value&) const override {
        throw std::runtime_error("noop");
    }
    bot::TaskResult execute(bot::TaskRequest&, std::string_view, std::string_view) const override { return {}; }
};

constexpr const char* SLAVE_YAML = "type: miaospeed\nid: local\naddress: 127.0.0.1:8765\ntoken: t\ncomment: 本地\n";

std::unique_ptr<bot::AppState> state_with(KoiConfig config) {
    auto st = std::make_unique<bot::AppState>(std::move(config), bot::builtin_language());
    st->set_task_executor(std::make_shared<Noop>());
    return st;
}

std::unique_ptr<bot::AppState> state_with_slaves() {
    KoiConfig config;
    config.slaveConfig.slaves = std::vector<koipy::Value>{koipy::load_yaml(SLAVE_YAML)};
    return state_with(std::move(config));
}

bot::MessageContext ctx_at(std::string text, std::int64_t chat_id, std::int32_t message_id) {
    bot::MessageContext c;
    c.chat_id = chat_id;
    c.sender_id = 2;
    c.message_id = message_id;
    c.text = std::move(text);
    return c;
}

bot::MessageContext ctx(std::string text) { return ctx_at(std::move(text), 1, 3); }

std::string lang(const bot::AppState& st, std::string_view key) {
    const std::string* s = st.language()->get(key);
    return s ? *s : std::string();
}

const bot::action::ReplyKeyboard& first_keyboard(const std::vector<bot::Action>& actions) {
    EXPECT_FALSE(actions.empty());
    auto* kb = std::get_if<bot::action::ReplyKeyboard>(&actions.at(0));
    if (!kb) throw std::runtime_error("expected a keyboard reply");
    return *kb;
}

// AppState is per test; the invitation deduplication table is process-wide.
struct ScopedSelection {
    std::string key;
    std::optional<bot::SelectionCache> previous;
    explicit ScopedSelection(const bot::MessageContext& ctx)
        : key(std::to_string(ctx.chat_id) + ":" + std::to_string(ctx.message_id)) {
        previous = bot::selection_cache(key);
        bot::remove_selection_cache(key);
    }
    ~ScopedSelection() {
        if (previous) bot::set_selection_cache(key, std::move(*previous));
        else bot::remove_selection_cache(key);
    }
    ScopedSelection(const ScopedSelection&) = delete;
    ScopedSelection& operator=(const ScopedSelection&) = delete;
};

}  // namespace

TEST(TaskCommand, InviteSkipsScriptStageAndStartsInvite) {
    auto st = state_with_slaves();
    auto c = ctx_at("/invite?slave=local&sort=订阅原序 test", 23, 1);
    ScopedSelection guard(c);
    auto actions = bot::handlers::task_stub(c, *st);
    ASSERT_FALSE(actions.empty());
    EXPECT_TRUE(std::holds_alternative<bot::action::InviteStart>(actions[0]));
}

TEST(TaskCommand, InviteSessionTargetsRepliedUser) {
    auto st = state_with_slaves();
    auto c = ctx_at("/invite?slave=local&sort=订阅原序 test", 24, 1);
    ScopedSelection guard(c);
    c.chat_kind = bot::ChatKind::Group;
    c.reply_to_message_id = 41;
    c.reply_to_sender_id = 777;
    auto actions = bot::handlers::task_stub(c, *st);
    ASSERT_FALSE(actions.empty());
    auto* start = std::get_if<bot::action::InviteStart>(&actions[0]);
    ASSERT_NE(start, nullptr);
    EXPECT_EQ(start->target_user_id, 777);
    EXPECT_EQ(start->owner_id, 2);
}

TEST(TaskCommand, InviteDoesNotRequireSubscriptionUrl) {
    auto st = state_with_slaves();
    auto c = ctx_at("/invite test", 21, 1);
    ScopedSelection guard(c);
    auto actions = bot::handlers::task_stub(c, *st);
    ASSERT_EQ(actions.size(), 1u);
    std::string text;
    if (auto* r = std::get_if<bot::action::Reply>(&actions[0])) text = r->text;
    if (auto* r = std::get_if<bot::action::ReplyKeyboard>(&actions[0])) text = r->text;
    EXPECT_EQ(text.find("无法从消息的参数中获取到订阅"), std::string::npos) << text;
}

TEST(TaskCommand, ReplyDocumentSuppliesTgSource) {
    auto st = state_with_slaves();
    bot::store_reply_document(8001, 99, 123456);
    auto c = ctx_at("/test?slave=local&sort=订阅原序", 8001, 1);
    c.reply_to_message_id = 99;
    EXPECT_FALSE(bot::handlers::task_stub(c, *st).empty());
    auto cached = bot::selection_cache("8001:1");
    ASSERT_TRUE(cached && cached->request);
    EXPECT_EQ(cached->request->task.url, "tg://123456");
    EXPECT_EQ(cached->request->task.messageID, std::optional<std::int64_t>(99));
}

TEST(TaskCommand, ReplyDocumentKeepsPositionalFilters) {
    auto st = state_with_slaves();
    bot::store_reply_document(8002, 99, 123457);
    auto c = ctx_at("/test?slave=local&sort=订阅原序 HK JP", 8002, 1);
    c.reply_to_message_id = 99;
    EXPECT_FALSE(bot::handlers::task_stub(c, *st).empty());
    auto cached = bot::selection_cache("8002:1");
    ASSERT_TRUE(cached && cached->request);
    EXPECT_EQ(cached->request->task.url, "tg://123457");
    EXPECT_EQ(cached->request->runtime.includeFilter, "HK");
    EXPECT_EQ(cached->request->runtime.excludeFilter, "JP");
}

TEST(TaskCommand, RepeatTaskWithoutCacheRepliesError7) {
    bot::AppState st(KoiConfig{}, bot::builtin_language());
    auto c = ctx("/re");
    c.sender_id = 987654;  // unique, so no other test's cache entry is hit
    auto actions = bot::handlers::repeat_task(c, st);
    ASSERT_EQ(actions.size(), 1u);
    auto* r = std::get_if<bot::action::Reply>(&actions[0]);
    ASSERT_NE(r, nullptr);
    EXPECT_NE(r->text.find("无法找到您的测试数据"), std::string::npos) << r->text;
}

TEST(TaskCommand, RepeatTaskSubmitsCachedRequest) {
    bot::AppState st(KoiConfig{}, bot::builtin_language());
    bot::TaskRequest cached;
    cached.task.taskID = "old-id";
    cached.task.creator = 2;
    cached.task.url = "https://a.b/sub";
    cached.task.site = "a.b";
    bot::store_slave_request(2, cached);

    auto actions = bot::handlers::repeat_task(ctx("/re"), st);
    ASSERT_EQ(actions.size(), 1u);
    auto* submit = std::get_if<bot::action::SubmitPreparedTask>(&actions[0]);
    ASSERT_NE(submit, nullptr);
    ASSERT_NE(submit->request, nullptr);
    EXPECT_EQ(submit->request->task.url, "https://a.b/sub");
    EXPECT_NE(submit->request->task.taskID, "old-id");
    EXPECT_EQ(submit->request->task.chatID, std::optional<std::int64_t>(1));
}

TEST(TaskCommand, ReIsRegisteredForUsers) {
    auto registry = bot::Registry::with_all();
    EXPECT_TRUE(registry.get("re").has_value());
}

TEST(TaskCommand, ReturnsNotIntegratedWithoutExecutor) {
    bot::AppState st(KoiConfig{}, bot::builtin_language());
    auto actions = bot::handlers::task_stub(ctx("/test https://a.b/sub"), st);
    EXPECT_EQ(actions, std::vector<bot::Action>{bot::plain(std::string(bot::TASK_NOT_INTEGRATED))});
}

TEST(TaskCommand, WithoutSlavesReportsNotFound) {
    auto st = state_with(KoiConfig{});
    auto actions = bot::handlers::task_stub(ctx_at("/test https://a.b/sub", 10, 1), *st);
    ASSERT_EQ(actions.size(), 1u);
    EXPECT_TRUE(std::holds_alternative<bot::action::Reply>(actions[0]));
}

TEST(TaskCommand, ShowsSlaveSelector) {
    auto st = state_with_slaves();
    auto actions = bot::handlers::task_stub(ctx_at("/test https://a.b/sub", 11, 1), *st);
    const auto& kb = first_keyboard(actions);
    EXPECT_EQ(kb.text, lang(*st, "slave_select"));
    ASSERT_FALSE(kb.buttons.empty());
    EXPECT_EQ(kb.buttons[0][0].callback_data, "/api/gsid?c=local");
    auto entry = bot::selection_cache("11:1");
    ASSERT_TRUE(entry);
    EXPECT_TRUE(entry->request.has_value());
    EXPECT_FALSE(entry->slave.has_value());
}

TEST(TaskCommand, ShowsSortSelector) {
    auto st = state_with_slaves();
    auto actions = bot::handlers::task_stub(ctx_at("/test?slave=local https://a.b/sub", 12, 1), *st);
    EXPECT_EQ(first_keyboard(actions).text, lang(*st, "sort_select"));
    auto entry = bot::selection_cache("12:1");
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->slave, std::optional<std::string>("local"));
    EXPECT_FALSE(entry->sort.has_value());
}

TEST(TaskCommand, ShowsScriptSelector) {
    auto st = state_with_slaves();
    auto actions = bot::handlers::task_stub(ctx_at("/test?slave=local&sort=origin https://a.b/sub", 13, 1), *st);
    EXPECT_EQ(first_keyboard(actions).text, lang(*st, "script_select"));
    auto entry = bot::selection_cache("13:1");
    ASSERT_TRUE(entry);
    EXPECT_TRUE(entry->sort.has_value());
    EXPECT_TRUE(entry->selected.empty());
}

TEST(TaskCommand, SubmitsWhenComplete) {
    auto st = state_with_slaves();
    auto actions = bot::handlers::task_stub(ctx_at("/analyze?slave=local https://a.b/sub", 14, 1), *st);
    ASSERT_FALSE(actions.empty());
    auto* submit = std::get_if<bot::action::SubmitTask>(&actions[0]);
    ASSERT_NE(submit, nullptr);
    EXPECT_EQ(submit->command, "analyze");
}

TEST(TaskCommand, TopoSubmitsWithoutItemSelector) {
    auto st = state_with_slaves();
    auto actions = bot::handlers::task_stub(ctx_at("/topo?slave=local https://a.b/sub", 16, 1), *st);
    ASSERT_FALSE(actions.empty());
    EXPECT_TRUE(std::holds_alternative<bot::action::SubmitTask>(actions[0]));
}

TEST(TaskCommand, RuleScriptOverridesItemSelector) {
    auto config = KoiConfig::from_yaml_str(
        "slaveConfig:\n  slaves:\n    - type: miaospeed\n      id: local\n      address: 127.0.0.1:8765\n"
        "      token: t\n      comment: 本地\n"
        "rules:\n  - name: myrule\n    url: https://a.b/sub\n    script:\n      - TEST_PING_RTT\n"
        "    slaveid:\n      - local\n    owner: 2\n    runtime:\n      sort: origin\n");
    auto st = state_with(std::move(config));
    auto actions = bot::handlers::task_stub(ctx_at("/test myrule", 18, 1), *st);
    ASSERT_FALSE(actions.empty());
    EXPECT_TRUE(std::holds_alternative<bot::action::SubmitTask>(actions[0]));
}

TEST(TaskCommand, UsesMultiSelectorForUser) {
    KoiConfig config;
    config.user = {koipy::Value(2)};
    config.slaveConfig.slaves = std::vector<koipy::Value>{koipy::load_yaml(SLAVE_YAML)};
    auto st = state_with(std::move(config));
    auto actions = bot::handlers::task_stub(ctx_at("/test https://a.b/sub", 15, 1), *st);
    const auto& kb = first_keyboard(actions);
    EXPECT_EQ(kb.text, lang(*st, "slave_multi_select"));
    ASSERT_FALSE(kb.buttons.empty());
    const auto& last = kb.buttons.back();
    ASSERT_GE(last.size(), 2u);
    EXPECT_EQ(last[0].callback_data, bot::api::CANCEL);
    EXPECT_EQ(last[1].callback_data, bot::api::SLAVE_MULTI_OK);
}
