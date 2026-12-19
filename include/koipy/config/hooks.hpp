// Port of utils/src/config/hooks.rs: listeners run after a config reload.
#pragma once

#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include "koipy/log.hpp"

namespace koipy::config {

// A reload hook. Throwing marks this hook as failed; the others still run.
using ReloadHook = std::shared_ptr<const std::function<void()>>;

// Registry of reload hooks. Copies share one registry, like the Arc in Rust.
class ReloadHooks {
public:
    ReloadHooks() : state_(std::make_shared<State>()) {}

    // Registers a hook once; the same pointer is not added twice.
    void add(const ReloadHook& hook) {
        std::unique_lock lock(state_->mutex);
        for (const auto& existing : state_->hooks) {
            if (existing == hook) return;
        }
        state_->hooks.push_back(hook);
    }

    // Runs a snapshot of the hooks in registration order, logging failures.
    void notify() const {
        std::vector<ReloadHook> snapshot;
        {
            std::shared_lock lock(state_->mutex);
            snapshot = state_->hooks;
        }
        for (const auto& hook : snapshot) {
            try {
                (*hook)();
            } catch (const std::exception& error) {
                log::error(std::string("配置重载钩子执行失败: ") + error.what());
            }
        }
    }

    std::size_t len() const {
        std::shared_lock lock(state_->mutex);
        return state_->hooks.size();
    }
    bool is_empty() const { return len() == 0; }

private:
    struct State {
        mutable std::shared_mutex mutex;
        std::vector<ReloadHook> hooks;
    };
    std::shared_ptr<State> state_;
};

}  // namespace koipy::config
