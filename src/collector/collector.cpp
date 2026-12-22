#include "koipy/collector/collector.hpp"

#include "koipy/strutil.hpp"
#include "koipy/version.hpp"

namespace koipy::collector {

std::string default_ua() { return std::string("koipy/") + koipy::VERSION + " curl/7.81.0"; }

std::string second_level_domain(std::string_view netloc) {
    if (netloc.find('.') == std::string_view::npos) {
        return {};
    }
    auto parts = split(netloc, ".");
    return parts[parts.size() - 2] + "." + parts[parts.size() - 1];
}

std::int64_t parse_update_interval(std::optional<std::string_view> raw) {
    if (!raw || raw->empty()) {
        return 0;
    }
    if (auto value = parse_i64(trim(*raw))) {
        return *value;
    }
    throw CollectorError("invalid subscription header: invalid update interval: \"" + std::string(*raw) + "\"");
}

}  // namespace koipy::collector
