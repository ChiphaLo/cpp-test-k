// Port of bot/src/queue/{mod,message}.rs and cron_delete_message from bot/src/cron.rs.

#include "koipy/bot/queue.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <string>

#include "koipy/log.hpp"

namespace koipy::bot {

bool group_rate_limit_ok(CronCounters& counters, std::int64_t chat_id, std::int64_t now) {
    std::lock_guard lock(counters.mu);
    if (auto* counter = counters.group_message_counter.get_mut(chat_id)) {
        const std::int64_t time_diff = now - counter->window_start;
        if (time_diff <= 60) {
            if (counter->count >= BOT_PER_MINUTE_LIMIT) {
                log::warn("群组触发编辑消息频率限制（每分钟 " + std::to_string(BOT_PER_MINUTE_LIMIT) +
                          " 条） chat_id=" + std::to_string(chat_id));
                return false;
            }
            counter->count += 1;
        } else {
            counter->count = 1;
            counter->window_start = now;
        }
        return true;
    }
    counters.group_message_counter.insert(chat_id, GroupCounter{1, now});
    return true;
}

std::int64_t SystemClock::now_secs() const {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void MessageDeleteQueue::put(std::int64_t chat_id, std::int32_t msg_id, std::uint64_t seconds, bool revoke) {
    std::lock_guard lock(mu_);
    for (auto& existing : entries_) {
        if (existing.chat_id == chat_id && existing.msg_id == msg_id) {
            existing.seconds = std::min(existing.seconds, seconds);
            existing.revoke = existing.revoke || revoke;
            return;
        }
    }
    if (entries_.size() < MESSAGE_QUEUE_LIMIT) {
        entries_.push_back(DeleteRequest{chat_id, msg_id, seconds, revoke});
    } else {
        dropped_ += 1;
    }
}

namespace {
std::vector<DeleteRequest> take(std::deque<DeleteRequest>& entries, std::size_t limit) {
    const std::size_t count = std::min(entries.size(), limit);
    std::vector<DeleteRequest> out(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(count));
    entries.erase(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(count));
    return out;
}
}  // namespace

std::vector<DeleteRequest> MessageDeleteQueue::take_batch() {
    std::lock_guard lock(mu_);
    return take(entries_, MESSAGE_BATCH_SIZE);
}

std::vector<DeleteRequest> MessageDeleteQueue::drain() {
    std::lock_guard lock(mu_);
    return take(entries_, std::numeric_limits<std::size_t>::max());
}

std::pair<std::size_t, std::size_t> MessageDeleteQueue::stats() const {
    std::lock_guard lock(mu_);
    return {entries_.size(), dropped_};
}

void cron_delete_message(MessageDeleteQueue& queue, MessageOps& ops, const Clock& clock) {
    const std::int64_t now = clock.now_secs();
    for (const auto& request : queue.take_batch()) {
        const auto date = ops.message_date(request.chat_id, request.msg_id);
        if (!date) continue;
        if (*date + static_cast<std::int64_t>(request.seconds) < now) {
            try {
                ops.delete_message(request.chat_id, request.msg_id, request.revoke);
            } catch (const std::exception&) {
                // Upstream ignores delete failures (`let _ = ...`).
            }
        } else {
            queue.put(request.chat_id, request.msg_id, request.seconds, request.revoke);
        }
    }
}

}  // namespace koipy::bot
