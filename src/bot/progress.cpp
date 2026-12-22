#include "koipy/bot/progress.hpp"

#include <algorithm>
#include <cstdio>

#include "koipy/bot/client.hpp"
#include "koipy/log.hpp"

namespace koipy::bot {

void EditQueueProgressSink::publish(const std::string& text, std::optional<Keyboard> reply_markup) {
    hub_->edit_queue.put(chat_id_, static_cast<std::int32_t>(message_id_), text, delay_secs_, std::move(reply_markup));
}

namespace {

std::string repeat(const std::string& s, std::size_t n) {
    std::string out;
    out.reserve(s.size() * n);
    for (std::size_t i = 0; i < n; ++i) out += s;
    return out;
}

std::string fixed(double v, int digits) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", digits, v);
    return buf;
}

// Length of the node-name column in the progress table.
std::size_t current_count(const MiaoSpeedClient& client, const std::string& node_key) {
    const auto& data = client.accumulator.progress_data;
    if (!data.is_object()) return 0;
    const auto it = data.find(node_key);
    return it != data.end() && it->is_array() ? it->size() : 0;
}

}  // namespace

std::pair<std::string, double> progress_bar(std::size_t current, std::size_t total, const ProgressLang& lang) {
    const double percentage =
        total == 0 ? 0.0 : std::clamp(static_cast<double>(current) / static_cast<double>(total) * 100.0, 0.0, 100.0);
    const std::size_t filled = std::min<std::size_t>(static_cast<std::size_t>(percentage / 5.0), 20);
    const std::size_t empty = 20 - filled;
    std::string bar = lang.get("KoiConfig_bot_bleft");
    bar += repeat(lang.get("KoiConfig_bot_bar"), filled);
    bar += repeat(lang.get("KoiConfig_bot_bspace"), empty);
    bar += lang.get("KoiConfig_bot_bright");
    return {bar, percentage};
}

std::string format_single_progress(int core_label, std::size_t current, std::size_t total, std::int64_t queuing,
                                   std::string_view backend_comment, const ProgressLang& lang) {
    std::string test_text;
    switch (core_label) {
        case 1: test_text = lang.get("progress_1"); break;
        case 2: test_text = lang.get("progress_2"); break;
        case 3: test_text = lang.get("progress_3"); break;
        default: test_text = "未知测试进行中"; break;
    }
    const auto [bar, percentage] = progress_bar(current, total, lang);
    std::string queue_text;
    if (queuing > 0) queue_text = lang.get("progress_5") + " `" + std::to_string(queuing) + "`\n\n";
    const std::size_t display_current = std::min(current, total);
    std::string out = lang.get("progress_4");
    out += backend_comment;
    out += "\n" + test_text + "\n" + queue_text + bar + "\n\n" + lang.get("progress_6") + "\n";
    out += fixed(percentage, 2) + "%     [" + std::to_string(display_current) + "/" + std::to_string(total) + "]";
    return out;
}

int task_core_label(const TaskRequest& request) {
    if (request.contain_speed()) return 1;
    if (request.contain_geo()) return 2;
    return 3;
}

std::size_t realtime_limit(std::size_t backend_count, std::size_t base_limit) {
    if (backend_count <= 1) return base_limit;
    return std::max<std::size_t>(base_limit / backend_count, 1);
}

void RealtimeHook::render(MiaoSpeedClient&, const TaskRequest&, const std::string&) {}

// --- SingleBackendProgressObserver ---

SingleBackendProgressObserver::SingleBackendProgressObserver(std::shared_ptr<const ProgressLang> lang_in,
                                                             ResultKeys keys_in)
    : lang(std::move(lang_in)), keys(std::move(keys_in)) {}

// The realtime option of the task applies until someone presses the toggle.
bool SingleBackendProgressObserver::realtime_on() const {
    return realtime_enabled_or(chat_id, message_id, request && request->runtime.realtime);
}

Keyboard SingleBackendProgressObserver::progress_keyboard(const MiaoSpeedClient& client) const {
    const std::size_t limit = realtime_limit(client.metadata.total, REALTIME_LIMIT);
    if (!realtime_possible || client.metadata.total > 1 || client.nodes.size() > limit) return stop_ikm(*lang);
    return realtime_on() ? conntest_ikm2(*lang) : conntest_ikm(*lang);
}

