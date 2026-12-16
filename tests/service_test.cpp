// Ports of the tests in bot/src/miaospeed/service.rs and the effective_output
// test in publishing.rs, plus whole runs of the service against scripted sockets.
#include <gtest/gtest.h>

#include <deque>
#include <map>
#include <mutex>

#include "koipy/bot/merge.hpp"
#include "koipy/bot/service.hpp"
#include "koipy/bot/speed_controls.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/error.hpp"
#include "koipy/json_writer.hpp"

using namespace koipy;
using namespace koipy::bot;
namespace ms = koipy::miaospeed;

namespace {

std::shared_ptr<const localization::LanguagePack> builtin() {
    static const auto pack = std::make_shared<const localization::LanguagePack>(builtin_language());
    return pack;
}

MiaoSpeedTaskService service() {
    return MiaoSpeedTaskService(std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated()), builtin());
}

TaskRequest request_with(std::initializer_list<const char*> items, std::optional<std::string> output) {
    TaskRequest request;
    request.task.botMsgChatID = 100;
    request.task.botMsgID = 7;
    request.runtime.output = std::move(output);
    for (const char* name : items) request.items.push_back(types::ItemType{name, std::nullopt});
    return request;
}

// A client that never connects; only its node count and backend total matter here.
MiaoSpeedClient client_with(std::size_t nodes, std::size_t total) {
    config::MiaoSpeedSlave slave;
    slave.address = "127.0.0.1:9";
    slave.tls = false;
    slave.token = "t";
    ms::SlaveRequest request;
    request.Options.Matrices = {ms::SlaveRequestMatrixEntry::ping()};
    request.Basics.ID = "t";
    request.Basics.Slave = "fake";
    request.Basics.SlaveName = "fake";
    std::vector<Value> list;
    for (std::size_t i = 0; i < nodes; ++i) list.push_back(Value{{"name", "n" + std::to_string(i)}});
    return MiaoSpeedClient(slave, request, list, BackendRunMetadata{0, total});
}

std::vector<std::string> callbacks(const Keyboard& board) {
    std::vector<std::string> out;
    for (const auto& row : board)
        for (const auto& button : row) out.push_back(button.callback_data);
    return out;
}

std::vector<std::string> calls(std::initializer_list<std::string_view> list) {
    return std::vector<std::string>(list.begin(), list.end());
}

}  // namespace

// --- service.rs ---

TEST(Service, ProgressKeyboardAlwaysHasStopButton) {
    for (const char* item : {"TEST_PING_RTT", "SPEED_AVERAGE", "GEOIP_INBOUND"}) {
        const auto observer = service().build_single_observer(request_with({item}, std::nullopt), nullptr);
        const auto board = callbacks(observer.progress_keyboard(client_with(3, 1)));
        EXPECT_NE(std::find(board.begin(), board.end(), api::SPEED_STOP), board.end()) << item;
    }
}

TEST(Service, ProgressKeyboardRealtimeGating) {
    auto observer = service().build_single_observer(request_with({"TEST_PING_RTT"}, std::nullopt), nullptr);
    EXPECT_EQ(callbacks(observer.progress_keyboard(client_with(3, 1))), calls({api::SPEED_STOP}));

    observer = service().build_single_observer(request_with({"SPEED_AVERAGE"}, std::nullopt), nullptr);
    EXPECT_EQ(callbacks(observer.progress_keyboard(client_with(3, 1))),
              calls({api::SPEED_REALTIME, api::SPEED_STOP}));

    observer = service().build_single_observer(request_with({"SPEED_AVERAGE"}, "json"), nullptr);
    EXPECT_EQ(callbacks(observer.progress_keyboard(client_with(3, 1))), calls({api::SPEED_STOP}));

    observer = service().build_single_observer(request_with({"SPEED_AVERAGE"}, std::nullopt), nullptr);
    EXPECT_EQ(callbacks(observer.progress_keyboard(client_with(41, 1))), calls({api::SPEED_STOP}));
    EXPECT_EQ(callbacks(observer.progress_keyboard(client_with(3, 2))), calls({api::SPEED_STOP}));
}

