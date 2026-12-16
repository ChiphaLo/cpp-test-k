#include "koipy/bot/cron.hpp"

#include <algorithm>
#include <limits>

#include "koipy/log.hpp"

namespace koipy::bot {

// --- MessageEditQueue ---

MessageEditQueue::InFlightEdit::~InFlightEdit() {
    if (!queue_) return;
    {
        std::lock_guard lock(queue_->mu_);
        queue_->in_flight_.erase(key_);
    }
    queue_->done_.notify_all();
}

bool MessageEditQueue::is_waiting(Key key, Instant now) const {
    if (const auto* until = retry_after_.get(key); until && *until > now) return true;
    if (const auto* until = slow_until_.get(key.first); until && *until > now) return true;
    return false;
}

bool MessageEditQueue::pending_has(Key key) const {
    return std::any_of(entries_.begin(), entries_.end(), [&](const auto& e) { return e.first == key; });
}

// PendingMessages::insert: merge into an existing entry, else append while there is room.
void MessageEditQueue::insert(Key key, EditRequest request, bool replace) {
    for (auto& [id, existing] : entries_) {
        if (id == key) {
            if (replace) existing = std::move(request);
            return;
        }
    }
    if (entries_.size() < MESSAGE_QUEUE_LIMIT)
        entries_.emplace_back(key, std::move(request));
    else
        dropped_ += 1;
}

void MessageEditQueue::put(std::int64_t chat_id, std::int32_t msg_id, std::string text, std::uint64_t seconds,
                           std::optional<Keyboard> ikm) {
    const Key key{chat_id, msg_id};
    std::lock_guard lock(mu_);
    if (finished_.contains_key(key)) return;
    insert(key, EditRequest{chat_id, msg_id, std::move(text), seconds, std::move(ikm), false}, true);
}

void MessageEditQueue::defer(EditRequest request) {
    const Key key{request.chat_id, request.msg_id};
    std::lock_guard lock(mu_);
    if (request.terminal || !finished_.contains_key(key)) insert(key, std::move(request), false);
}

namespace {
template <class K>
void extend_wait(types::LastUpdatedOrderedMap<K, std::chrono::steady_clock::time_point>& waits, K key,
                 std::chrono::steady_clock::time_point until) {
    const auto* current = waits.get(key);
    if (!current || *current < until) waits.insert(key, until);
}
}  // namespace

void MessageEditQueue::retry_at(std::int64_t chat_id, std::int32_t msg_id, TelegramWaitKind kind,
                                std::uint32_t seconds) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    std::lock_guard lock(mu_);
    if (kind == TelegramWaitKind::Flood)
        extend_wait(retry_after_, Key{chat_id, msg_id}, until);
    else
        extend_wait(slow_until_, chat_id, until);
}

bool MessageEditQueue::must_wait(std::int64_t chat_id, std::int32_t msg_id) const {
    std::lock_guard lock(mu_);
    return is_waiting({chat_id, msg_id}, std::chrono::steady_clock::now());
}

bool MessageEditQueue::put_terminal(std::int64_t chat_id, std::int32_t msg_id, const std::string& text) {
    const Key key{chat_id, msg_id};
    std::lock_guard lock(mu_);
    finished_.insert(key, true);
    if (entries_.size() == MESSAGE_QUEUE_LIMIT && !pending_has(key)) {
        const auto it = std::find_if(entries_.begin(), entries_.end(), [](const auto& e) { return !e.second.terminal; });
        if (it != entries_.end()) {
            entries_.erase(it);
            dropped_ += 1;
        }
    }
    const std::size_t dropped = dropped_;
    insert(key, EditRequest{chat_id, msg_id, text, 0, std::nullopt, true}, true);
    return dropped_ == dropped;
}

std::optional<MessageEditQueue::InFlightEdit> MessageEditQueue::begin_edit(const EditRequest& request) {
    const Key key{request.chat_id, request.msg_id};
    std::lock_guard lock(mu_);
    if ((!request.terminal && finished_.contains_key(key)) || pending_has(key) || in_flight_.contains(key))
        return std::nullopt;
    in_flight_[key] = ++generation_;
    return std::optional<InFlightEdit>(std::in_place, this, key);
}

std::size_t MessageEditQueue::in_flight_count() const {
    std::lock_guard lock(mu_);
    return in_flight_.size();
}

bool MessageEditQueue::finish_message(std::int64_t chat_id, std::int32_t msg_id) {
    const Key key{chat_id, msg_id};
    std::unique_lock lock(mu_);
    if (finished_.contains_key(key)) return false;
    finished_.insert(key, true);
    std::erase_if(entries_, [&](const auto& e) { return e.first == key && !e.second.terminal; });
    if (const auto it = in_flight_.find(key); it != in_flight_.end()) {
        const std::uint64_t generation = it->second;
        done_.wait(lock, [&] {
            const auto now = in_flight_.find(key);
            return now == in_flight_.end() || now->second != generation;
        });
    }
    return true;
}

