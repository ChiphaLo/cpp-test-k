#include "koipy/bot/publishing.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <vector>

#include "koipy/bot/results.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/export/anime.hpp"
#include "koipy/export/naming.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

namespace {

// Rust `f64 as i64`: truncates toward zero, saturates, NaN → 0.
std::int64_t as_i64(double v) {
    if (std::isnan(v)) return 0;
    if (v >= 9.2233720368547758e18) return std::numeric_limits<std::int64_t>::max();
    if (v <= -9.2233720368547758e18) return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(v);
}

std::string py_str(const Value& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    if (value.is_null()) return "None";
    return to_json_string(value, false);
}

std::size_t char_count(std::string_view s) { return utf8_decode(s).size(); }

std::string take_chars(std::string_view s, std::size_t n) {
    auto cps = utf8_decode(s);
    if (cps.size() > n) cps.resize(n);
    return utf8_encode(cps);
}

std::string truncate_compact_text(std::string text) {
    if (char_count(text) > GUEST_COMPACT_MAX_TEXT_LENGTH)
        return take_chars(text, GUEST_COMPACT_MAX_TEXT_LENGTH - 3) + "...";
    return text;
}

std::string join(const std::vector<std::string>& parts, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out += sep;
        out += parts[i];
    }
    return out;
}

std::pair<std::size_t, std::vector<std::string>> compact_node_lines(const localization::LanguagePack& lang,
                                                                    const TaskResult& result) {
    const auto node_key = ResultKeys::from_pack(lang).node_name;
    std::vector<const Value*> node_names;
    if (result.data.is_object()) {
        auto it = result.data.find(node_key);
        if (it != result.data.end() && it->is_array())
            for (const auto& v : *it) node_names.push_back(&v);
    }
    const std::size_t node_count = node_names.size();
    std::vector<std::pair<std::string, const Value*>> metric_columns;
    if (result.data.is_object()) {
        for (auto it = result.data.begin(); it != result.data.end(); ++it) {
            if (metric_columns.size() >= GUEST_COMPACT_MAX_METRICS) break;
            const std::string& name = it.key();
            if (name == node_key || name.starts_with('_')) continue;
            if (!it->is_array() || it->size() < node_count) continue;
            metric_columns.emplace_back(name, &*it);
        }
    }
    std::vector<std::string> lines;
    for (std::size_t index = 0; index < node_names.size() && index < GUEST_COMPACT_MAX_NODES; ++index) {
        std::vector<std::string> metrics;
        for (const auto& [metric_name, values] : metric_columns) {
            std::string value = py_str(index < values->size() ? (*values)[index] : Value());
            if (char_count(value) > 48) value = take_chars(value, 45) + "...";
            metrics.push_back(metric_name + ": " + value);
        }
        std::string line = std::to_string(index + 1) + ". " + py_str(*node_names[index]);
        if (!metrics.empty()) line += " | " + join(metrics, " | ");
        lines.push_back(std::move(line));
    }
    if (node_count > GUEST_COMPACT_MAX_NODES)
        lines.push_back("... +" + std::to_string(node_count - GUEST_COMPACT_MAX_NODES) + lang.get_or("ws_info16", "个节点"));
    return {node_count, lines};
}

std::string replace_all(std::string text, std::string_view from, std::string_view to) {
    for (std::size_t pos = 0; (pos = text.find(from, pos)) != std::string::npos; pos += to.size())
        text.replace(pos, from.size(), to);
    return text;
}

}  // namespace

RenderKind select_render_kind(const TaskRequest& request, const Value& data) {
    const bool pro = data.is_object() && data.contains("_slave_names");
    if (request.contain_geo()) return pro ? RenderKind::TopoPro : RenderKind::Topo;
    return pro ? RenderKind::KoiPro : RenderKind::Koi;
}

std::size_t result_node_count(const localization::LanguagePack& lang, const TaskResult& result) {
    if (!result.data.is_object()) return 0;
    const auto node_key = ResultKeys::from_pack(lang).node_name;
    if (auto it = result.data.find(node_key); it != result.data.end() && it->is_array()) return it->size();
    if (auto it = result.data.find("_slave_names"); it != result.data.end() && it->is_array()) return it->size();
    if (auto it = result.data.find("inbound"); it != result.data.end() && it->is_object())
        for (const auto& column : *it)
            if (column.is_array()) return column.size();
    return 0;
}

