// Port of bot/src/telegram/mod.rs: the update loop (run), handle_update and send_action.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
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
#include "koipy/bot/guest.hpp"
#include "koipy/bot/invite.hpp"
#include "koipy/bot/router.hpp"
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

// A question the bot asked and the answer it waits for (state.rs pending_input,
// held by the config editor and the rule dialogs in telegram/callback.rs).
struct PendingInput {
    enum class Kind { CfgEdit, RuleEdit, RuleNewName, RuleNewUrl };
    Kind kind = Kind::CfgEdit;
    std::int64_t actor_id = 0;
    std::optional<std::string> actor_username;
    std::string target;                     // config path, or rule name
    std::optional<std::int64_t> rule_owner;  // RuleEdit: the rule's owner when asked
    bot::MessageHandle menu;                // the message whose button asked
    bot::MessageHandle prompt;              // the question
    std::int64_t deadline = 0;
};
inline constexpr std::int64_t PENDING_INPUT_SECS = 60;

// One guest's inline message and its selections (telegram/guest.rs GuestTask).
struct GuestTask {
    std::string inline_message_id;
    std::string task_id;
    bot::GuestSession session;
    bot::TaskRequest request;
    bool started = false;                         // guards against running twice
    std::optional<IncomingMessage> reply_message;  // what the guest's query replied to
};
// The session table is cleared when it reaches this size (GUEST_SESSION_LIMIT).
inline constexpr std::size_t GUEST_SESSION_LIMIT = 256;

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
        state_.set_task_executor(std::move(executor));
    }
    // Task jobs still running on worker threads.
    std::size_t active_jobs() const { return jobs_->active.load(); }
    // Shutdown: keeps running the calls jobs hand back until every job thread
    // has finished or `timeout` passes. Returns true when none is left.
    bool wait_jobs(std::chrono::milliseconds timeout);

    // Guest sessions waiting for a button or still running.
    std::size_t guest_session_count() const { return guest_sessions_.size(); }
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
    // Sends the "task submitted" receipt, protected when the task asks for it.
    SentMessage send_task_receipt(const bot::TaskRequest& request, std::int64_t chat_id, std::int32_t reply_to);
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

    // Config editor and rule pages (src/telegram/pages.cpp).
    void handle_cfg_page(const CallbackQuery& query, const bot::CallbackRoute& route);
    void handle_rule_page(const CallbackQuery& query, const bot::CallbackRoute& route);
    void handle_lang_select(const CallbackQuery& query, const std::string& code);
    void send_demo_image(const CallbackQuery& query);
    // Asks the rule dialog's question in the actor's private chat; false when it could not.
    bool ask_rule_input(PendingInput input, const std::string& prompt, bool first);
    // True when the message answered a question the bot asked in that chat.
    bool deliver_pending_input(const IncomingMessage& message);
    void answer_rule_input(const PendingInput& input, const std::string& text);
    void expire_pending_inputs();
    // Guest queries (src/telegram/guest.cpp).
    void handle_guest_query(const GuestQuery& query);
    void handle_guest_button(const CallbackQuery& query, const bot::GuestRoute& route);
    // Fetches a replied document if the task needs one, then runs the task on a worker.
    void start_guest_execution(const std::string& inline_message_id);
    void edit_inline(const std::string& inline_message_id, const std::string& text, const bot::Keyboard* buttons);
    void store_guest_session(GuestTask task);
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
    std::shared_ptr<JobCalls> jobs_ = std::make_shared<JobCalls>();
    std::vector<std::string> bot_usernames_;
    std::optional<bot::action::Shutdown> last_shutdown_;
    // Keyed by the chat the answer comes from; only the TDLib thread touches it.
    std::map<std::int64_t, PendingInput> pending_inputs_;
    // Keyed by inline message id; only the TDLib thread touches it.
    std::map<std::string, GuestTask> guest_sessions_;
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
