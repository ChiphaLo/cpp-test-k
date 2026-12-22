// Unit tests for the speed-test client and progress display, ported from the
// upstream tests in miaospeed/client.rs (dispatch_tests) and
// miaospeed/progress.rs, plus sessions against a scripted socket.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <future>
#include <thread>

#include "koipy/bot/client.hpp"
#include "koipy/bot/progress.hpp"
#include "koipy/bot/speed_controls.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/error.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/miaospeed/signature.hpp"
#include "koipy/value.hpp"

using namespace koipy;
using namespace koipy::bot;
namespace ms = koipy::miaospeed;
using namespace std::chrono_literals;

namespace {

Value obj(const std::string& text) { return Value::parse(text); }

struct Lang final : LangTexts {
    std::string error() const override { return "ERR"; }
    std::string ws_conn_err5() const override { return "CANCELLED"; }
    std::string ws_conn_err4() const override { return "E4"; }
    std::string ws_conn_err6() const override { return "CLOSED"; }
};

// Replays scripted frames; records what was sent and how it ended.
struct ScriptedSocket final : ms::TaskSocket {
    struct Log {
        std::vector<std::string> sent;
        bool clean = false, aborted = false;
    };
    std::deque<ms::SocketFrame> frames;
    std::shared_ptr<Log> log = std::make_shared<Log>();
    bool fail_send = false;
    bool reverse = false;

    bool is_reverse() const override { return reverse; }
    void send_text(const std::string& text) override {
        if (fail_send) throw Error::transport("send request failed: broken pipe");
        log->sent.push_back(text);
    }
    ms::SocketFrame recv(std::optional<std::chrono::milliseconds>, const std::atomic<bool>* cancel) override {
        if (cancel && cancel->load()) return ms::SocketFrame::of(ms::SocketFrame::Kind::Cancelled);
        if (frames.empty()) return ms::SocketFrame::of(ms::SocketFrame::Kind::Timeout);
        auto f = frames.front();
        frames.pop_front();
        return f;
    }
    void finish_clean() override { log->clean = true; }
    void abort() override { log->aborted = true; }
};

config::MiaoSpeedSlave local_slave() {
    config::MiaoSpeedSlave s;
    s.id = "s1";
    s.comment = "Local";
    s.address = "127.0.0.1:8765";
    s.tls = false;
    s.token = "tok";
    return s;
}

ms::SlaveRequest ping_request() {
    ms::SlaveRequest r;
    r.Options.Matrices = {ms::SlaveRequestMatrixEntry::ping()};
    return r;
}

std::string progress_frame(int index, int queuing = 0) {
    Value matrices = Value::array({Value{{"Type", "TEST_PING_RTT"}, {"Payload", to_json_string(Value{{"Value", 42}}, false)}}});
    return to_json_string(
        Value{{"ID", "x"},
              {"Result", nullptr},
              {"Error", ""},
              {"Progress",
               {{"Index", index},
                {"Queuing", queuing},
                {"Record",
                 {{"Grouping", std::to_string(index)},
                  {"ProxyInfo", {{"Name", "n" + std::to_string(index)}, {"Type", "ss"}}},
                  {"Matrices", matrices}}}}}},
        false);
}

std::string result_frame(int count) {
    Value results = Value::array();
    for (int i = 0; i < count; ++i) {
        results.push_back(Value{{"ProxyInfo", {{"Name", "n" + std::to_string(i)}, {"Type", "ss"}}},
                                {"Matrices", Value::array({Value{{"Type", "TEST_PING_RTT"},
                                                                 {"Payload", to_json_string(Value{{"Value", 42}}, false)}}})}});
    }
    return to_json_string(Value{{"Result", {{"Results", results}}}, {"Error", ""}}, false);
}

std::vector<Value> two_nodes() { return {Value{{"name", "n0"}, {"type", "ss"}}, Value{{"name", "n1"}, {"type", "ss"}}}; }

// Hands the next prepared socket to the client.
MiaoSpeedClient::SocketOpener opener_for(std::unique_ptr<ScriptedSocket>& socket) {
    auto holder = std::make_shared<std::unique_ptr<ScriptedSocket>>(std::move(socket));
    return [holder](const MiaoSpeedClient::Headers&, std::chrono::milliseconds) -> std::unique_ptr<ms::TaskSocket> {
        if (!*holder) throw Error::transport("connection refused");
        return std::move(*holder);
    };
}

struct RecordingObserver final : ProgressObserver {
    std::vector<std::int64_t> queuing;
    std::vector<std::string> errors;
    std::function<void()> on_each;
    void on_progress(MiaoSpeedClient&, const ms::SlaveResponse& r) override {
        queuing.push_back(r.Progress.Queuing);
        if (on_each) on_each();
    }
    void on_error(MiaoSpeedClient&, const std::string& e) override { errors.push_back(e); }
};

struct RecordingSink final : ProgressSink {
    std::vector<std::pair<std::string, std::optional<Keyboard>>> published;
    void publish(const std::string& text, std::optional<Keyboard> kb) override { published.emplace_back(text, kb); }
};

}  // namespace