std::string result_json_filename(const TaskRequest& request) {
    const std::string now = format_local_time(std::chrono::system_clock::now(), "%Y%m%d%H%M%S");
    return now + "-" + exporter::sanitize_file_stem(request.task.site) + "-" +
           exporter::sanitize_file_stem(request.task.name) + ".json";
}

std::string result_media_filename(const TaskRequest& request, std::string_view ext) {
    std::string_view site = request.task.site;
    while (!site.empty() && (site.front() == '*' || site.front() == '.')) site.remove_prefix(1);
    return exporter::next_export_time() + "-" + exporter::sanitize_file_stem(site) + "." + std::string(ext);
}

std::string result_delivery_caption(const localization::LanguagePack& lang, const config::KoiConfig& config,
                                    const TaskRequest& request, const TaskResult& result, bool with_total_elapsed) {
    const auto elapsed = as_i64(result.timeUsed);
    const auto total_elapsed = with_total_elapsed ? as_i64(now_secs() - request.task.createTime) : 0;
    const auto trace = result_trace_caption(config, request);
    return image_delivery_caption(lang, elapsed, total_elapsed,
                                  trace ? std::optional<std::string_view>(*trace) : std::nullopt);
}

std::string render_result_json(const TaskResult& result) { return to_json_string(result.data, true); }

std::optional<std::string> result_error_text(const localization::LanguagePack& lang, const TaskResult& result) {
    std::optional<std::string> raw;
    if (result.data.is_object()) {
        auto it = result.data.find("error");
        if (it != result.data.end() && it->is_string()) raw = it->get<std::string>();
    }
    if (!raw) raw = result.error;
    if (!raw) return std::nullopt;
    const std::string error(trim(*raw));
    if (error.empty()) return std::nullopt;
    if (error.starts_with("❌")) return error;
    return lang.get_or("error", "❌发生错误:") + " " + error;
}

std::string invalid_result_text(const localization::LanguagePack& lang) {
    return lang.get_or("result_invalid", "❌任务未返回有效的测速结果，请确认测速后端已启动且连接正常");
}

bool has_required_result_columns(const TaskRequest& request, const localization::LanguagePack& lang,
                                 const TaskResult& result) {
    switch (select_render_kind(request, result.data)) {
        case RenderKind::Koi:
        case RenderKind::KoiPro: {
            if (!result.data.is_object()) return false;
            auto it = result.data.find(ResultKeys::from_pack(lang).node_name);
            return it != result.data.end() && it->is_array() && !it->empty();
        }
        case RenderKind::Topo:
        case RenderKind::TopoPro:
            return true;
    }
    return true;
}

std::string render_result_text(const localization::LanguagePack& lang, const TaskResult& result) {
    if (auto error = result_error_text(lang, result)) return *error;
    auto [node_count, node_lines] = compact_node_lines(lang, result);
    if (node_count == 0) return invalid_result_text(lang);
    const auto duration = exporter::format_duration(as_i64(result.timeUsed));
    std::vector<std::string> lines;
    lines.push_back(replace_all(lang.get_or("result_completed", "✅任务完成，耗时 %1"), "%1", duration));
    lines.insert(lines.end(), node_lines.begin(), node_lines.end());
    return truncate_compact_text(join(lines, "\n"));
}

std::string render_result_fallback_text(const localization::LanguagePack& lang, std::string_view reason,
                                        const TaskResult& result) {
    std::string r(trim(reason));
    if (r.empty()) r = "-";
    const auto header =
        replace_all(lang.get_or("result_render_fallback", "⚠️结果图生成失败，已改为文本结果。\n原因：%1"), "%1", r);
    return header + "\n\n" + render_result_text(lang, result);
}

