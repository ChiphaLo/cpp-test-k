#pragma once

// A small part of utils/src/collector: the user agents, the subscription
// size limit, a blocking subscription download (libcurl) and two header
// helpers. The blacklist collector is in blacklist.hpp; site-title scraping
// is not ported.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace koipy::collector {

inline constexpr std::size_t SUB_SIZE_LIMIT = 52428800;
inline constexpr std::string_view DEFAULT_SUB_UA = "ClashMetaForAndroid/2.8.9.Meta Mihomo/0.16 Clash-verge/1.7.5";

/// "koipy/<version> curl/7.81.0", as upstream sends for downloads.
std::string default_ua();

class CollectorError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct FetchResult {
    long status = 0;
    std::string body;
    /// Raw `subscription-userinfo` response header, if any.
    std::optional<std::string> userinfo;
    /// Raw `profile-update-interval` response header, if any.
    std::optional<std::string> update_interval;
};

struct FetchOptions {
    std::string user_agent{DEFAULT_SUB_UA};
    long timeout_seconds = 20;
    std::size_t size_limit = SUB_SIZE_LIMIT;
    /// Proxy URL for this request; empty uses libcurl's environment defaults.
    std::optional<std::string> proxy;
};

/// Downloads a subscription. Throws CollectorError on transport errors, on a
/// non-2xx status and when the body exceeds the size limit.
FetchResult fetch_subscription(const std::string& url, const FetchOptions& options = {});

/// "a.b.example.com" → "example.com"; no dot → "".
std::string second_level_domain(std::string_view netloc);
/// Empty/absent → 0; otherwise a trimmed integer, or CollectorError.
std::int64_t parse_update_interval(std::optional<std::string_view> raw);

}  // namespace koipy::collector
