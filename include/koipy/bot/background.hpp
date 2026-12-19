// Port of bot/src/background.rs and background_tasks.rs: tracked background
// threads, the startup jobs (command list, latency, blocklists) and the
// periodic maintenance loop.
#pragma once

#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "koipy/collector/blacklist.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::bot {

// Owns the threads of active background jobs. Tokio aborts a future at its
// next await; a C++ thread cannot be killed, so a job receives a stop token
// and is expected to return soon after a stop is requested.
class BackgroundTaskManager {
public:
    using Job = std::function<void(std::stop_token)>;

    BackgroundTaskManager() = default;
    BackgroundTaskManager(const BackgroundTaskManager&) = delete;
    BackgroundTaskManager& operator=(const BackgroundTaskManager&) = delete;
    ~BackgroundTaskManager() { cancel_all(); }

    std::uint64_t create(std::optional<std::string> name, Job job);
    // Tracked jobs, including finished ones that were not reaped yet.
    std::size_t size() const;
    bool empty() const { return size() == 0; }
    // Joins finished jobs; one that threw is logged, not rethrown.
    std::size_t reap_finished();
    // Requests a stop for every job and joins them all.
    void cancel_all();

private:
    struct Task {
        std::uint64_t id = 0;
        std::optional<std::string> name;
        std::shared_ptr<std::atomic<bool>> finished;
        std::shared_ptr<std::exception_ptr> error;
        std::jthread thread;
        std::string label() const { return name.value_or("<unnamed>"); }
    };
    static void finish(Task& task);

    mutable std::mutex mu_;
    std::vector<Task> tasks_;
    std::atomic<std::uint64_t> next_id_{0};
};

// Waits up to `seconds` or until a stop is requested; true when stopped.
bool sleep_or_stop(std::stop_token stop, double seconds);

// --- background_tasks.rs ---

struct TgBotCommand {
    std::string command, description;
    bool operator==(const TgBotCommand&) const = default;
};

// The command list to publish, starting from what Telegram already has (or
// nothing when autoResetCommands). nullopt when no commands are configured,
// in which case upstream leaves the list alone.
std::optional<std::vector<TgBotCommand>> plan_bot_commands(const config::KoiConfig& config,
                                                           std::vector<TgBotCommand> existing);

// Python truthiness of the first collected text.
bool first_is_usable(const collector::CollectedTexts& list);
// Strings of an optional YAML list; other scalars are skipped.
std::vector<std::string> yaml_strings(const std::vector<Value>& values);
// Feeds collected texts into the shared lists, as init_sub_blacklist does
// after its download. Returns {urls updated, domains updated}.
std::pair<bool, bool> apply_sub_blacklist(const collector::CollectedTexts& urls,
                                          const collector::CollectedTexts& domains,
                                          const collector::BlacklistCollector& collector,
                                          const localization::LanguagePack& lang);
// Downloads both blocklists named in the config (or the defaults) and applies them.
void init_sub_blacklist(const config::KoiConfig& config, const localization::LanguagePack& lang);

}  // namespace koipy::bot