// --- client.rs dispatch_tests ---

TEST(ClientWatchdog, OnlyRenewsWhenCompletionCountIncreases) {
    const auto window = 30s;
    ProgressWatchdog watchdog(window);
    const auto expired = ProgressWatchdog::Clock::now() - window;
    watchdog.deadline = expired;
    watchdog.record(0);
    EXPECT_EQ(watchdog.deadline, expired);
    EXPECT_FALSE(watchdog.remaining().has_value());
    watchdog.record(1);
    const auto renewed = watchdog.deadline;
    EXPECT_GT(renewed, expired);
    watchdog.record(1);
    watchdog.record(0);
    EXPECT_EQ(watchdog.deadline, renewed);
}

TEST(ClientWatchdog, ErrorNamesTheWindow) {
    const ProgressWatchdog watchdog(180s);
    const auto err = watchdog.error(Lang{});
    EXPECT_EQ(err.kind, BackendErrorKind::Stalled);
    EXPECT_STREQ(err.what(), "Backend produced no new node results (180 s)");
}

TEST(ClientTruthiness, MatchesPython) {
    const auto progress = obj(R"({"ID":"x","Result":null,"Error":"","Progress":{"Index":0}})");
    EXPECT_FALSE(truthy_field(progress, "Result"));
    EXPECT_FALSE(truthy_field(progress, "Error"));
    EXPECT_TRUE(truthy_field(progress, "Progress"));

    const auto final_frame = obj(R"({"Result":{"Results":[{"ProxyInfo":{"Name":"n"}}]},"Error":""})");
    EXPECT_TRUE(truthy_field(final_frame, "Result"));
    EXPECT_FALSE(truthy_field(final_frame, "Error"));

    const auto misc = obj(R"({"a":0,"b":0.0,"c":1,"d":false,"e":true,"f":[],"g":{},"h":"x","i":[0]})");
    EXPECT_FALSE(truthy_field(misc, "a"));
    EXPECT_FALSE(truthy_field(misc, "b"));
    EXPECT_TRUE(truthy_field(misc, "c"));
    EXPECT_FALSE(truthy_field(misc, "d"));
    EXPECT_TRUE(truthy_field(misc, "e"));
    EXPECT_FALSE(truthy_field(misc, "f"));
    EXPECT_FALSE(truthy_field(misc, "g"));
    EXPECT_TRUE(truthy_field(misc, "h"));
    EXPECT_TRUE(truthy_field(misc, "i"));
    EXPECT_FALSE(truthy_field(misc, "missing"));
}

// --- client construction and helpers ---

TEST(Client, RejectsAnEmptyMatrixList) {
    try {
        MiaoSpeedClient client(local_slave(), ms::SlaveRequest{}, {});
        FAIL() << "expected an error";
    } catch (const BackendError& e) {
        EXPECT_EQ(e.kind, BackendErrorKind::Configuration);
        EXPECT_STREQ(e.what(), "SlaveRequest.Options.Matrices is empty");
    }
}

