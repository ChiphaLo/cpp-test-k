// Port of bot/src/state.rs: configuration and bot identity shared by handlers.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "koipy/config/hooks.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::bot {

class TaskExecutor;

class AppState {
public:
    AppState(config::KoiConfig config, localization::LanguagePack language);

    // Snapshots: the returned pointer stays valid while a reload swaps in a new one.
    std::shared_ptr<const config::KoiConfig> config() const;
    std::shared_ptr<const localization::LanguagePack> language() const;

    void replace_config(config::KoiConfig config);
    void replace_language(localization::LanguagePack language);
    // Saves to config_path (then reloads from disk) when set; throws koipy::Error.
    void commit_config(config::KoiConfig next);
    void on_reload(const config::ReloadHook& hook) { hooks_.add(hook); }
    std::size_t reload_hook_count() const { return hooks_.len(); }

    void set_config_path(std::string path);
    std::optional<std::string> config_path() const;
    void set_data_dir(std::string dir);
    std::optional<std::string> data_dir() const;
    void set_resources_dir(std::string dir);
    std::optional<std::string> resources_dir() const;

    std::string bot_username() const;
    void set_bot_username(std::string name);
    std::vector<std::string> bot_usernames() const;
    void set_bot_usernames(std::vector<std::string> names);
    std::optional<std::int64_t> bot_id() const;
    void set_bot_id(std::int64_t id);
    std::string default_invoker() const;

    // Null until the runner installs one; task commands then answer
    // TASK_NOT_INTEGRATED, as upstream does.
    using ExecutorFactory = std::function<std::shared_ptr<const TaskExecutor>(
        const AppState&, std::shared_ptr<const config::KoiConfig>)>;
    void set_task_executor(std::shared_ptr<const TaskExecutor> executor);
    // Builds an executor per task so each task runs with the configuration it was created with.
    void set_task_executor_factory(ExecutorFactory factory);
    bool has_task_executor() const;
    // An executor for the current configuration.
    std::shared_ptr<const TaskExecutor> task_executor() const;
    std::shared_ptr<const TaskExecutor> task_executor_for(std::shared_ptr<const config::KoiConfig> config) const;

    std::chrono::steady_clock::duration uptime() const { return std::chrono::steady_clock::now() - started_at_; }
    std::chrono::system_clock::time_point started_at() const { return started_wall_; }
    // "%Y-%m-%d %H:%M:%S" in local time.
    std::string started_at_local() const;

private:
    mutable std::mutex mu_;
    std::shared_ptr<const config::KoiConfig> config_;
    std::shared_ptr<const localization::LanguagePack> language_;
    config::ReloadHooks hooks_;
    std::optional<std::string> config_path_, data_dir_, resources_dir_;
    std::string bot_username_;
    std::vector<std::string> bot_usernames_;
    std::optional<std::int64_t> bot_id_;
    ExecutorFactory task_executor_;
    std::chrono::steady_clock::time_point started_at_;
    std::chrono::system_clock::time_point started_wall_;
};

// The bundled zh-CN pack (resources/localization/zh-CN.yml, embedded at build time).
localization::LanguagePack builtin_language();
// builtin_language() overlaid with translation.resources[translation.lang], resolved against base_dir.
localization::LanguagePack load_language(const config::KoiConfig& config, const std::string& base_dir);

// Rust chrono::Local formatting of a wall-clock time.
std::string format_local_time(std::chrono::system_clock::time_point tp, const char* fmt = "%Y-%m-%d %H:%M:%S");

}  // namespace koipy::bot
