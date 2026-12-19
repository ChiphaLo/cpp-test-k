// Backend health and latency report (upstream utils/src/export/metrics_draw.rs).
#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "koipy/export/draw.hpp"
#include "koipy/types/ipcheck.hpp"

namespace koipy::localization {
class LanguagePack;
}

namespace koipy::exporter {

// Formats an f64 like Rust's `Display`: shortest round-trip digits, never an
// exponent ("1e21" prints all 22 digits), "-0" for negative zero, "NaN",
// "inf" and "-inf".
std::string rust_f64_display(double value);

// "-" for an empty reason, otherwise the pack's `health_<reason>` text or the
// reason itself.
std::string failure_label(const localization::LanguagePack& pack, const std::string& reason);

// (field, label) pairs for the report, without the dropped fields.
std::vector<std::pair<std::string, std::string>> metric_columns(const localization::LanguagePack& pack);

// One metric cell, or nullopt for an unknown field or an unparsable number.
std::optional<std::string> metric_field_value(const localization::LanguagePack& pack, const types::NetworkMetrics& m,
                                              const std::string& field);

// Primary key label and the table that KoiDraw renders.
std::pair<std::string, InfoTable> metric_table(const types::NetworkMetricResult& result,
                                               const localization::LanguagePack& pack);

class NetworkMetricsDraw {
public:
    // Throws Error::draw("metrics_result is empty.") for an empty result.
    NetworkMetricsDraw(const types::NetworkMetricResult& result, DrawConfig cfg,
                       const localization::LanguagePack& pack, KoiFont font);

    std::vector<std::uint8_t> draw();
    // PNG bytes and the canvas size, which decides photo or document.
    std::pair<std::vector<std::uint8_t>, std::pair<std::uint32_t, std::uint32_t>> draw_with_size();

    const KoiDraw& koidraw() const { return koidraw_; }

private:
    static KoiDraw build(const types::NetworkMetricResult& result, DrawConfig cfg,
                         const localization::LanguagePack& pack, KoiFont font);
    KoiDraw koidraw_;
};

}  // namespace koipy::exporter