TEST(Client, FillsRequestNodesAndTokens) {
    std::vector<Value> nodes{Value{{"name", "a"}}, Value("raw: yaml")};
    MiaoSpeedClient client(local_slave(), ping_request(), nodes);
    ASSERT_EQ(client.request.Nodes.size(), 2u);
    EXPECT_EQ(client.request.Nodes[0].Name, "0");
    EXPECT_EQ(client.request.Nodes[0].Payload, R"({"name":"a"})");
    EXPECT_EQ(client.request.Nodes[1].Payload, "raw: yaml");
    EXPECT_EQ(client.buildtoken, bot::DEFAULT_BUILD_TOKEN);
    EXPECT_EQ(client.token, "tok");
    EXPECT_EQ(client.ssl_type, ms::SslType::None);

    auto tls = local_slave();
    tls.tls = true;
    tls.skipCertVerify = true;
    tls.buildtoken = "bt";
    const MiaoSpeedClient self_signed(tls, ping_request(), {});
    EXPECT_EQ(self_signed.ssl_type, ms::SslType::SelfSigned);
    EXPECT_EQ(self_signed.buildtoken, "bt");
}

TEST(Client, SignRequestSetsTheChallenge) {
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    const auto challenge = client.sign_request();
    EXPECT_FALSE(challenge.empty());
    EXPECT_EQ(challenge, client.request.Challenge);
    EXPECT_EQ(client.hash_miaospeed("", "abc"), ms::hash_ms(client.buildtoken, "tok", "abc"));
}

TEST(Client, ProgressTimeoutFollowsSpeedDurations) {
    MiaoSpeedClient client(local_slave(), ping_request(), {});
    EXPECT_EQ(client.progress_timeout(), 180s);
    client.request.Options.Matrices = {ms::SlaveRequestMatrixEntry{ms::MatrixType::SpeedAverage, ""},
                                       ms::SlaveRequestMatrixEntry{ms::MatrixType::UspeedAverage, ""}};
    client.request.Configs.DownloadDuration = 60;
    client.request.Configs.UploadDuration = 30;
    EXPECT_EQ(client.progress_timeout(), 210s);  // (60 + 30) * 2 + 30
    client.request.Options.Matrices = {ms::SlaveRequestMatrixEntry{ms::MatrixType::UspeedAverage, ""}};
    EXPECT_EQ(client.progress_timeout(), 180s);  // 30 * 2 + 30 = 90 < 180
}

TEST(Client, HandleTextDispatchesFrames) {
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    const Lang lang;
    ms::SlaveResponse response;
    EXPECT_EQ(client.handle_text("[1,2]", lang, &response), MiaoSpeedClient::FrameAction::Continue);
    EXPECT_EQ(client.handle_text(R"({"Progress":{}})", lang, &response), MiaoSpeedClient::FrameAction::Continue);
    EXPECT_EQ(client.handle_text(progress_frame(0, 3), lang, &response), MiaoSpeedClient::FrameAction::Progress);
    EXPECT_EQ(response.Progress.Queuing, 3);
    EXPECT_EQ(client.accumulator.completed_nodes(), 1u);
    try {
        client.handle_text(R"({"Error":"busy"})", lang, &response);
        FAIL();
    } catch (const BackendError& e) {
        EXPECT_EQ(e.kind, BackendErrorKind::Remote);
        EXPECT_STREQ(e.what(), "ERR busy");
    }
    try {
        client.handle_text("{not json", lang, &response);
        FAIL();
    } catch (const BackendError& e) {
        EXPECT_EQ(e.kind, BackendErrorKind::Protocol);
        EXPECT_EQ(std::string(e.what()).rfind("invalid websocket JSON: ", 0), 0u);
    }
    EXPECT_EQ(client.handle_text(result_frame(2), lang, &response), MiaoSpeedClient::FrameAction::Complete);
}

TEST(Client, ErrorTextPerKind) {
    const MiaoSpeedClient client(local_slave(), ping_request(), {});
    const Lang lang;
    EXPECT_EQ(client.error_text(BackendError(BackendErrorKind::Remote, "ERR x"), lang), "ERR x");
    EXPECT_EQ(client.error_text(BackendError(BackendErrorKind::Cancelled, ""), lang), "CANCELLED");
    EXPECT_EQ(client.error_text(BackendError(BackendErrorKind::Connection, "boom"), lang), "ERR boom");
    EXPECT_EQ(client.error_text(BackendError(BackendErrorKind::Stalled, "slow"), lang), "ERR slow");
}

