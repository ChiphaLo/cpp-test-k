// Tests for the Telegram update loop (bot/src/telegram/mod.rs) and the
// delete queue (bot/src/queue, bot/src/cron.rs) against a fake client.
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/command.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/speed_controls.hpp"
#include "koipy/bot/executor.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/languages.hpp"
#include "koipy/bot/rule_selector.hpp"
#include "koipy/strutil.hpp"
#include "koipy/bot/queue.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/error.hpp"
#include "koipy/telegram/callback.hpp"
#include "koipy/telegram/runner.hpp"
#include "koipy/telegram/transport.hpp"
#include "koipy/value.hpp"

namespace bot = koipy::bot;
namespace tg = koipy::telegram;

namespace {

struct Call {
    std::string kind;
    std::int64_t chat_id = 0;
    std::int32_t message_id = 0;
    std::optional<std::int32_t> reply_to;
    std::string text;
    bool has_entities = false;
    bot::Keyboard buttons;
};

class FakeTransport : public tg::Transport {
public:
    std::deque<tg::Update> updates;
    std::vector<Call> calls;
    std::map<std::pair<std::int64_t, std::int32_t>, tg::ReplyInfo> replies;
    std::map<std::pair<std::int64_t, std::int32_t>, std::int64_t> dates;
    std::optional<std::string> document_bytes;
    tg::BotIdentity identity{777, "KoiBot", {"KoiBot", "koibot", "OtherAlias"}, "Koi"};
    std::int64_t now = 1000;
    std::int32_t next_id = 100;
    std::set<std::int32_t> protected_ids;  // messages sent with protect_content
    bool fail_sends = false;
    std::atomic<std::size_t> handed_out{0};  // read by other threads in tests

    std::optional<tg::Update> poll(std::chrono::milliseconds) override {
        if (updates.empty()) return std::nullopt;
        tg::Update u = updates.front();
        updates.pop_front();
        ++handed_out;
        return u;
    }
    tg::BotIdentity me() override { return identity; }

    tg::SentMessage send_text(std::int64_t chat_id, std::optional<std::int32_t> reply_to,
                              const tg::FormattedText& text, const bot::Keyboard* buttons,
                              bool protect_content = false) override {
        if (fail_sends) throw koipy::Error::transport("send refused");
        const std::int32_t id = next_id++;
        if (protect_content) protected_ids.insert(id);
        dates[{chat_id, id}] = now;
        calls.push_back({"send", chat_id, id, reply_to, text.text, !text.entities.empty(),
                         buttons ? *buttons : bot::Keyboard{}});
        return {chat_id, id};
    }
    void edit_text(std::int64_t chat_id, std::int32_t msg_id, const tg::FormattedText& text,
                   const bot::Keyboard* buttons) override {
        calls.push_back({"edit", chat_id, msg_id, std::nullopt, text.text, !text.entities.empty(),
                         buttons ? *buttons : bot::Keyboard{}});
    }
    void edit_reply_markup(std::int64_t chat_id, std::int32_t msg_id, const bot::Keyboard* buttons) override {
        calls.push_back({"markup", chat_id, msg_id, std::nullopt, "", false, buttons ? *buttons : bot::Keyboard{}});
    }
    tg::SentMessage send_file(std::int64_t chat_id, std::optional<std::int32_t> reply_to,
                              const std::optional<std::string>& path, const std::string& data,
                              const std::string& name, const std::optional<tg::FormattedText>& caption,
                              bool as_document, bool protect_content = false) override {
        const std::int32_t id = next_id++;
        if (protect_content) protected_ids.insert(id);
        dates[{chat_id, id}] = now;
        calls.push_back({as_document ? "document" : "photo", chat_id, id, reply_to,
                         (path ? *path : name + ":" + data) + "|" + (caption ? caption->text : ""), false, {}});
        return {chat_id, id};
    }
    void edit_photo(std::int64_t chat_id, std::int32_t msg_id, const std::string& data, const std::string& name,
                    const tg::FormattedText& caption) override {
        calls.push_back({"edit_photo", chat_id, msg_id, std::nullopt, name + ":" + std::to_string(data.size()) + "|" +
                                                                          caption.text,
                         false, {}});
    }
    void delete_message(std::int64_t chat_id, std::int32_t msg_id, bool) override {
        dates.erase({chat_id, msg_id});
        calls.push_back({"delete", chat_id, msg_id, std::nullopt, "", false, {}});
    }
    std::optional<std::int64_t> message_date(std::int64_t chat_id, std::int32_t msg_id) override {
        auto it = dates.find({chat_id, msg_id});
        if (it == dates.end()) return std::nullopt;
        return it->second;
    }
    void send_chat_action(std::int64_t chat_id, bool) override {
        calls.push_back({"action", chat_id, 0, std::nullopt, "", false, {}});
    }
    void answer_callback(const std::string& query_id, const std::string& text, bool) override {
        calls.push_back({"answer", 0, 0, std::nullopt, query_id + "|" + text, false, {}});
    }
    void leave_chat(std::int64_t chat_id) override {
        calls.push_back({"leave", chat_id, 0, std::nullopt, "", false, {}});
    }
    std::optional<tg::ReplyInfo> get_reply(std::int64_t chat_id, std::int32_t msg_id) override {
        calls.push_back({"get_reply", chat_id, msg_id, std::nullopt, "", false, {}});
        auto it = replies.find({chat_id, msg_id});
        if (it == replies.end()) return std::nullopt;
        return it->second;
    }
    std::string download(const tg::IncomingDocument&) override {
        if (!document_bytes) throw koipy::Error::transport("no file");
        return *document_bytes;
    }
    tg::FormattedText parse_html(std::string_view text) override { return {"<html>" + std::string(text), {}}; }
    tg::FormattedText parse_markdown(std::string_view text) override { return {"<md>" + std::string(text), {}}; }
    std::vector<bot::TgBotCommand> commands;
    bool fail_commands = false;
    std::vector<bot::TgBotCommand> get_commands() override {
        calls.push_back({"get_commands", 0, 0, std::nullopt, "", false, {}});
        if (fail_commands) throw koipy::Error::transport("no commands");
        return commands;
    }
    void set_commands(const std::vector<bot::TgBotCommand>& list) override {
        calls.push_back({"set_commands", 0, 0, std::nullopt, "", false, {}});
        commands = list;
    }
    double ping() override {
        calls.push_back({"ping", 0, 0, std::nullopt, "", false, {}});
        return 0.042;
    }
    // Guest queries: "guest_answer" records the article, "inline_edit" and
    // "inline_media" the edits; the inline message id goes in text before '|'.
    bool fail_guest_answer = false;
    std::string answer_guest_query(std::int64_t query_id, const std::string& title, const tg::FormattedText& text,
                                   const bot::Keyboard* buttons) override {
        if (fail_guest_answer) throw koipy::Error::transport("answer refused");
        calls.push_back({"guest_answer", 0, 0, std::nullopt, std::to_string(query_id) + "|" + title + "|" + text.text,
                         !text.entities.empty(), buttons ? *buttons : bot::Keyboard{}});
        return "inline-" + std::to_string(query_id);
    }
    void edit_inline_text(const std::string& inline_message_id, const tg::FormattedText& text,
                          const bot::Keyboard* buttons) override {
        calls.push_back({"inline_edit", 0, 0, std::nullopt, inline_message_id + "|" + text.text,
                         !text.entities.empty(), buttons ? *buttons : bot::Keyboard{}});
    }
    void edit_inline_media(const std::string& inline_message_id, const std::string& data, const std::string& name,
                           const tg::FormattedText& caption, bool as_document) override {
        calls.push_back({"inline_media", 0, 0, std::nullopt,
                         inline_message_id + "|" + name + ":" + std::to_string(data.size()) + "|" + caption.text +
                             (as_document ? "|document" : "|photo"),
                         false, {}});
    }
    std::map<std::int64_t, std::string> usernames, display_names;
    std::map<std::pair<std::int64_t, std::int32_t>, std::string> message_texts;
    std::optional<std::string> message_text(std::int64_t chat_id, std::int32_t msg_id) override {
        auto it = message_texts.find({chat_id, msg_id});
        if (it == message_texts.end()) return std::nullopt;
        return it->second;
    }
    std::optional<std::string> chat_username(std::int64_t chat_id) override {
        auto it = usernames.find(chat_id);
        if (it == usernames.end()) return std::nullopt;
        return it->second;
    }
    std::optional<std::string> user_display_name(std::int64_t user_id) override {
        auto it = display_names.find(user_id);
        if (it == display_names.end()) return std::nullopt;
        return it->second;
    }

    std::vector<Call> of(const std::string& kind) const {
        std::vector<Call> out;
        for (const auto& c : calls) {
            if (c.kind == kind) out.push_back(c);
        }
        return out;
    }
};

class FakeClock : public bot::Clock {
public:
    std::int64_t now = 1000;
    std::int64_t now_secs() const override { return now; }
};

tg::IncomingMessage msg(std::string text, std::int64_t sender = 42, std::int32_t id = 5) {
    tg::IncomingMessage m;
    m.ctx.chat_id = sender;
    m.ctx.sender_id = sender;
    m.ctx.message_id = id;
    m.ctx.text = std::move(text);
    return m;
}

koipy::config::KoiConfig admin_config(std::int64_t admin = 42) {
    koipy::config::KoiConfig config;
    config.admin = {koipy::Value(admin)};
    return config;
}

// Tests press buttons back to back, so the per-user button interval is off
// unless a test sets bot.echoLimit itself (see CallbackPressesAreRateLimited).
koipy::config::KoiConfig without_button_limit(koipy::config::KoiConfig config) {
    if (config.bot.echoLimit == koipy::config::KoiConfig{}.bot.echoLimit) config.bot.echoLimit = 0;
    return config;
}

struct Fixture {
    FakeTransport transport;
    FakeClock clock;
    bot::AppState state;
    bot::PermissiveGate gate;
    tg::BotRunner runner;

