#include <curl/curl.h>

#include <memory>
#include <mutex>

#include "koipy/collector/collector.hpp"
#include "koipy/strutil.hpp"

namespace koipy::collector {

namespace {

struct Transfer {
    FetchResult result;
    std::size_t limit = 0;
    bool too_large = false;
};

std::size_t on_body(char* data, std::size_t size, std::size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const std::size_t n = size * count;
    if (t->result.body.size() + n > t->limit) {
        t->too_large = true;
        return 0;  // aborts the transfer
    }
    t->result.body.append(data, n);
    return n;
}

std::size_t on_header(char* data, std::size_t size, std::size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const std::size_t n = size * count;
    std::string_view line(data, n);
    const auto colon = line.find(':');
    if (colon != std::string_view::npos) {
        const auto name = ascii_lower(trim(line.substr(0, colon)));
        const auto value = std::string(trim(line.substr(colon + 1)));
        if (name == "subscription-userinfo") t->result.userinfo = value;
        if (name == "profile-update-interval") t->result.update_interval = value;
    }
    return n;
}

}  // namespace

FetchResult fetch_subscription(const std::string& url, const FetchOptions& options) {
    static std::once_flag init;
    std::call_once(init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });

    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) throw CollectorError("HTTP request failed: curl_easy_init failed");
    Transfer transfer;
    transfer.limit = options.size_limit;
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, options.user_agent.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, options.timeout_seconds);
    curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(options.size_limit));
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &on_body);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, &on_header);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &transfer);
    if (options.proxy && !options.proxy->empty()) curl_easy_setopt(curl.get(), CURLOPT_PROXY, options.proxy->c_str());

    const CURLcode code = curl_easy_perform(curl.get());
    if (transfer.too_large || code == CURLE_FILESIZE_EXCEEDED) {
        throw CollectorError("download failed: subscription exceeds the " +
                             std::to_string(options.size_limit / 1024 / 1024) + "MB limit");
    }
    if (code != CURLE_OK) {
        throw CollectorError(std::string("HTTP request failed: ") + curl_easy_strerror(code));
    }
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &transfer.result.status);
    const bool is_http = url.rfind("http", 0) == 0;
    if (is_http && (transfer.result.status < 200 || transfer.result.status >= 300)) {
        throw CollectorError("HTTP request failed: status " + std::to_string(transfer.result.status));
    }
    return transfer.result;
}

}  // namespace koipy::collector
