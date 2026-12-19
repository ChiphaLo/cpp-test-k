// Unit tests ported from the upstream #[test] functions in
// miaospeed/connections.rs, miaospeed/ui.rs, query/realtime.rs and
// query/stopspeed.rs, plus checks of the delayed stop and closed-receiver paths.

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "koipy/bot/connections.hpp"
#include "koipy/bot/speed_controls.hpp"
#include "koipy/bot/state.hpp"

using namespace koipy::bot;

namespace {

std::shared_ptr<ConnectionRegistry> isolated_registry() {
    return std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated());
}

}  // namespace

TEST(Connections, StopWithNoConnectionReportsMissing) {
    auto registry = ConnectionRegistry::isolated();
    EXPECT_EQ(registry.stop("task-1", 0), "❌无法找到对应的WebSocket连接");
}

TEST(Connections, StopClosesTrackedConnection) {
    auto registry = isolated_registry();
    ConnectionGuard guard(registry, "task-2");
    EXPECT_EQ(registry->stop("task-2", 0), "");
    EXPECT_TRUE(guard.cancel()->try_recv());
    EXPECT_TRUE(registry->is_empty());
}

TEST(Connections, TransferMovesConnections) {
    auto registry = isolated_registry();
    ConnectionGuard guard(registry, "old");
    registry->transfer("old", "new");
    EXPECT_FALSE(registry->contains("old"));
    EXPECT_TRUE(registry->contains("new"));
    EXPECT_TRUE(registry->stop("new", 0).empty());
    EXPECT_TRUE(guard.cancel()->try_recv());
}

TEST(Connections, NewSharesProcessGlobalTable) {
    auto registry = std::make_shared<ConnectionRegistry>();
    ConnectionGuard guard(registry, "shared-key");
    ConnectionRegistry other;
    EXPECT_TRUE(other.contains("shared-key"));
    EXPECT_TRUE(other.stop("shared-key", 0).empty());
    EXPECT_TRUE(guard.cancel()->try_recv());
    registry->stop("shared-key", 0);
}

TEST(Connections, GuardUnregistersOnDestruction) {
    auto registry = isolated_registry();
    {
        ConnectionGuard a(registry, "k");
        ConnectionGuard b(registry, "k");
        EXPECT_EQ(registry->len(), 1U);
    }
    EXPECT_TRUE(registry->is_empty());
}

TEST(Connections, DelayedStopReturnsWaitingTextThenCancels) {
    auto registry = isolated_registry();
    ConnectionGuard guard(registry, "late");
    EXPECT_EQ(registry->stop("late", 1), "⏳测速任务正在取消......");
    EXPECT_FALSE(guard.cancel()->try_recv());
    EXPECT_TRUE(guard.cancel()->wait_for(std::chrono::seconds(5)));
    EXPECT_FALSE(registry->contains("late"));
}

TEST(Connections, StopReportsClosedReceiver) {
    auto registry = isolated_registry();
    ConnectionGuard a(registry, "k");
    ConnectionGuard b(registry, "k");
    a.cancel()->close_receiver();
    b.cancel()->close_receiver();
    EXPECT_EQ(registry->stop("k", 0), "connection already closed; connection already closed");
}


// ---- ui.rs, realtime.rs and stopspeed.rs ----

namespace {

class FixedLang final : public ProgressLang {
public:
    std::string get(std::string_view key) const override {
        if (key == "realtime") return "{c:danger}❌实时渲染{}";
        if (key == "realtime2") return "{c:success}✔️实时渲染{}";
        if (key == "task_stop_1") return "{c:danger}🛑中止测试{}";
        return "";
    }
};

std::vector<std::pair<std::string, std::string>> flatten(const Keyboard& board) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& row : board)
        for (const auto& b : row) out.emplace_back(b.text, b.callback_data);
    return out;
}

using Pairs = std::vector<std::pair<std::string, std::string>>;

}  // namespace

TEST(SpeedControls, ConntestIkmMatchesPython) {
    EXPECT_EQ(flatten(conntest_ikm(FixedLang{})),
              (Pairs{{"❌实时渲染", std::string(api::SPEED_REALTIME)}, {"🛑中止测试", std::string(api::SPEED_STOP)}}));
}

TEST(SpeedControls, ConntestIkm2MatchesPython) {
    EXPECT_EQ(flatten(conntest_ikm2(FixedLang{})),
              (Pairs{{"✔️实时渲染", std::string(api::SPEED_REALTIME2)}, {"🛑中止测试", std::string(api::SPEED_STOP)}}));
}

TEST(SpeedControls, StopIkmMatchesPython) {
    EXPECT_EQ(flatten(stop_ikm(FixedLang{})), (Pairs{{"🛑中止测试", std::string(api::SPEED_STOP)}}));
}

