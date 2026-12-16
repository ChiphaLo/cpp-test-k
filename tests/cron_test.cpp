// Ports of the tests in bot/src/queue/message.rs, queue/ws_message.rs,
// queue/handler.rs, cron.rs and the edit-queue sink test in miaospeed/progress.rs.
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <thread>
#include <tuple>

#include "koipy/bot/cron.hpp"
#include "koipy/bot/progress.hpp"

using namespace koipy;
using namespace koipy::bot;

namespace {

struct FakeClock : Clock {
    explicit FakeClock(std::int64_t now) : now(now) {}
    std::int64_t now;
    std::int64_t now_secs() const override { return now; }
};

// A missing key means the message is gone (message_date returns nullopt).
struct FakeOps : MessageOps {
    FakeOps() = default;
    explicit FakeOps(std::initializer_list<std::tuple<std::int64_t, std::int32_t, std::int64_t>> pairs) {
        for (const auto& [c, m, d] : pairs) dates[{c, m}] = d;
    }
    std::map<std::pair<std::int64_t, std::int32_t>, std::int64_t> dates;
    std::vector<std::tuple<std::int64_t, std::int32_t, std::string>> edits;
    std::vector<std::tuple<std::int64_t, std::int32_t, bool>> deletes;
    std::optional<BotError> fail_next;

    std::optional<std::int64_t> message_date(std::int64_t chat_id, std::int32_t msg_id) override {
        const auto it = dates.find({chat_id, msg_id});
        if (it == dates.end()) return std::nullopt;
        return it->second;
    }
    void edit_message_text(std::int64_t chat_id, std::int32_t msg_id, const std::string& text,
                           const Keyboard*) override {
        if (fail_next) {
            BotError error = *fail_next;
            fail_next.reset();
            throw error;
        }
        edits.emplace_back(chat_id, msg_id, text);
    }
    void delete_message(std::int64_t chat_id, std::int32_t msg_id, bool revoke) override {
        deletes.emplace_back(chat_id, msg_id, revoke);
    }
};

ImageSendItem image_item(std::int64_t chat_id, ImageSendPriority priority, std::int64_t timestamp = 1,
                         std::optional<std::string> name = std::nullopt) {
    ImageSendItem item;
    item.chat_id = chat_id;
    item.image_data = std::vector<std::uint8_t>{};
    item.image_name = std::move(name);
    item.priority = priority;
    item.timestamp = timestamp;
    return item;
}

}  // namespace

// --- queue/message.rs ---

