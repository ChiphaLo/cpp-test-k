// Port of utils/src/collector/blacklist.rs: the shared subscription URL and
// domain blocklists, and the collector that downloads them.
#pragma once

#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace koipy::collector {

class BlackList {
public:
    // Each text is split on '\n'; entries are trimmed and lowercased, blanks skipped.
    BlackList& update(const std::vector<std::string>& texts);
    BlackList& update(std::initializer_list<std::string_view> texts);
    bool contains(std::string_view value) const;  // case-insensitive
    std::size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }
    const std::vector<std::string>& entries() const { return entries_; }
    bool operator==(const BlackList&) const = default;

private:
    void add_text(std::string_view text);
    std::vector<std::string> entries_;
};

// A process-wide list behind a reader-writer lock.
class SharedBlackList {
public:
    void update(const std::vector<std::string>& texts);
    bool contains(std::string_view value) const;
    std::vector<std::string> entries() const;
    std::size_t size() const;
    void clear();

private:
    mutable std::shared_mutex mu_;
    BlackList list_;
};

SharedBlackList& sub_url_black_list();
SharedBlackList& sub_domain_black_list();

using CollectedTexts = std::vector<std::optional<std::string>>;

class BlacklistCollector {
public:
    static const std::vector<std::string>& default_remote_url();
    static const std::vector<std::string>& default_remote_url2();

    BlacklistCollector() : BlacklistCollector(std::nullopt, std::nullopt, std::nullopt) {}
    BlacklistCollector(std::optional<std::vector<std::string>> remote_url,
                       std::optional<std::vector<std::string>> remote_url2, std::optional<std::string> proxy);

    // Downloads every source in parallel; a source that fails or answers
    // anything but 200 yields nullopt in its slot.
    std::pair<CollectedTexts, CollectedTexts> collect(std::optional<std::string> proxy = std::nullopt) const;

    std::optional<std::string> proxy;
    std::vector<std::string> remote_url;
    std::vector<std::string> remote_url2;
};

}  // namespace koipy::collector