TEST(SpeedControls, RealtimeLimitIs40) { EXPECT_EQ(REALTIME_LIMIT, 40U); }

TEST(SpeedControls, PackLangReturnsEmptyForMissingKey) {
    const auto pack = builtin_language();
    const PackProgressLang lang(pack);
    EXPECT_EQ(lang.get("no-such-progress-key"), "");
}

TEST(Realtime, ToggleTargets) {
    EXPECT_EQ(realtime_toggle_target(api::SPEED_REALTIME), RealtimeKeyboard::Realtime);
    EXPECT_EQ(realtime_toggle_target(api::SPEED_REALTIME2), RealtimeKeyboard::Normal);
    EXPECT_EQ(realtime_toggle_target("koipy:/api/speed?action=realtime"), RealtimeKeyboard::Realtime);
}

TEST(Realtime, StateRoundtrip) {
    EXPECT_FALSE(realtime_enabled(1, 2));
    set_realtime_enabled(1, 2, true);
    EXPECT_TRUE(realtime_enabled(1, 2));
    clear_realtime_state(1, 2);
    EXPECT_FALSE(realtime_enabled(1, 2));
}

TEST(Realtime, KeyboardModeSelectsMatchingFirstButton) {
    const FixedLang lang;
    EXPECT_EQ(realtime_keyboard(RealtimeKeyboard::Realtime, lang)[0][0].callback_data, api::SPEED_REALTIME2);
    EXPECT_EQ(realtime_keyboard(RealtimeKeyboard::Normal, lang)[0][0].callback_data, api::SPEED_REALTIME);
}

TEST(StopSpeed, ConnectionKeys) {
    EXPECT_EQ(resolve_chat_conn_key(100, 7, "task-abc"), "task-abc");
    EXPECT_EQ(resolve_chat_conn_key(100, 7, std::nullopt), "100:7");
    EXPECT_EQ(resolve_inline_conn_key(std::nullopt), std::nullopt);
    EXPECT_EQ(resolve_inline_conn_key("t1"), std::optional<std::string>("t1"));
    EXPECT_EQ(connection_key(std::nullopt, 100, 7), resolve_chat_conn_key(100, 7, std::nullopt));
    EXPECT_EQ(connection_key("t-9", 100, 7), resolve_chat_conn_key(100, 7, "t-9"));
    EXPECT_EQ(connection_key("", 1, 2), "1:2");
}

TEST(StopSpeed, MissingKeySchedulesDelayedCancel) {
    const auto lang = builtin_language();
    const auto outcome = stop_task("no-such-conn-key", lang);
    EXPECT_FALSE(outcome.cancelled);
    EXPECT_TRUE(outcome.scheduled);
    EXPECT_EQ(outcome.status, "⏳测速任务正在取消......");
}

TEST(StopSpeed, HitsRegisteredConnectionAndCancels) {
    const auto lang = builtin_language();
    auto registry = std::make_shared<ConnectionRegistry>();
    ConnectionGuard guard(registry, "ss-hit-key");
    ASSERT_TRUE(registry->contains("ss-hit-key"));
    const auto outcome = stop_task("ss-hit-key", lang);
    EXPECT_TRUE(outcome.cancelled);
    EXPECT_FALSE(outcome.scheduled);
    EXPECT_EQ(outcome.status, "");
    EXPECT_TRUE(guard.cancel()->try_recv());
    EXPECT_FALSE(registry->contains("ss-hit-key"));
}

TEST(StopSpeed, ForMessagePrefersResolvedTaskId) {
    const auto lang = builtin_language();
    auto registry = std::make_shared<ConnectionRegistry>();
    ConnectionGuard guard(registry, "task-xyz");
    const auto outcome = stop_task_for_message(100, 7, "task-xyz", lang);
    EXPECT_TRUE(outcome.cancelled);
    EXPECT_TRUE(guard.cancel()->try_recv());
    EXPECT_FALSE(registry->contains("task-xyz"));
}

TEST(StopSpeed, ForMessageFallsBackToChatKey) {
    const auto lang = builtin_language();
    auto registry = std::make_shared<ConnectionRegistry>();
    ConnectionGuard guard(registry, "100:7");
    const auto outcome = stop_task_for_message(100, 7, std::nullopt, lang);
    EXPECT_TRUE(outcome.cancelled);
    EXPECT_TRUE(guard.cancel()->try_recv());
}

TEST(StopSpeed, ForMessageWithNothingTrackedSchedulesBothKeys) {
    const auto lang = builtin_language();
    const auto outcome = stop_task_for_message(5, 6, "nothing-here", lang);
    EXPECT_FALSE(outcome.cancelled);
    EXPECT_TRUE(outcome.scheduled);
    EXPECT_EQ(outcome.status, "⏳测速任务正在取消......");
}
