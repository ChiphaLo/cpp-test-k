// Port of bot/src/miaospeed/progress.rs: progress text, progress observers
// and the schedulers that decide when each backend may start.
//
// The original's futures become blocking calls. Observer and sink methods
// may throw BackendError.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/bot/cron.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/results.hpp"
#include "koipy/bot/speed_controls.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/miaospeed/types.hpp"

namespace koipy::bot {

class MiaoSpeedClient;

enum class BackendStatus { Pending, Running, Failed, Finished };

struct BackendProgressState {
    std::string backend_id;
    std::string comment;
    std::size_t total = 0;
    std::size_t current = 0;
    std::int64_t queuing = 0;
    BackendStatus status = BackendStatus::Pending;
    std::string error;

    BackendProgressState(std::string id, std::string c, std::size_t t)
        : backend_id(std::move(id)), comment(std::move(c)), total(t) {}
};

// (bar, percentage): 20 cells, percentage clamped to [0, 100].
std::pair<std::string, double> progress_bar(std::size_t current, std::size_t total, const ProgressLang& lang);
std::string format_single_progress(int core_label, std::size_t current, std::size_t total, std::int64_t queuing,
                                   std::string_view backend_comment, const ProgressLang& lang);
// 1 for speed, 2 for topology, 3 for everything else.
int task_core_label(const TaskRequest& request);
// Splits the realtime rendering allowance among backends, at least 1 each.
std::size_t realtime_limit(std::size_t backend_count, std::size_t base_limit);

class ProgressSink {
public:
    virtual ~ProgressSink() = default;
    virtual void publish(const std::string& text, std::optional<Keyboard> reply_markup) = 0;
    virtual void publish_error(const std::string& text) { publish(text, std::nullopt); }
};

// Sends progress through the cron edit queue, five seconds after the message was posted.
class EditQueueProgressSink : public ProgressSink {
public:
    EditQueueProgressSink(std::shared_ptr<CronHub> hub, std::int64_t chat_id, std::int64_t message_id)
        : hub_(std::move(hub)), chat_id_(chat_id), message_id_(message_id) {}
    void publish(const std::string& text, std::optional<Keyboard> reply_markup) override;
    // The job publishes the final error directly after draining progress.
    void publish_error(const std::string&) override {}

private:
    std::shared_ptr<CronHub> hub_;
    std::int64_t chat_id_;
    std::int64_t message_id_;
    std::uint64_t delay_secs_ = 5;
};

// Live rendering of partial results; the default does nothing.
class RealtimeHook {
public:
    virtual ~RealtimeHook() = default;
    virtual void render(MiaoSpeedClient& client, const TaskRequest& request, const std::string& progress_text);
};

class ProgressObserver {
public:
    virtual ~ProgressObserver() = default;
    virtual void on_progress(MiaoSpeedClient& client, const miaospeed::SlaveResponse& response) = 0;
    virtual void on_error(MiaoSpeedClient& client, const std::string& error) = 0;
};

class NullProgressObserver final : public ProgressObserver {
public:
    void on_progress(MiaoSpeedClient&, const miaospeed::SlaveResponse&) override {}
    void on_error(MiaoSpeedClient&, const std::string&) override {}
};

class SingleBackendProgressObserver final : public ProgressObserver {
public:
    SingleBackendProgressObserver(std::shared_ptr<const ProgressLang> lang, ResultKeys keys);

    Keyboard progress_keyboard(const MiaoSpeedClient& client) const;
    bool realtime_on() const;
    // Publishes when at most one node is done, when all are, or every fourth
    // node once `update_interval_secs` has passed since the last publish.
    void publish_text_if_due(MiaoSpeedClient& client, std::int64_t queuing, std::optional<Keyboard> keyboard,
                             const ResultKeys& keys);

    void on_progress(MiaoSpeedClient& client, const miaospeed::SlaveResponse& response) override;
    void on_error(MiaoSpeedClient& client, const std::string& error) override;

