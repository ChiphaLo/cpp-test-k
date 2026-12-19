// Port of bot/src/cache.rs: process-wide caches shared by the handlers and the
// index of running tasks by their Telegram message.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "koipy/bot/queue.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/types/cache.hpp"

namespace koipy::bot {

inline constexpr std::size_t TASK_CACHE_MAX_SIZE = 256;
inline constexpr std::uint64_t TASK_CACHE_TTL_SECONDS = 1800;

struct MessageHandle {
    std::int64_t chat_id = 0;
    std::int32_t message_id = 0;
    bool operator==(const MessageHandle&) const = default;
};

// A running task and the message that shows it.
class TaskContext {
public:
    TaskContext(std::string task_id, std::optional<std::string> target_key)
        : task_id_(std::move(task_id)), target_key_(std::move(target_key)) {}
    std::string_view task_id() const { return task_id_; }
    std::optional<std::string> target_key() const {
        std::lock_guard lock(mu_);
        return target_key_;
    }
    void set_target_key(std::optional<std::string> key) {
        std::lock_guard lock(mu_);
        target_key_ = std::move(key);
    }

private:
    std::string task_id_;
    mutable std::mutex mu_;
    std::optional<std::string> target_key_;
};

using TaskSessionRepo = types::TaskSessionRepository<TaskContext>;
using SubCache = BoundedOrderedMap<std::string, std::pair<std::string, double>>;
using InviteMsgCache = types::TimedBoundedCache<std::string, MessageHandle>;

// Every cache sits behind its own mutex, as upstream's ProcessCaches does.
// The invite session cache comes with the invite flow, which is not ported.
struct ProcessCaches {
    template <class T>
    struct Locked {
        mutable std::mutex mu;
        T value;
        template <class... A>
        explicit Locked(A&&... a) : value(std::forward<A>(a)...) {}
    };

    Locked<types::CheckSlaveCache> check_slave;
    Locked<types::LastUpdatedOrderedMap<std::string, SelectionCache>> accept{100};
    Locked<types::LastUpdatedOrderedMap<std::string, TaskRequest>> slave_req{100};
    Locked<SubCache> sub{100};
    Locked<SubCache> document_sub{100};
    Locked<BoundedOrderedMap<std::string, std::int64_t>> reply_doc{100};
    Locked<InviteMsgCache> invite{TASK_CACHE_MAX_SIZE, TASK_CACHE_TTL_SECONDS};
    Locked<InviteMsgCache> bot_message{TASK_CACHE_MAX_SIZE, TASK_CACHE_TTL_SECONDS};
    Locked<TaskSessionRepo> task_session_repo{TASK_CACHE_MAX_SIZE, TASK_CACHE_TTL_SECONDS};
};

ProcessCaches& process_caches();

// Unregisters the task when it goes out of scope.
class TaskSessionGuard {
public:
    explicit TaskSessionGuard(std::string task_id) : task_id_(std::move(task_id)) {}
    TaskSessionGuard(const TaskSessionGuard&) = delete;
    TaskSessionGuard& operator=(const TaskSessionGuard&) = delete;
    TaskSessionGuard(TaskSessionGuard&& other) noexcept : task_id_(std::move(other.task_id_)), live_(other.live_) {
        other.live_ = false;
    }
    ~TaskSessionGuard();
    const std::string& task_id() const { return task_id_; }

private:
    std::string task_id_;
    bool live_ = true;
};

[[nodiscard]] TaskSessionGuard register_task_session(const std::string& task_id, std::int64_t chat_id,
                                                     std::int64_t message_id);
void unregister_task_session(const std::string& task_id);
std::optional<std::string> resolve_task_id_for_message(std::int64_t chat_id, std::int64_t message_id);

void store_slave_request(std::int64_t creator, const TaskRequest& request);
std::optional<TaskRequest> load_slave_request(std::int64_t creator);

// Subscription bodies; a lifetime of 0 or less never hits.
std::optional<std::string> cached_sub_raw(const std::string& url, std::int64_t cache_time, double now);
std::size_t cleanup_subscription_cache(std::int64_t cache_time, double now);
void remove_expired_subscriptions(SubCache& cache, std::int64_t ttl, double now);
void store_sub_raw(const std::string& url, const std::string& raw, double now);
// tg:// and invite:// bodies live as long as a task session.
std::optional<std::string> cached_document_subscription(const std::string& url);

// AppState::selection_cache and friends upstream: keyboard selections by
// "{chat_id}:{message_id}" of the command message.
std::optional<SelectionCache> selection_cache(const std::string& key);
void set_selection_cache(const std::string& key, SelectionCache entry);
void remove_selection_cache(const std::string& key);

void store_reply_document(std::int64_t chat_id, std::int32_t message_id, std::int64_t document_id);
std::optional<std::int64_t> reply_document_id(std::int64_t chat_id, std::int32_t message_id);

}  // namespace koipy::bot