std::string SingleBackendProgressObserver::progress_text(const MiaoSpeedClient& client, std::int64_t queuing,
                                                         std::string_view backend_comment) const {
    return format_single_progress(core_label, current_count(client, keys.node_name), client.nodes.size(), queuing,
                                  backend_comment, *lang);
}

void SingleBackendProgressObserver::publish_text_if_due(MiaoSpeedClient& client, std::int64_t queuing,
                                                        std::optional<Keyboard> keyboard, const ResultKeys& keys_in) {
    const std::size_t current = current_count(client, keys_in.node_name);
    const auto now = std::chrono::steady_clock::now();
    const double since = std::chrono::duration<double>(now - client.last_progress).count();
    const bool should_publish =
        current <= 1 || current == client.nodes.size() || (current % 4 == 0 && since > update_interval_secs);
    if (!should_publish) return;
    client.last_progress = now;
    const std::string text = progress_text(client, queuing, client.slave.comment);
    if (sink) sink->publish(text, std::move(keyboard));
}

void SingleBackendProgressObserver::on_progress(MiaoSpeedClient& client, const miaospeed::SlaveResponse& response) {
    // Inline guest tests offer only the stop control during speed measurements.
    std::optional<Keyboard> keyboard;
    if (inline_guest) {
        if (core_label == 1) keyboard = stop_ikm(*lang);
    } else {
        keyboard = progress_keyboard(client);
    }
    std::exception_ptr published;
    try {
        publish_text_if_due(client, response.Progress.Queuing, std::move(keyboard), keys);
    } catch (...) {
        published = std::current_exception();
    }
    if (realtime_possible && client.metadata.total <= 1 &&
        client.nodes.size() <= realtime_limit(client.metadata.total, REALTIME_LIMIT) &&
        realtime_on() && realtime && request) {
        const std::string text = progress_text(client, response.Progress.Queuing, client.slave.comment);
        try {
            realtime->render(client, *request, text);
        } catch (const std::exception& e) {
            log::debug(std::string("实时渲染失败（已忽略）: ") + e.what());
        }
    }
    if (published) std::rethrow_exception(published);
}

void SingleBackendProgressObserver::on_error(MiaoSpeedClient&, const std::string& error) {
    if (sink) sink->publish_error(error);
}

// --- MultiBackendProgressObserver ---

MultiBackendProgressObserver::MultiBackendProgressObserver(
    std::int64_t chat_id_in, std::int64_t message_id_in, std::size_t total_nodes,
    const std::vector<std::pair<std::string, std::string>>& comments, std::optional<Keyboard> keyboard_in,
    std::shared_ptr<const ProgressLang> lang_in, std::shared_ptr<ProgressSink> sink_in)
    : chat_id(chat_id_in),
      message_id(message_id_in),
      keyboard(std::move(keyboard_in)),
      lang(std::move(lang_in)),
      sink(std::move(sink_in)),
      last_update_(Clock::now() - std::chrono::hours(1)) {
    for (const auto& [id, comment] : comments) states.emplace_back(id, comment, total_nodes);
}

BackendProgressState* MultiBackendProgressObserver::state_mut(const std::string& backend_id) {
    for (auto& s : states)
        if (s.backend_id == backend_id) return &s;
    return nullptr;
}

void MultiBackendProgressObserver::update_state(const std::string& backend_id, std::size_t current,
                                                std::size_t total, std::int64_t queuing) {
    if (auto* state = state_mut(backend_id)) {
        state->current = std::min(current, total);
        state->total = total;
        state->queuing = queuing;
        state->status = BackendStatus::Running;
    }
}

void MultiBackendProgressObserver::set_error(const std::string& backend_id, const std::string& error) {
    if (auto* state = state_mut(backend_id)) {
        state->error = error;
        state->status = BackendStatus::Failed;
    }
    flush_if_due(true);
}