    std::shared_ptr<ProgressSink> sink;
    std::shared_ptr<RealtimeHook> realtime;
    double update_interval_secs = 4.0;
    std::shared_ptr<const ProgressLang> lang;
    ResultKeys keys;
    bool realtime_possible = false;
    std::int64_t chat_id = 0;
    std::int64_t message_id = 0;
    std::shared_ptr<const TaskRequest> request;
    int core_label = 0;
    bool inline_guest = false;

private:
    std::string progress_text(const MiaoSpeedClient& client, std::int64_t queuing,
                              std::string_view backend_comment) const;
};

// Combines every backend's progress into one message. Not locked; see MultiObserverHandle.
class MultiBackendProgressObserver {
public:
    using Clock = std::chrono::steady_clock;
    MultiBackendProgressObserver(std::int64_t chat_id, std::int64_t message_id, std::size_t total_nodes,
                                 const std::vector<std::pair<std::string, std::string>>& comments,
                                 std::optional<Keyboard> keyboard, std::shared_ptr<const ProgressLang> lang,
                                 std::shared_ptr<ProgressSink> sink);

    void update_state(const std::string& backend_id, std::size_t current, std::size_t total, std::int64_t queuing);
    void set_error(const std::string& backend_id, const std::string& error);
    void mark_finished(const std::string& backend_id);
    void flush_if_due(bool force);
    std::string build_text() const;

    std::int64_t chat_id;
    std::int64_t message_id;
    std::optional<Keyboard> keyboard;
    double update_interval_secs = 3.0;
    std::shared_ptr<const ProgressLang> lang;
    std::vector<BackendProgressState> states;
    std::shared_ptr<ProgressSink> sink;

private:
    BackendProgressState* state_mut(const std::string& backend_id);
    Clock::time_point last_update_;
};

class BackendScheduler {
public:
    virtual ~BackendScheduler() = default;
    // Blocks until backend `index` may start.
    virtual void wait(std::size_t index) = 0;
    virtual void on_progress(std::size_t index, std::size_t current, std::size_t total) = 0;
    virtual void on_finished(std::size_t index) = 0;
};

class ParallelScheduler final : public BackendScheduler {
public:
    void wait(std::size_t) override {}
    void on_progress(std::size_t, std::size_t, std::size_t) override {}
    void on_finished(std::size_t) override {}
};

// One start permit per backend; backend 0 holds one from the start, and a
// finished backend hands one to its successor, once.
class EventScheduler : public BackendScheduler {
public:
    explicit EventScheduler(std::size_t backend_count);
    void wait(std::size_t index) override;
    void on_progress(std::size_t, std::size_t, std::size_t) override {}
    void on_finished(std::size_t index) override { release_successor(index); }

private:
    void release_successor(std::size_t index);

    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<bool> permits_;
    std::vector<bool> released_;
};

// The next backend starts on the first progress update.
class PipelineScheduler final : public EventScheduler {
public:
    using EventScheduler::EventScheduler;
    void on_progress(std::size_t index, std::size_t current, std::size_t total) override;
};

// The next backend starts once this one has every node.
class SequentialScheduler final : public EventScheduler {
public:
    using EventScheduler::EventScheduler;
    void on_progress(std::size_t index, std::size_t current, std::size_t total) override;
};

// "pipeline", "sequential", anything else parallel.
std::shared_ptr<BackendScheduler> create_scheduler(std::optional<std::string_view> mode, std::size_t backend_count);

// A MultiBackendProgressObserver shared by every backend's client.
class MultiObserverHandle final : public ProgressObserver {
public:
    struct Shared {
        explicit Shared(MultiBackendProgressObserver o) : observer(std::move(o)) {}
        std::mutex mu;
        MultiBackendProgressObserver observer;
    };
    MultiObserverHandle(std::shared_ptr<Shared> shared, std::shared_ptr<BackendScheduler> scheduler, ResultKeys keys)
        : shared(std::move(shared)), scheduler(std::move(scheduler)), keys(std::move(keys)) {}

    void on_progress(MiaoSpeedClient& client, const miaospeed::SlaveResponse& response) override;
    void on_error(MiaoSpeedClient& client, const std::string& error) override;

    std::shared_ptr<Shared> shared;
    std::shared_ptr<BackendScheduler> scheduler;
    ResultKeys keys;
};

class SpeedTestGate {
public:
    SpeedTestGate(std::size_t num_backends, std::string_view mode);
    void wait_for_start(std::size_t backend_index) { scheduler_->wait(backend_index); }
    void signal_next(std::size_t backend_index, std::size_t current, std::size_t total) {
        scheduler_->on_progress(backend_index, current, total);
    }
    void signal_on_error(std::size_t backend_index) { scheduler_->on_finished(backend_index); }

private:
    std::shared_ptr<BackendScheduler> scheduler_;
};

}  // namespace koipy::bot
