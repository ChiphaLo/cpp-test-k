#include "koipy/bot/realtime.hpp"

#include <utility>

#include "koipy/bot/client.hpp"
#include "koipy/bot/publishing.hpp"
#include "koipy/log.hpp"

namespace koipy::bot {

ImageRealtimeHook::ImageRealtimeHook(std::shared_ptr<const config::KoiConfig> config,
                                     std::shared_ptr<const localization::LanguagePack> lang,
                                     std::filesystem::path resources, std::shared_ptr<const ResultCleanHook> cleaner,
                                     std::int64_t chat_id, std::int32_t message_id, std::string app_version,
                                     OpsPoster post)
    : config_(std::move(config)),
      lang_(std::move(lang)),
      resources_(std::move(resources)),
      cleaner_(std::move(cleaner)),
      chat_id_(chat_id),
      message_id_(message_id),
      app_version_(std::move(app_version)),
      post_(std::move(post)) {}

bool ImageRealtimeHook::perf_log_due() {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(perf_mu_);
    if (last_perf_log_ && now - *last_perf_log_ < std::chrono::seconds(1)) return false;
    last_perf_log_ = now;
    return true;
}

void ImageRealtimeHook::render(MiaoSpeedClient& client, const TaskRequest& request,
                               const std::string& progress_text) {
    Value snapshot = client.accumulator.snapshot();
    if (!snapshot.is_object() || snapshot.empty()) return;
    // The same cleaning as the final result: "ms" on delays, converted speeds.
    const std::string ping_url = request.configs ? request.configs->PingAddress : std::string();
    const std::optional<std::string_view> sort =
        request.runtime.sort ? std::optional<std::string_view>(*request.runtime.sort) : std::nullopt;
    TaskResult result;
    result.data = cleaner_ ? cleaner_->clean(std::move(snapshot), sort, ping_url) : std::move(snapshot);

    const bool log_perf = perf_log_due();
    const auto started = std::chrono::steady_clock::now();
    RenderedImage rendered = render_result_image(request, result, *config_, *lang_, resources_, app_version_);
    if (log_perf) {
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        log::debug("实时图已渲染 width=" + std::to_string(rendered.size.first) +
                   " height=" + std::to_string(rendered.size.second) + " bytes=" +
                   std::to_string(rendered.bytes.size()) + " elapsed_ms=" + std::to_string(ms));
    }
    if (!post_) return;

    bool schedule = false;
    {
        std::lock_guard lock(pending_->mu);
        schedule = !pending_->image.has_value();
        pending_->image.emplace(std::move(rendered.bytes), progress_text);
    }
    if (!schedule) return;  // the queued edit picks up this newer image
    post_([pending = pending_, chat_id = chat_id_, message_id = message_id_](TaskJobOps& ops) {
        std::pair<std::vector<std::uint8_t>, std::string> image;
        {
            std::lock_guard lock(pending->mu);
            if (!pending->image) return;
            image = std::move(*pending->image);
            pending->image.reset();
        }
        try {
            ops.edit_photo(chat_id, message_id, image.first, std::string(REALTIME_IMAGE_NAME), image.second);
        } catch (const std::exception& e) {
            throw std::runtime_error(std::string("实时图编辑失败: ") + e.what());
        }
    });
}

ImageRealtimeFactory::ImageRealtimeFactory(std::shared_ptr<const config::KoiConfig> config,
                                           std::shared_ptr<const localization::LanguagePack> lang,
                                           std::filesystem::path resources,
                                           std::shared_ptr<const ResultCleanHook> cleaner, std::string app_version,
                                           OpsPoster post)
    : config_(std::move(config)),
      lang_(std::move(lang)),
      resources_(std::move(resources)),
      cleaner_(std::move(cleaner)),
      app_version_(std::move(app_version)),
      post_(std::move(post)) {}

std::shared_ptr<RealtimeHook> ImageRealtimeFactory::create(const TaskRequest&, std::int64_t chat_id,
                                                           std::int32_t message_id) {
    return std::make_shared<ImageRealtimeHook>(config_, lang_, resources_, cleaner_, chat_id, message_id,
                                               app_version_, post_);
}

}  // namespace koipy::bot
