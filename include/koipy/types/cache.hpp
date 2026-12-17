// Port of utils/src/types/cache.rs: bounded/timed caches and the task
// session index used by the bot.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/types/ipcheck.hpp"

namespace koipy::types {

// A monotonic seconds source (arbitrary origin, never goes backwards).
using Clock = std::function<double()>;

// Process-wide monotonic clock, origin at its first use.
Clock system_clock();

// A clock the tests move by hand. Copies share the same time.
class ManualClock {
public:
    explicit ManualClock(double start = 0.0) : now_(std::make_shared<double>(start)) {}
    void set(double t) const { *now_ = t; }
    void advance(double delta) const { *now_ += delta; }
    double now() const { return *now_; }
    Clock clock() const {
        auto shared = now_;
        return [shared] { return *shared; };
    }

private:
    std::shared_ptr<double> now_;
};

// Map ordered by last update, with an optional capacity (0 = unbounded).
// Faithful to upstream, including that an unbounded map appends a second
// entry for a key it already has (lookups then see the first one).
template <class K, class V>
class LastUpdatedOrderedMap {
public:
    explicit LastUpdatedOrderedMap(std::size_t capacity = 0) : capacity_(capacity) {}
    static LastUpdatedOrderedMap unbounded() { return LastUpdatedOrderedMap(0); }

    std::size_t capacity() const { return capacity_; }
    std::size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }

    bool contains_key(const K& key) const { return find(key) != entries_.end(); }
    const V* get(const K& key) const {
        auto it = find(key);
        return it == entries_.end() ? nullptr : &it->second;
    }
    V* get_mut(const K& key) {
        auto it = std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.first == key; });
        return it == entries_.end() ? nullptr : &it->second;
    }

    std::vector<K> keys() const {
        std::vector<K> out;
        out.reserve(entries_.size());
        for (const auto& e : entries_) out.push_back(e.first);
        return out;
    }
    const std::vector<std::pair<K, V>>& entries() const { return entries_; }

    // Inserts an entry and evicts the oldest entry when full.
    void insert(K key, V value) {
        const bool is_contain = contains_key(key);
        if (capacity_ > 0) {
            if (entries_.size() - (is_contain ? 1 : 0) >= capacity_) entries_.erase(entries_.begin());
            if (is_contain) {
                entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                              [&](const auto& e) { return e.first == key; }),
                               entries_.end());
            }
        }
        entries_.emplace_back(std::move(key), std::move(value));
    }

    std::optional<V> remove(const K& key) {
        auto it = std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.first == key; });
        if (it == entries_.end()) return std::nullopt;
        V value = std::move(it->second);
        entries_.erase(it);
        return value;
    }

    std::optional<std::pair<K, V>> pop_oldest() {
        if (entries_.empty()) return std::nullopt;
        auto front = std::move(entries_.front());
        entries_.erase(entries_.begin());
        return front;
    }

    void clear() { entries_.clear(); }

private:
    typename std::vector<std::pair<K, V>>::const_iterator find(const K& key) const {
        return std::find_if(entries_.begin(), entries_.end(), [&](const auto& e) { return e.first == key; });
    }

    std::size_t capacity_;
    std::vector<std::pair<K, V>> entries_;
};

// Capacity-limited cache whose entries expire `ttl_seconds` after insertion
// (strictly greater than; ttl 0 never expires).
template <class K, class V>
class TimedBoundedCache {
public:
    TimedBoundedCache(std::size_t max_size, std::uint64_t ttl_seconds, Clock clock = system_clock())
        : ttl_seconds_(ttl_seconds), clock_(std::move(clock)), inner_(max_size) {}

    std::uint64_t ttl_seconds() const { return ttl_seconds_; }
    // Counts all entries including those awaiting expiry cleanup.
    std::size_t size() const { return inner_.size(); }
    bool empty() const { return inner_.empty(); }
    std::size_t capacity() const { return inner_.capacity(); }
    std::vector<K> keys() const { return inner_.keys(); }

    void insert(K key, V value) {
        cleanup();
        const double ts = clock_();
        inner_.insert(std::move(key), {std::move(value), ts});
    }

    // Discards an expired entry during lookup.
    const V* get(const K& key) {
        const auto* entry = inner_.get(key);
        if (entry == nullptr) return nullptr;
        if (is_expired(entry->second)) {
            inner_.remove(key);
            return nullptr;
        }
        return &entry->first;
    }

    bool contains(const K& key) { return get(key) != nullptr; }

    // Removes and returns an entry, expired or not.
    std::optional<V> pop(const K& key) {
        auto entry = inner_.remove(key);
        if (!entry) return std::nullopt;
        return std::move(entry->first);
    }

    // Removes expired entries; returns how many.
    std::size_t cleanup() {
        if (ttl_seconds_ == 0) return 0;
        const double now = clock_();
        const double ttl = static_cast<double>(ttl_seconds_);
        std::vector<K> expired;
        for (const auto& [k, entry] : inner_.entries()) {
            if (now - entry.second > ttl) expired.push_back(k);
        }
        for (const auto& k : expired) inner_.remove(k);
        return expired.size();
    }

private:
    bool is_expired(double timestamp) const {
        if (ttl_seconds_ == 0) return false;
        return clock_() - timestamp > static_cast<double>(ttl_seconds_);
    }

    std::uint64_t ttl_seconds_;
    Clock clock_;
    LastUpdatedOrderedMap<K, std::pair<V, double>> inner_;
};

