// Port of bot/src/state.rs.
#include "koipy/bot/state.hpp"

#include <ctime>
#include <filesystem>

#include "koipy/config/loader.hpp"
#include "koipy/log.hpp"

namespace koipy::embedded {
extern const unsigned char zh_cn_yml[];
extern const std::size_t zh_cn_yml_len;
}  // namespace koipy::embedded

namespace koipy::bot {

AppState::AppState(config::KoiConfig config, localization::LanguagePack language)
    : config_(std::make_shared<const config::KoiConfig>(std::move(config))),
      language_(std::make_shared<const localization::LanguagePack>(std::move(language))),
      started_at_(std::chrono::steady_clock::now()),
      started_wall_(std::chrono::system_clock::now()) {}

std::shared_ptr<const config::KoiConfig> AppState::config() const {
    std::lock_guard lock(mu_);
    return config_;
}

std::shared_ptr<const localization::LanguagePack> AppState::language() const {
    std::lock_guard lock(mu_);
    return language_;
}

void AppState::replace_config(config::KoiConfig config) {
    {
        std::lock_guard lock(mu_);
        config_ = std::make_shared<const config::KoiConfig>(std::move(config));
    }
    hooks_.notify();
}

void AppState::replace_language(localization::LanguagePack language) {
    std::lock_guard lock(mu_);
    language_ = std::make_shared<const localization::LanguagePack>(std::move(language));
}

void AppState::commit_config(config::KoiConfig next) {
    if (auto path = config_path()) {
        next.save(*path);
        replace_config(config::load_file(*path).config);
    } else {
        replace_config(std::move(next));
    }
}

#define KOIPY_GETSET(field, type)                       \
    void AppState::set_##field(type value) {            \
        std::lock_guard lock(mu_);                      \
        field##_ = std::move(value);                    \
    }
KOIPY_GETSET(bot_username, std::string)
KOIPY_GETSET(bot_usernames, std::vector<std::string>)
#undef KOIPY_GETSET

void AppState::set_config_path(std::string path) {
    std::lock_guard lock(mu_);
    config_path_ = std::move(path);
}
std::optional<std::string> AppState::config_path() const {
    std::lock_guard lock(mu_);
    return config_path_;
}
void AppState::set_data_dir(std::string dir) {
    std::lock_guard lock(mu_);
    data_dir_ = std::move(dir);
}
std::optional<std::string> AppState::data_dir() const {
    std::lock_guard lock(mu_);
    return data_dir_;
}
void AppState::set_resources_dir(std::string dir) {
    std::lock_guard lock(mu_);
    resources_dir_ = std::move(dir);
}
std::optional<std::string> AppState::resources_dir() const {
    std::lock_guard lock(mu_);
    return resources_dir_;
}
std::string AppState::bot_username() const {
    std::lock_guard lock(mu_);
    return bot_username_;
}
std::vector<std::string> AppState::bot_usernames() const {
    std::lock_guard lock(mu_);
    return bot_usernames_;
}
std::optional<std::int64_t> AppState::bot_id() const {
    std::lock_guard lock(mu_);
    return bot_id_;
}
void AppState::set_bot_id(std::int64_t id) {
    std::lock_guard lock(mu_);
    bot_id_ = id;
}
std::string AppState::default_invoker() const {
    auto id = bot_id();
    return id ? std::to_string(*id) : std::string();
}

std::string format_local_time(std::chrono::system_clock::time_point tp, const char* fmt) {
    std::time_t t = std::chrono::system_clock::to_time_t(tp);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[64];
    std::size_t n = std::strftime(buf, sizeof buf, fmt, &tm);
    return std::string(buf, n);
}

std::string AppState::started_at_local() const { return format_local_time(started_wall_); }

localization::LanguagePack builtin_language() {
    try {
        return localization::LanguagePack::from_yaml_str(
            std::string_view(reinterpret_cast<const char*>(embedded::zh_cn_yml), embedded::zh_cn_yml_len));
    } catch (...) {
        return localization::LanguagePack::from_yaml_str("{}");
    }
}

localization::LanguagePack load_language(const config::KoiConfig& config, const std::string& base_dir) {
    localization::LanguagePack pack = builtin_language();
    auto it = config.translation.resources.find(config.translation.lang);
    if (it == config.translation.resources.end()) return pack;
    std::filesystem::path candidate(it->second);
    std::filesystem::path path = candidate.is_absolute() ? candidate : std::filesystem::path(base_dir) / candidate;
    try {
        pack.merge_over(localization::LanguagePack::from_yaml_file(path.string()));
    } catch (const std::exception& err) {
        log::warn("语言包加载失败，回退到内置 zh-CN path=" + path.string() + " error=" + err.what());
    }
    return pack;
}

void AppState::set_task_executor(std::shared_ptr<const TaskExecutor> executor) {
    if (!executor) {
        set_task_executor_factory(nullptr);
        return;
    }
    set_task_executor_factory(
        [executor](const AppState&, std::shared_ptr<const config::KoiConfig>) { return executor; });
}

void AppState::set_task_executor_factory(ExecutorFactory factory) {
    std::lock_guard lock(mu_);
    task_executor_ = std::move(factory);
}

bool AppState::has_task_executor() const {
    std::lock_guard lock(mu_);
    return static_cast<bool>(task_executor_);
}

std::shared_ptr<const TaskExecutor> AppState::task_executor() const { return task_executor_for(config()); }

std::shared_ptr<const TaskExecutor> AppState::task_executor_for(std::shared_ptr<const config::KoiConfig> config) const {
    ExecutorFactory factory;
    {
        std::lock_guard lock(mu_);
        factory = task_executor_;
    }
    if (!factory) return nullptr;
    return factory(*this, std::move(config));
}

}  // namespace koipy::bot