std::string guest_compact_text(const localization::LanguagePack& lang, const TaskRequest& request,
                               const TaskResult& result) {
    auto [node_count, node_lines] = compact_node_lines(lang, result);
    const std::string task_name = request.task.name.empty() ? lang.get_or("test", "连通性测试") : request.task.name;
    char secs[64];
    std::snprintf(secs, sizeof secs, "%.1f", std::max(result.timeUsed, 0.0));
    std::vector<std::string> lines{
        task_name + ": " + lang.get_or("success", "成功"),
        lang.get_or("task_name", "'") + request.task.site,
        std::to_string(node_count) + lang.get_or("ws_info16", "个节点"),
        lang.get_or("time_used", "⏱️测试耗时=") + " " + secs + "s",
    };
    lines.insert(lines.end(), node_lines.begin(), node_lines.end());
    return truncate_compact_text(join(lines, "\n"));
}

std::string image_delivery_caption(const localization::LanguagePack& lang, std::int64_t elapsed,
                                   std::int64_t total_elapsed, std::optional<std::string_view> additional_caption) {
    std::string caption = lang.get_or("time_used", "⏱️测试耗时=") + " " + std::to_string(elapsed) + "s";
    if (total_elapsed != 0) caption += lang.get_or("time_used2", "'") + " " + std::to_string(total_elapsed) + "s";
    if (additional_caption) caption += "\n" + std::string(*additional_caption);
    return caption;
}

std::optional<std::string> result_trace_caption(const config::KoiConfig& config, const TaskRequest& request) {
    if (!config.image.watermark.trace) return std::nullopt;
    const std::string creator = request.task.creator ? std::to_string(*request.task.creator) : "None";
    return "#uid_" + creator + " #timestamp_" + std::to_string(as_i64(request.task.createTime));
}

// ---------------------------------------------------------------------------
// Drawing the result (render_result_image / render_result_video)
// ---------------------------------------------------------------------------

std::string result_cell_text(const Value& value) {
    if (value.is_null()) return "None";
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    if (value.is_string()) return value.get<std::string>();
    if (value.is_array()) {
        std::vector<std::string> items;
        for (const auto& item : value) items.push_back("'" + result_cell_text(item) + "'");
        return "[" + join(items, ", ") + "]";
    }
    return to_json_string(value, false);
}

exporter::InfoTable info_table_from_data(const Value& data) {
    exporter::InfoTable table;
    if (!data.is_object()) return table;
    for (auto it = data.begin(); it != data.end(); ++it) {
        // Script cell styles reach the renderer as one JSON scalar.
        if (it.key() == STYLE_KEY) {
            table.insert(it.key(), {exporter::CellValue::make_scalar(to_json_string(*it, false))});
            continue;
        }
        if (it.key().starts_with('_') || !it->is_array()) continue;
        std::vector<exporter::CellValue> cells;
        for (const auto& item : *it) {
            if (item.is_array()) {
                std::vector<std::string> nested;
                for (const auto& inner : item) nested.push_back(result_cell_text(inner));
                cells.push_back(exporter::CellValue::make_nested(std::move(nested)));
            } else {
                cells.push_back(exporter::CellValue::make_scalar(result_cell_text(item)));
            }
        }
        table.insert(it.key(), std::move(cells));
    }
    return table;
}