    explicit Fixture(koipy::config::KoiConfig config = admin_config(),
                     bot::Registry registry = bot::Registry::with_all())
        : state(without_button_limit(std::move(config)), bot::builtin_language()),
          runner(transport, state, std::move(registry), gate, clock) {
        runner.start();
    }
};

// A test handler that records the context the runner passed in.
bot::MessageContext g_seen;
std::vector<bot::Action> record_handler(const bot::MessageContext& ctx, bot::AppState&) {
    g_seen = ctx;
    return {bot::plain("ok")};
}

}  // namespace

TEST(TelegramRunner, StartStoresIdentityAndDistinctUsernames) {
    Fixture f;
    EXPECT_EQ(f.state.bot_id(), 777);
    EXPECT_EQ(f.state.bot_username(), "KoiBot");
    EXPECT_EQ(f.runner.bot_usernames(), (std::vector<std::string>{"KoiBot", "OtherAlias"}));
}

TEST(TelegramRunner, CommandRepliesToTheMessage) {
    Fixture f;
    EXPECT_FALSE(f.runner.handle_update(msg("/version")));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_EQ(sends[0].chat_id, 42);
    EXPECT_EQ(sends[0].reply_to, 5);
    // Default parse mode is strict koipy Markdown: `3.0.0` becomes a code entity.
    EXPECT_NE(sends[0].text.find("3.0.0"), std::string::npos);
    EXPECT_EQ(sends[0].text.find('`'), std::string::npos) << sends[0].text;
    EXPECT_TRUE(sends[0].has_entities);
}

TEST(TelegramRunner, OutgoingAndPlainTextAreIgnored) {
    Fixture f;
    auto out = msg("/version");
    out.outgoing = true;
    f.runner.handle_update(out);
    f.runner.handle_update(msg("hello there"));
    EXPECT_TRUE(f.transport.calls.empty());
}

TEST(TelegramRunner, DeniedCommandSendsEphemeralReplyThatCronDeletes) {
    Fixture f;
    f.runner.handle_update(msg("/reload", 9));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_EQ(f.runner.delete_queue().len(), 1u);

    f.clock.now = 1010;  // date + 10 is not yet in the past
    f.runner.cron_tick();
    EXPECT_TRUE(f.transport.of("delete").empty());
    EXPECT_EQ(f.runner.delete_queue().len(), 1u);

    f.clock.now = 1011;
    f.runner.cron_tick();
    auto deletes = f.transport.of("delete");
    ASSERT_EQ(deletes.size(), 1u);
    EXPECT_EQ(deletes[0].message_id, sends[0].message_id);
    EXPECT_TRUE(f.runner.delete_queue().is_empty());
}

TEST(TelegramRunner, KillmeAndRestartStopTheLoop) {
    {
        Fixture f;
        f.transport.updates.push_back(msg("/killme"));
        f.transport.updates.push_back(msg("/version"));
        std::atomic<bool> stop{false};
        tg::RunOutcome out = f.runner.run(stop);
        EXPECT_TRUE(out.by_command);
        EXPECT_FALSE(out.restart);
        ASSERT_EQ(f.transport.of("send").size(), 1u);  // the bye text; /version never ran
        EXPECT_EQ(f.transport.updates.size(), 1u);
    }
    {
        Fixture f;
        f.transport.updates.push_back(msg("/restart"));
        std::atomic<bool> stop{false};
        tg::RunOutcome out = f.runner.run(stop);
        EXPECT_TRUE(out.by_command);
        EXPECT_TRUE(out.restart);
    }
}

TEST(TelegramRunner, StopFlagEndsTheLoopAndSendErrorsAreSurvived) {
    Fixture f;
    f.transport.fail_sends = true;
    f.transport.updates.push_back(msg("/version"));
    std::atomic<bool> stop{false};
    std::thread stopper([&] {
        while (f.transport.handed_out.load() == 0) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        stop = true;
    });
    tg::RunOutcome out = f.runner.run(stop);
    stopper.join();
    EXPECT_FALSE(out.by_command);
}

TEST(TelegramRunner, ReplyInfoIsFilledForCommands) {
    bot::Registry registry = bot::Registry::with_builtins();
    registry.register_command("probe", record_handler, bot::Access::tourist());
    Fixture f(admin_config(), std::move(registry));
    f.transport.replies[{42, 4}] = tg::ReplyInfo{777, "quoted text"};

    auto m = msg("/probe");
    m.ctx.reply_to_message_id = 4;
    f.runner.handle_update(m);
    EXPECT_EQ(g_seen.reply_to_sender_id, 777);
    EXPECT_TRUE(g_seen.replies_to_bot);
    EXPECT_EQ(g_seen.reply_text, "quoted text");

    // Plain messages never cost a lookup.
    auto plain = msg("just chatting");
    plain.ctx.reply_to_message_id = 4;
    const auto before = f.transport.of("get_reply").size();
    f.runner.handle_update(plain);
    EXPECT_EQ(f.transport.of("get_reply").size(), before);
}

TEST(TelegramRunner, ConfigUpdateFromAdminReplacesConfig) {
    Fixture f;
    f.transport.document_bytes = "admin:\n  - 42\nbot:\n  parseMode: HTML\n";
    auto m = msg("#koipy_config_update");
    m.document = tg::IncomingDocument{"file-1", "config.yaml", 40};
    f.runner.handle_update(m);
    EXPECT_EQ(f.state.config()->bot.parseMode, "HTML");
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_EQ(edits[0].text, f.state.language()->get_or("reload_ok2", "") + "\n");
    EXPECT_NE(edits[0].text, "\n");
    ASSERT_EQ(edits[0].buttons.size(), 1u);
    EXPECT_EQ(edits[0].buttons[0][0].callback_data, "/api/config/reloadPage");

    // The new parse mode applies to the next reply.
    f.runner.handle_update(msg("/version"));
    EXPECT_EQ(f.transport.of("send").back().text.rfind("<html>", 0), 0u);
}

TEST(TelegramRunner, ConfigUpdateReportsErrorsAndIgnoresNonAdmins) {
    Fixture f;
    auto m = msg("#koipy_config_update");
    f.runner.handle_update(m);  // no document attached
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_NE(edits[0].text.find("无法读取上传的配置文件"), std::string::npos) << edits[0].text;
    EXPECT_TRUE(edits[0].buttons.empty());

    Fixture g;
    g.runner.handle_update(msg("#koipy_config_update", 9));
    EXPECT_TRUE(g.transport.calls.empty());
}

TEST(TelegramRunner, AboutUsesFallbackTextWithButtons) {
    Fixture f;
    f.runner.handle_update(msg("/about"));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_NE(sends[0].text.find("koipy-cpp"), std::string::npos);
    EXPECT_FALSE(sends[0].buttons.empty());
}

TEST(TelegramRunner, CallbacksAreAcknowledged) {
    Fixture f;
    tg::CallbackQuery q;
    q.query_id = "q1";
    q.data = "/api/close";
    f.runner.handle_update(q);
    auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_EQ(answers[0].text, "q1|");
}

TEST(TelegramRunner, LeaveChatAndDocumentActions) {
    Fixture f;
    f.runner.handle_update(msg("/leave -100123"));
    auto leaves = f.transport.of("leave");
    ASSERT_EQ(leaves.size(), 1u);
    EXPECT_EQ(leaves[0].chat_id, -100123);
}

TEST(TelegramRunner, TaskHelpers) {
    koipy::config::KoiConfig config;
    EXPECT_TRUE(tg::is_task_command("test", config));
    EXPECT_FALSE(tg::is_task_command("start", config));
    EXPECT_TRUE(tg::needs_reply_text("re", config));
    EXPECT_TRUE(tg::needs_reply_text("speed", config));
}

TEST(TelegramOps, ParseModes) {
    koipy::config::KoiConfig config;
    EXPECT_EQ(tg::resolve_parse_mode(config), tg::ParseMode::Markdown);
    for (auto [raw, mode] : std::vector<std::pair<std::string, tg::ParseMode>>{
             {"DEFAULT", tg::ParseMode::Default},
             {"MARKDOWN", tg::ParseMode::Markdown},
             {"HTML", tg::ParseMode::Html},
             {"DISABLED", tg::ParseMode::Disabled},
             {"html", tg::ParseMode::Default}}) {
        config.bot.parseMode = raw;
        EXPECT_EQ(tg::resolve_parse_mode(config), mode) << raw;
    }
    FakeTransport t;
    tg::TelegramOps ops(t, tg::ParseMode::Disabled);
    EXPECT_EQ(ops.parse_plain("  **x**  ").text, "**x**");
    ops.set_parse_mode(tg::ParseMode::Markdown);
    EXPECT_EQ(ops.parse_plain("**x**").text, "x");
    EXPECT_EQ(ops.build_input("<b>x</b>", bot::Format::Html).text, "<html><b>x</b>");
    EXPECT_EQ(ops.build_input("x", bot::Format::Markdown).text, "<md>x");
}

// Ports of the upstream queue tests.
TEST(BotQueue, BoundedMapClearsWhenFull) {
    bot::BoundedOrderedMap<int, std::string> map(3);
    map.insert(1, "a");
    map.insert(2, "b");
    map.insert(3, "c");
    map.insert(4, "d");
    EXPECT_EQ(map.len(), 1u);
    EXPECT_TRUE(map.contains(4));
}