TEST(Service, ProgressKeyboardFollowsRealtimeToggleState) {
    const auto observer = service().build_single_observer(request_with({"SPEED_AVERAGE"}, std::nullopt), nullptr);
    set_realtime_enabled(100, 7, true);
    EXPECT_EQ(callbacks(observer.progress_keyboard(client_with(3, 1))),
              calls({api::SPEED_REALTIME2, api::SPEED_STOP}));
    clear_realtime_state(100, 7);
    EXPECT_EQ(callbacks(observer.progress_keyboard(client_with(3, 1))),
              calls({api::SPEED_REALTIME, api::SPEED_STOP}));
}

// --- publishing.rs ---

TEST(Service, EffectiveOutputDowngradesVideoWithoutSpeed) {
    TaskRequest request;
    request.runtime.output = std::string(OUTPUT_VIDEO);
    EXPECT_EQ(effective_output(request), OUTPUT_IMAGE);
    request.items = {types::ItemType{"SPEED_AVERAGE", std::nullopt}};
    EXPECT_EQ(effective_output(request), OUTPUT_VIDEO);
    request.runtime.output.reset();
    EXPECT_EQ(effective_output(request), OUTPUT_IMAGE);
    request.runtime.output = std::string(OUTPUT_VIDEO);
    for (int i = 0; i < 41; ++i) request.proxies.push_back(Value{{"name", "n"}});
    EXPECT_EQ(effective_output(request), OUTPUT_IMAGE);  // over the realtime limit
}

TEST(Service, PackLangTextsFallBackToTheOriginalTexts) {
    const PackLangTexts texts(std::make_shared<const localization::LanguagePack>());
    EXPECT_EQ(texts.error(), "❌发生错误:");
    EXPECT_EQ(texts.ws_conn_err5(), "❌测速任务已取消");
    EXPECT_EQ(texts.no_backend_progress(), "Backend produced no new node results");
}

// --- whole runs against scripted sockets ---

namespace {

struct ScriptedSocket final : ms::TaskSocket {
    std::deque<ms::SocketFrame> frames;
    bool is_reverse() const override { return false; }
    void send_text(const std::string&) override {}
    ms::SocketFrame recv(std::optional<std::chrono::milliseconds>, const std::atomic<bool>* cancel) override {
        if (cancel && cancel->load()) return ms::SocketFrame::of(ms::SocketFrame::Kind::Cancelled);
        if (frames.empty()) return ms::SocketFrame::of(ms::SocketFrame::Kind::Closed);
        auto f = frames.front();
        frames.pop_front();
        return f;
    }
    void finish_clean() override {}
    void abort() override {}
};

std::string ping_payload(int value) { return to_json_string(Value{{"Value", value}}, false); }

std::string progress_frame(int index, int value) {
    Value matrices = Value::array({Value{{"Type", "TEST_PING_RTT"}, {"Payload", ping_payload(value)}}});
    return to_json_string(
        Value{{"Progress",
               {{"Index", index},
                {"Queuing", 0},
                {"Record",
                 {{"Grouping", std::to_string(index)},
                  {"ProxyInfo", {{"Name", "n" + std::to_string(index)}, {"Type", "ss"}}},
                  {"Matrices", matrices}}}}},
              {"Error", ""}},
        false);
}

std::string result_frame(int count, int value) {
    Value results = Value::array();
    for (int i = 0; i < count; ++i)
        results.push_back(Value{{"ProxyInfo", {{"Name", "n" + std::to_string(i)}, {"Type", "ss"}}},
                                {"Matrices", Value::array({Value{{"Type", "TEST_PING_RTT"},
                                                                 {"Payload", ping_payload(value)}}})}});
    return to_json_string(Value{{"Result", {{"Results", results}}}, {"Error", ""}}, false);
}

std::deque<ms::SocketFrame> good_run(int value) {
    return {ms::SocketFrame::make_text(progress_frame(0, value)), ms::SocketFrame::make_text(progress_frame(1, value)),
            ms::SocketFrame::make_text(result_frame(2, value))};
}

config::MiaoSpeedSlave slave(const std::string& id, const std::string& comment) {
    config::MiaoSpeedSlave s;
    s.id = id;
    s.comment = comment;
    s.address = "127.0.0.1:8765";
    s.tls = false;
    s.token = "tok";
    return s;
}

TaskRequest ping_task(std::vector<config::MiaoSpeedSlave> slaves) {
    TaskRequest request;
    request.task.taskID = "task-1";
    request.task.site = "test";
    request.task.botMsgChatID = 100;
    request.task.botMsgID = 7;
    request.items = {types::ItemType{"TEST_PING_RTT", std::nullopt}};
    request.proxies = {Value{{"name", "n0"}, {"type", "ss"}}, Value{{"name", "n1"}, {"type", "ss"}}};
    request.slaves = std::move(slaves);
    return request;
}

struct RecordingPublisher final : ResultPublisherHook {
    std::mutex mu;
    std::vector<TaskResult> published;
    void publish(const TaskRequest&, const TaskResult& result, const ms::SlaveRequestConfigs&) override {
        std::lock_guard lock(mu);
        published.push_back(result);
    }
};

// Each backend id gets its own scripted frames; an id with none fails to connect.
std::function<MiaoSpeedClient::SocketOpener(const config::MiaoSpeedSlave&)> scripted(
    std::map<std::string, std::deque<ms::SocketFrame>> scripts) {
    auto shared = std::make_shared<std::map<std::string, std::deque<ms::SocketFrame>>>(std::move(scripts));
    return [shared](const config::MiaoSpeedSlave& s) -> MiaoSpeedClient::SocketOpener {
        const auto it = shared->find(s.id.value_or(""));
        if (it == shared->end())
            return [](const MiaoSpeedClient::Headers&, std::chrono::milliseconds) -> std::unique_ptr<ms::TaskSocket> {
                throw Error::transport("connection refused");
            };
        auto frames = std::make_shared<std::deque<ms::SocketFrame>>(it->second);
        return [frames](const MiaoSpeedClient::Headers&, std::chrono::milliseconds) -> std::unique_ptr<ms::TaskSocket> {
            auto socket = std::make_unique<ScriptedSocket>();
            socket->frames = *frames;
            return socket;
        };
    };
}

}  // namespace

