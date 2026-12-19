// Ports of bot/src/queue/message.rs (MessageEditQueue), queue/ws_message.rs,
// queue/handler.rs and the rest of bot/src/cron.rs: the queues that carry
// progress edits and images to Telegram, and the periodic loops that drain them.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "koipy/bot/error.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/queue.hpp"
#include "koipy/types/cache.hpp"

namespace koipy::bot {

// --- queue/message.rs: MessageEditQueue ---

struct EditRequest {
    std::int64_t chat_id = 0;
    std::int32_t msg_id = 0;
    std::string text;
    std::uint64_t seconds = 0;
    std::optional<Keyboard> reply_markup;
    bool terminal = false;
    bool operator==(const EditRequest&) const = default;
};

class MessageEditQueue {
public:
    using Key = std::pair<std::int64_t, std::int32_t>;
    using Instant = std::chrono::steady_clock::time_point;

    // Marks an edit in flight until destroyed; finish_message waits for it.
    class InFlightEdit {
    public:
        InFlightEdit(MessageEditQueue* queue, Key key) : queue_(queue), key_(key) {}
        InFlightEdit(InFlightEdit&& other) noexcept : queue_(std::exchange(other.queue_, nullptr)), key_(other.key_) {}
        InFlightEdit& operator=(InFlightEdit&&) = delete;
        ~InFlightEdit();

    private:
        MessageEditQueue* queue_;
        Key key_;
    };

    // A later update for the same message replaces the earlier one; ignored once the message is finished.
    void put(std::int64_t chat_id, std::int32_t msg_id, std::string text, std::uint64_t seconds,
             std::optional<Keyboard> ikm);
    void defer(EditRequest request);
    void retry_at(std::int64_t chat_id, std::int32_t msg_id, TelegramWaitKind kind, std::uint32_t seconds);
    bool must_wait(std::int64_t chat_id, std::int32_t msg_id) const;
    // Queues the final text; false when the queue had to drop an update for it.
    bool put_terminal(std::int64_t chat_id, std::int32_t msg_id, const std::string& text);
    std::optional<InFlightEdit> begin_edit(const EditRequest& request);
    std::size_t in_flight_count() const;
    // Only the first caller may publish a final response; waits for an edit in flight.
    bool finish_message(std::int64_t chat_id, std::int32_t msg_id);
    // Terminal edits first, then the rest, at most MESSAGE_BATCH_SIZE.
    std::vector<EditRequest> take_batch();
    std::vector<EditRequest> drain();
    std::pair<std::size_t, std::size_t> stats() const;
    std::size_t len() const { return stats().first; }
    bool is_empty() const { return len() == 0; }

private:
    bool is_waiting(Key key, Instant now) const;
    void insert(Key key, EditRequest request, bool replace);
    bool pending_has(Key key) const;