// --- whole sessions against a scripted socket ---

TEST(ClientSession, CompletesAndReportsProgress) {
    auto socket = std::make_unique<ScriptedSocket>();
    socket->frames = {ms::SocketFrame::of(ms::SocketFrame::Kind::Binary), ms::SocketFrame::make_text(progress_frame(0, 2)),
                      ms::SocketFrame::make_text(progress_frame(1)), ms::SocketFrame::make_text(result_frame(2))};
    const auto log = socket->log;
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    client.opener = opener_for(socket);
    auto registry = std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated());
    RecordingObserver observer;
    const auto result = client.start("task-1", registry, &observer, Lang{});
    EXPECT_FALSE(result.data.contains("error")) << to_json_string(result.data, false);
    const auto node_key = ResultKeys::from_pack(builtin_language()).node_name;
    ASSERT_TRUE(result.data.contains(node_key)) << to_json_string(result.data, false);
    EXPECT_EQ(result.data[node_key], Value::array({"n0", "n1"}));
    EXPECT_EQ(observer.queuing, (std::vector<std::int64_t>{2, 0}));
    EXPECT_TRUE(observer.errors.empty());
    ASSERT_EQ(log->sent.size(), 1u);
    EXPECT_NE(log->sent[0].find("\"Challenge\""), std::string::npos);
    EXPECT_TRUE(log->clean);
    EXPECT_FALSE(log->aborted);
    EXPECT_GE(result.endTime, result.startTime);
    EXPECT_TRUE(registry->is_empty());  // the guard removed the connection
}

TEST(ClientSession, ReverseProgressShowsFirstAndLastWithinTheThrottle) {
    for (bool reverse : {false, true}) {
        auto socket = std::make_unique<ScriptedSocket>();
        socket->reverse = reverse;
        for (int i = 0; i < 4; ++i) socket->frames.push_back(ms::SocketFrame::make_text(progress_frame(i, 3 - i)));
        socket->frames.push_back(ms::SocketFrame::make_text(result_frame(4)));
        std::vector<Value> nodes;
        for (int i = 0; i < 4; ++i) nodes.push_back(Value{{"name", "n" + std::to_string(i)}, {"type", "ss"}});
        MiaoSpeedClient client(local_slave(), ping_request(), nodes);
        client.opener = opener_for(socket);
        RecordingObserver observer;
        client.start("k", std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated()), &observer, Lang{});
        // Frames arrive faster than 250 ms apart, so a reverse backend shows only the milestones.
        const std::vector<std::int64_t> expected = reverse ? std::vector<std::int64_t>{3, 0}
                                                           : std::vector<std::int64_t>{3, 2, 1, 0};
        EXPECT_EQ(observer.queuing, expected) << (reverse ? "reverse" : "direct");
    }
}

TEST(ClientSession, RemoteErrorReachesResultAndObserver) {
    auto socket = std::make_unique<ScriptedSocket>();
    socket->frames = {ms::SocketFrame::make_text(R"({"Error":"no slots"})")};
    const auto log = socket->log;
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    client.opener = opener_for(socket);
    RecordingObserver observer;
    const auto result =
        client.start("k", std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated()), &observer, Lang{});
    EXPECT_EQ(result.data["error"], "ERR no slots");
    EXPECT_EQ(observer.errors, (std::vector<std::string>{"ERR no slots"}));
    EXPECT_TRUE(log->aborted);
}

TEST(ClientSession, ClosedSocketUsesWsConnErr6) {
    auto socket = std::make_unique<ScriptedSocket>();
    socket->frames = {ms::SocketFrame::of(ms::SocketFrame::Kind::Closed)};
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    client.opener = opener_for(socket);
    const auto result =
        client.start("k", std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated()), nullptr, Lang{});
    EXPECT_EQ(result.data["error"], "ERR CLOSED");
}

TEST(ClientSession, OpenFailureIsAConnectionError) {
    std::unique_ptr<ScriptedSocket> none;
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    client.opener = opener_for(none);
    const auto result =
        client.start("k", std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated()), nullptr, Lang{});
    EXPECT_EQ(result.data["error"], "ERR 传输层错误: connection refused");
}

