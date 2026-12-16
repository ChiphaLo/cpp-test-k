// Port of bot/src/miaospeed/submit.rs: applies node filters, DNS settings and
// the task name before a task is run.
#pragma once

#include <optional>
#include <string>

#include "koipy/bot/task_types.hpp"
#include "koipy/cleaner/clash.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::bot {

class TaskSubmissionService {
public:
    TaskSubmissionService(const config::KoiConfig& config, const localization::LanguagePack& language)
        : config_(config), language_(language) {}

    void prepare(TaskRequest& request, cleaner::ClashCleaner& cleaner, bool is_invite) const;
    // The error text to show, or nullopt when the task can run.
    std::optional<std::string> prepare_for_execution(TaskRequest& request, cleaner::ClashCleaner& cleaner,
                                                     bool is_invite) const;
    void apply_nodes(TaskRequest& request, cleaner::ClashCleaner& cleaner) const;
    void apply_dns(TaskRequest& request, const cleaner::ClashCleaner& cleaner, bool is_invite) const;
    void set_task_name(TaskRequest& request) const;

private:
    std::string lang(std::string_view key, std::string_view fallback) const;
    bool is_configured_user(std::optional<std::int64_t> actor) const;

    const config::KoiConfig& config_;
    const localization::LanguagePack& language_;
};

}  // namespace koipy::bot
