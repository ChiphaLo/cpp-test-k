// Port of bot/src/telegram/mod.rs: the update loop (run), handle_update and send_action.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "koipy/bot/background.hpp"
#include "koipy/bot/command.hpp"
#include "koipy/bot/cron.hpp"
#include "koipy/bot/executor.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/invite.hpp"
#include "koipy/bot/job.hpp"
#include "koipy/bot/queue.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/telegram/ops.hpp"
#include "koipy/telegram/transport.hpp"

namespace koipy::telegram {

// Where an invitation goes (telegram/invite.rs InviteTarget).
struct InviteTarget {
    std::int64_t target_chat_id = 0;
    std::int32_t target_message_id = 0;
    std::int32_t command_message_id = 0;  // selector cache key
    std::int64_t target_user_id = 0;      // the invitee, session key
    std::int64_t owner_id = 0;
    std::string owner_name;
    std::optional<std::int32_t> topic_id;
};

// Why run() returned.
struct RunOutcome {
    bool by_command = false;  // /killme or /restart
    bool restart = false;     // /restart: the supervisor should start the bot again
};

class BotRunner {
public:
    BotRunner(Transport& transport, bot::AppState& state, bot::Registry registry, bot::LicenseGate& gate,
              const bot::Clock& clock);

    // Reads the bot's own identity and stores its id and usernames in the state.
    void start();
    // Startup jobs from telegram/mod.rs: publishes the command list and logs
    // the latency on this thread (the Telegram client is single-threaded),
    // then starts the blocklist download and the maintenance loop.
    void start_background();
    bot::BackgroundTaskManager& background() { return *background_; }

    // Handles one update. Returns true when a command asked the process to stop.
    // Throws when Telegram rejects a call; run() logs that and goes on.
    bool handle_update(const Update& update);

    // Polls updates and drives the cron queues once a second until `stop` is set
    // or a command asks to stop.
    RunOutcome run(const std::atomic<bool>& stop);

    // One cron pass: edits, deletes, WebSocket edits, queued files, then the
    // Telegram calls that task jobs handed over.
    void cron_tick();
    // Runs the Telegram calls that task jobs handed over.
    void drain_job_calls();

    // Replaces the executor made from the state (tests); null disables tasks.
    void set_task_executor(std::shared_ptr<const bot::TaskExecutor> executor) {
        executor_ = executor;
        state_.set_task_executor(std::move(executor));
    }
    // Task jobs still running on worker threads.
    std::size_t active_jobs() const { return jobs_->active.load(); }

    bot::MessageDeleteQueue& delete_queue() { return hub_->delete_queue; }
    bot::CronHub& cron_hub() { return *hub_; }
    const std::vector<std::string>& bot_usernames() const { return bot_usernames_; }
    std::optional<bot::action::Shutdown> last_shutdown() const { return last_shutdown_; }

private:
    bool handle_message(const IncomingMessage& message);
    void handle_callback(const CallbackQuery& query);
    // Button pages (src/telegram/callback.cpp).
    std::string selection_key(const CallbackQuery& query, std::int32_t& target_id);
    void edit_callback_message(const CallbackQuery& query, const std::string& text, const bot::Keyboard* buttons);
    void edit_script_selector(const CallbackQuery& query, const bot::SelectionCache& cache);
    void show_script_selector(const CallbackQuery& query, const bot::SelectionCache& cache);
    void edit_slave_multi_selector(const CallbackQuery& query, const bot::SelectionCache& cache);
    void invite_after_selector(const CallbackQuery& query, std::int32_t command_id, const bot::SelectionCache& cache);
    void advance_after_slave(const CallbackQuery& query, const std::string& key, std::int32_t target_id,
                             const bot::SelectionCache& cache);
    void apply_preset_and_submit(const CallbackQuery& query, const std::string& key, std::int32_t target_id,
                                 std::optional<std::string_view> preset, const std::vector<std::string>& items,
                                 bool include_configured);
    void submit_from_cache(const CallbackQuery& query, const std::string& key, std::int32_t target_id);
    void handle_config_update(const IncomingMessage& message);
    bool run_actions(const IncomingMessage& message, std::vector<bot::Action> actions);
    void send_action(const IncomingMessage& message, bot::Action action);
    void submit_task(const IncomingMessage& message, const bot::action::SubmitTask& task);
    void submit_prepared_task(const IncomingMessage& message, const bot::TaskRequest& request);
    // /checkslave(s): a notice, then the probes on a worker thread.
    void start_check(const IncomingMessage& message, bot::action::CheckSlaves job);
    void deliver_check_result(std::int64_t chat_id, std::int32_t bot_msg_id, std::int32_t reply_to,
                              std::vector<bot::Action> actions);
    void run_deferred(const IncomingMessage& message, bot::action::DeferredReplies deferred);
    // Invitations (src/telegram/invite.cpp).
    void start_invite(const InviteTarget& target);
    void run_invite_pass(const IncomingMessage& message, const std::string& params);
    // True when the message was the invitee's subscription (or a reply about it).
    bool handle_invite_input(const IncomingMessage& message);
    void finish_invite(const IncomingMessage& message, const bot::InviteSessionPtr& session, bot::InviteInput input);
    // Cancels invitations whose invitee sent nothing in time.
    void expire_invites();
    std::string sender_display(std::int64_t user_id);
    // Runs `job` on a detached worker thread with a snapshot of the state.
    void spawn_job(std::function<void(const bot::TaskJobEnv&)> job);

    // Calls handed over by task jobs; shared so a job may outlive the runner.
    struct JobCalls {
        std::mutex mu;
        std::deque<bot::OpsTask> calls;
        std::atomic<std::size_t> active{0};
    };

    Transport& transport_;
    bot::AppState& state_;
    bot::Registry registry_;
    bot::LicenseGate& gate_;
    const bot::Clock& clock_;
    TelegramOps ops_;
    bot::FloodLimiter flood_;
    std::shared_ptr<bot::CronHub> hub_ = std::make_shared<bot::CronHub>();
    std::shared_ptr<const bot::TaskExecutor> executor_;
    std::shared_ptr<JobCalls> jobs_ = std::make_shared<JobCalls>();
    std::vector<std::string> bot_usernames_;
    std::optional<bot::action::Shutdown> last_shutdown_;
    // Last, so its threads stop before the rest of the runner goes away.
    std::unique_ptr<bot::BackgroundTaskManager> background_ = std::make_unique<bot::BackgroundTaskManager>();
};

// background_tasks.rs on the Transport.
void sync_bot_commands(Transport& transport, const config::KoiConfig& config, const localization::LanguagePack& lang);
void log_latency(Transport& transport);
// One pass of the runtime-maintenance loop: the debug usage line.
std::string runtime_usage_report(const bot::CronHub& hub);

// Whether the command launches a speed-test task.
bool is_task_command(const std::string& name, const config::KoiConfig& config);
// Task commands and /re fall back to the replied-to message for their argument.
bool needs_reply_text(const std::string& name, const config::KoiConfig& config);

}  // namespace koipy::telegram