TEST(ClientSession, SendFailureAborts) {
    auto socket = std::make_unique<ScriptedSocket>();
    socket->fail_send = true;
    const auto log = socket->log;
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    client.opener = opener_for(socket);
    const auto result =
        client.start("k", std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated()), nullptr, Lang{});
    EXPECT_EQ(result.data["error"], "ERR 传输层错误: send request failed: broken pipe");
    EXPECT_TRUE(log->aborted);
}

TEST(ClientSession, StopFromTheConnectionTableCancels) {
    auto socket = std::make_unique<ScriptedSocket>();
    socket->frames = {ms::SocketFrame::make_text(progress_frame(0)), ms::SocketFrame::make_text(progress_frame(1))};
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    client.opener = opener_for(socket);
    auto registry = std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated());
    RecordingObserver observer;
    observer.on_each = [&] { registry->stop("task-9", 0); };
    const auto result = client.start("task-9", registry, &observer, Lang{});
    EXPECT_EQ(result.data["error"], "CANCELLED");
    EXPECT_EQ(observer.queuing.size(), 1u);
}

TEST(ClientSession, StallWithEveryNodeReportedRecoversTheResult) {
    auto socket = std::make_unique<ScriptedSocket>();
    // After two progress frames the script runs dry and recv reports a timeout.
    socket->frames = {ms::SocketFrame::make_text(progress_frame(0)), ms::SocketFrame::make_text(progress_frame(1))};
    const auto log = socket->log;
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    client.opener = opener_for(socket);
    const auto result =
        client.start("k", std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated()), nullptr, Lang{});
    EXPECT_FALSE(result.data.contains("error")) << to_json_string(result.data, false);
    EXPECT_EQ(result.data[ResultKeys::from_pack(builtin_language()).node_name], Value::array({"n0", "n1"}));
    EXPECT_TRUE(log->aborted);
}

TEST(ClientSession, StallWithMissingNodesFails) {
    auto socket = std::make_unique<ScriptedSocket>();
    socket->frames = {ms::SocketFrame::make_text(progress_frame(0))};
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    client.opener = opener_for(socket);
    const auto result =
        client.start("k", std::make_shared<ConnectionRegistry>(ConnectionRegistry::isolated()), nullptr, Lang{});
    EXPECT_EQ(result.data["error"], "ERR Backend produced no new node results (180 s)");
}

TEST(ClientPing, ReportsVersionAndLatency) {
    auto socket = std::make_unique<ScriptedSocket>();
    socket->frames = {ms::SocketFrame::make_text(R"({"Result":{"Results":[]},"MiaoSpeedVersion":"4.6.1"})")};
    MiaoSpeedClient client(local_slave(), ping_request(), {});
    client.opener = opener_for(socket);
    const auto r = client.ping_result(3s, PING_READ_TIMEOUT);
    EXPECT_EQ(r.error, "");
    EXPECT_GT(r.latency, 0.0);
    EXPECT_EQ(r.version, "4.6.1");
}

TEST(ClientPing, ClassifiesFailures) {
    const auto run = [](std::deque<ms::SocketFrame> frames) {
        auto socket = std::make_unique<ScriptedSocket>();
        socket->frames = std::move(frames);
        MiaoSpeedClient client(local_slave(), ping_request(), {});
        client.opener = opener_for(socket);
        return client.ping_result(3s, 200ms).error;
    };
    using F = ms::SocketFrame;
    EXPECT_EQ(run({F::make_text(R"({"Error":"bad token"})")}), "remote_error");
    EXPECT_EQ(run({F::make_text(R"({"Result":{}})")}), "invalid_response");
    EXPECT_EQ(run({F::make_text("[]")}), "invalid_response");
    EXPECT_EQ(run({F::make_text("nope")}), "invalid_response");
    EXPECT_EQ(run({F::of(F::Kind::Closed)}), "disconnected");
    EXPECT_EQ(run({}), "response_timeout");
    // A progress-style frame is skipped while waiting for the result.
    EXPECT_EQ(run({F::make_text(R"({"Result":null,"Error":""})"), F::make_text(R"({"Error":"x"})")}), "remote_error");

    std::unique_ptr<ScriptedSocket> none;
    MiaoSpeedClient refused(local_slave(), ping_request(), {});
    refused.opener = opener_for(none);
    EXPECT_EQ(refused.ping_result(3s, 200ms).error, "unreachable");
    EXPECT_EQ(refused.ping(), (std::pair<std::int64_t, std::string>{0, "N/A"}));

    MiaoSpeedClient timed_out(local_slave(), ping_request(), {});
    timed_out.opener = [](const MiaoSpeedClient::Headers&, std::chrono::milliseconds) -> std::unique_ptr<ms::TaskSocket> {
        throw Error::transport("connect timed out");
    };
    EXPECT_EQ(timed_out.ping_result(3s, 200ms).error, "connect_timeout");
}

