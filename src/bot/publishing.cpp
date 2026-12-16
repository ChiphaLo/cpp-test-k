#include "koipy/bot/publishing.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include "koipy/bot/results.hpp"
#include "koipy/bot/state.hpp"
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

}  // namespace koipy::bot
