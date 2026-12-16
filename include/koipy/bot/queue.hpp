// Port of bot/src/queue/{mod,message}.rs and the delete half of bot/src/cron.rs:
// rate-limit counters and the delayed message deletion queue.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "koipy/bot/keyboard.hpp"

namespace koipy::bot {

// Capacity-limited map that keeps insertion order; it clears itself when full.
template <typename K, typename V>
class BoundedOrderedMap {
public:
    explicit BoundedOrderedMap(std::size_t capacity) : capacity_(capacity) {}

    const V* get(const K& key) const {
        for (const auto& [k, v] : entries_) {
            if (k == key) return &v;
        }
        return nullptr;
    }
    V* get_mut(const K& key) {
        for (auto& [k, v] : entries_) {
            if (k == key) return &v;
        }
        return nullptr;
    }
    bool contains(const K& key) const { return get(key) != nullptr; }

    void insert(K key, V value) {
        const bool is_contain = contains(key);
        if (capacity_ > 0) {
            if (entries_.size() - (is_contain ? 1 : 0) >= capacity_) entries_.clear();
            if (is_contain && !entries_.empty()) {
                std::erase_if(entries_, [&](const auto& e) { return e.first == key; });
            }
        }
        entries_.emplace_back(std::move(key), std::move(value));
    }
    std::size_t len() const { return entries_.size(); }
    bool is_empty() const { return entries_.empty(); }
    // Keeps the entries for which keep(key, value) is true.
    template <class F>
    void retain(F keep) {
        std::erase_if(entries_, [&](auto& e) { return !keep(e.first, e.second); });
    }

private:
    std::size_t capacity_;
    std::vector<std::pair<K, V>> entries_;
};

struct GroupCounter {
    std::uint32_t count = 0;
    std::int64_t window_start = 0;
    bool operator==(const GroupCounter&) const = default;
};

inline constexpr std::uint32_t BOT_PER_MINUTE_LIMIT = 20;
inline constexpr std::int64_t MIN_EDIT_INTERVAL = 2;

struct CronCounters {
    std::mutex mu;
    BoundedOrderedMap<std::int64_t, GroupCounter> group_message_counter{100};
    BoundedOrderedMap<std::string, std::int64_t> message_edit_cooldown{1000};
};

// At most BOT_PER_MINUTE_LIMIT bot messages per group per 60 s window.
bool group_rate_limit_ok(CronCounters& counters, std::int64_t chat_id, std::int64_t now);

// Telegram message operations the cron loops need (queue/mod.rs MessageOps).
class MessageOps {
public:
    virtual ~MessageOps() = default;
    // Message timestamp in Unix seconds; nullopt when the message is gone or unknown.
    virtual std::optional<std::int64_t> message_date(std::int64_t chat_id, std::int32_t msg_id) = 0;
    // Throws koipy::Error on failure.
    virtual void edit_message_text(std::int64_t chat_id, std::int32_t msg_id, const std::string& text,
                                   const Keyboard* reply_markup) = 0;
    virtual void delete_message(std::int64_t chat_id, std::int32_t msg_id, bool revoke) = 0;
};

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::int64_t now_secs() const = 0;
};

class SystemClock : public Clock {
public:
    std::int64_t now_secs() const override;
};

struct DeleteRequest {
    std::int64_t chat_id = 0;
    std::int32_t msg_id = 0;
    std::uint64_t seconds = 0;
    bool revoke = false;
    bool operator==(const DeleteRequest&) const = default;
};

inline constexpr std::size_t MESSAGE_QUEUE_LIMIT = 1000;
inline constexpr std::size_t MESSAGE_BATCH_SIZE = 50;

class MessageDeleteQueue {
public:
    // A second request for the same message keeps the shorter delay; revoke is sticky.
    void put(std::int64_t chat_id, std::int32_t msg_id, std::uint64_t seconds, bool revoke);
    std::vector<DeleteRequest> take_batch();
    std::vector<DeleteRequest> drain();
    // (pending, dropped because the queue was full)
    std::pair<std::size_t, std::size_t> stats() const;
    std::size_t len() const { return stats().first; }
    bool is_empty() const { return len() == 0; }

private:
    mutable std::mutex mu_;
    std::deque<DeleteRequest> entries_;
    std::size_t dropped_ = 0;
};

// Deletes the queued messages whose `date + seconds` has passed and puts the rest back.
void cron_delete_message(MessageDeleteQueue& queue, MessageOps& ops, const Clock& clock);

}  // namespace koipy::bot
