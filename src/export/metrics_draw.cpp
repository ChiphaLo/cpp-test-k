#include "koipy/export/metrics_draw.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>

#include "koipy/error.hpp"
#include "koipy/localization/pack.hpp"

namespace koipy::exporter {
namespace {

constexpr const char* METRIC_FIELDS[] = {
    "id",           "name",        "status",          "timestamp",          "version",        "min_rtt",
    "avg_rtt",      "median_rtt",  "max_rtt",         "url_test",           "error",          "retries",
    "packet_loss",  "jitter",      "successful_samples", "failed_samples", "std_dev_rtt",    "percentile_95_rtt",
};

constexpr const char* DROPPED_FIELDS[] = {"id", "percentile_95_rtt"};

bool dropped(std::string_view f) {
    return std::any_of(std::begin(DROPPED_FIELDS), std::end(DROPPED_FIELDS), [&](const char* d) { return f == d; });
}

bool wants_ms_suffix(const std::string& field) {
    return field.find("rtt") != std::string::npos || field == "jitter" || field == "url_test";
}

std::string field_label(const localization::LanguagePack& pack, const std::string& field) {
    if (const std::string* v = pack.get("NetworkMetrics_" + field)) return *v;
    return field;
}

}  // namespace

std::string rust_f64_display(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value > 0 ? "inf" : "-inf";
    const bool neg = std::signbit(value);
    if (value == 0.0) return neg ? "-0" : "0";
    // Shortest round-trip digits in scientific form, then spelled out in full.
    char buf[64];
    auto res = std::to_chars(buf, buf + sizeof buf, std::fabs(value), std::chars_format::scientific);
    std::string sci(buf, res.ptr);
    const auto e = sci.find('e');
    std::string digits;
    for (char ch : sci.substr(0, e))
        if (ch != '.') digits += ch;
    const int exp = std::atoi(sci.c_str() + e + 1);
    std::string out;
    const int point = exp + 1;  // digits before the decimal point
    if (point <= 0) {
        out = "0." + std::string(static_cast<std::size_t>(-point), '0') + digits;
    } else if (static_cast<std::size_t>(point) >= digits.size()) {
        out = digits + std::string(static_cast<std::size_t>(point) - digits.size(), '0');
    } else {
        out = digits.substr(0, static_cast<std::size_t>(point)) + "." + digits.substr(static_cast<std::size_t>(point));
    }
    return neg ? "-" + out : out;
}

std::string failure_label(const localization::LanguagePack& pack, const std::string& reason) {
    if (reason.empty()) return "-";
    if (const std::string* v = pack.get("health_" + reason)) return *v;
    return reason;
}

std::vector<std::pair<std::string, std::string>> metric_columns(const localization::LanguagePack& pack) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const char* f : METRIC_FIELDS)
        if (!dropped(f)) out.emplace_back(f, field_label(pack, f));
    return out;
}

std::optional<std::string> metric_field_value(const localization::LanguagePack& pack, const types::NetworkMetrics& m,
                                              const std::string& field) {
    std::string text;
    // Rust formats each number with Display and parses it back before the
    // millisecond formatting; Display output always parses back to the same
    // value, so the number is used directly.
    std::optional<double> number;
    if (field == "id") {
        text = m.id;
    } else if (field == "name") {
        text = m.name;
    } else if (field == "status") {
        text = m.status;
    } else if (field == "timestamp") {
        text = m.timestamp;
    } else if (field == "version") {
        text = m.version;
    } else if (field == "min_rtt" || field == "median_rtt" || field == "avg_rtt" || field == "max_rtt" ||
               field == "packet_loss" || field == "jitter" || field == "std_dev_rtt") {
        if (m.unsupported) return *m.unsupported;
        number = field == "min_rtt"       ? m.min_rtt
                 : field == "avg_rtt"     ? m.avg_rtt
                 : field == "median_rtt"  ? m.median_rtt
                 : field == "max_rtt"     ? m.max_rtt
                 : field == "packet_loss" ? m.packet_loss
                 : field == "jitter"      ? m.jitter
                                          : m.std_dev_rtt;
    } else if (field == "url_test") {
        if (!m.available()) return std::string("—");
        number = m.url_test;
    } else if (field == "error") {
        text = failure_label(pack, m.error);
    } else if (field == "retries") {
        if (m.retries == 0) {
            text = "-";
        } else {
            text = std::to_string(m.retries) + " " + (m.available() ? "✅" : "❌");
        }
    } else if (field == "successful_samples") {
        text = std::to_string(m.successful_samples);
    } else if (field == "failed_samples") {
        text = std::to_string(m.failed_samples);
    } else if (field == "percentile_95_rtt") {
        number = m.percentile_95_rtt;
    } else {
        return std::nullopt;
    }
    if (wants_ms_suffix(field)) {
        if (number) return types::NetworkMetrics::format_ms(*number);
        // A text field whose name asks for a suffix: Rust parses the text.
        double v = 0.0;
        auto r = std::from_chars(text.data(), text.data() + text.size(), v);
        if (r.ec != std::errc() || r.ptr != text.data() + text.size()) return std::nullopt;
        return types::NetworkMetrics::format_ms(v);
    }
    if (number) return rust_f64_display(*number);
    return text;
}

std::pair<std::string, InfoTable> metric_table(const types::NetworkMetricResult& result,
                                               const localization::LanguagePack& pack) {
    auto columns = metric_columns(pack);
    std::string primary = columns.empty() ? std::string("name") : columns.front().second;
    InfoTable table;
    for (const auto& [field, label] : columns) {
        std::vector<CellValue> col;
        col.reserve(result.metrics.size());
        for (const auto& m : result.metrics)
            col.push_back(CellValue::make_scalar(metric_field_value(pack, m, field).value_or("")));
        table.insert(label, std::move(col));
    }
    return {primary, table};
}

KoiDraw NetworkMetricsDraw::build(const types::NetworkMetricResult& result, DrawConfig cfg,
                                  const localization::LanguagePack& pack, KoiFont font) {
    if (!result.is_truthy()) throw Error::draw("metrics_result is empty.");
    cfg.sort = "默认";
    auto [primary, table] = metric_table(result, pack);
    return KoiDraw(KoiVariant::Koi, primary, std::move(table), std::move(cfg), ExportLang::from_pack(pack),
                   std::move(font));
}

NetworkMetricsDraw::NetworkMetricsDraw(const types::NetworkMetricResult& result, DrawConfig cfg,
                                       const localization::LanguagePack& pack, KoiFont font)
    : koidraw_(build(result, std::move(cfg), pack, std::move(font))) {}

std::vector<std::uint8_t> NetworkMetricsDraw::draw() { return draw_with_size().first; }

std::pair<std::vector<std::uint8_t>, std::pair<std::uint32_t, std::uint32_t>> NetworkMetricsDraw::draw_with_size() {
    Canvas canvas = koidraw_.render();
    std::pair<std::uint32_t, std::uint32_t> size{canvas.image().width, canvas.image().height};
    return {canvas.report_png(koidraw_.cfg.image.cornerRadius), size};
}

}  // namespace koipy::exporter