    mutable std::mutex mu_;
    std::condition_variable done_;
    std::deque<std::pair<Key, EditRequest>> entries_;
    std::size_t dropped_ = 0;
    types::LastUpdatedOrderedMap<Key, bool> finished_{MESSAGE_QUEUE_LIMIT};
    std::map<Key, std::uint64_t> in_flight_;  // key -> generation
    std::uint64_t generation_ = 0;
    types::LastUpdatedOrderedMap<Key, Instant> retry_after_{MESSAGE_QUEUE_LIMIT};
    types::LastUpdatedOrderedMap<std::int64_t, Instant> slow_until_{MESSAGE_QUEUE_LIMIT};
};

// --- queue/ws_message.rs ---

inline constexpr std::size_t WS_QUEUE_MAX_SIZE = 1000;
inline constexpr std::size_t IMAGE_QUEUE_MAX_SIZE = 500;

struct WsMessageItem {
    std::int64_t chat_id = 0;
    std::int32_t msg_id = 0;
    std::string text;
    std::int64_t delay = 0;
    std::optional<Keyboard> reply_markup;
    std::int64_t timestamp = 0;
    bool operator==(const WsMessageItem&) const = default;
};

class WsMessageQueue {
public:
    explicit WsMessageQueue(std::size_t max_size = WS_QUEUE_MAX_SIZE) : max_size_(max_size) {}
    // Drops (with a warning) when full.
    void put(WsMessageItem item);
    void put_ws_message(std::int64_t chat_id, std::int32_t msg_id, std::string text, std::int64_t delay,
                        std::optional<Keyboard> reply_markup, std::int64_t now);
    std::vector<WsMessageItem> drain();
    void requeue(WsMessageItem item) { put(std::move(item)); }
    std::size_t len() const;
    bool is_empty() const { return len() == 0; }

private:
    mutable std::mutex mu_;
    std::deque<WsMessageItem> items_;
    std::size_t max_size_;
};

enum class ImageSendPriority { Urgent = 0, High = 1, Normal = 2, Low = 3 };

// A file path or bytes in memory.
using ImageData = std::variant<std::string, std::vector<std::uint8_t>>;

struct ImageSendItem {
    std::int64_t chat_id = 0;
    ImageData image_data;
    std::string caption;
    std::int32_t reply_to_msg_id = 0;
    std::optional<std::string> image_name;
    bool force_document = false;
    bool protect_content = false;
    ImageSendPriority priority = ImageSendPriority::Normal;
    std::int64_t timestamp = 0;
    std::optional<std::int32_t> message_thread_id;
    bool operator==(const ImageSendItem&) const = default;
};

// Lowest priority value first, then the earliest timestamp.
class ImageSendQueue {
public:
    void put_nowait(ImageSendItem item);
    void put_image(std::int64_t chat_id, ImageData image_data, std::string caption, std::int32_t reply_to_msg_id,
                   std::optional<std::string> image_name, bool force_document, bool protect_content,
                   ImageSendPriority priority, std::optional<std::int32_t> message_thread_id, std::int64_t now);
    std::optional<ImageSendItem> pop();
    std::size_t qsize() const;
    bool is_empty() const { return qsize() == 0; }

private:
    mutable std::mutex mu_;
    std::vector<ImageSendItem> heap_;
};

// --- queue/handler.rs ---

struct HandlerExpiryEntry {
    std::string handle;
    std::int32_t group = 0;
    std::uint64_t seconds = 0;
    std::int64_t submitted_at = 0;
    bool operator==(const HandlerExpiryEntry&) const = default;
};

class HandlerExpiryQueue {
public:
    void put(std::string handle, std::int32_t group, std::uint64_t seconds, std::int64_t submitted_at);
    std::vector<HandlerExpiryEntry> drain();
    std::size_t len() const;
    bool is_empty() const { return len() == 0; }

private:
    mutable std::mutex mu_;
    std::deque<HandlerExpiryEntry> entries_;
};

bool is_expired(const HandlerExpiryEntry& entry, std::int64_t now);

// --- cron.rs ---

class ImageSender {
public:
    virtual ~ImageSender() = default;
    // Throws on delivery failure.
    virtual void send(const ImageSendItem& item) = 0;
};

inline constexpr std::size_t IMAGE_BATCH_SIZE = 3;

void cron_edit_message(MessageEditQueue& queue, MessageOps& ops, const Clock& clock, CronCounters& counters);
void cron_ws_message(WsMessageQueue& queue, MessageOps& ops, const Clock& clock, CronCounters& counters);
void cron_image_send(ImageSender& sender, ImageSendQueue& queue, const Clock& clock);
// Returns the expired handles and puts the rest back.
std::vector<std::string> cron_handler_expiry(HandlerExpiryQueue& queue, const Clock& clock);

struct CronHub {
    MessageDeleteQueue delete_queue;
    MessageEditQueue edit_queue;
    WsMessageQueue ws_queue;
    CronCounters counters;
    std::shared_ptr<ImageSendQueue> image_queue = std::make_shared<ImageSendQueue>();
};

// Edits, deletes and WebSocket edits; images are sent separately.
void tick(CronHub& hub, MessageOps& ops, const Clock& clock);

}  // namespace koipy::bot