std::vector<EditRequest> MessageEditQueue::take_batch() {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(mu_);
    std::vector<EditRequest> batch;
    for (const bool terminal : {true, false}) {
        std::size_t index = 0;
        while (index < entries_.size() && batch.size() < MESSAGE_BATCH_SIZE) {
            const auto& [key, edit] = entries_[index];
            if (edit.terminal == terminal && !in_flight_.contains(key) && !is_waiting(key, now)) {
                batch.push_back(std::move(entries_[index].second));
                entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(index));
            } else {
                ++index;
            }
        }
    }
    return batch;
}

std::vector<EditRequest> MessageEditQueue::drain() {
    std::lock_guard lock(mu_);
    std::vector<EditRequest> out;
    out.reserve(entries_.size());
    for (auto& e : entries_) out.push_back(std::move(e.second));
    entries_.clear();
    return out;
}

std::pair<std::size_t, std::size_t> MessageEditQueue::stats() const {
    std::lock_guard lock(mu_);
    return {entries_.size(), dropped_};
}

// --- WsMessageQueue ---

void WsMessageQueue::put(WsMessageItem item) {
    std::lock_guard lock(mu_);
    if (items_.size() >= max_size_) {
        log::warn("WSMessageQueue is full, dropping message msg_id=" + std::to_string(item.msg_id));
        return;
    }
    items_.push_back(std::move(item));
}

void WsMessageQueue::put_ws_message(std::int64_t chat_id, std::int32_t msg_id, std::string text, std::int64_t delay,
                                    std::optional<Keyboard> reply_markup, std::int64_t now) {
    put(WsMessageItem{chat_id, msg_id, std::move(text), delay, std::move(reply_markup), now});
}

std::vector<WsMessageItem> WsMessageQueue::drain() {
    std::lock_guard lock(mu_);
    std::vector<WsMessageItem> out(std::make_move_iterator(items_.begin()), std::make_move_iterator(items_.end()));
    items_.clear();
    return out;
}

std::size_t WsMessageQueue::len() const {
    std::lock_guard lock(mu_);
    return items_.size();
}

// --- ImageSendQueue ---

namespace {
// std heap is a max-heap: "less" means delivered later.
bool later(const ImageSendItem& a, const ImageSendItem& b) {
    if (a.priority != b.priority) return a.priority > b.priority;
    return a.timestamp > b.timestamp;
}
}  // namespace

void ImageSendQueue::put_nowait(ImageSendItem item) {
    std::lock_guard lock(mu_);
    if (heap_.size() >= IMAGE_QUEUE_MAX_SIZE) {
        log::warn("ImageSendQueue is full, dropping image " + item.image_name.value_or(""));
        return;
    }
    heap_.push_back(std::move(item));
    std::push_heap(heap_.begin(), heap_.end(), later);
}

void ImageSendQueue::put_image(std::int64_t chat_id, ImageData image_data, std::string caption,
                               std::int32_t reply_to_msg_id, std::optional<std::string> image_name,
                               bool force_document, bool protect_content, ImageSendPriority priority,
                               std::optional<std::int32_t> message_thread_id, std::int64_t now) {
    put_nowait(ImageSendItem{chat_id, std::move(image_data), std::move(caption), reply_to_msg_id, std::move(image_name),
                             force_document, protect_content, priority, now, message_thread_id});
}

std::optional<ImageSendItem> ImageSendQueue::pop() {
    std::lock_guard lock(mu_);
    if (heap_.empty()) return std::nullopt;
    std::pop_heap(heap_.begin(), heap_.end(), later);
    ImageSendItem item = std::move(heap_.back());
    heap_.pop_back();
    return item;
}

std::size_t ImageSendQueue::qsize() const {
    std::lock_guard lock(mu_);
    return heap_.size();
}

// --- HandlerExpiryQueue ---

void HandlerExpiryQueue::put(std::string handle, std::int32_t group, std::uint64_t seconds,
                             std::int64_t submitted_at) {
    std::lock_guard lock(mu_);
    entries_.push_back(HandlerExpiryEntry{std::move(handle), group, seconds, submitted_at});
}

std::vector<HandlerExpiryEntry> HandlerExpiryQueue::drain() {
    std::lock_guard lock(mu_);
    std::vector<HandlerExpiryEntry> out(entries_.begin(), entries_.end());
    entries_.clear();
    return out;
}

std::size_t HandlerExpiryQueue::len() const {
    std::lock_guard lock(mu_);
    return entries_.size();
}

bool is_expired(const HandlerExpiryEntry& entry, std::int64_t now) {
    return now - entry.submitted_at > static_cast<std::int64_t>(entry.seconds);
}

// --- cron loops ---

namespace {
bool on_cooldown(CronCounters& counters, const std::string& key, std::int64_t now) {
    std::lock_guard lock(counters.mu);
    const auto* last = counters.message_edit_cooldown.get(key);
    return last && now - *last < MIN_EDIT_INTERVAL;
}

void mark_edited(CronCounters& counters, std::string key, std::int64_t at) {
    std::lock_guard lock(counters.mu);
    counters.message_edit_cooldown.insert(std::move(key), at);
}

std::string cooldown_key(std::int64_t chat_id, std::int32_t msg_id) {
    return std::to_string(chat_id) + ":" + std::to_string(msg_id);
}
}  // namespace