void MultiBackendProgressObserver::mark_finished(const std::string& backend_id) {
    if (auto* state = state_mut(backend_id); state && state->status != BackendStatus::Failed) {
        state->status = BackendStatus::Finished;
        state->current = state->total;
    }
    flush_if_due(true);
}

void MultiBackendProgressObserver::flush_if_due(bool force) {
    const auto now = Clock::now();
    if (!force && std::chrono::duration<double>(now - last_update_).count() < update_interval_secs) return;
    last_update_ = now;
    const std::string text = build_text();
    if (sink) sink->publish(text, keyboard);
}

std::string MultiBackendProgressObserver::build_text() const {
    std::vector<std::string> lines{lang->get("progress_6") + "\n"};
    std::vector<std::string> errors;
    for (const auto& state : states) {
        if (!state.error.empty()) {
            errors.push_back("`" + state.comment + ":` " + state.error + "\n");
            continue;
        }
        const auto [bar, percentage] = progress_bar(state.current, state.total, *lang);
        std::string line = "`" + state.comment + ":` \n" + bar + " " + fixed(percentage, 1) + "%\n";
        if (state.queuing > 0) line += " (Q:" + std::to_string(state.queuing) + ")";
        lines.push_back(std::move(line));
    }
    lines.insert(lines.end(), errors.begin(), errors.end());
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i) out += "\n";
        out += lines[i];
    }
    return out;
}

// --- MultiObserverHandle ---

void MultiObserverHandle::on_progress(MiaoSpeedClient& client, const miaospeed::SlaveResponse& response) {
    const std::string backend_id = client.slave.id.value_or("");
    const std::size_t current = current_count(client, keys.node_name);
    const std::size_t total = client.nodes.size();
    const std::int64_t queuing = response.Progress.Queuing;
    const std::size_t index = client.metadata.index;
    const bool force = current >= total;
    {
        std::lock_guard lock(shared->mu);
        shared->observer.update_state(backend_id, current, total, queuing);
    }
    scheduler->on_progress(index, current, total);
    std::lock_guard lock(shared->mu);
    shared->observer.flush_if_due(force);
}

void MultiObserverHandle::on_error(MiaoSpeedClient& client, const std::string& error) {
    std::lock_guard lock(shared->mu);
    shared->observer.set_error(client.slave.id.value_or(""), error);
}

// --- schedulers ---

EventScheduler::EventScheduler(std::size_t backend_count) {
    backend_count = std::max<std::size_t>(backend_count, 1);
    permits_.assign(backend_count, false);
    released_.assign(backend_count, false);
    permits_[0] = true;
}

void EventScheduler::wait(std::size_t index) {
    std::unique_lock lock(mu_);
    if (index >= permits_.size()) return;
    cv_.wait(lock, [&] { return permits_[index]; });
    permits_[index] = false;  // Notify::notified consumes the stored permit
}

void EventScheduler::release_successor(std::size_t index) {
    std::lock_guard lock(mu_);
    if (index < released_.size()) {
        if (released_[index]) return;
        released_[index] = true;
    }
    const std::size_t successor = index + 1;
    if (successor != 0 && successor < permits_.size()) {
        log::info("MiaoSpeed scheduler released backend " + std::to_string(successor) + " after backend " +
                  std::to_string(index));
        permits_[successor] = true;
        cv_.notify_all();
    }
}

void PipelineScheduler::on_progress(std::size_t index, std::size_t current, std::size_t) {
    if (current >= 1) on_finished(index);
}

// Sequential backends start only after the previous one has finished.
void SequentialScheduler::on_progress(std::size_t, std::size_t, std::size_t) {}

std::shared_ptr<BackendScheduler> create_scheduler(std::optional<std::string_view> mode, std::size_t backend_count) {
    if (mode == "pipeline") return std::make_shared<PipelineScheduler>(backend_count);
    if (mode == "sequential") return std::make_shared<SequentialScheduler>(backend_count);
    return std::make_shared<ParallelScheduler>();
}

SpeedTestGate::SpeedTestGate(std::size_t num_backends, std::string_view mode)
    : scheduler_(create_scheduler(mode, std::max<std::size_t>(num_backends, 1))) {}

}  // namespace koipy::bot