TEST(ClientPing, ReverseFailureAsksThePool) {
    auto reverse = local_slave();
    reverse.reverse = true;
    reverse.id = "rev";
    const auto fail = [](const MiaoSpeedClient::Headers&, std::chrono::milliseconds) -> std::unique_ptr<ms::TaskSocket> {
        throw Error::transport("no idle session");
    };
    MiaoSpeedClient client(reverse, ping_request(), {});
    client.opener = fail;
    set_reverse_pool_probe({});
    EXPECT_EQ(client.ping_result(3s, 200ms).error, "configuration");
    set_reverse_pool_probe({[](const std::string& id) { return id == "rev"; }, [](const std::string&) -> std::size_t { return 2; }});
    EXPECT_EQ(client.ping_result(3s, 200ms).error, "busy");
    set_reverse_pool_probe({[](const std::string&) { return true; }, [](const std::string&) -> std::size_t { return 0; }});
    EXPECT_EQ(client.ping_result(3s, 200ms).error, "unreachable");
    set_reverse_pool_probe({});
}

// --- progress.rs tests ---

namespace {
struct FixedLang final : ProgressLang {
    std::string get(std::string_view key) const override {
        if (key == "KoiConfig_bot_bleft") return "[`";
        if (key == "KoiConfig_bot_bar") return "=";
        if (key == "KoiConfig_bot_bspace") return " ";
        if (key == "KoiConfig_bot_bright") return "`]";
        return "";
    }
};
}  // namespace

TEST(Progress, BarBoundedTo20Cells) {
    const FixedLang lang;
    auto [bar, pct] = progress_bar(0, 10, lang);
    EXPECT_EQ(bar, "[`                    `]");
    EXPECT_EQ(pct, 0.0);
    std::tie(bar, pct) = progress_bar(10, 10, lang);
    EXPECT_EQ(bar, "[`====================`]");
    EXPECT_EQ(pct, 100.0);
    EXPECT_EQ(progress_bar(15, 10, lang).second, 100.0);
}

TEST(Progress, TextUsesTaskCoreLabel) {
    const auto pack = builtin_language();
    const PackProgressLang lang(pack);
    EXPECT_NE(format_single_progress(1, 3, 10, 0, "Local", lang).find("速度测试进行中"), std::string::npos);
    EXPECT_NE(format_single_progress(2, 3, 10, 0, "Local", lang).find("拓扑分析测试进行中"), std::string::npos);
    EXPECT_NE(format_single_progress(3, 3, 10, 0, "Local", lang).find("连通性测试进行中"), std::string::npos);
    EXPECT_NE(format_single_progress(0, 3, 10, 0, "Local", lang).find("未知测试进行中"), std::string::npos);
}

TEST(Progress, RealtimeLimitSplitsByBackends) {
    EXPECT_EQ(realtime_limit(1, 40), 40u);
    EXPECT_EQ(realtime_limit(4, 40), 10u);
    EXPECT_EQ(realtime_limit(100, 40), 1u);
}

TEST(Progress, PipelineSchedulerReleasesOnFirstProgress) {
    const auto scheduler = create_scheduler("pipeline", 3);
    auto waiter = std::async(std::launch::async, [&] { scheduler->wait(1); });
    std::this_thread::sleep_for(20ms);
    scheduler->on_progress(0, 1, 10);
    EXPECT_EQ(waiter.wait_for(1s), std::future_status::ready);
}