TEST(BotQueue, BoundedMapReplaceKeepsCapacity) {
    bot::BoundedOrderedMap<int, std::string> map(3);
    map.insert(1, "a");
    map.insert(2, "b");
    map.insert(1, "a2");
    map.insert(3, "c");
    ASSERT_NE(map.get(1), nullptr);
    EXPECT_EQ(*map.get(1), "a2");
    EXPECT_EQ(map.len(), 3u);
}

TEST(BotQueue, GroupLimitAtTwentyPerMinute) {
    bot::CronCounters counters;
    for (std::uint32_t i = 0; i < bot::BOT_PER_MINUTE_LIMIT; ++i) {
        EXPECT_TRUE(bot::group_rate_limit_ok(counters, 42, 1000));
    }
    EXPECT_FALSE(bot::group_rate_limit_ok(counters, 42, 1030));
    EXPECT_TRUE(bot::group_rate_limit_ok(counters, 42, 1000 + 61));
}

TEST(BotQueue, DeleteQueueMergesAndCaps) {
    bot::MessageDeleteQueue queue;
    queue.put(1, 2, 30, false);
    queue.put(1, 2, 10, true);
    queue.put(1, 3, 5, false);
    auto batch = queue.drain();
    ASSERT_EQ(batch.size(), 2u);
    EXPECT_EQ(batch[0], (bot::DeleteRequest{1, 2, 10, true}));
    EXPECT_EQ(batch[1], (bot::DeleteRequest{1, 3, 5, false}));

    for (int i = 0; i < 1005; ++i) queue.put(1, i, 1, false);
    EXPECT_EQ(queue.stats(), (std::pair<std::size_t, std::size_t>{1000, 5}));
    EXPECT_EQ(queue.take_batch().size(), bot::MESSAGE_BATCH_SIZE);
}

TEST(BotQueue, CronDropsRequestsForUnknownMessages) {
    FakeTransport t;
    FakeClock clock;
    tg::TelegramOps ops(t, tg::ParseMode::Markdown);
    bot::MessageDeleteQueue queue;
    queue.put(1, 99, 0, false);  // no date known: dropped, as upstream does
    bot::cron_delete_message(queue, ops, clock);
    EXPECT_TRUE(queue.is_empty());
    EXPECT_TRUE(t.of("delete").empty());
}

// ---- Speed-test jobs: worker thread, hand-off and drain ----

namespace {

class PlanningExecutor final : public bot::TaskExecutor {
public:
    std::string url;
    bot::TaskPlan plan(const bot::MessageContext& ctx, const bot::AppState&, std::string_view,
                       const std::vector<std::string>&, const koipy::Value&) const override {
        bot::TaskPlan p;
        auto& r = p.request;
        koipy::config::MiaoSpeedSlave slave;
        slave.id = "local";
        slave.address = "127.0.0.1:8765";
        slave.token = "t";
        r.slave = slave;
        r.merge_items({"TEST_PING_RTT"}, koipy::config::KoiConfig{});
        r.task.taskID = bot::new_task_id();
        r.task.url = url;
        r.task.site = "local";
        r.task.creator = ctx.sender_id;
        r.task.messageID = ctx.message_id;
        r.task.chatID = ctx.chat_id;
        r.runtime.output = "image";
        return p;
    }
    bot::TaskResult execute(bot::TaskRequest&, std::string_view, std::string_view) const override {
        bot::TaskResult result;
        result.data["节点名称"] = koipy::Value::array({"HK-01"});
        return result;
    }
};

}  // namespace

TEST(TelegramRunner, SubmittedTaskRunsOnWorkerAndEditsReceipt) {
    const auto dir = std::filesystem::temp_directory_path() / "koipy-runner-job";
    std::filesystem::create_directories(dir);
    const auto sub = dir / "sub.yaml";
    std::ofstream(sub) << "proxies:\n  - name: HK-01\n    type: ss\n    server: 1.2.3.4\n    port: 8388\n"
                          "    cipher: aes-256-gcm\n    password: pw\n";

    auto config = admin_config();
    config.slaveConfig.slaves = std::vector<koipy::Value>{
        koipy::load_yaml("type: miaospeed\nid: local\naddress: 127.0.0.1:8765\ntoken: t\ncomment: 本地\n")};
    Fixture f(std::move(config));
    f.state.set_resources_dir((std::filesystem::temp_directory_path() / "koipy-no-resources").string());
    auto executor = std::make_shared<PlanningExecutor>();
    // Tasks never read local files: serve the nodes from the subscription cache.
    executor->url = "https://koipy-runner-job.invalid/sub";
    koipy::bot::store_sub_raw(executor->url, std::string("proxies:\n  - name: HK-01\n    type: ss\n    server: 1.2.3.4\n    port: 8388\n"
        "    cipher: aes-256-gcm\n    password: pw\n"), koipy::bot::now_secs());
    f.runner.set_task_executor(executor);

    f.runner.handle_update(msg("/analyze?slave=local https://a.b/sub"));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);  // the receipt
    const std::int32_t receipt = sends[0].message_id;

    for (int i = 0; i < 500 && f.runner.active_jobs() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_EQ(f.runner.active_jobs(), 0u);
    EXPECT_TRUE(f.transport.of("edit").empty());  // nothing touches Telegram until the drain

    f.runner.drain_job_calls();
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_EQ(edits[0].message_id, receipt);
    // No drawing assets in this fixture: the report falls back to text with the reason.
    EXPECT_NE(edits[0].text.find("⚠️结果图生成失败"), std::string::npos) << edits[0].text;
    EXPECT_NE(edits[0].text.find("字体加载失败"), std::string::npos) << edits[0].text;
    std::filesystem::remove_all(dir);
}

TEST(TelegramRunner, RepeatWithoutHistoryRepliesError7) {
    auto config = admin_config();
    config.user = {koipy::Value(4242)};
    Fixture f(std::move(config));
    f.runner.handle_update(msg("/re", 4242));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_NE(sends[0].text.find("无法找到您的测试数据"), std::string::npos) << sends[0].text;
}

// ---- Button presses (telegram/callback.rs) ----

namespace {

tg::CallbackQuery press(std::string data, std::int32_t message_id, std::int64_t sender = 42) {
    tg::CallbackQuery q;
    q.query_id = "q";
    q.chat_id = 42;
    q.message_id = message_id;
    q.sender_id = sender;
    q.data = std::move(data);
    return q;
}

std::string lang_or(const bot::AppState& st, std::string_view key, std::string_view fallback) {
    return bot::lang_text_or(st, key, fallback);
}

std::string lang_of(const bot::AppState& st, std::string_view key) {
    const std::string* s = st.language()->get(key);
    return s ? *s : std::string();
}

koipy::config::KoiConfig config_with_slave() {
    auto config = admin_config();
    config.slaveConfig.slaves = std::vector<koipy::Value>{
        koipy::load_yaml("type: miaospeed\nid: local\naddress: 127.0.0.1:8765\ntoken: t\ncomment: 本地\n")};
    return config;
}

}  // namespace

TEST(TelegramCallback, SelectorPagesLeadToASubmittedTask) {
    const auto dir = std::filesystem::temp_directory_path() / "koipy-callback-job";
    std::filesystem::create_directories(dir);
    const auto sub = dir / "sub.yaml";
    std::ofstream(sub) << "proxies:\n  - name: HK-01\n    type: ss\n    server: 1.2.3.4\n    port: 8388\n"
                          "    cipher: aes-256-gcm\n    password: pw\n";

    Fixture f(config_with_slave());
    f.state.set_resources_dir((std::filesystem::temp_directory_path() / "koipy-no-resources").string());
    f.runner.set_task_executor(std::make_shared<PlanningExecutor>());

    // /test without options opens the backend selector, replying to the command.
    f.runner.handle_update(msg("/test https://a.b/sub", 42, 5));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    const std::int32_t selector = sends[0].message_id;
    EXPECT_EQ(sends[0].reply_to, 5);
    f.transport.replies[{42, selector}] = tg::ReplyInfo{42, "/test https://a.b/sub", 5};
    // Read the nodes from a local file instead of the network.
    auto cached = bot::selection_cache("42:5");
    ASSERT_TRUE(cached && cached->request);
    // Tasks never read local files: serve the nodes from the subscription cache.
    cached->request->task.url = "https://koipy-callback-job.invalid/sub";
    bot::store_sub_raw(cached->request->task.url, std::string("proxies:\n  - name: HK-01\n    type: ss\n    server: 1.2.3.4\n    port: 8388\n"
        "    cipher: aes-256-gcm\n    password: pw\n"), bot::now_secs());
    bot::set_selection_cache("42:5", *cached);

    f.runner.handle_update(press("/api/gsid?c=local", selector));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    // The text goes through the Markdown parser, so check the keyboard that came with it.
    EXPECT_EQ(edits[0].buttons, bot::sort_selector_buttons(*f.state.language()));
    EXPECT_EQ(bot::selection_cache("42:5")->slave, std::optional<std::string>("local"));

    f.runner.handle_update(press("/api/sort/origin", selector));
    edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 2u);
    ASSERT_FALSE(edits[1].buttons.empty());
    EXPECT_EQ(edits[1].buttons[0][0].callback_data.rfind("/api/script", 0), 0u) << edits[1].buttons[0][0].callback_data;
    EXPECT_TRUE(bot::selection_cache("42:5")->sort.has_value());

    // "Ping only" applies a preset and submits: the selector goes, a receipt replies to the command.
    f.runner.handle_update(press("/api/alive", selector));
    auto deletes = f.transport.of("delete");
    ASSERT_EQ(deletes.size(), 1u);
    EXPECT_EQ(deletes[0].message_id, selector);
    sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 2u);
    EXPECT_EQ(sends[1].reply_to, 5);
    const std::int32_t receipt = sends[1].message_id;
    EXPECT_FALSE(bot::selection_cache("42:5").has_value());

    for (int i = 0; i < 500 && f.runner.active_jobs() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_EQ(f.runner.active_jobs(), 0u);
    f.runner.drain_job_calls();
    edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 3u);
    EXPECT_EQ(edits[2].message_id, receipt);
    EXPECT_NE(edits[2].text.find("字体加载失败"), std::string::npos) << edits[2].text;
    EXPECT_EQ(f.transport.of("answer").size(), 3u);
    std::filesystem::remove_all(dir);
}

