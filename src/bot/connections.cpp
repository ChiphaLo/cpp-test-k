#include "koipy/bot/connections.hpp"

#include <thread>

namespace koipy::bot {

bool CancelToken::send() {
    std::lock_guard lock(mu_);
    if (!receiver_alive_) return false;
    ++pending_;
    raised_.store(true);
    cv_.notify_all();
    return true;
}

bool CancelToken::try_recv() {
    std::lock_guard lock(mu_);
    if (pending_ == 0) return false;
    --pending_;
    return true;
}

bool CancelToken::wait_for(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mu_);
    if (!cv_.wait_for(lock, timeout, [&] { return pending_ > 0; })) return false;
    --pending_;
    return true;
}

void CancelToken::close_receiver() {
    std::lock_guard lock(mu_);
    receiver_alive_ = false;
}

ConnectionRegistry& ConnectionRegistry::global() {
    static ConnectionRegistry instance(std::make_shared<Table>());
    return instance;
}

ConnectionRegistry::ConnectionRegistry() : table_(global().table_) {}

ConnectionRegistry ConnectionRegistry::isolated() { return ConnectionRegistry(std::make_shared<Table>()); }

void ConnectionRegistry::register_connection(const std::string& key, std::shared_ptr<CancelToken> cancel) {
    std::lock_guard lock(table_->mu);
    table_->entries[key].push_back(std::move(cancel));
}

void ConnectionRegistry::unregister_connection(const std::shared_ptr<CancelToken>& cancel) {
    std::lock_guard lock(table_->mu);
    for (auto it = table_->entries.begin(); it != table_->entries.end();) {
        std::erase(it->second, cancel);
        it = it->second.empty() ? table_->entries.erase(it) : std::next(it);
    }
}

void ConnectionRegistry::transfer(const std::string& source_key, const std::string& target_key) {
    if (source_key == target_key) return;
    std::lock_guard lock(table_->mu);
    auto it = table_->entries.find(source_key);
    if (it == table_->entries.end()) return;
    auto connections = std::move(it->second);
    table_->entries.erase(it);
    auto& target = table_->entries[target_key];
    target.insert(target.end(), connections.begin(), connections.end());
}

std::string ConnectionRegistry::stop(const std::string& key, std::uint64_t delay) {
    if (delay > 0) {
        std::thread([table = table_, key, delay] {
            std::this_thread::sleep_for(std::chrono::seconds(delay));
            stop_now(*table, key);
        }).detach();
        return "⏳测速任务正在取消......";
    }
    return stop_now(*table_, key);
}

std::string ConnectionRegistry::stop_now(Table& table, const std::string& key) {
    std::vector<std::shared_ptr<CancelToken>> connections;
    {
        std::lock_guard lock(table.mu);
        if (auto it = table.entries.find(key); it != table.entries.end()) {
            connections = std::move(it->second);
            table.entries.erase(it);
        }
    }
    if (connections.empty()) return "❌无法找到对应的WebSocket连接";
    std::string errors;
    for (const auto& ws : connections) {
        if (!ws->send()) {
            if (!errors.empty()) errors += "; ";
            errors += "connection already closed";
        }
    }
    return errors;
}

std::size_t ConnectionRegistry::stop_all() {
    std::map<std::string, std::vector<std::shared_ptr<CancelToken>>> entries;
    {
        std::lock_guard lock(table_->mu);
        entries.swap(table_->entries);
    }
    std::size_t signalled = 0;
    for (const auto& [key, connections] : entries)
        for (const auto& ws : connections) signalled += ws->send() ? 1 : 0;
    return signalled;
}

bool ConnectionRegistry::contains(const std::string& key) const {
    std::lock_guard lock(table_->mu);
    return table_->entries.contains(key);
}

std::size_t ConnectionRegistry::len() const {
    std::lock_guard lock(table_->mu);
    return table_->entries.size();
}

ConnectionGuard::ConnectionGuard(std::shared_ptr<ConnectionRegistry> registry, const std::string& key)
    : registry_(std::move(registry)), cancel_(std::make_shared<CancelToken>()) {
    registry_->register_connection(key, cancel_);
}

ConnectionGuard::~ConnectionGuard() { registry_->unregister_connection(cancel_); }

}  // namespace koipy::bot