namespace {

std::vector<std::string> slave_names_of(const Value& data) {
    std::vector<std::string> names;
    if (!data.is_object()) return names;
    if (auto it = data.find("_slave_names"); it != data.end() && it->is_array())
        for (const auto& v : *it) names.push_back(result_cell_text(v));
    return names;
}

exporter::InfoTable table_of(const Value& data, const char* key) {
    if (data.is_object())
        if (auto it = data.find(key); it != data.end() && it->is_object()) return info_table_from_data(*it);
    return {};
}

std::string lowercase(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// Encodes the PNG and asks for document delivery when either side reaches the pixel threshold.
RenderedImage finish(exporter::Canvas canvas, std::pair<std::uint32_t, std::uint32_t> size,
                     const config::ImageCfg& image) {
    RenderedImage out;
    try {
        out.bytes = canvas.report_png(image.cornerRadius);
    } catch (const std::exception& e) {
        throw RenderError(std::string("PNG 编码失败: ") + e.what());
    }
    out.size = size;
    out.force_document = exporter::requires_document(size, false, image.pixelThreshold);
    return out;
}

void require_data(const localization::LanguagePack& lang, const TaskResult& result) {
    if (!result.has_data()) throw RenderError(lang.get_or("ws_info13", "❌无效的测试结果数据，任务已被丢弃"));
}

}  // namespace

exporter::DrawConfig build_draw_config(const TaskRequest& request, const TaskResult& result,
                                       const config::KoiConfig& config, const localization::LanguagePack& lang,
                                       const std::filesystem::path& resources_dir, std::string_view app_version) {
    exporter::DrawConfig cfg;
    cfg.image = config.image;
    cfg.resources_dir = resources_dir;
    cfg.app_version = std::string(app_version);
    cfg.no_unlocked_stats = !request.contain_geo() || !request.contain_speed();
    std::optional<std::string_view> sort;
    if (request.runtime.sort) sort = config::sort_alias(lowercase(*request.runtime.sort));
    cfg.sort = std::string(sort.value_or("订阅原序"));
    cfg.timeused = exporter::format_duration_bare(as_i64(result.timeUsed));
    const auto traffic_key = lang.get_or("Export_TrafficUsed", "消耗流量");
    cfg.trafficused = 0.0;
    if (result.data.is_object())
        if (auto it = result.data.find(traffic_key); it != result.data.end() && it->is_number())
            cfg.trafficused = it->get<double>();
    // Show the active node filters in the report.
    cfg.filter.include = request.runtime.includeFilter;
    cfg.filter.exclude = request.runtime.excludeFilter;
    // Backend version suffix.
    cfg.slave_version.clear();
    if (result.data.is_object())
        if (auto it = result.data.find("version"); it != result.data.end() && it->is_string())
            cfg.slave_version = it->get<std::string>();
    const std::int64_t download_threads = request.configs ? request.configs->DownloadThreading : 4;
    const std::int64_t upload_threads = request.configs ? request.configs->UploadThreading : 4;
    cfg.thread_num = request.contain_uspeed()
                         ? "↓" + std::to_string(download_threads) + "↑" + std::to_string(upload_threads)
                         : "↓" + std::to_string(download_threads);
    cfg.slavereq.slave = request.slave;
    cfg.slavereq.slaves = request.slaves;
    cfg.slavereq.task_name = request.task.name;
    cfg.slavereq.task_site = request.task.site;
    cfg.slavereq.task_creator = request.task.creator;
    cfg.slavereq.task_create_time = request.task.createTime;
    cfg.slavereq.contain_geo = request.contain_geo();
    cfg.slavereq.contain_ping = request.contain_ping();
    cfg.slavereq.slave_ready = request.slave && !request.slave->is_reverse();
    cfg.slavereq.ping_url = request.runtime.pingURL.value_or("");
    return cfg;
}

exporter::KoiFont load_font(const std::filesystem::path& resources_dir, const config::KoiConfig& config,
                            std::int64_t size) {
    std::string_view raw = config.image.font;
    while (raw.starts_with("./")) raw.remove_prefix(2);
    std::filesystem::path path = resources_dir / std::filesystem::path(std::string(raw));
    if (!std::filesystem::is_regular_file(path)) {
        std::string_view stripped = raw;
        if (stripped.starts_with("resources/")) stripped.remove_prefix(std::string_view("resources/").size());
        path = resources_dir / std::filesystem::path(std::string(stripped));
    }
    try {
        return exporter::KoiFont::load(path, size);
    } catch (const std::exception& e) {
        throw RenderError(std::string("字体加载失败: ") + e.what());
    }
}

RenderedImage render_result_image(const TaskRequest& request, const TaskResult& result,
                                  const config::KoiConfig& config, const localization::LanguagePack& lang,
                                  const std::filesystem::path& resources_dir, std::string_view app_version) {
    require_data(lang, result);
    auto cfg = build_draw_config(request, result, config, lang, resources_dir, app_version);
    auto export_lang = exporter::ExportLang::from_pack(lang);
    const auto keys = ResultKeys::from_pack(lang);
    const auto kind = select_render_kind(request, result.data);

    switch (kind) {
        case RenderKind::Topo:
        case RenderKind::TopoPro: {
            const auto inbound = table_of(result.data, "inbound");
            const auto outbound = table_of(result.data, "outbound");
            const auto font = load_font(resources_dir, config, cfg.frontsize);
            std::optional<exporter::Composed> composed;
            try {
                composed = kind == RenderKind::TopoPro
                               ? exporter::TopoDrawPro::render(cfg, export_lang, font, inbound, outbound,
                                                               slave_names_of(result.data))
                               : exporter::TopoDraw::render(cfg, export_lang, font, inbound, outbound);
            } catch (const std::exception& e) {
                throw RenderError(std::string("拓扑图渲染失败: ") + e.what());
            }
            return finish(std::move(composed->canvas), composed->size, config.image);
        }
        case RenderKind::KoiPro: {
            auto font = load_font(resources_dir, config, cfg.frontsize);
            try {
                exporter::ProDraw draw(exporter::ProVariant::KoiPro, keys.node_name, info_table_from_data(result.data),
                                       std::move(cfg), std::move(export_lang), std::move(font),
                                       slave_names_of(result.data));
                auto canvas = draw.render();
                const std::pair<std::uint32_t, std::uint32_t> size{canvas.width(), canvas.height()};
                return finish(std::move(canvas), size, config.image);
            } catch (const RenderError&) {
                throw;
            } catch (const std::exception& e) {
                throw RenderError(std::string("多后端渲染失败: ") + e.what());
            }
        }
        case RenderKind::Koi:
            break;
    }
    auto font = load_font(resources_dir, config, cfg.frontsize);
    try {
        exporter::KoiDraw draw(exporter::KoiVariant::Koi, keys.node_name, info_table_from_data(result.data),
                               std::move(cfg), std::move(export_lang), std::move(font));
        auto canvas = draw.render();
        const std::pair<std::uint32_t, std::uint32_t> size{canvas.width(), canvas.height()};
        return finish(std::move(canvas), size, config.image);
    } catch (const RenderError&) {
        throw;
    } catch (const std::exception& e) {
        throw RenderError(std::string("渲染失败: ") + e.what());
    }
}

RenderedImage render_result_image_with_perf(const TaskRequest& request, const TaskResult& result,
                                            const config::KoiConfig& config, const localization::LanguagePack& lang,
                                            const std::filesystem::path& resources_dir, std::string_view app_version,
                                            RenderSource source) {
    auto timer = RenderTimer::start(source, config.image.memoryMonitor);
    auto image = render_result_image(request, result, config, lang, resources_dir, app_version);
    timer.finish(image.size, result_node_count(lang, result), image.bytes.size());
    return image;
}

RenderedImage render_result_video(const TaskRequest& request, const TaskResult& result,
                                  const config::KoiConfig& config, const localization::LanguagePack& lang,
                                  const std::filesystem::path& resources_dir, std::string_view app_version) {
    auto timer = RenderTimer::start(RenderSource::Video, config.image.memoryMonitor);
    require_data(lang, result);
    auto cfg = build_draw_config(request, result, config, lang, resources_dir, app_version);
    auto export_lang = exporter::ExportLang::from_pack(lang);
    const auto keys = ResultKeys::from_pack(lang);
    auto font = load_font(resources_dir, config, cfg.frontsize);
    std::optional<exporter::KoiAnimeDraw> anime;
    try {
        anime.emplace(exporter::KoiDraw(exporter::KoiVariant::Koi, keys.node_name, info_table_from_data(result.data),
                                        std::move(cfg), std::move(export_lang), std::move(font)));
    } catch (const std::exception& e) {
        throw RenderError(std::string("渲染失败: ") + e.what());
    }
    std::filesystem::path path;
    RenderedImage out;
    try {
        std::tie(path, out.size) = anime->draw_video_blocking(std::filesystem::temp_directory_path(), 60, 30);
    } catch (const std::exception& e) {
        throw RenderError(e.what());
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) throw RenderError("读取视频失败: " + path.string());
    out.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    std::filesystem::remove(path, ec);
    out.force_document = true;
    timer.finish(out.size, result_node_count(lang, result), out.bytes.size());
    return out;
}

}  // namespace koipy::bot
