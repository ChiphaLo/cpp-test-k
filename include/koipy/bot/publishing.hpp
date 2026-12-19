// Port of the text and naming parts of bot/src/miaospeed/publishing.rs: how a
// finished task is captioned, named, checked and reported as text. Drawing the
// result images and videos (koipy_core::export) is not ported yet.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::bot {

enum class RenderKind { Koi, KoiPro, Topo, TopoPro };

RenderKind select_render_kind(const TaskRequest& request, const Value& data);
std::size_t result_node_count(const localization::LanguagePack& lang, const TaskResult& result);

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
