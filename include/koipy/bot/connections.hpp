// Port of bot/src/miaospeed/connections.rs: the table of running backend
// connections, keyed by task id or "chat:message", that a stop button cancels.
// A tokio unbounded channel becomes a shared CancelToken.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace koipy::bot {

// One cancel channel. The registry holds the sending side; the connection
// task holds the receiving side and waits on it.
class CancelToken {
public:
    // Fails (returns false) when the receiver is gone, like UnboundedSender::send.
    bool send();
    // Non-blocking receive; true once a cancel was sent.
    bool try_recv();
    // Waits up to `timeout` for a cancel.
    bool wait_for(std::chrono::milliseconds timeout);
    void close_receiver();
    // Set by the first successful send() and never cleared; blocking calls
    // such as TaskSocket::recv poll it.
    const std::atomic<bool>* flag() const { return &raised_; }
    bool raised() const { return raised_.load(); }

private:
    std::atomic<bool> raised_{false};
    std::mutex mu_;
    std::condition_variable cv_;
    std::size_t pending_ = 0;
    bool receiver_alive_ = true;
};

class ConnectionRegistry {
public:
    // The process-wide table.
    static ConnectionRegistry& global();
    // A handle that shares the global table.
    ConnectionRegistry();
    // A handle with its own table (tests).
    static ConnectionRegistry isolated();

    void register_connection(const std::string& key, std::shared_ptr<CancelToken> cancel);
    void unregister_connection(const std::shared_ptr<CancelToken>& cancel);
    void transfer(const std::string& source_key, const std::string& target_key);
    // With delay > 0 the stop runs after `delay` seconds on a background thread
    // and the waiting text is returned at once.
    std::string stop(const std::string& key, std::uint64_t delay);
    // Cancels every registered connection; returns how many were signalled.
    std::size_t stop_all();
    bool contains(const std::string& key) const;
    std::size_t len() const;
    bool is_empty() const { return len() == 0; }

private:
    struct Table {
        mutable std::mutex mu;
        std::map<std::string, std::vector<std::shared_ptr<CancelToken>>> entries;
    };
    explicit ConnectionRegistry(std::shared_ptr<Table> table) : table_(std::move(table)) {}
    static std::string stop_now(Table& table, const std::string& key);

    std::shared_ptr<Table> table_;
};

// Registers a connection on construction and removes it on destruction.
class ConnectionGuard {
public:
    ConnectionGuard(std::shared_ptr<ConnectionRegistry> registry, const std::string& key);
    ~ConnectionGuard();
    ConnectionGuard(const ConnectionGuard&) = delete;
    ConnectionGuard& operator=(const ConnectionGuard&) = delete;

    // The receiving side of the cancel channel.
    const std::shared_ptr<CancelToken>& cancel() const { return cancel_; }

private:
    std::shared_ptr<ConnectionRegistry> registry_;
    std::shared_ptr<CancelToken> cancel_;
};

}  // namespace koipy::bot
