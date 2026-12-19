#include "koipy/collector/blacklist.hpp"

#include <algorithm>
#include <cctype>
#include <future>
#include <mutex>

#include "koipy/collector/collector.hpp"
#include "koipy/log.hpp"

namespace koipy::collector {

namespace {

std::string_view trim(std::string_view s) {
    // Rust str::trim strips Unicode whitespace; blocklists are ASCII.
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::string lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return std::tolower(c); });
    return out;
}

std::optional<std::string> fetch_text(const std::string& url, const std::optional<std::string>& proxy) {
    FetchOptions options;
    options.user_agent = default_ua();
    options.proxy = proxy;
    try {
        auto result = fetch_subscription(url, options);
        if (result.status != 200) return std::nullopt;
        return std::move(result.body);
    } catch (const CollectorError& e) {
        // Upstream logs transport errors and silently drops non-200 answers.
        const std::string what = e.what();
        if (what.find("status ") == std::string::npos) log::error("Error fetching " + url + ": " + what);
        return std::nullopt;
    }
}

CollectedTexts fetch_all(const std::vector<std::string>& urls, const std::optional<std::string>& proxy) {
    std::vector<std::future<std::optional<std::string>>> jobs;
    jobs.reserve(urls.size());
    for (const auto& url : urls) jobs.push_back(std::async(std::launch::async, fetch_text, url, proxy));
    CollectedTexts out;
    out.reserve(jobs.size());
    for (auto& job : jobs) out.push_back(job.get());
    return out;
}

}  // namespace

void BlackList::add_text(std::string_view text) {
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = std::min(text.find('\n', start), text.size());
        const auto value = trim(text.substr(start, end - start));
        if (!value.empty()) entries_.push_back(lower(value));
        start = end + 1;
    }
}

BlackList& BlackList::update(const std::vector<std::string>& texts) {
    for (const auto& text : texts) add_text(text);
    return *this;
}

BlackList& BlackList::update(std::initializer_list<std::string_view> texts) {
    for (auto text : texts) add_text(text);
    return *this;
}

bool BlackList::contains(std::string_view value) const {
    return std::find(entries_.begin(), entries_.end(), lower(value)) != entries_.end();
}

void SharedBlackList::update(const std::vector<std::string>& texts) {
    std::unique_lock lock(mu_);
    list_.update(texts);
}

bool SharedBlackList::contains(std::string_view value) const {
    std::shared_lock lock(mu_);
    return list_.contains(value);
}

std::vector<std::string> SharedBlackList::entries() const {
    std::shared_lock lock(mu_);
    return list_.entries();
}

std::size_t SharedBlackList::size() const {
    std::shared_lock lock(mu_);
    return list_.size();
}

void SharedBlackList::clear() {
    std::unique_lock lock(mu_);
    list_ = BlackList{};
}

SharedBlackList& sub_url_black_list() {
    static SharedBlackList list;
    return list;
}

SharedBlackList& sub_domain_black_list() {
    static SharedBlackList list;
    return list;
}

const std::vector<std::string>& BlacklistCollector::default_remote_url() {
    static const std::vector<std::string> urls{
        "https://raw.githubusercontent.com/koipy-org/koihub/master/proxypool_url.txt"};
    return urls;
}

const std::vector<std::string>& BlacklistCollector::default_remote_url2() {
    static const std::vector<std::string> urls{
        "https://raw.githubusercontent.com/koipy-org/koihub/master/proxypool_domain.txt"};
    return urls;
}

BlacklistCollector::BlacklistCollector(std::optional<std::vector<std::string>> remote_url_,
                                       std::optional<std::vector<std::string>> remote_url2_,
                                       std::optional<std::string> proxy_)
    : proxy(std::move(proxy_)),
      remote_url(remote_url_ ? std::move(*remote_url_) : default_remote_url()),
      remote_url2(remote_url2_ ? std::move(*remote_url2_) : default_remote_url2()) {}

std::pair<CollectedTexts, CollectedTexts> BlacklistCollector::collect(std::optional<std::string> override_proxy) const {
    const auto& use = override_proxy ? override_proxy : proxy;
    auto urls = std::async(std::launch::async, fetch_all, std::cref(remote_url), use);
    auto domains = fetch_all(remote_url2, use);
    return {urls.get(), std::move(domains)};
}

}  // namespace koipy::collector