TEST(TelegramCallback, ScriptToggleOnlyChangesTheKeyboard) {
    Fixture f(config_with_slave());
    f.runner.set_task_executor(std::make_shared<PlanningExecutor>());
    f.runner.handle_update(msg("/test?slave=local&sort=origin https://a.b/sub", 42, 6));
    const std::int32_t selector = f.transport.of("send").at(0).message_id;
    f.transport.replies[{42, selector}] = tg::ReplyInfo{42, "", 6};

    f.runner.handle_update(press("/api/script?show=TEST_PING_RTT", selector));
    EXPECT_TRUE(f.transport.of("edit").empty());
    ASSERT_EQ(f.transport.of("markup").size(), 1u);
    EXPECT_EQ(bot::selection_cache("42:6")->selected, (std::set<std::string>{"TEST_PING_RTT"}));

    f.runner.handle_update(press("/api/script?action=okpage", selector));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_NE(edits[0].text.find("{'TEST_PING_RTT'}"), std::string::npos) << edits[0].text;
}

TEST(TelegramCallback, CancelClearsTheSelection) {
    Fixture f(config_with_slave());
    f.runner.set_task_executor(std::make_shared<PlanningExecutor>());
    f.runner.handle_update(msg("/test https://a.b/sub", 42, 7));
    const std::int32_t selector = f.transport.of("send").at(0).message_id;
    f.transport.replies[{42, selector}] = tg::ReplyInfo{42, "", 7};
    ASSERT_TRUE(bot::selection_cache("42:7").has_value());

    f.runner.handle_update(press("/api/cancel", selector));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_NE(edits[0].text.find("已取消"), std::string::npos) << edits[0].text;
    EXPECT_FALSE(bot::selection_cache("42:7").has_value());
}

TEST(TelegramCallback, EmptyMultiSelectionIsAnAlert) {
    Fixture f;
    f.runner.handle_update(press("/api/sm/ok", 300));
    auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_EQ(answers[0].text, "q|" + lang_of(f.state, "error_4"));
}

TEST(TelegramCallback, UnknownButtonsAlert) {
    Fixture f;
    f.runner.handle_update(press("/api/nothing-here", 300));
    f.runner.handle_update(press("/api/ok", 300));         // upstream's `_ =>` arm
    f.runner.handle_update(press("/api/g/x", 300));        // a guest button off an inline message: ignored
    auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 2u);
    EXPECT_NE(answers[0].text.find("未知的回调类型"), std::string::npos) << answers[0].text;
    EXPECT_NE(answers[1].text.find("未知的回调类型"), std::string::npos) << answers[1].text;
    EXPECT_TRUE(f.transport.of("edit").empty());
}

TEST(TelegramCallback, RealtimeToggleNeedsAUser) {
    Fixture f;
    f.runner.handle_update(press("/api/speed?action=realtime", 300, 9));
    auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_EQ(answers[0].text, "q|" + lang_of(f.state, "realtime3"));

    auto config = admin_config();
    config.user = {koipy::Value(9)};
    Fixture g(std::move(config));
    g.runner.handle_update(press("/api/speed?action=realtime", 301, 9));
    ASSERT_EQ(g.transport.of("markup").size(), 1u);
    EXPECT_TRUE(bot::realtime_enabled(42, 301));
    bot::clear_realtime_state(42, 301);
}

TEST(TelegramCallback, StopWithoutConnectionRepliesCancelled) {
    Fixture f;
    f.runner.handle_update(press("/api/speed?action=stop", 302));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_EQ(sends[0].reply_to, 302);
    ASSERT_EQ(f.transport.of("markup").size(), 1u);
    EXPECT_TRUE(f.transport.of("markup")[0].buttons.empty());
}

TEST(TelegramCallback, ReloadPageOffersBothChoicesAndReloadNeedsAFile) {
    Fixture f;
    f.runner.handle_update(press("/api/config/reloadPage", 303));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    ASSERT_EQ(edits[0].buttons.size(), 1u);
    ASSERT_EQ(edits[0].buttons[0].size(), 2u);
    EXPECT_EQ(edits[0].buttons[0][0].callback_data, bot::api::CFG_SAVE_AND_RELOAD);
    EXPECT_EQ(edits[0].buttons[0][1].callback_data, bot::api::CFG_RELOAD);

    f.runner.handle_update(press("/api/config/reload", 303));  // no config path in tests
    edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 2u);
    EXPECT_NE(edits[1].text.find("失败"), std::string::npos) << edits[1].text;
}

TEST(TelegramCallback, Helpers) {
    EXPECT_EQ(tg::python_set_repr({}), "set()");
    EXPECT_EQ(tg::python_set_repr({"b", "a"}), "{'a', 'b'}");
    std::vector<std::string> raw;
    for (int i = 0; i < 12; ++i) raw.push_back("s" + std::to_string(i));
    EXPECT_EQ(tg::script_page_slice(raw, 1).size(), 10u);
    EXPECT_EQ(tg::script_page_slice(raw, 2), (std::vector<std::string>{"s10", "s11"}));
    EXPECT_TRUE(tg::script_page_slice(raw, 3).empty());
    EXPECT_EQ(tg::script_page_slice(raw, 0).front(), "s0");

    bot::SelectionCache cache;
    EXPECT_EQ(tg::invite_owner_id(cache, 42), 42);
    cache.request = bot::TaskRequest{};
    cache.request->task.creator = 7;
    EXPECT_EQ(tg::invite_owner_id(cache, -100123), 7);

    auto config = config_with_slave();
    cache.slave = "local";
    cache.selected = {"TEST_PING_RTT"};
    bot::TaskRequest request;
    tg::apply_selection_cache(cache, request, config);
    EXPECT_EQ(request.runtime.sort, std::optional<std::string>("订阅原序"));
    ASSERT_TRUE(request.slave.has_value());
    EXPECT_EQ(request.slave->id, std::optional<std::string>("local"));
    EXPECT_EQ(request.items.size(), 1u);
}

namespace {
void wait_for_jobs(tg::BotRunner& runner) {
    for (int i = 0; i < 1000 && runner.active_jobs() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
}  // namespace

TEST(TelegramRunner, CheckSlavesRunsOnWorkerAndEditsTheNotice) {
    auto config = admin_config();
    config.slaveConfig.slaves = std::vector<koipy::Value>{
        koipy::load_yaml("{id: s1, type: miaospeed, comment: US-01, address: '127.0.0.1:1'}")};
    Fixture f(std::move(config));
    std::vector<koipy::types::NetworkMetrics> none;
    bot::health_cache().record(none, 0);

    f.runner.handle_update(msg("/checkslaves?output=text"));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_EQ(sends[0].text, "🔍正在检查后端情况...");
    EXPECT_EQ(sends[0].reply_to, 5);
    const std::int32_t notice = sends[0].message_id;

    wait_for_jobs(f.runner);
    ASSERT_EQ(f.runner.active_jobs(), 0u);
    // A second check may start once the probes are done.
    const auto again = bot::handlers::checkslaves(msg("/checkslaves").ctx, f.state);
    EXPECT_TRUE(std::holds_alternative<bot::action::CheckSlaves>(again[0]));

    f.runner.drain_job_calls();
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_EQ(edits[0].message_id, notice);
    EXPECT_NE(edits[0].text.find("✅存活后端 0个"), std::string::npos) << edits[0].text;
}

TEST(TelegramRunner, CheckSlavesJsonReplacesTheNoticeWithADocument) {
    auto config = admin_config();
    config.slaveConfig.slaves = std::vector<koipy::Value>{
        koipy::load_yaml("{id: s1, type: miaospeed, comment: US-01, address: '127.0.0.1:1'}")};
    Fixture f(std::move(config));
    f.runner.handle_update(msg("/checkslave?output=json"));
    const std::int32_t notice = f.transport.of("send").at(0).message_id;
    wait_for_jobs(f.runner);
    f.runner.drain_job_calls();
    auto docs = f.transport.of("document");
    ASSERT_EQ(docs.size(), 1u);
    EXPECT_EQ(docs[0].text.rfind("checkslaves_results.json:", 0), 0u) << docs[0].text;
    auto deletes = f.transport.of("delete");
    ASSERT_EQ(deletes.size(), 1u);
    EXPECT_EQ(deletes[0].message_id, notice);
}

TEST(TelegramRunner, SubinfoFetchRunsOffTheUpdateThread) {
    auto config = admin_config();
    config.user = {koipy::Value(42)};
    Fixture f(std::move(config));
    f.runner.handle_update(msg("/subinfo http://127.0.0.1:1/sub"));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_EQ(sends[0].text, "正在查询流量信息...");
    wait_for_jobs(f.runner);
    f.runner.drain_job_calls();
    sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 2u);
    EXPECT_EQ(sends[1].text, "❌此订阅无法获取流量信息~");
    EXPECT_EQ(sends[1].reply_to, 5);
}

TEST(TelegramRunner, BornPromotesTheFirstPrivateSenderAndRestarts) {
    Fixture f(koipy::config::KoiConfig{});
    auto m = msg("hello", 77);
    m.ctx.sender_username = "carol";
    f.transport.updates.push_back(m);
    std::atomic<bool> stop{false};
    tg::RunOutcome out = f.runner.run(stop);
    EXPECT_TRUE(out.by_command);
    EXPECT_TRUE(out.restart);
    auto sends = f.transport.of("send");
    ASSERT_GE(sends.size(), 1u);
    EXPECT_NE(sends[0].text.find("UID: 77"), std::string::npos) << sends[0].text;
    ASSERT_EQ(f.state.config()->admin.size(), 1u);
    EXPECT_EQ(f.state.config()->admin[0], koipy::Value(77));
}

TEST(TelegramRunner, BornIgnoresGroupsAndConfiguredBots) {
    {
        Fixture f(koipy::config::KoiConfig{});
        auto m = msg("hello", 77);
        m.ctx.chat_kind = bot::ChatKind::Group;
        m.ctx.chat_id = -100;
        f.runner.handle_update(m);
        EXPECT_TRUE(f.state.config()->admin.empty());
    }
    {
        Fixture f;  // admin 42 already set
        f.runner.handle_update(msg("hello", 77));
        EXPECT_EQ(f.state.config()->admin.size(), 1u);
        EXPECT_TRUE(f.transport.of("send").empty());
    }
}

TEST(TelegramRunner, SchemeLinkFromAdminAddsABackend) {
    Fixture f;
    f.runner.handle_update(msg(
        "miaospeed://eyJUb2tlbiI6ICJ0b2sxMjMiLCAiQmluZGVyIjogImV4YW1wbGUuY29tOjQ0MyIsICJNaWFvS29TaWduZWRUTFMiOiB0cnVl"
        "LCAiUGF0aCI6ICIvbXMifQ=="));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 2u);
    EXPECT_EQ(sends[0].text.rfind("Received data:", 0), 0u) << sends[0].text;
    ASSERT_EQ(sends[1].buttons.size(), 1u);
    EXPECT_EQ(sends[1].buttons[0][0].callback_data, "/api/config/reloadPage");
    ASSERT_TRUE(f.state.config()->slaveConfig.slaves);
    EXPECT_EQ(f.state.config()->slaveConfig.slaves->size(), 1u);
}

