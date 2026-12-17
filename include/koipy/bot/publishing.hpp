// Port of bot/src/miaospeed/publishing.rs: how a finished task is drawn,
// captioned, named, checked and reported as text.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"
#include "koipy/export/draw.hpp"
#include "koipy/export/font.hpp"
#include "koipy/export/table.hpp"
#include "koipy/bot/perf.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::bot {

enum class RenderKind { Koi, KoiPro, Topo, TopoPro };

RenderKind select_render_kind(const TaskRequest& request, const Value& data);
std::size_t result_node_count(const localization::LanguagePack& lang, const TaskResult& result);

// A drawn report.
struct RenderedImage {
    std::vector<std::uint8_t> bytes;
    std::pair<std::uint32_t, std::uint32_t> size;
    // Sends the result as an uncompressed document.
    bool force_document = false;
};

// Rendering failed; what() is the text shown to the user (upstream's Err(String)).
class RenderError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Result columns as a drawing table; keys starting with '_' and non-list values are skipped.
exporter::InfoTable info_table_from_data(const Value& data);
// Python str() of a result value, as the drawing table shows it.
std::string result_cell_text(const Value& value);
exporter::DrawConfig build_draw_config(const TaskRequest& request, const TaskResult& result,
                                       const config::KoiConfig& config, const localization::LanguagePack& lang,
                                       const std::filesystem::path& resources_dir, std::string_view app_version);
// Throws RenderError("字体加载失败: ...").
exporter::KoiFont load_font(const std::filesystem::path& resources_dir, const config::KoiConfig& config,
                            std::int64_t size);
// Draws the result as a PNG report; throws RenderError.
RenderedImage render_result_image(const TaskRequest& request, const TaskResult& result,
                                  const config::KoiConfig& config, const localization::LanguagePack& lang,
                                  const std::filesystem::path& resources_dir, std::string_view app_version);
// render_result_image plus one INFO performance line (RenderTimer) for `source`.
RenderedImage render_result_image_with_perf(const TaskRequest& request, const TaskResult& result,
                                            const config::KoiConfig& config, const localization::LanguagePack& lang,
                                            const std::filesystem::path& resources_dir, std::string_view app_version,
                                            RenderSource source);
// Draws the animated report with FFmpeg (blocking); throws RenderError.
RenderedImage render_result_video(const TaskRequest& request, const TaskResult& result,
                                  const config::KoiConfig& config, const localization::LanguagePack& lang,
                                  const std::filesystem::path& resources_dir, std::string_view app_version);

std::string result_json_filename(const TaskRequest& request);
std::string result_media_filename(const TaskRequest& request, std::string_view ext);
std::string result_delivery_caption(const localization::LanguagePack& lang, const config::KoiConfig& config,
                                    const TaskRequest& request, const TaskResult& result, bool with_total_elapsed);
// serde_json::to_string_pretty of the result columns.
std::string render_result_json(const TaskResult& result);

std::optional<std::string> result_error_text(const localization::LanguagePack& lang, const TaskResult& result);
std::string invalid_result_text(const localization::LanguagePack& lang);
bool has_required_result_columns(const TaskRequest& request, const localization::LanguagePack& lang,
                                 const TaskResult& result);
std::string render_result_text(const localization::LanguagePack& lang, const TaskResult& result);
std::string render_result_fallback_text(const localization::LanguagePack& lang, std::string_view reason,
                                        const TaskResult& result);

inline constexpr std::size_t GUEST_COMPACT_MAX_NODES = 12;
inline constexpr std::size_t GUEST_COMPACT_MAX_METRICS = 4;
inline constexpr std::size_t GUEST_COMPACT_MAX_TEXT_LENGTH = 3900;

std::string guest_compact_text(const localization::LanguagePack& lang, const TaskRequest& request,
                               const TaskResult& result);
std::string image_delivery_caption(const localization::LanguagePack& lang, std::int64_t elapsed,
                                   std::int64_t total_elapsed, std::optional<std::string_view> additional_caption);
std::optional<std::string> result_trace_caption(const config::KoiConfig& config, const TaskRequest& request);

}  // namespace koipy::bot
