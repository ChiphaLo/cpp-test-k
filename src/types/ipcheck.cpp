#include "koipy/types/ipcheck.hpp"

#include <cmath>
#include <cstdio>

#include "koipy/config/rename.hpp"

namespace koipy::types {

bool NetworkMetrics::available() const { return error.empty() && std::isfinite(url_test) && url_test > 0.0; }

bool NetworkMetrics::counts_as_failure() const {
    return !available() && error != "configuration" && error != "internal" && error != "busy";
}

std::string NetworkMetrics::format_ms(double ms) {
    if (ms < 0.0 || !std::isfinite(ms)) return "N/A";
    if (ms > 0.0 && ms < 0.01) return "<0.01ms";
    // Rust's `{:.2}` and printf's `%.2f` both round the exact binary value
    // half-to-even, so they agree digit for digit.
    char buf[400];
    std::snprintf(buf, sizeof buf, "%.2f", ms);
    std::string text(buf);
    while (!text.empty() && text.back() == '0') text.pop_back();
    while (!text.empty() && text.back() == '.') text.pop_back();
    return text + "ms";
}

NetworkMetrics& NetworkMetrics::mark_unsupported(std::string_view text) {
    unsupported = std::string(text);
    return *this;
}

bool NetworkMetrics::is_present() const { return !timestamp.empty() && !name.empty(); }

std::string NetworkMetricResult::to_json() const {
    try {
        return config::to_compact_json(serde::ser(*this));
    } catch (const std::exception&) {
        return "{}";
    }
}

}  // namespace koipy::types