TEST(EditQueue, FinishBlocksInFlightEditsAndRejectsStaleBatchItems) {
    MessageEditQueue queue;
    queue.put(1, 7, "in flight", 0, std::nullopt);
    auto edit = queue.take_batch().back();
    queue.put(1, 7, "stale batch", 0, std::nullopt);
    auto stale = queue.take_batch().back();
    auto active = queue.begin_edit(edit);
    ASSERT_TRUE(active.has_value());

    auto finish = std::async(std::launch::async, [&] { return queue.finish_message(1, 7); });
    EXPECT_EQ(finish.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    queue.put(1, 7, "late progress", 0, std::nullopt);
    EXPECT_FALSE(queue.begin_edit(stale).has_value());
    queue.defer(stale);
    EXPECT_TRUE(queue.is_empty());

    active.reset();
    EXPECT_TRUE(finish.get());
    EXPECT_FALSE(queue.finish_message(1, 7));
    queue.put(2, 7, "different chat", 0, std::nullopt);
    EXPECT_EQ(queue.len(), 1u);
}

TEST(EditQueue, TerminalReplacementPreservesRetryAndSlowModeIsChatScoped) {
    MessageEditQueue queue;
    queue.put(1, 7, "progress", 0, std::nullopt);
    auto progress = queue.take_batch().back();
    queue.finish_message(1, 7);
    EXPECT_TRUE(queue.put_terminal(1, 7, "result"));
    queue.retry_at(1, 7, TelegramWaitKind::Flood, 60);
    queue.defer(progress);
    queue.put(1, 8, "same chat", 0, std::nullopt);
    EXPECT_EQ(queue.take_batch()[0].msg_id, 8);

    queue.retry_at(1, 7, TelegramWaitKind::SlowMode, 60);
    queue.put(1, 8, "same chat", 0, std::nullopt);
    queue.put(2, 7, "other chat", 0, std::nullopt);
    auto batch = queue.take_batch();
    ASSERT_EQ(batch.size(), 1u);
    EXPECT_EQ(batch[0].chat_id, 2);
    auto pending = queue.drain();
    EXPECT_TRUE(pending[0].terminal);
    EXPECT_EQ(pending[0].text, "result");
}

TEST(EditQueue, OverloadedEditQueueKeepsTheLatestUpdateForExistingMessages) {
    MessageEditQueue queue;
    for (std::int32_t id = 0; id < static_cast<std::int32_t>(MESSAGE_QUEUE_LIMIT); ++id)
        queue.put(1, id, "old", 0, std::nullopt);
    queue.put(1, 1, "latest", 0, std::nullopt);
    queue.put(2, 1, "overflow", 0, std::nullopt);
    EXPECT_EQ(queue.stats(), (std::pair<std::size_t, std::size_t>{MESSAGE_QUEUE_LIMIT, 1}));
    auto batch = queue.take_batch();
    ASSERT_EQ(batch.size(), MESSAGE_BATCH_SIZE);
    EXPECT_EQ(batch[1].text, "latest");
    queue.put(1, 1, "newer", 0, std::nullopt);
    for (auto& item : batch)
        if (item.msg_id == 1) queue.defer(item);
    const auto rest = queue.drain();
    EXPECT_TRUE(std::any_of(rest.begin(), rest.end(), [](const EditRequest& r) { return r.text == "newer"; }));
}

TEST(EditQueue, DeleteQueueRoundtrip) {
    MessageDeleteQueue q;
    q.put(1, 2, 10, false);
    q.put(3, 4, 20, true);
    EXPECT_EQ(q.len(), 2u);
    auto items = q.drain();
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0].seconds, 10u);
    EXPECT_TRUE(items[1].revoke);
    EXPECT_TRUE(q.is_empty());
}

TEST(EditQueue, EditQueueCarriesMarkup) {
    MessageEditQueue q;
    q.put(1, 2, "文本", 2, std::nullopt);
    auto items = q.drain();
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(items[0].text, "文本");
    EXPECT_FALSE(items[0].reply_markup.has_value());
}

// A full queue makes room for a final text by dropping the oldest progress update.
TEST(EditQueue, TerminalTextDisplacesAProgressUpdateWhenFull) {
    MessageEditQueue queue;
    for (std::int32_t id = 0; id < static_cast<std::int32_t>(MESSAGE_QUEUE_LIMIT); ++id)
        queue.put(1, id, "old", 0, std::nullopt);
    EXPECT_TRUE(queue.put_terminal(9, 9, "final"));
    EXPECT_EQ(queue.stats(), (std::pair<std::size_t, std::size_t>{MESSAGE_QUEUE_LIMIT, 1}));
    const auto batch = queue.take_batch();
    EXPECT_TRUE(batch[0].terminal);
    EXPECT_EQ(batch[0].text, "final");
    EXPECT_EQ(batch[1].msg_id, 1);  // msg 0 made room
}

// --- queue/ws_message.rs ---

TEST(WsQueue, BoundedDropsOnFull) {
    WsMessageQueue q(2);
    for (std::int32_t i = 0; i < 5; ++i) q.put_ws_message(1, i, "t", 0, std::nullopt, i);
    EXPECT_EQ(q.len(), 2u);
}

TEST(WsQueue, ImageQueuePrioritizes) {
    ImageSendQueue q;
    q.put_nowait(image_item(1, ImageSendPriority::Low, 100, "low"));
    q.put_nowait(image_item(1, ImageSendPriority::Urgent, 200, "urgent"));
    q.put_nowait(image_item(1, ImageSendPriority::Normal, 50, "normal1"));
    q.put_nowait(image_item(1, ImageSendPriority::Normal, 40, "normal2"));
    EXPECT_EQ(q.pop()->image_name, "urgent");
    EXPECT_EQ(q.pop()->image_name, "normal2");  // same priority: earliest first
    EXPECT_EQ(q.pop()->image_name, "normal1");
    EXPECT_EQ(q.pop()->image_name, "low");
    EXPECT_FALSE(q.pop().has_value());
}