TEST(TelegramRunner, SchemeLinkFromOthersIsIgnored) {
    Fixture f;
    f.runner.handle_update(msg("miaospeed://eyJUb2tlbiI6ICJ0In0=", 99));
    EXPECT_TRUE(f.transport.of("send").empty());
    EXPECT_FALSE(f.state.config()->slaveConfig.slaves && !f.state.config()->slaveConfig.slaves->empty());
}

TEST(TelegramRunner, StartupSyncsPinnedCommandsAndPings) {
    auto config = admin_config();
    koipy::config::Command test;
    test.name = "test";
    test.pin = true;
    test.text = "测速";
    config.bot.commands = {test};
    config.bot.inviteBlacklistURL = std::vector<koipy::Value>{koipy::Value("http://127.0.0.1:1/u")};
    config.bot.inviteBlacklistDomain = std::vector<koipy::Value>{koipy::Value("http://127.0.0.1:1/d")};
    Fixture f(std::move(config));
    f.transport.commands = {{"old", "o"}};
    f.runner.start_background();
    EXPECT_EQ(f.transport.of("get_commands").size(), 1u);
    EXPECT_EQ(f.transport.of("set_commands").size(), 1u);
    EXPECT_EQ(f.transport.commands, (std::vector<bot::TgBotCommand>{{"old", "o"}, {"test", "测速"}}));
    EXPECT_EQ(f.transport.of("ping").size(), 1u);
    EXPECT_EQ(f.runner.background().size(), 2u);
    f.runner.background().cancel_all();
    EXPECT_TRUE(f.runner.background().empty());
}

TEST(TelegramRunner, StartupSurvivesACommandReadFailure) {
    auto config = admin_config();
    config.bot.commands.clear();
    config.bot.inviteBlacklistURL = std::vector<koipy::Value>{};
    config.bot.inviteBlacklistDomain = std::vector<koipy::Value>{};
    Fixture f(std::move(config));
    f.transport.fail_commands = true;
    f.runner.start_background();
    EXPECT_TRUE(f.transport.of("set_commands").empty());
    f.runner.background().cancel_all();
}

// --- Invitations (telegram/invite.rs) ---

namespace {

constexpr std::int64_t kGroup = -1'001'234'567'890;
constexpr std::int64_t kInvitee = 900;
constexpr const char* kInviteSub =
    "proxies:\n  - name: 香港-01\n    type: ss\n    server: 1.2.3.4\n    port: 8388\n"
    "    cipher: aes-256-gcm\n    password: pw\n";

// Records the request each invitation task runs with.
class CapturingExecutor final : public bot::TaskExecutor {
public:
    mutable std::mutex mu;
    mutable std::vector<bot::TaskRequest> seen;
    bot::TaskPlan plan(const bot::MessageContext&, const bot::AppState&, std::string_view,
                       const std::vector<std::string>&, const koipy::Value&) const override {
        throw std::runtime_error("not used");
    }
    bot::TaskResult execute(bot::TaskRequest& request, std::string_view, std::string_view) const override {
        std::lock_guard lock(mu);
        seen.push_back(request);
        bot::TaskResult result;
        result.data["节点名称"] = koipy::Value::array({"HK-01"});
        return result;
    }
};

koipy::config::KoiConfig invite_config() {
    auto config = admin_config();
    config.slaveConfig.slaves = std::vector<koipy::Value>{
        koipy::load_yaml("type: miaospeed\nid: local\naddress: 127.0.0.1:8765\ntoken: t\ncomment: 本地\n")};
    return config;
}

// The admin replies to the invitee's message 41 in the group with /invite.
struct InviteFixture : Fixture {
    std::shared_ptr<CapturingExecutor> executor = std::make_shared<CapturingExecutor>();
    std::string key;
    std::string task_type;
    std::int32_t invite_msg = 0;

    explicit InviteFixture(std::optional<std::string> group_username = std::nullopt) : Fixture(invite_config()) {
        if (group_username) transport.usernames[kGroup] = *group_username;
        runner.set_task_executor(executor);
        transport.display_names[42] = "Chief";
        transport.replies[{kGroup, 41}] = tg::ReplyInfo{kInvitee, "hi", 41};
        auto m = msg("/invite@KoiBot?slave=local&sort=订阅原序", 42, 7);
        m.ctx.chat_id = kGroup;
        m.ctx.chat_kind = bot::ChatKind::Channel;
        m.ctx.reply_to_message_id = 41;
        runner.handle_update(m);
    }

    // The caches are process-wide, and every test uses the same command message.
    ~InviteFixture() {
        bot::remove_selection_cache(std::to_string(kGroup) + ":7");
        bot::pop_invite_session(std::to_string(kInvitee));
    }

    // Reads the invitation keyboard's first deep link.
    void read_invitation() {
        const auto sends = transport.of("send");
        ASSERT_FALSE(sends.empty());
        const auto& invitation = sends.back();
        invite_msg = invitation.message_id;
        ASSERT_FALSE(invitation.buttons.empty()) << invitation.text;
        const std::string url = *invitation.buttons.at(0).at(0).url;
        const std::string marker = "?start=";
        const auto payload = url.substr(url.find(marker) + marker.size());
        key = payload.substr(0, payload.find('_'));
        const auto rest = payload.substr(key.size() + 1);
        task_type = rest.substr(0, rest.find('_'));
    }

    tg::IncomingMessage from_invitee(std::string text, std::int32_t id) {
        auto m = msg(std::move(text), kInvitee, id);
        m.ctx.chat_kind = bot::ChatKind::Private;
        return m;
    }

    // Waits for the task's job, then runs what it queued for this thread.
    void wait_jobs() {
        for (int i = 0; i < 500 && runner.active_jobs() > 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        runner.cron_tick();
    }
};

}  // namespace

TEST(TelegramInvite, InviteSendsDeepLinksToTheInvitee) {
    InviteFixture f;
    f.read_invitation();
    const auto invitation = f.transport.of("send").back();
    EXPECT_EQ(invitation.chat_id, kGroup);
    EXPECT_NE(invitation.text.find("Chief"), std::string::npos) << invitation.text;
    EXPECT_EQ(f.key.size(), 8u);
    EXPECT_NE(invitation.buttons[0][0].url->find("https://t.me/KoiBot?start=" + f.key + "_"), std::string::npos);
    auto session = bot::get_invite_session(std::to_string(kInvitee));
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->state, "pending");
    ASSERT_TRUE(session->origin);
    EXPECT_EQ(session->origin->command_message_id, 7);
    bot::pop_invite_session(std::to_string(kInvitee));
}

TEST(TelegramInvite, WrongKeyIsRefused) {
    InviteFixture f;
    f.read_invitation();
    f.runner.handle_update(f.from_invitee("/start WRONGKEY_" + f.task_type + "_default", 3));
    const auto reply = f.transport.of("send").back();
    EXPECT_EQ(reply.chat_id, kInvitee);
    EXPECT_EQ(reply.text, lang_of(f.state, "invite_5"));
    EXPECT_FALSE(bot::invite_waiting_for(kInvitee));
    bot::pop_invite_session(std::to_string(kInvitee));
}