// Stores the most recent backend health report per backend id.
class CheckSlaveCache {
public:
    explicit CheckSlaveCache(Clock clock = system_clock()) : clock_(std::move(clock)), inner_(4096) {}

    // Records a round; updates each metric's consecutive_failures in place.
    // A non-positive ttl clears the cache instead.
    void record(std::vector<NetworkMetrics>& metrics, std::int64_t ttl);
    void record(NetworkMetrics& metric, std::int64_t ttl);
    // Metrics recorded less than ttl seconds ago (ttl clamped to 0..=86400).
    NetworkMetricResult snapshot(std::int64_t ttl) const;

    std::size_t size() const {
        std::lock_guard lock(mu_);
        return inner_.size();
    }
    bool empty() const { return size() == 0; }

    // Test hook: the recorded-at time of one backend.
    double* recorded_at(const std::string& id);

private:
    void record_at(NetworkMetrics& metric, double now);

    // /checkslave records from a worker thread while the selector pages read.
    mutable std::mutex mu_;
    Clock clock_;
    LastUpdatedOrderedMap<std::string, std::pair<double, NetworkMetrics>> inner_;
};

// Indexes active tasks by id and by the chat/inline message showing them.
// `C` provides task_id(), target_key() -> optional<string> and
// set_target_key(optional<string>).
template <class C>
class TaskSessionRepository {
public:
    TaskSessionRepository(std::size_t max_size, std::uint64_t ttl_seconds, Clock clock = system_clock())
        : sessions_(max_size, ttl_seconds, clock), targets_(max_size, ttl_seconds, clock) {}

    static std::string chat_key(std::int64_t chat_id, std::int64_t message_id) {
        return "chat:" + std::to_string(chat_id) + ":" + std::to_string(message_id);
    }
    static std::string inline_key(std::string_view inline_message_id) {
        return "inline:" + std::string(inline_message_id);
    }

    std::size_t session_count() const { return sessions_.size(); }
    std::size_t target_count() const { return targets_.size(); }

    void register_session(std::shared_ptr<C> context) {
        const std::string task_id(context->task_id());
        if (const auto* previous = sessions_.get(task_id)) {
            const std::optional<std::string> prev_target = (*previous)->target_key();
            if (prev_target != context->target_key() && prev_target) remove_target(*prev_target, task_id);
        }
        sessions_.insert(task_id, context);
        if (auto tk = context->target_key()) targets_.insert(*tk, task_id);
    }

    std::shared_ptr<C> resolve(std::optional<std::string_view> task_id, std::optional<std::string_view> target_key) {
        if (task_id) {
            const auto* found = sessions_.get(std::string(*task_id));
            return found ? *found : nullptr;
        }
        if (target_key) {
            const std::string tk(*target_key);
            const auto* mapped = targets_.get(tk);
            if (mapped != nullptr) {
                const std::string resolved_task_id = *mapped;
                const auto* found = sessions_.get(resolved_task_id);
                std::shared_ptr<C> context = found ? *found : nullptr;
                if (!context) remove_target(tk, resolved_task_id);
                return context;
            }
        }
        return nullptr;
    }

    // Moves a session to a replacement message.
    bool rebind(std::string_view task_id, std::string_view old_target_key, std::string_view new_target_key) {
        const std::string tid(task_id);
        const auto* found = sessions_.get(tid);
        if (found == nullptr) return false;
        std::shared_ptr<C> context = *found;
        remove_target(old_target_key, tid);
        const auto current = context->target_key();
        if (current != std::optional<std::string>(std::string(old_target_key)) && current) {
            remove_target(*current, tid);
        }
        context->set_target_key(new_target_key.empty() ? std::nullopt
                                                       : std::optional<std::string>(std::string(new_target_key)));
        sessions_.insert(tid, context);
        if (!new_target_key.empty()) targets_.insert(std::string(new_target_key), tid);
        return true;
    }

    void unregister(std::string_view task_id) {
        const std::string tid(task_id);
        if (auto context = sessions_.pop(tid)) {
            if (auto tk = (*context)->target_key()) remove_target(*tk, tid);
        }
    }

    // Unregisters the tracked task when it goes out of scope.
    class TrackGuard {
    public:
        TrackGuard(TaskSessionRepository& repo, std::string task_id) : repo_(&repo), task_id_(std::move(task_id)) {}
        TrackGuard(const TrackGuard&) = delete;
        TrackGuard& operator=(const TrackGuard&) = delete;
        TrackGuard(TrackGuard&& other) noexcept : repo_(std::exchange(other.repo_, nullptr)), task_id_(std::move(other.task_id_)) {}
        ~TrackGuard() {
            if (repo_ != nullptr) repo_->unregister(task_id_);
        }
        const std::string& task_id() const { return task_id_; }

    private:
        TaskSessionRepository* repo_;
        std::string task_id_;
    };

    [[nodiscard]] TrackGuard track(std::shared_ptr<C> context) {
        std::string task_id(context->task_id());
        register_session(std::move(context));
        return TrackGuard(*this, std::move(task_id));
    }

private:
    void remove_target(std::string_view target_key, std::string_view task_id) {
        if (target_key.empty()) return;
        const std::string tk(target_key);
        const auto* mapped = targets_.get(tk);
        if (mapped != nullptr && *mapped == task_id) targets_.pop(tk);
    }

    TimedBoundedCache<std::string, std::shared_ptr<C>> sessions_;
    TimedBoundedCache<std::string, std::string> targets_;
};

}  // namespace koipy::types
