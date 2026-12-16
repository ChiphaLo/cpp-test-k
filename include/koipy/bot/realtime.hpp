// Port of bot/src/miaospeed/realtime.rs: live result images while a speed
// test runs. The hook renders on the task thread and hands the photo edit to
// the Telegram thread through the job poster; edits that have not gone out
// yet are replaced by the newest image instead of piling up.
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "koipy/bot/job.hpp"
#include "koipy/bot/progress.hpp"
#include "koipy/bot/service.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::bot {

inline constexpr std::string_view REALTIME_IMAGE_NAME = "koipy-realtime.png";

class ImageRealtimeHook final : public RealtimeHook {
public:
    ImageRealtimeHook(std::shared_ptr<const config::KoiConfig> config,
                      std::shared_ptr<const localization::LanguagePack> lang, std::filesystem::path resources,
                      std::shared_ptr<const ResultCleanHook> cleaner, std::int64_t chat_id, std::int32_t message_id,
                      std::string app_version, OpsPoster post);

    // Renders the cleaned snapshot; nothing happens while it is empty.
    // Throws RenderError when drawing fails (the observer logs and ignores it).
    void render(MiaoSpeedClient& client, const TaskRequest& request, const std::string& progress_text) override;

private:
    struct Pending {
        std::mutex mu;
        std::optional<std::pair<std::vector<std::uint8_t>, std::string>> image;  // bytes, caption
    };

    bool perf_log_due();

    std::shared_ptr<const config::KoiConfig> config_;
    std::shared_ptr<const localization::LanguagePack> lang_;
    std::filesystem::path resources_;
    std::shared_ptr<const ResultCleanHook> cleaner_;
    std::int64_t chat_id_;
    std::int32_t message_id_;
    std::string app_version_;
    OpsPoster post_;
    std::shared_ptr<Pending> pending_ = std::make_shared<Pending>();
    std::mutex perf_mu_;
    std::optional<std::chrono::steady_clock::time_point> last_perf_log_;
};

class ImageRealtimeFactory final : public RealtimeFactory {
public:
    ImageRealtimeFactory(std::shared_ptr<const config::KoiConfig> config,
                         std::shared_ptr<const localization::LanguagePack> lang, std::filesystem::path resources,
                         std::shared_ptr<const ResultCleanHook> cleaner, std::string app_version, OpsPoster post);

    std::shared_ptr<RealtimeHook> create(const TaskRequest& request, std::int64_t chat_id,
                                         std::int32_t message_id) override;

private:
    std::shared_ptr<const config::KoiConfig> config_;
    std::shared_ptr<const localization::LanguagePack> lang_;
    std::filesystem::path resources_;
    std::shared_ptr<const ResultCleanHook> cleaner_;
    std::string app_version_;
    OpsPoster post_;
};

}  // namespace koipy::bot