TEST(TelegramInvite, SubscriptionFromTheInviteeRunsTheTaskInTheGroup) {
    InviteFixture f("demo");
    f.read_invitation();
    f.runner.handle_update(f.from_invitee("/start " + f.key + "_" + f.task_type + "_default", 3));
    ASSERT_TRUE(bot::invite_waiting_for(kInvitee));
    const auto prompt = f.transport.of("send").back();
    EXPECT_EQ(prompt.chat_id, kInvitee);
    EXPECT_EQ(prompt.reply_to, 3);
    EXPECT_NE(prompt.text.find(lang_of(f.state, "invite_6")), std::string::npos) << prompt.text;
    const auto waiting = f.transport.of("edit").back();
    EXPECT_EQ(waiting.message_id, f.invite_msg);
    EXPECT_NE(waiting.text.find(lang_of(f.state, "invite_10")), std::string::npos) << waiting.text;

    // Not a subscription: the invitee is told and the invitation keeps waiting.
    f.runner.handle_update(f.from_invitee("hello", 4));
    EXPECT_EQ(f.transport.of("send").back().text, lang_of(f.state, "invite_12"));
    ASSERT_TRUE(bot::invite_waiting_for(kInvitee));

    // A cached subscription keeps the task off the network.
    const std::string url = "https://invite-sub.invalid/sub";
    bot::store_sub_raw(url, kInviteSub, bot::now_secs());
    f.runner.handle_update(f.from_invitee(url + " 香港", 5));
    EXPECT_FALSE(bot::invite_waiting_for(kInvitee));
    const auto sends = f.transport.of("send");
    ASSERT_GE(sends.size(), 2u);
    const auto& confirm = sends[sends.size() - 2];
    EXPECT_EQ(confirm.chat_id, kInvitee);
    EXPECT_EQ(confirm.text, lang_of(f.state, "invite_14"));
    ASSERT_EQ(confirm.buttons.size(), 1u);
    EXPECT_EQ(confirm.buttons[0][0].url, "https://t.me/demo");
    const auto& receipt = sends.back();
    EXPECT_EQ(receipt.chat_id, kGroup);
    EXPECT_EQ(receipt.reply_to, 41);
    const auto deletes = f.transport.of("delete");
    ASSERT_FALSE(deletes.empty());
    EXPECT_EQ(deletes[0].message_id, f.invite_msg);

    f.wait_jobs();
    ASSERT_EQ(f.runner.active_jobs(), 0u);
    std::lock_guard lock(f.executor->mu);
    ASSERT_EQ(f.executor->seen.size(), 1u);
    const auto& request = f.executor->seen[0];
    EXPECT_EQ(request.task.url, url);
    EXPECT_EQ(request.runtime.includeFilter, "香港");
    EXPECT_EQ(request.task.creator, 42);
    EXPECT_EQ(request.task.chatID, kGroup);
    EXPECT_EQ(request.task.addons["is_invite"], true);
    ASSERT_TRUE(request.slave);
    EXPECT_EQ(request.slave->id, "local");
    EXPECT_FALSE(request.items.empty());
}

TEST(TelegramInvite, InvitationIsCancelledWhenTheInviteeSendsNothing) {
    InviteFixture f;
    f.read_invitation();
    f.runner.handle_update(f.from_invitee("/start " + f.key + "_" + f.task_type + "_default", 3));
    ASSERT_TRUE(bot::invite_waiting_for(kInvitee));

    f.clock.now += bot::INVITE_WAITING_SECS - 1;
    f.runner.cron_tick();
    EXPECT_TRUE(bot::invite_waiting_for(kInvitee));

    f.clock.now += 1;
    f.runner.cron_tick();
    EXPECT_FALSE(bot::invite_waiting_for(kInvitee));
    const auto edit = f.transport.of("edit").back();
    EXPECT_EQ(edit.message_id, f.invite_msg);
    EXPECT_EQ(edit.text, lang_of(f.state, "invite_13"));
    EXPECT_EQ(bot::get_invite_session(std::to_string(kInvitee)), nullptr);
}

TEST(TelegramInvite, UploadedFileIsTheSubscription) {
    InviteFixture f;
    f.read_invitation();
    f.runner.handle_update(f.from_invitee("/start " + f.key + "_" + f.task_type + "_default", 3));

    auto big = f.from_invitee("", 4);
    big.document = tg::IncomingDocument{"1", "huge.yaml", bot::INVITE_DOCUMENT_LIMIT + 1};
    f.runner.handle_update(big);
    EXPECT_EQ(f.transport.of("send").back().text, lang_of(f.state, "file_too_large"));
    ASSERT_TRUE(bot::invite_waiting_for(kInvitee));

    f.transport.document_bytes = kInviteSub;
    auto file = f.from_invitee("", 5);
    file.document = tg::IncomingDocument{"2", "mine.yaml", 100};
    f.runner.handle_update(file);
    EXPECT_FALSE(bot::invite_waiting_for(kInvitee));
    f.wait_jobs();
    std::lock_guard lock(f.executor->mu);
    ASSERT_EQ(f.executor->seen.size(), 1u) << f.transport.of("edit").back().text;
    EXPECT_EQ(f.executor->seen[0].task.url, "invite://" + f.key + "/mine.yaml");
    EXPECT_EQ(f.executor->seen[0].task.site, "mine.yaml");
}

// ---- Config editor, rule menu, language page and demo image (callback.rs) ----

namespace {

constexpr std::int32_t kMenu = 300;

koipy::config::KoiConfig config_with_raw() {
    auto config = admin_config();
    config.raw_config = koipy::load_yaml("network:\n  httpProxy: http://old:1\n");
    return config;
}

koipy::config::KoiConfig config_with_rule(std::int64_t owner = 42) {
    auto config = admin_config();
    config.user = {koipy::Value(43)};
    koipy::config::Rule rule;
    rule.name = "r1";
    rule.url = "https://rules.invalid/r1.list";
    rule.owner = owner;
    config.rules.push_back(rule);
    return config;
}

const koipy::config::Rule* find_rule(const bot::AppState& state, const std::string& name) {
    static thread_local std::shared_ptr<const koipy::config::KoiConfig> keep;
    keep = state.config();
    for (const auto& r : keep->rules)
        if (r.name == name) return &r;
    return nullptr;
}

// The menu at kMenu in chat 42 replies to a message by `initiator`.
struct RuleFixture : Fixture {
    explicit RuleFixture(koipy::config::KoiConfig config = config_with_rule(), std::int64_t initiator = 42)
        : Fixture(std::move(config)) {
        transport.replies[{42, kMenu}] = {initiator, "/rule", 41};
    }
};

}  // namespace

TEST(TelegramPages, LanguageButtonSwitchesTheLanguage) {
    Fixture f(config_with_raw());
    f.runner.handle_update(press(std::string(bot::api::LANG_SELECT) + bot::BUILTIN_ZH_CN, kMenu));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_EQ(edits[0].message_id, kMenu);
    EXPECT_NE(edits[0].text.find("/set translation.lang zh_CN"), std::string::npos) << edits[0].text;
    EXPECT_NE(edits[0].text.find("zh_CN"), std::string::npos);
    ASSERT_EQ(edits[0].buttons.size(), 1u);
    EXPECT_EQ(edits[0].buttons[0][0].callback_data, bot::api::CFG_RELOAD_PAGE);
}

TEST(TelegramPages, UnknownLanguageSaysItWasNotFound) {
    Fixture f(config_with_raw());
    f.runner.handle_update(press(std::string(bot::api::LANG_SELECT) + "xx_YY", kMenu));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    // Markdown: the code span around the language code becomes an entity.
    std::string failed = koipy::replace_all(
        lang_or(f.state, "refresh_lang_failed", "语言切换失败，未找到 `%1` 对应的语言包文件"), "%1", "xx_YY");
    failed = koipy::replace_all(failed, "`", "");
    EXPECT_NE(edits[0].text.find(failed), std::string::npos) << edits[0].text;
    EXPECT_TRUE(edits[0].buttons.empty());
}

TEST(TelegramPages, ConfigPageListsTheRoot) {
    Fixture f(config_with_raw());
    f.transport.message_texts[{42, kMenu}] = "$.";
    f.runner.handle_update(press(std::string(bot::api::CFG_PAGE) + "1", kMenu));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_NE(edits[0].text.find("/get $."), std::string::npos) << edits[0].text;
    EXPECT_FALSE(edits[0].buttons.empty());
}

TEST(TelegramPages, ConfigDeleteRunsTheCommand) {
    Fixture f(config_with_raw());
    f.transport.message_texts[{42, kMenu}] = "$.network.httpProxy";
    f.runner.handle_update(press(std::string(bot::api::CFG_DEL), kMenu));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_NE(edits[0].text.find("/del $.network.httpProxy"), std::string::npos) << edits[0].text;
    EXPECT_NE(edits[0].text.find(lang_of(f.state, "success")), std::string::npos) << edits[0].text;
    EXPECT_FALSE(edits[0].buttons.empty());
}

TEST(TelegramPages, ConfigEditTakesTheNextMessageAsTheValue) {
    Fixture f(config_with_raw());
    f.transport.message_texts[{42, kMenu}] = "$.network.httpProxy";
    f.runner.handle_update(press(std::string(bot::api::CFG_EDIT), kMenu));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    const std::int32_t prompt = sends[0].message_id;
    EXPECT_EQ(sends[0].text, lang_of(f.state, "set_value2"));

    f.runner.handle_update(msg("http://new:2", 42, 6));
    auto deletes = f.transport.of("delete");
    ASSERT_EQ(deletes.size(), 2u);
    EXPECT_EQ(deletes[0].message_id, prompt);
    EXPECT_EQ(deletes[1].message_id, kMenu);
    sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 2u);
    EXPECT_NE(sends[1].text.find("/set $.network.httpProxy http://new:2"), std::string::npos) << sends[1].text;
    EXPECT_FALSE(sends[1].buttons.empty());

    // The question is answered, so the next message is an ordinary one.
    f.runner.handle_update(msg("http://again:3", 42, 7));
    EXPECT_EQ(f.transport.of("send").size(), 2u);
}

