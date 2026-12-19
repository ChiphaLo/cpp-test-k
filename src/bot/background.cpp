#include "koipy/bot/background.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>

#include "koipy/log.hpp"

namespace koipy::bot {

std::uint64_t BackgroundTaskManager::create(std::optional<std::string> name, Job job) {
    Task task;
    task.id = next_id_.fetch_add(1);
    task.name = std::move(name);
    task.finished = std::make_shared<std::atomic<bool>>(false);
    task.error = std::make_shared<std::exception_ptr>();
    task.thread = std::jthread([job = std::move(job), finished = task.finished,
                                error = task.error](std::stop_token stop) {
        try {
            job(stop);
        } catch (...) {
            *error = std::current_exception();
        }
        finished->store(true, std::memory_order_release);
    });
    const auto id = task.id;
    std::lock_guard lock(mu_);
    tasks_.push_back(std::move(task));
    return id;
}

std::size_t BackgroundTaskManager::size() const {
    std::lock_guard lock(mu_);
    return tasks_.size();
}

void BackgroundTaskManager::finish(Task& task) {
    if (task.thread.joinable()) task.thread.join();
    if (*task.error) {
        try {
            std::rethrow_exception(*task.error);
        } catch (const std::exception& e) {
            log::error("后台任务异常退出 task_id=" + std::to_string(task.id) + " task=" + task.label() +
                       " error=" + e.what());
        } catch (...) {
            log::error("后台任务异常退出 task_id=" + std::to_string(task.id) + " task=" + task.label());
        }
    }
}

std::size_t BackgroundTaskManager::reap_finished() {
    std::vector<Task> done;
    {
        std::lock_guard lock(mu_);
        auto split = std::stable_partition(tasks_.begin(), tasks_.end(), [](const Task& task) {
            return !task.finished->load(std::memory_order_acquire);
        });
        std::move(split, tasks_.end(), std::back_inserter(done));
        tasks_.erase(split, tasks_.end());
    }
    for (auto& task : done) finish(task);
    return done.size();
}

void BackgroundTaskManager::cancel_all() {
    std::vector<Task> tasks;
    {
        std::lock_guard lock(mu_);
        tasks.swap(tasks_);
    }
    for (auto& task : tasks) task.thread.request_stop();
    for (auto& task : tasks) finish(task);
}

bool sleep_or_stop(std::stop_token stop, double seconds) {
    std::mutex mu;
    std::condition_variable_any cv;
    std::unique_lock lock(mu);
    cv.wait_for(lock, stop, std::chrono::duration<double>(seconds), [] { return false; });
    return stop.stop_requested();
}

std::optional<std::vector<TgBotCommand>> plan_bot_commands(const config::KoiConfig& config,
                                                           std::vector<TgBotCommand> existing) {
    std::vector<TgBotCommand> botcmds;
    if (!config.bot.autoResetCommands) botcmds = std::move(existing);
    if (config.bot.commands.empty()) return std::nullopt;

    auto cmd_lists = config.bot.commands;
    std::stable_sort(cmd_lists.begin(), cmd_lists.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    for (const auto& item : cmd_lists) {
        if (!item.enable || item.name.empty()) continue;
        std::string_view name = item.name;
        while (!name.empty() && name.front() == '/') name.remove_prefix(1);
        const TgBotCommand target{std::string(name), item.text.empty() ? std::string(name) : item.text};
        if (item.pin) {
            if (std::find(botcmds.begin(), botcmds.end(), target) == botcmds.end()) botcmds.push_back(target);
        } else {
            std::erase(botcmds, target);
        }
    }
    return botcmds;
}

bool first_is_usable(const collector::CollectedTexts& list) {
    return !list.empty() && list.front() && !list.front()->empty();
}

std::vector<std::string> yaml_strings(const std::vector<Value>& values) {
    std::vector<std::string> out;
    for (const auto& value : values)
        if (value.is_string()) out.push_back(value.get<std::string>());
    return out;
}

namespace {

std::vector<std::string> present(const collector::CollectedTexts& texts) {
    std::vector<std::string> out;
    for (const auto& text : texts)
        if (text) out.push_back(*text);
    return out;
}

// Rust {:?} of a Vec<String>: ["a", "b"].
std::string debug_list(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) out += (i ? ", \"" : "\"") + items[i] + "\"";
    return out + "]";
}

}  // namespace

std::pair<bool, bool> apply_sub_blacklist(const collector::CollectedTexts& urls,
                                          const collector::CollectedTexts& domains,
                                          const collector::BlacklistCollector& collector,
                                          const localization::LanguagePack& lang) {
    std::pair<bool, bool> updated{false, false};
    if (first_is_usable(urls)) {
        collector::sub_url_black_list().update(present(urls));
        log::info(lang.get_or("init1", "") + debug_list(collector.remote_url));
        updated.first = true;
    }
    if (first_is_usable(domains)) {
        collector::sub_domain_black_list().update(present(domains));
        log::info(lang.get_or("init3", "") + debug_list(collector.remote_url2));
        updated.second = true;
    } else {
        log::warn(lang.get_or("init2", ""));
    }
    return updated;
}

void init_sub_blacklist(const config::KoiConfig& config, const localization::LanguagePack& lang) {
    std::optional<std::vector<std::string>> urls, domains;
    if (config.bot.inviteBlacklistURL) urls = yaml_strings(*config.bot.inviteBlacklistURL);
    if (config.bot.inviteBlacklistDomain) domains = yaml_strings(*config.bot.inviteBlacklistDomain);
    const collector::BlacklistCollector collector(std::move(urls), std::move(domains), config.network.httpProxy);
    // collect() reports failures per source and never throws for a download.
    const auto [url_texts, domain_texts] = collector.collect();
    apply_sub_blacklist(url_texts, domain_texts, collector, lang);
}

}  // namespace koipy::bot
