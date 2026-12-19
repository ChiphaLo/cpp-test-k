#include "koipy/export/naming.hpp"

#include <chrono>
#include <ctime>
#include <mutex>
#include <optional>
#include <thread>

#include "koipy/strutil.hpp"

namespace koipy::exporter {

std::string sanitize_file_stem(std::string_view input) {
    constexpr std::size_t MAX_STEM_BYTES = 112;
    std::string cleaned;
    for (char32_t c : utf8_decode(trim(input))) {
        switch (c) {
            case '<': case '>': case ':': case '"': case '/': case '\\': case '|': case '?': case '*':
                cleaned += '-';
                break;
            default:
                if (c <= 0x1f) cleaned += '-';
                else utf8_append(cleaned, c);
        }
    }
    // floor_char_boundary(MAX_STEM_BYTES - 1)
    std::size_t end = std::min(cleaned.size(), MAX_STEM_BYTES - 1);
    while (end > 0 && end < cleaned.size() && (static_cast<unsigned char>(cleaned[end]) & 0xC0) == 0x80) --end;
    std::string_view trimmed(cleaned.data(), end);
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '.')) trimmed.remove_suffix(1);
    if (trimmed.empty()) return "unnamed";
    std::string base(trimmed.substr(0, trimmed.find('.')));
    for (auto& ch : base)
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    bool reserved = base == "CON" || base == "PRN" || base == "AUX" || base == "NUL";
    for (std::string_view prefix : {"COM", "LPT"}) {
        if (!std::string_view(base).starts_with(prefix)) continue;
        const std::string_view suffix = std::string_view(base).substr(prefix.size());
        for (std::string_view digit : {"1", "2", "3", "4", "5", "6", "7", "8", "9", "¹", "²", "³"})
            if (suffix == digit) reserved = true;
    }
    if (reserved) return "_" + std::string(trimmed);
    return std::string(trimmed);
}

std::string next_export_time() {
    static std::mutex mu;
    static std::optional<std::string> last;
    auto now_label = [] {
        const auto now = std::chrono::system_clock::now();
        const std::time_t t = std::chrono::system_clock::to_time_t(now);
        std::tm tm{};
        localtime_r(&t, &tm);
        char buf[32];
        std::strftime(buf, sizeof buf, "%Y-%m-%dT%H-%M-%S", &tm);
        const auto micros =
            std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count() % 1000000;
        char frac[8];
        std::snprintf(frac, sizeof frac, "%06lld", static_cast<long long>(micros));
        return (std::string(buf) + "." + frac).substr(0, 23);
    };
    std::lock_guard lock(mu);
    auto label = now_label();
    while (last && *last == label) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        label = now_label();
    }
    last = label;
    return label;
}

std::string format_duration_bare(std::int64_t total_secs) {
    const std::int64_t total = std::max<std::int64_t>(total_secs, 0);
    const auto d = total / 86400, h = (total % 86400) / 3600, m = (total % 3600) / 60, s = total % 60;
    auto n = [](std::int64_t v) { return std::to_string(v); };
    if (d > 0) return n(d) + "d" + n(h) + "h" + n(m) + "m" + n(s);
    if (h > 0) return n(h) + "h" + n(m) + "m" + n(s);
    if (m > 0) return n(m) + "m" + n(s);
    return n(s);
}

std::string format_duration(std::int64_t total_secs) { return format_duration_bare(total_secs) + "s"; }

}  // namespace koipy::exporter