TEST(ServiceRun, SingleBackendPublishesTheCleanedResultAndSendsProgress) {
    auto svc = service();
    auto publisher = std::make_shared<RecordingPublisher>();
    auto hub = std::make_shared<CronHub>();
    svc.with_publisher(publisher).with_progress_hub(hub);
    svc.socket_opener = scripted({{"s1", good_run(42)}});
    TaskRequest request = ping_task({slave("s1", "Local")});

    const TaskResult result = svc.execute(request, "1.0", "koipy");
    EXPECT_FALSE(result.data.contains("error")) << to_json_string(result.data, false);
    EXPECT_EQ(result.data[svc.keys.node_name], Value::array({"n0", "n1"}));
    ASSERT_EQ(publisher->published.size(), 1u);
    EXPECT_TRUE(request.slave.has_value());
    EXPECT_TRUE(request.configs.has_value());
    const auto edits = hub->edit_queue.drain();
    ASSERT_FALSE(edits.empty());
    EXPECT_EQ(edits.back().chat_id, 100);
    EXPECT_EQ(edits.back().msg_id, 7);
    EXPECT_EQ(edits.back().seconds, 5u);
}

TEST(ServiceRun, SingleBackendErrorIsReturnedWithoutPublishing) {
    auto svc = service();
    auto publisher = std::make_shared<RecordingPublisher>();
    svc.with_publisher(publisher);
    svc.socket_opener = scripted({});
    TaskRequest request = ping_task({slave("s1", "Local")});
    const TaskResult result = svc.execute(request, "1.0", "koipy");
    ASSERT_TRUE(result.data.contains("error"));
    EXPECT_NE(result.data["error"].get<std::string>().find("connection refused"), std::string::npos);
    EXPECT_TRUE(publisher->published.empty());
}

TEST(ServiceRun, SingleWithoutSlaveIsAConfigurationError) {
    TaskRequest request = ping_task({});
    try {
        service().execute_single(request, "1.0", "koipy", nullptr);
        FAIL() << "expected an error";
    } catch (const BackendError& e) {
        EXPECT_EQ(e.kind, BackendErrorKind::Configuration);
        EXPECT_STREQ(e.what(), "SlaveType must be MiaoSpeed. Please check your SlaveRequest Object.");
    }
}