TEST(WsQueue, DedupInputsAreDrainable) {
    WsMessageQueue q(100);
    q.put_ws_message(1, 7, "v1", 0, std::nullopt, 1);
    q.put_ws_message(1, 7, "v2", 0, std::nullopt, 2);
    auto items = q.drain();
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[1].text, "v2");
}

// --- queue/handler.rs ---

TEST(HandlerExpiry, Roundtrip) {
    HandlerExpiryQueue q;
    q.put("h1", 3, 10, 100);
    q.put("h2", 3, 10, 100);
    auto entries = q.drain();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_FALSE(is_expired(entries[0], 105));
    EXPECT_TRUE(is_expired(entries[0], 111));
    EXPECT_TRUE(q.is_empty());
}

// --- cron.rs ---

TEST(Cron, EditDelayRequeuesUntilDue) {
    MessageEditQueue queue;
    queue.put(1, 5, "v1", 10, std::nullopt);  // sent at 100, editable after 110
    FakeOps ops{{1, 5, 100}};
    CronCounters counters;

    cron_edit_message(queue, ops, FakeClock(105), counters);
    EXPECT_TRUE(ops.edits.empty());
    EXPECT_EQ(queue.len(), 1u);

    cron_edit_message(queue, ops, FakeClock(111), counters);
    ASSERT_EQ(ops.edits.size(), 1u);
    EXPECT_EQ(ops.edits[0], std::make_tuple(std::int64_t{1}, std::int32_t{5}, std::string("v1")));
    EXPECT_TRUE(queue.is_empty());
}

TEST(Cron, EditSkipsZeroIds) {
    MessageEditQueue queue;
    queue.put(0, 0, "bad", 0, std::nullopt);
    FakeOps ops;
    CronCounters counters;
    cron_edit_message(queue, ops, FakeClock(10), counters);
    EXPECT_TRUE(ops.edits.empty());
    EXPECT_TRUE(queue.is_empty());
}

TEST(Cron, EditRateLimitedRequeues) {
    MessageEditQueue queue;
    queue.put(7, 5, "v", 0, std::nullopt);
    FakeOps ops{{7, 5, 0}};
    CronCounters counters;
    counters.group_message_counter.insert(7, GroupCounter{20, 1000});

    cron_edit_message(queue, ops, FakeClock(1000), counters);
    EXPECT_TRUE(ops.edits.empty());
    EXPECT_EQ(queue.len(), 1u);
}

// A flood wait puts the edit back and holds it until the wait ends.
TEST(Cron, FloodWaitDefersTheEdit) {
    MessageEditQueue queue;
    queue.put(1, 5, "v", 0, std::nullopt);
    FakeOps ops{{1, 5, 0}};
    ops.fail_next = BotError::telegram_wait(TelegramWaitKind::Flood, 60);
    CronCounters counters;

    cron_edit_message(queue, ops, FakeClock(100), counters);
    EXPECT_TRUE(ops.edits.empty());
    EXPECT_EQ(queue.len(), 1u);
    EXPECT_TRUE(queue.must_wait(1, 5));
    EXPECT_EQ(queue.in_flight_count(), 0u);
    EXPECT_TRUE(queue.take_batch().empty());
}

TEST(Cron, DeleteOnlyAfterExpiry) {
    MessageDeleteQueue queue;
    queue.put(1, 10, 10, false);
    queue.put(1, 20, 20, false);
    FakeOps ops{{1, 10, 100}, {1, 20, 100}};
    cron_delete_message(queue, ops, FakeClock(111));
    ASSERT_EQ(ops.deletes.size(), 1u);
    EXPECT_EQ(ops.deletes[0], std::make_tuple(std::int64_t{1}, std::int32_t{10}, false));
    EXPECT_EQ(queue.len(), 1u);
}