TEST(TelegramPages, ConfigEditCancelAndTimeout) {
    Fixture f(config_with_raw());
    f.transport.message_texts[{42, kMenu}] = "$.network.httpProxy";
    f.runner.handle_update(press(std::string(bot::api::CFG_EDIT), kMenu));
    const std::int32_t prompt = f.transport.of("send").at(0).message_id;
    f.runner.handle_update(msg("/cancel", 42, 6));
    auto deletes = f.transport.of("delete");
    ASSERT_EQ(deletes.size(), 1u);
    EXPECT_EQ(deletes[0].message_id, prompt);

    f.runner.handle_update(press(std::string(bot::api::CFG_EDIT), kMenu));
    f.clock.now += tg::PENDING_INPUT_SECS - 1;
    f.runner.cron_tick();
    EXPECT_TRUE(f.transport.of("edit").empty());
    f.clock.now += 1;
    f.runner.cron_tick();
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_EQ(edits[0].message_id, kMenu);
    EXPECT_EQ(edits[0].text, lang_of(f.state, "timeout1"));
}

TEST(TelegramPages, RuleMenuIsOnlyForTheMemberWhoOpenedIt) {
    RuleFixture f;
    f.runner.handle_update(press("/api/rule/close", kMenu, 43));
    auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_EQ(answers[0].text, "q|" + lang_of(f.state, "rule3"));
    EXPECT_TRUE(f.transport.of("delete").empty());

    f.runner.handle_update(press("/api/rule/close", kMenu));
    auto deletes = f.transport.of("delete");
    ASSERT_EQ(deletes.size(), 1u);
    EXPECT_EQ(deletes[0].message_id, kMenu);
}

TEST(TelegramPages, NewRuleAsksForANameThenAUrl) {
    RuleFixture f;
    f.runner.handle_update(press("/api/rule/new", kMenu));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_EQ(sends[0].chat_id, 42);

    f.runner.handle_update(msg("r1", 42, 6));  // taken
    sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 2u);
    EXPECT_EQ(sends[1].reply_to, kMenu);
    EXPECT_EQ(sends[1].text, lang_or(f.state, "rule_name_exists", "❌规则名称已存在"));

    f.runner.handle_update(press("/api/rule/new", kMenu));
    f.runner.handle_update(msg("myrule", 42, 7));
    f.runner.handle_update(msg("not a url", 42, 8));
    sends = f.transport.of("send");
    EXPECT_EQ(sends.back().text, lang_or(f.state, "rule_invalid_url", "❌无效的 URL"));
    EXPECT_EQ(find_rule(f.state, "myrule"), nullptr);

    f.runner.handle_update(press("/api/rule/new", kMenu));
    f.runner.handle_update(msg("myrule", 42, 9));
    f.runner.handle_update(msg("https://rules.invalid/my.list", 42, 10));
    sends = f.transport.of("send");
    EXPECT_EQ(sends.back().text, lang_of(f.state, "rule4") + "myrule");
    EXPECT_EQ(sends.back().reply_to, kMenu);
    const auto* rule = find_rule(f.state, "myrule");
    ASSERT_NE(rule, nullptr);
    EXPECT_EQ(rule->url, "https://rules.invalid/my.list");
    EXPECT_EQ(rule->owner, 42);
}

TEST(TelegramPages, BuiltinRuleNamesAreRefused) {
    RuleFixture f;
    f.runner.handle_update(press("/api/rule/new", kMenu));
    f.runner.handle_update(msg(bot::BUILDIN_RULES[0], 42, 6));
    EXPECT_EQ(f.transport.of("send").back().text, lang_of(f.state, "rule15"));
}

TEST(TelegramPages, EditingARuleChangesItsUrl) {
    RuleFixture f;
    f.runner.handle_update(press("/api/rule?name=r1&action=edit", kMenu));
    ASSERT_EQ(f.transport.of("send").size(), 1u);
    f.runner.handle_update(msg("https://rules.invalid/new.list", 42, 6));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_EQ(edits[0].message_id, kMenu);
    EXPECT_NE(edits[0].text.find("r1"), std::string::npos) << edits[0].text;
    EXPECT_EQ(find_rule(f.state, "r1")->url, "https://rules.invalid/new.list");
}

TEST(TelegramPages, DeletingARuleRemovesIt) {
    RuleFixture f;
    f.runner.handle_update(press("/api/rule?name=r1&action=del", kMenu));
    auto edits = f.transport.of("edit");
    ASSERT_EQ(edits.size(), 1u);
    EXPECT_EQ(edits[0].text, lang_of(f.state, "rule10") + "r1");  // `r1` is a code entity
    EXPECT_TRUE(edits[0].has_entities);
    EXPECT_EQ(find_rule(f.state, "r1"), nullptr);
}

TEST(TelegramPages, MembersCannotTouchSomeoneElsesRule) {
    auto config = config_with_rule(42);
    RuleFixture f(std::move(config), 43);
    f.runner.handle_update(press("/api/rule?name=r1&action=del", kMenu, 43));
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 1u);
    EXPECT_EQ(sends[0].text, lang_of(f.state, "rule3"));
    EXPECT_NE(find_rule(f.state, "r1"), nullptr);
}

TEST(TelegramPages, RuleQuestionTimesOut) {
    RuleFixture f;
    f.runner.handle_update(press("/api/rule/new", kMenu));
    const std::int32_t prompt = f.transport.of("send").at(0).message_id;
    f.clock.now += tg::PENDING_INPUT_SECS;
    f.runner.cron_tick();
    auto sends = f.transport.of("send");
    ASSERT_EQ(sends.size(), 2u);
    EXPECT_EQ(sends[1].reply_to, prompt);
    EXPECT_EQ(sends[1].text, lang_of(f.state, "timeout1"));
    f.runner.handle_update(msg("late", 42, 6));
    EXPECT_EQ(f.transport.of("send").size(), 2u);
}

