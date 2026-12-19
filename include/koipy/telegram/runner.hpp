// Port of bot/src/telegram/mod.rs: the update loop (run), handle_update and send_action.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "koipy/bot/command.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/queue.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/telegram/ops.hpp"
#include "koipy/telegram/transport.hpp"

namespace koipy::telegram {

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

    // Handles one update. Returns true when a command asked the process to stop.
    // Throws when Telegram rejects a call; run() logs that and goes on.
    bool handle_update(const Update& update);

    // Polls updates and drives the cron queues once a second until `stop` is set
    // or a command asks to stop.
    RunOutcome run(const std::atomic<bool>& stop);

    // One cron pass (upstream cron::tick, delete queue only for now).
    void cron_tick();

    bot::MessageDeleteQueue& delete_queue() { return delete_queue_; }
    const std::vector<std::string>& bot_usernames() const { return bot_usernames_; }
    std::optional<bot::action::Shutdown> last_shutdown() const { return last_shutdown_; }

private:
    bool handle_message(const IncomingMessage& message);
    void handle_callback(const CallbackQuery& query);
    void handle_config_update(const IncomingMessage& message);
    bool run_actions(const IncomingMessage& message, std::vector<bot::Action> actions);
    void send_action(const IncomingMessage& message, bot::Action action);

    Transport& transport_;
    bot::AppState& state_;
    bot::Registry registry_;
    bot::LicenseGate& gate_;
    const bot::Clock& clock_;
    TelegramOps ops_;
    bot::FloodLimiter flood_;
    bot::MessageDeleteQueue delete_queue_;
    bot::CronCounters counters_;
    std::vector<std::string> bot_usernames_;
    std::optional<bot::action::Shutdown> last_shutdown_;
};

// Whether the command launches a speed-test task.
bool is_task_command(const std::string& name, const config::KoiConfig& config);
// Task commands and /re fall back to the replied-to message for their argument.
bool needs_reply_text(const std::string& name, const config::KoiConfig& config);

}  // namespace koipy::telegram