// Upstream eb10413: progress never releases the next backend, only the finish does.
TEST(Progress, SequentialSchedulerReleasesOnlyAfterCompletion) {
    const auto scheduler = create_scheduler("sequential", 2);
    scheduler->wait(0);
    auto waiter = std::async(std::launch::async, [&] { scheduler->wait(1); });
    for (std::size_t current : {0u, 5u, 10u}) {
        scheduler->on_progress(0, current, 10);
        EXPECT_EQ(waiter.wait_for(20ms), std::future_status::timeout);
    }
    scheduler->on_finished(0);
    EXPECT_EQ(waiter.wait_for(1s), std::future_status::ready);
}

TEST(Progress, ErrorReleasesSuccessor) {
    const auto scheduler = create_scheduler("sequential", 2);
    auto waiter = std::async(std::launch::async, [&] { scheduler->wait(1); });
    std::this_thread::sleep_for(20ms);
    scheduler->on_finished(0);
    EXPECT_EQ(waiter.wait_for(1s), std::future_status::ready);
}

TEST(Progress, FirstBackendStartsAtOnceAndParallelNeverWaits) {
    const auto sequential = create_scheduler("sequential", 2);
    sequential->wait(0);
    sequential->wait(7);  // out of range: no event, no wait
    const auto parallel = create_scheduler(std::nullopt, 2);
    parallel->wait(1);
    SpeedTestGate gate(0, "pipeline");
    gate.wait_for_start(0);
    SUCCEED();
}

TEST(Progress, SingleObserverPublishesWhenDue) {
    auto sink = std::make_shared<RecordingSink>();
    const auto pack = builtin_language();
    SingleBackendProgressObserver observer(std::make_shared<PackProgressLang>(pack), ResultKeys::from_pack(pack));
    observer.sink = sink;
    observer.core_label = 3;
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    const Lang lang;
    ms::SlaveResponse response;
    client.handle_text(progress_frame(0), lang, &response);
    observer.on_progress(client, response);
    ASSERT_EQ(sink->published.size(), 1u);
    EXPECT_NE(sink->published[0].first.find("[1/2]"), std::string::npos);
    // Realtime is not possible, so only the stop button is offered.
    ASSERT_TRUE(sink->published[0].second.has_value());
    EXPECT_EQ(*sink->published[0].second, stop_ikm(*observer.lang));

    observer.inline_guest = true;
    client.handle_text(progress_frame(1), lang, &response);
    observer.on_progress(client, response);
    ASSERT_EQ(sink->published.size(), 2u);
    EXPECT_FALSE(sink->published[1].second.has_value());  // inline guest, not a speed test
    observer.on_error(client, "boom");
    EXPECT_EQ(sink->published.back().first, "boom");
}

TEST(Progress, MultiObserverHandleTracksEachBackend) {
    auto sink = std::make_shared<RecordingSink>();
    const FixedLang fixed;
    auto lang = std::make_shared<FixedLang>();
    auto shared = std::make_shared<MultiObserverHandle::Shared>(MultiBackendProgressObserver(
        1, 2, 2, {{"s1", "Local"}, {"s2", "Far"}}, std::nullopt, lang, sink));
    auto scheduler = create_scheduler("pipeline", 2);
    MultiObserverHandle handle(shared, scheduler, ResultKeys::from_pack(builtin_language()));
    MiaoSpeedClient client(local_slave(), ping_request(), two_nodes());
    const Lang l;
    ms::SlaveResponse response;
    client.handle_text(progress_frame(0), l, &response);
    handle.on_progress(client, response);
    EXPECT_EQ(shared->observer.states[0].current, 1u);
    EXPECT_EQ(shared->observer.states[0].status, BackendStatus::Running);
    ASSERT_EQ(sink->published.size(), 1u);  // the first flush is always due
    scheduler->wait(1);                     // pipeline released backend 1
    handle.on_error(client, "down");
    EXPECT_EQ(shared->observer.states[0].status, BackendStatus::Failed);
    shared->observer.mark_finished("s1");  // a failed backend stays failed
    EXPECT_EQ(shared->observer.states[0].status, BackendStatus::Failed);
    shared->observer.mark_finished("s2");
    EXPECT_EQ(shared->observer.states[1].current, 2u);
    EXPECT_NE(sink->published.back().first.find("`Local:` down"), std::string::npos);
    (void)fixed;
}