TEST(TelegramPages, DemoButtonSendsTheSampleImage) {
    Fixture f;
    f.state.set_resources_dir(KOIPY_RESOURCES_DIR);
    f.runner.handle_update(press(std::string(bot::api::DEMO_IMAGE), kMenu));
    // A full-size render: slow in Debug and under the sanitizers.
    for (int i = 0; i < 6000 && f.runner.active_jobs() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    f.runner.cron_tick();
    auto photos = f.transport.of("photo");
    auto documents = f.transport.of("document");
    photos.insert(photos.end(), documents.begin(), documents.end());
    ASSERT_EQ(photos.size(), 1u);
    EXPECT_EQ(photos[0].chat_id, 42);
    EXPECT_EQ(photos[0].reply_to, kMenu);
    EXPECT_NE(photos[0].text.find("demo.png"), std::string::npos) << photos[0].text.substr(0, 80);
    EXPECT_NE(photos[0].text.find(lang_of(f.state, "demo5")), std::string::npos);
}

// ---- Guest queries (telegram/guest.rs) ----

namespace {

constexpr std::int64_t kGuestChat = -1'009'999;
constexpr std::int64_t kGuest = 555;
constexpr const char* kGuestUrl = "https://guest-sub.invalid/sub";

tg::GuestQuery guest_query(std::string text, std::int64_t query_id = 1) {
    tg::GuestQuery q;
    q.query_id = query_id;
    q.message = msg(std::move(text), kGuest, 30);
    q.message.ctx.chat_id = kGuestChat;
    q.message.ctx.chat_kind = bot::ChatKind::Channel;
    return q;
}

tg::CallbackQuery guest_press(std::string action, std::string inline_id = "inline-1") {
    tg::CallbackQuery q;
    q.query_id = "gq";
    q.sender_id = kGuest;
    q.data = std::string(bot::api::GUEST) + action;
    q.inline_message_id = std::move(inline_id);
    return q;
}

struct GuestFixture : Fixture {
    std::shared_ptr<CapturingExecutor> executor = std::make_shared<CapturingExecutor>();

    GuestFixture() : Fixture(invite_config()) {
        runner.set_task_executor(executor);
        bot::store_sub_raw(kGuestUrl, kInviteSub, bot::now_secs());
    }

    void wait_jobs() {
        for (int i = 0; i < 500 && runner.active_jobs() > 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        runner.cron_tick();
    }

    std::vector<std::string> inline_texts() const {
        std::vector<std::string> out;
        for (const auto& c : transport.of("inline_edit")) out.push_back(c.text);
        return out;
    }
};

}  // namespace

TEST(TelegramGuest, QueryAnswersWithTheSlavePage) {
    GuestFixture f;
    EXPECT_FALSE(f.runner.handle_update(guest_query(std::string("@KoiBot /test ") + kGuestUrl)));
    const auto answers = f.transport.of("guest_answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_TRUE(answers[0].text.starts_with("1|" + lang_or(f.state, "test", "测试") + "|")) << answers[0].text;
    EXPECT_FALSE(answers[0].buttons.empty());
    EXPECT_EQ(f.runner.guest_session_count(), 1u);
    EXPECT_TRUE(f.transport.of("send").empty());
}

TEST(TelegramGuest, QueriesWithoutTheBotOrACommandAreIgnored) {
    GuestFixture f;
    f.runner.handle_update(guest_query(std::string("/test ") + kGuestUrl));
    f.runner.handle_update(guest_query("@KoiBot hello"));
    f.runner.handle_update(guest_query("@KoiBot /invite"));
    EXPECT_TRUE(f.transport.calls.empty());
    EXPECT_EQ(f.runner.guest_session_count(), 0u);
}

TEST(TelegramGuest, RealtimeIsRefused) {
    GuestFixture f;
    f.runner.handle_update(guest_query(std::string("@KoiBot /test?realtime=true ") + kGuestUrl));
    const auto answers = f.transport.of("guest_answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_NE(answers[0].text.find(lang_or(f.state, "realtime_guest", "❌内联模式不支持实时渲染")), std::string::npos)
        << answers[0].text;
    EXPECT_EQ(f.runner.guest_session_count(), 0u);
}

TEST(TelegramGuest, ButtonsWalkToTheResult) {
    GuestFixture f;
    f.runner.handle_update(guest_query(std::string("@KoiBot /test?output=text ") + kGuestUrl));
    ASSERT_EQ(f.runner.guest_session_count(), 1u);

    f.runner.handle_update(guest_press("s:0"));
    f.runner.handle_update(guest_press("ok"));
    f.runner.handle_update(guest_press("o:rtt"));
    f.runner.handle_update(guest_press("q:all"));
    const auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 4u);
    for (const auto& a : answers) EXPECT_EQ(a.text, "gq|") << a.text;

    f.wait_jobs();
    {
        std::lock_guard lock(f.executor->mu);
        ASSERT_EQ(f.executor->seen.size(), 1u) << f.inline_texts().back();
        const auto& request = f.executor->seen[0];
        EXPECT_EQ(request.task.url, kGuestUrl);
        EXPECT_EQ(request.task.taskID, "guest-1");
        ASSERT_EQ(request.slaves.size(), 1u);
        EXPECT_EQ(request.slaves[0].id, "local");
        // Guest tasks start from runtime.sort (upstream 55405c7), so the sort page is
        // skipped and the late o:rtt press changes nothing.
        EXPECT_EQ(request.runtime.sort, "订阅原序");
        EXPECT_FALSE(request.items.empty());
    }
    const auto texts = f.inline_texts();
    ASSERT_FALSE(texts.empty());
    for (const auto& t : texts) EXPECT_TRUE(t.starts_with("inline-1|")) << t;
    EXPECT_NE(texts.back().find(lang_or(f.state, "success", "成功")), std::string::npos) << texts.back();
    EXPECT_NE(texts.back().find("1" + lang_or(f.state, "ws_info16", "个节点")), std::string::npos) << texts.back();
    EXPECT_EQ(f.runner.guest_session_count(), 0u);
}

TEST(TelegramGuest, BackendAndSortOptionsSkipToTheScriptPage) {
    GuestFixture f;
    f.runner.handle_update(
        guest_query(std::string("@KoiBot /test?output=text&slave=local&sort=订阅原序 ") + kGuestUrl));
    const auto answers = f.transport.of("guest_answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_NE(answers[0].text.find("请选择要测试的脚本名称"), std::string::npos) << answers[0].text;
    f.runner.handle_update(guest_press("q:all"));
    f.wait_jobs();
    std::lock_guard lock(f.executor->mu);
    ASSERT_EQ(f.executor->seen.size(), 1u);
    EXPECT_EQ(f.executor->seen[0].task.taskID, "guest-1");
    EXPECT_EQ(f.executor->seen[0].runtime.sort, "订阅原序");
}

TEST(TelegramGuest, CancelEndsTheSession) {
    GuestFixture f;
    f.runner.handle_update(guest_query(std::string("@KoiBot /test ") + kGuestUrl));
    f.runner.handle_update(guest_press("x"));
    const auto texts = f.inline_texts();
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_EQ(texts[0], "inline-1|" + lang_or(f.state, "b_cancel2", "已取消"));
    EXPECT_EQ(f.runner.guest_session_count(), 0u);
    f.runner.handle_update(guest_press("ok"));
    const auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 2u);
    EXPECT_EQ(answers[1].text, "gq|" + lang_or(f.state, "query_not_found", "❌按钮资源已回收~"));
}

TEST(TelegramGuest, EmptyPicksAlertAndStay) {
    GuestFixture f;
    f.runner.handle_update(guest_query(std::string("@KoiBot /test ") + kGuestUrl));
    f.runner.handle_update(guest_press("ok"));
    const auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_NE(answers[0].text.find("节点数量为空"), std::string::npos) << answers[0].text;
    EXPECT_TRUE(f.transport.of("inline_edit").empty());
    EXPECT_EQ(f.runner.guest_session_count(), 1u);
}

TEST(TelegramGuest, RepliedFileIsTheSubscription) {
    GuestFixture f;
    auto query = guest_query("@KoiBot /test?output=text");
    query.message.ctx.reply_to_message_id = 29;
    auto replied = msg("", 600, 29);
    replied.ctx.chat_id = kGuestChat;
    replied.document = tg::IncomingDocument{"F9", "mine.yaml", 100};
    query.references.push_back(replied);
    f.transport.document_bytes = kInviteSub;
    f.runner.handle_update(query);
    ASSERT_EQ(f.transport.of("guest_answer").size(), 1u) << f.transport.calls.size();
    f.runner.handle_update(guest_press("s:0"));
    f.runner.handle_update(guest_press("ok"));
    f.runner.handle_update(guest_press("o:rtt"));
    f.runner.handle_update(guest_press("q:all"));
    f.wait_jobs();
    std::lock_guard lock(f.executor->mu);
    ASSERT_EQ(f.executor->seen.size(), 1u) << f.inline_texts().back();
    EXPECT_TRUE(f.executor->seen[0].task.url.starts_with("tg://")) << f.executor->seen[0].task.url;
}

TEST(TelegramGuest, FailedAnswerKeepsNoSession) {
    GuestFixture f;
    f.transport.fail_guest_answer = true;
    f.runner.handle_update(guest_query(std::string("@KoiBot /test ") + kGuestUrl));
    EXPECT_EQ(f.runner.guest_session_count(), 0u);
}

TEST(TelegramGuest, ImageResultReplacesTheInlineMessage) {
    GuestFixture f;
    f.state.set_resources_dir(KOIPY_RESOURCES_DIR);
    f.runner.handle_update(
        guest_query(std::string("@KoiBot /test?output=image&slave=local&sort=订阅原序 ") + kGuestUrl));
    f.runner.handle_update(guest_press("q:all"));
    // Rendering takes several seconds in a Debug build.
    for (int i = 0; i < 6000 && f.runner.active_jobs() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    f.runner.cron_tick();
    const auto media = f.transport.of("inline_media");
    ASSERT_EQ(media.size(), 1u) << (f.inline_texts().empty() ? "" : f.inline_texts().back());
    EXPECT_TRUE(media[0].text.starts_with("inline-1|koipy-result.png:")) << media[0].text;
    EXPECT_NE(media[0].text.find(lang_or(f.state, "time_used", "⏱️测试耗时=")), std::string::npos) << media[0].text;
    EXPECT_EQ(f.runner.guest_session_count(), 0u);
}

TEST(TelegramGuest, ImageFailureFallsBackToText) {
    GuestFixture f;
    f.state.set_resources_dir((std::filesystem::temp_directory_path() / "koipy-no-resources").string());
    f.runner.handle_update(
        guest_query(std::string("@KoiBot /test?output=image&slave=local&sort=订阅原序 ") + kGuestUrl));
    f.runner.handle_update(guest_press("q:all"));
    f.wait_jobs();
    EXPECT_TRUE(f.transport.of("inline_media").empty());
    const auto texts = f.inline_texts();
    ASSERT_FALSE(texts.empty());
    EXPECT_NE(texts.back().find("1. HK-01"), std::string::npos) << texts.back();
    EXPECT_EQ(f.runner.guest_session_count(), 0u);
}

// Upstream 8bef730: a user's presses are limited to one per half echoLimit.
TEST(TelegramCallback, CallbackPressesAreRateLimited) {
    auto config = admin_config();
    config.bot.echoLimit = 10;
    Fixture f(std::move(config));
    f.runner.handle_update(press("/api/nothing-here", 300));
    f.runner.handle_update(press("/api/nothing-here", 300));
    f.runner.handle_update(press("/api/nothing-here", 300, 9));
    const auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 3u);
    EXPECT_NE(answers[0].text.find("未知的回调类型"), std::string::npos) << answers[0].text;
    EXPECT_EQ(answers[1].text, "q|") << "the second press within 5 s is only acknowledged";
    EXPECT_NE(answers[2].text.find("未知的回调类型"), std::string::npos) << "another user is not limited";
}

// Upstream f4531fd: only admins may use the reload buttons.
TEST(TelegramCallback, ReloadButtonsNeedAnAdmin) {
    Fixture f;
    f.runner.handle_update(press("/api/config/reloadPage", 303, 9));
    const auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_EQ(answers[0].text, "q|" + lang_of(f.state, "is_not_admin")) << answers[0].text;
    EXPECT_TRUE(f.transport.of("edit").empty());
}

// Upstream 8bef730: with strictMode only the task owner and admins may press its buttons.
TEST(TelegramCallback, StrictModeKeepsOthersOffTheButtons) {
    auto config = admin_config();
    config.bot.strictMode = true;
    config.user = {koipy::Value(9)};
    Fixture f(std::move(config));
    f.runner.handle_update(press("/api/speed?action=realtime", 303, 9));  // private chat 42, pressed by 9
    const auto answers = f.transport.of("answer");
    ASSERT_EQ(answers.size(), 1u);
    EXPECT_NE(answers[0].text.find("不要乱动别人的操作"), std::string::npos) << answers[0].text;
}

// Upstream 8bef730: with antiGroup the bot leaves a group a non-admin added it to.
TEST(TelegramRunner, AntiGroupLeavesWhenANonAdminAddsTheBot) {
    auto config = admin_config();
    config.bot.antiGroup = true;
    Fixture f(std::move(config));
    auto added = msg("", 9, 6);
    added.ctx.chat_id = -100123;
    added.ctx.chat_kind = bot::ChatKind::Group;
    added.added_user_ids = {777};
    f.runner.handle_update(added);
    ASSERT_EQ(f.transport.of("leave").size(), 1u);
    EXPECT_EQ(f.transport.of("leave")[0].chat_id, -100123);

    auto by_admin = added;
    by_admin.ctx.sender_id = 42;
    Fixture g([] {
        auto c = admin_config();
        c.bot.antiGroup = true;
        return c;
    }());
    g.runner.handle_update(by_admin);
    EXPECT_TRUE(g.transport.of("leave").empty());
}
