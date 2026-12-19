// Port of bot/src/webapi/auth.rs.
#include <openssl/crypto.h>

#include <cmath>

#include "koipy/bot/webapi.hpp"

namespace koipy::bot::webapi {

void AuthFailBook::prune(double now) {
    for (auto it = states_.begin(); it != states_.end();) {
        const auto& s = it->second;
        if (s.lock_until <= now && s.last_failure <= now - AUTH_WINDOW_SECONDS * 2.0) {
            it = states_.erase(it);
        } else {
            ++it;
        }
    }
}

std::int64_t AuthFailBook::lockout_seconds(const std::string& client, double now) const {
    const auto it = states_.find(client);
    if (it == states_.end() || it->second.lock_until <= now) return 0;
    return static_cast<std::int64_t>(std::max(std::ceil(it->second.lock_until - now), 1.0));
}

void AuthFailBook::record_failure(const std::string& client, double now) {
    const auto it = states_.find(client);
    const bool stale = it == states_.end() || now - it->second.window_start > AUTH_WINDOW_SECONDS;
    AuthFailState state;
    if (stale) {
        state.window_start = now;
        state.last_failure = now;
    } else {
        state = it->second;
    }
    state.count += 1;
    state.last_failure = now;
    if (state.count >= AUTH_MAX_FAILURES) {
        state.lock_until = now + AUTH_LOCK_SECONDS;
        state.count = 0;
        state.window_start = now;
    }
    states_[client] = state;
}

void AuthFailBook::clear(const std::string& client) { states_.erase(client); }

std::optional<AuthFailState> AuthFailBook::state_of(const std::string& client) const {
    const auto it = states_.find(client);
    if (it == states_.end()) return std::nullopt;
    return it->second;
}

AuthOutcome authorize(AuthFailBook& book, std::string_view configured_password, std::string_view input_password,
                      const std::string& client, double now) {
    if (configured_password.empty()) return AuthOutcome::unauthorized();
    book.prune(now);
    if (const auto retry_after = book.lockout_seconds(client, now); retry_after > 0) {
        return AuthOutcome::locked(retry_after);
    }
    // Like subtle's ct_eq: a length mismatch fails at once, equal lengths compare in constant time.
    const bool matched = input_password.size() == configured_password.size() &&
                         CRYPTO_memcmp(input_password.data(), configured_password.data(), input_password.size()) == 0;
    if (matched) {
        book.clear(client);
        return AuthOutcome::allow();
    }
    book.record_failure(client, now);
    return AuthOutcome::unauthorized();
}

}  // namespace koipy::bot::webapi