TEST(ServiceRun, MultiWithoutSlavesIsAConfigurationError) {
    TaskRequest request = ping_task({});
    try {
        service().execute_multi(request, "1.0", "koipy", nullptr);
        FAIL() << "expected an error";
    } catch (const BackendError& e) {
        EXPECT_STREQ(e.what(), "ms_no_slave");
    }
}

TEST(ServiceRun, MultiBackendMergesEveryBackendAndPublishesOnce) {
    auto svc = service();
    auto publisher = std::make_shared<RecordingPublisher>();
    auto hub = std::make_shared<CronHub>();
    svc.with_publisher(publisher).with_progress_hub(hub);
    svc.socket_opener = scripted({{"a", good_run(10)}, {"b", good_run(20)}});
    TaskRequest request = ping_task({slave("a", "Alpha"), slave("b", "Beta")});

    const TaskResult result = svc.execute(request, "1.0", "koipy");
    ASSERT_EQ(publisher->published.size(), 1u);
    EXPECT_EQ(publisher->published[0].data, result.data);
    EXPECT_FALSE(result.data.contains("error")) << to_json_string(result.data, false);
    EXPECT_EQ(result.data[svc.keys.node_name], Value::array({"n0", "n1"}));
    // The merger keeps one ping column per backend, named after it.
    const std::string dump = to_json_string(result.data, false);
    EXPECT_NE(dump.find("Alpha"), std::string::npos) << dump;
    EXPECT_NE(dump.find("Beta"), std::string::npos) << dump;
    EXPECT_TRUE(request.configs.has_value());
    EXPECT_FALSE(hub->edit_queue.is_empty());
}

// The merged result matches what merging the two single runs gives.
TEST(ServiceRun, MultiBackendResultEqualsTheMergerOnSingleRuns) {
    auto run_single = [](const std::string& id, const std::string& comment, int value) {
        auto svc = service();
        svc.socket_opener = scripted({{id, good_run(value)}});
        TaskRequest request = ping_task({slave(id, comment)});
        return svc.execute(request, "1.0", "koipy");
    };
    auto svc = service();
    svc.socket_opener = scripted({{"a", good_run(10)}, {"b", good_run(20)}});
    TaskRequest request = ping_task({slave("a", "Alpha"), slave("b", "Beta")});
    const TaskResult merged = svc.execute(request, "1.0", "koipy");

    std::vector<TaskResult> singles = {run_single("a", "Alpha", 10), run_single("b", "Beta", 20)};
    for (auto& single : singles)
        single.data = IdentityCleaner{}.clean(std::move(single.data), config::SORT_ORIGIN, "");
    const TaskResult expected =
        BackendResultMerger{svc.keys}.merge(singles, {"Alpha", "Beta"}, &request.proxies);
    EXPECT_EQ(merged.data, expected.data);
}

TEST(ServiceRun, MultiBackendKeepsGoingWhenOneBackendFails) {
    auto svc = service();
    auto publisher = std::make_shared<RecordingPublisher>();
    svc.with_publisher(publisher);
    svc.socket_opener = scripted({{"a", good_run(10)}});  // "b" refuses the connection
    TaskRequest request = ping_task({slave("a", "Alpha"), slave("b", "Beta")});
    const TaskResult result = svc.execute(request, "1.0", "koipy");
    ASSERT_EQ(publisher->published.size(), 1u);
    EXPECT_EQ(result.data[svc.keys.node_name], Value::array({"n0", "n1"}));
}

TEST(ServiceRun, ExecuteWithSinkSendsProgressInline) {
    struct Sink final : ProgressSink {
        std::vector<std::string> texts;
        void publish(const std::string& text, std::optional<Keyboard>) override { texts.push_back(text); }
    };
    auto svc = service();
    svc.socket_opener = scripted({{"s1", good_run(42)}});
    auto sink = std::make_shared<Sink>();
    TaskRequest request = ping_task({slave("s1", "Local")});
    const TaskResult result = svc.execute_with_sink(request, "1.0", "koipy", sink);
    EXPECT_FALSE(result.data.contains("error"));
    EXPECT_FALSE(sink->texts.empty());
}