TEST(Cron, WsDedupKeepsLastValueFirstPosition) {
    WsMessageQueue queue(100);
    queue.put_ws_message(1, 7, "v1", 0, std::nullopt, 1);
    queue.put_ws_message(1, 8, "other", 0, std::nullopt, 2);
    queue.put_ws_message(1, 7, "v2", 0, std::nullopt, 3);
    FakeOps ops{{1, 7, 0}, {1, 8, 0}};
    CronCounters counters;
    cron_ws_message(queue, ops, FakeClock(10), counters);
    ASSERT_EQ(ops.edits.size(), 2u);
    EXPECT_EQ(std::get<2>(ops.edits[0]), "v2");
    EXPECT_EQ(std::get<1>(ops.edits[0]), 7);
    EXPECT_EQ(std::get<2>(ops.edits[1]), "other");
}

TEST(Cron, WsCooldownRequeuesRecentEdit) {
    WsMessageQueue queue(100);
    queue.put_ws_message(1, 7, "v1", 0, std::nullopt, 1);
    FakeOps ops{{1, 7, 0}};
    CronCounters counters;

    cron_ws_message(queue, ops, FakeClock(10), counters);
    EXPECT_EQ(ops.edits.size(), 1u);

    queue.put_ws_message(1, 7, "v2", 0, std::nullopt, 2);
    cron_ws_message(queue, ops, FakeClock(10), counters);
    EXPECT_EQ(ops.edits.size(), 1u);
    EXPECT_EQ(queue.len(), 1u);

    cron_ws_message(queue, ops, FakeClock(13), counters);
    ASSERT_EQ(ops.edits.size(), 2u);
    EXPECT_EQ(std::get<2>(ops.edits[1]), "v2");
}

namespace {
struct FakeSender : ImageSender {
    std::vector<std::int64_t> sent;
    void send(const ImageSendItem& item) override { sent.push_back(item.chat_id); }
};
}  // namespace

TEST(Cron, ImageSendBatchesOfThree) {
    ImageSendQueue queue;
    for (std::int64_t chat = 1; chat <= 5; ++chat) queue.put_nowait(image_item(chat, ImageSendPriority::Normal));
    FakeSender sender;
    cron_image_send(sender, queue, FakeClock(10));
    EXPECT_EQ(sender.sent.size(), 3u);
    EXPECT_EQ(queue.qsize(), 2u);
}

TEST(Cron, HandlerExpirySplitsExpiredAndPending) {
    HandlerExpiryQueue queue;
    queue.put("h_pending", 3, 10, 100);
    queue.put("h_expired", 3, 5, 100);
    const auto expired = cron_handler_expiry(queue, FakeClock(106));
    EXPECT_EQ(expired, std::vector<std::string>{"h_expired"});
    EXPECT_EQ(queue.len(), 1u);
}

TEST(Cron, TickDrivesAllQueues) {
    CronHub hub;
    hub.edit_queue.put(1, 1, "e", 0, std::nullopt);
    hub.delete_queue.put(1, 2, 0, false);
    hub.ws_queue.put_ws_message(1, 3, "w", 0, std::nullopt, 0);
    FakeOps ops{{1, 1, 0}, {1, 2, 0}, {1, 3, 0}};
    tick(hub, ops, FakeClock(100));
    EXPECT_EQ(ops.edits.size() + ops.deletes.size(), 3u);
}

// --- miaospeed/progress.rs ---

TEST(Cron, EditQueueSinkPushesProgressText) {
    auto hub = std::make_shared<CronHub>();
    EditQueueProgressSink sink(hub, 42, 7);
    sink.publish("进度文本", std::nullopt);
    sink.publish_error("ignored");
    const auto items = hub->edit_queue.drain();
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(items[0].chat_id, 42);
    EXPECT_EQ(items[0].msg_id, 7);
    EXPECT_EQ(items[0].text, "进度文本");
    EXPECT_EQ(items[0].seconds, 5u);
}