void cron_edit_message(MessageEditQueue& queue, MessageOps& ops, const Clock& clock, CronCounters& counters) {
    const std::int64_t now = clock.now_secs();
    for (auto& edit : queue.take_batch()) {
        if (edit.chat_id == 0 || edit.msg_id == 0) continue;
        if (!edit.terminal) {
            const auto date = ops.message_date(edit.chat_id, edit.msg_id);
            if (!date) continue;
            if (*date + static_cast<std::int64_t>(edit.seconds) >= now) {
                queue.defer(std::move(edit));
                continue;
            }
        }
        if (queue.must_wait(edit.chat_id, edit.msg_id)) {
            queue.defer(std::move(edit));
            continue;
        }
        std::string key = cooldown_key(edit.chat_id, edit.msg_id);
        const bool cooling = on_cooldown(counters, key, now);
        if ((!edit.terminal && cooling) || !group_rate_limit_ok(counters, edit.chat_id, now)) {
            queue.defer(std::move(edit));
            continue;
        }
        auto in_flight = queue.begin_edit(edit);
        if (!in_flight) continue;
        try {
            ops.edit_message_text(edit.chat_id, edit.msg_id, edit.text,
                                  edit.reply_markup ? &*edit.reply_markup : nullptr);
            mark_edited(counters, std::move(key), clock.now_secs());
        } catch (const BotError& error) {
            if (error.kind() == BotError::Kind::TelegramWait) {
                queue.retry_at(edit.chat_id, edit.msg_id, error.wait_kind(), error.wait_seconds());
                queue.defer(std::move(edit));
            } else if (edit.terminal) {
                log::warn(std::string("Terminal edit failed: ") + error.what());
            }
        } catch (const std::exception& error) {
            if (edit.terminal) log::warn(std::string("Terminal edit failed: ") + error.what());
        }
    }
}

void cron_ws_message(WsMessageQueue& queue, MessageOps& ops, const Clock& clock, CronCounters& counters) {
    const std::int64_t now = clock.now_secs();
    // Keep the latest edit for each message in first-seen order.
    std::vector<WsMessageItem> unique;
    std::vector<std::pair<std::int64_t, std::int32_t>> seen;
    for (auto& item : queue.drain()) {
        const std::pair key{item.chat_id, item.msg_id};
        const auto pos = std::find(seen.begin(), seen.end(), key);
        if (pos != seen.end()) {
            unique[static_cast<std::size_t>(pos - seen.begin())] = std::move(item);
        } else {
            seen.push_back(key);
            unique.push_back(std::move(item));
        }
    }
    for (auto& item : unique) {
        std::string key = cooldown_key(item.chat_id, item.msg_id);
        if (on_cooldown(counters, key, now)) {
            queue.requeue(std::move(item));
            continue;
        }
        const auto date = ops.message_date(item.chat_id, item.msg_id);
        if (!date) continue;
        if (*date + item.delay >= now) {
            queue.requeue(std::move(item));
            continue;
        }
        if (!group_rate_limit_ok(counters, item.chat_id, now)) {
            queue.requeue(std::move(item));
            continue;
        }
        try {
            ops.edit_message_text(item.chat_id, item.msg_id, item.text,
                                  item.reply_markup ? &*item.reply_markup : nullptr);
            mark_edited(counters, std::move(key), now);
        } catch (const std::exception&) {
        }
    }
}

void cron_image_send(ImageSender& sender, ImageSendQueue& queue, const Clock& clock) {
    if (queue.is_empty()) return;
    (void)clock.now_secs();
    for (std::size_t i = 0; i < IMAGE_BATCH_SIZE; ++i) {
        auto item = queue.pop();
        if (!item) break;
        try {
            sender.send(*item);
        } catch (const std::exception& e) {
            log::warn("发送图片失败 chat_id=" + std::to_string(item->chat_id) + ": " + e.what());
        }
    }
}

std::vector<std::string> cron_handler_expiry(HandlerExpiryQueue& queue, const Clock& clock) {
    const std::int64_t now = clock.now_secs();
    std::vector<std::string> expired;
    std::vector<HandlerExpiryEntry> pending;
    for (auto& entry : queue.drain()) {
        if (is_expired(entry, now))
            expired.push_back(std::move(entry.handle));
        else
            pending.push_back(std::move(entry));
    }
    for (auto& entry : pending) queue.put(std::move(entry.handle), entry.group, entry.seconds, entry.submitted_at);
    return expired;
}

void tick(CronHub& hub, MessageOps& ops, const Clock& clock) {
    cron_edit_message(hub.edit_queue, ops, clock, hub.counters);
    cron_delete_message(hub.delete_queue, ops, clock);
    cron_ws_message(hub.ws_queue, ops, clock, hub.counters);
}

}  // namespace koipy::bot
