#include "koipy/bot/cache.hpp"

namespace koipy::bot {

namespace {

bool subscription_is_fresh(std::int64_t ttl, double now, double stored_at) {
    return ttl > 0 && now - stored_at <= static_cast<double>(ttl);
}

bool document_subscription(std::string_view url) {
    return url.starts_with("tg://") || url.starts_with("invite://");
}

ProcessCaches::Locked<SubCache>& subscription_cache(std::string_view url) {
    return document_subscription(url) ? process_caches().document_sub : process_caches().sub;
}

std::optional<std::string> lookup_fresh(ProcessCaches::Locked<SubCache>& cache, const std::string& url,
                                        std::int64_t ttl, double now) {
    std::lock_guard lock(cache.mu);
    const auto* entry = cache.value.get(url);
    if (entry == nullptr) return std::nullopt;
    if (subscription_is_fresh(ttl, now, entry->second)) return entry->first;
    cache.value.retain([&](const std::string& key, const auto&) { return key != url; });
    return std::nullopt;
}

}  // namespace

ProcessCaches& process_caches() {
    static ProcessCaches caches;
    return caches;
}

TaskSessionGuard::~TaskSessionGuard() {
    if (live_) unregister_task_session(task_id_);
}

TaskSessionGuard register_task_session(const std::string& task_id, std::int64_t chat_id, std::int64_t message_id) {
    auto context = std::make_shared<TaskContext>(task_id, TaskSessionRepo::chat_key(chat_id, message_id));
    auto& repo = process_caches().task_session_repo;
    std::lock_guard lock(repo.mu);
    repo.value.register_session(std::move(context));
    return TaskSessionGuard(task_id);
}

void unregister_task_session(const std::string& task_id) {
    auto& repo = process_caches().task_session_repo;
    std::lock_guard lock(repo.mu);
    repo.value.unregister(task_id);
}

std::optional<std::string> resolve_task_id_for_message(std::int64_t chat_id, std::int64_t message_id) {
    const auto key = TaskSessionRepo::chat_key(chat_id, message_id);
    auto& repo = process_caches().task_session_repo;
    std::lock_guard lock(repo.mu);
    auto context = repo.value.resolve(std::nullopt, key);
    if (!context) return std::nullopt;
    return std::string(context->task_id());
}

void store_slave_request(std::int64_t creator, const TaskRequest& request) {
    auto& cache = process_caches().slave_req;
    std::lock_guard lock(cache.mu);
    cache.value.insert(std::to_string(creator), request);
}

std::optional<TaskRequest> load_slave_request(std::int64_t creator) {
    auto& cache = process_caches().slave_req;
    std::lock_guard lock(cache.mu);
    const auto* found = cache.value.get(std::to_string(creator));
    return found ? std::optional<TaskRequest>(*found) : std::nullopt;
}

std::optional<std::string> cached_sub_raw(const std::string& url, std::int64_t cache_time, double now) {
    if (cache_time <= 0) return std::nullopt;
    return lookup_fresh(process_caches().sub, url, cache_time, now);
}

void remove_expired_subscriptions(SubCache& cache, std::int64_t ttl, double now) {
    cache.retain([&](const std::string&, const auto& v) { return subscription_is_fresh(ttl, now, v.second); });
}

std::size_t cleanup_subscription_cache(std::int64_t cache_time, double now) {
    auto clean = [now](ProcessCaches::Locked<SubCache>& cache, std::int64_t ttl) {
        std::lock_guard lock(cache.mu);
        const auto previous = cache.value.len();
        remove_expired_subscriptions(cache.value, ttl, now);
        return previous - cache.value.len();
    };
    return clean(process_caches().sub, cache_time) +
           clean(process_caches().document_sub, static_cast<std::int64_t>(TASK_CACHE_TTL_SECONDS));
}

void store_sub_raw(const std::string& url, const std::string& raw, double now) {
    auto& cache = subscription_cache(url);
    std::lock_guard lock(cache.mu);
    cache.value.insert(url, {raw, now});
}

std::optional<SelectionCache> selection_cache(const std::string& key) {
    auto& cache = process_caches().accept;
    std::lock_guard lock(cache.mu);
    if (const auto* entry = cache.value.get(key)) return *entry;
    return std::nullopt;
}

void set_selection_cache(const std::string& key, SelectionCache entry) {
    auto& cache = process_caches().accept;
    std::lock_guard lock(cache.mu);
    cache.value.insert(key, std::move(entry));
}

void remove_selection_cache(const std::string& key) {
    auto& cache = process_caches().accept;
    std::lock_guard lock(cache.mu);
    cache.value.remove(key);
}

std::optional<std::string> cached_document_subscription(const std::string& url) {
    if (!document_subscription(url)) return std::nullopt;
    return lookup_fresh(process_caches().document_sub, url, static_cast<std::int64_t>(TASK_CACHE_TTL_SECONDS),
                        now_secs());
}

void store_reply_document(std::int64_t chat_id, std::int32_t message_id, std::int64_t document_id) {
    auto& cache = process_caches().reply_doc;
    std::lock_guard lock(cache.mu);
    cache.value.insert(std::to_string(chat_id) + ":" + std::to_string(message_id), document_id);
}

std::optional<std::int64_t> reply_document_id(std::int64_t chat_id, std::int32_t message_id) {
    auto& cache = process_caches().reply_doc;
    std::lock_guard lock(cache.mu);
    const auto* found = cache.value.get(std::to_string(chat_id) + ":" + std::to_string(message_id));
    return found ? std::optional<std::int64_t>(*found) : std::nullopt;
}

}  // namespace koipy::bot
