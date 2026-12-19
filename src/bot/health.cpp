#include "koipy/bot/health.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <tuple>

#include "koipy/bot/client.hpp"
#include "koipy/bot/request.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/collector/netmetrics.hpp"
#include "koipy/miaospeed/transport.hpp"
#include "koipy/miaospeed/types.hpp"
#include "koipy/version.hpp"

namespace koipy::bot {

using types::NetworkMetrics;
using types::NetworkStatus;

namespace {

std::optional<MiaoSpeedClient> make_client(const config::MiaoSpeedSlave& slave, std::string_view invoker) {
    try {
        auto configs = miaospeed::SlaveRequestConfigs::from_option(slave.option);
        configs.check();
        miaospeed::SlaveRequest request;
        request.Basics.ID = "koipy ping task";
        request.Basics.Slave = slave.id.value_or("");
        request.Basics.SlaveName = slave.comment;
        request.Basics.Invoker = resolve_invoker(slave, invoker);
        request.Basics.Version = VERSION;
        request.Options.Filter.clear();
        request.Options.Matrices = {miaospeed::SlaveRequestMatrixEntry::ping()};
        request.Configs = std::move(configs);
        return std::optional<MiaoSpeedClient>(std::in_place, slave, std::move(request), std::vector<Value>{});
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::chrono::milliseconds clamp_ms(std::int64_t v, std::int64_t lo, std::int64_t hi) {
    return std::chrono::milliseconds(std::clamp(v, lo, hi));
}

bool is_transient(const std::string& error) {
    return error == "response_timeout" || error == "connect_timeout" || error == "unreachable" ||
           error == "disconnected";
}

std::string repeat(std::string_view s, std::size_t n) {
    std::string out;
    for (std::size_t i = 0; i < n; ++i) out += s;
    return out;
}

}  // namespace

std::string_view classify_health(const NetworkMetrics& m) {
    if (!m.available()) {
        const auto& e = m.error;
        if (e == "configuration") return NetworkStatus::INVAILD;
        if (e == "busy") return "⏳";
        if (e == "remote_error" || e == "invalid_response" || e == "handshake" || e == "disconnected" ||
            e == "response_timeout")
            return "⚠️";
        if (m.successful_samples > 0) return "⚠️";
        return NetworkStatus::DEAD;
    }
    if (m.url_test > 1000.0) return NetworkStatus::SLOW;
    if (m.url_test > 600.0) return NetworkStatus::ALIVE3;
    if (m.url_test > 300.0 || m.retries > 0 || m.failed_samples > 0) return NetworkStatus::ALIVE2;
    return NetworkStatus::ALIVE;
}

NetworkMetrics probe_backend(const config::MiaoSpeedSlave& slave, NetworkMetrics m, std::uint32_t attempt,
                             const config::HealtCheckCfg& cfg, std::string_view invoker,
                             std::string_view unsupported, bool tcp) {
    const auto started = std::chrono::steady_clock::now();
    const auto connect = clamp_ms(cfg.connectTimeout, 1, 300000);
    std::optional<miaospeed::MiaoSpeedEndpoint> endpoint;
    try {
        auto ep = miaospeed::MiaoSpeedEndpoint::from_slave(slave);
        if (ep.port >= 1 && ep.port <= 65535) endpoint = std::move(ep);
    } catch (const std::exception&) {
    }
    auto client = make_client(slave, invoker);
    if (client && !(slave.is_reverse() || endpoint)) client.reset();
    if (attempt == 0) {
        if (endpoint && tcp && !slave.is_reverse() && client) {
            m = collector::sample_endpoint(
                endpoint->host, static_cast<std::uint16_t>(endpoint->port),
                static_cast<std::size_t>(std::clamp<std::int64_t>(cfg.numSamples, 1, 1000)), connect,
                slave.id ? std::optional<std::string_view>(*slave.id) : std::nullopt,
                std::optional<std::string_view>(slave.comment), clamp_ms(cfg.sampleInterval, 0, 60000),
                static_cast<std::size_t>(std::clamp<std::int64_t>(cfg.maxConsecutiveFailures, 1, 1000)));
        } else {
            m.mark_unsupported(unsupported);
        }
        m.id = slave.id.value_or("");
        m.name = slave.comment.empty() ? m.id : slave.comment;
    }
    if (client) {
        auto result = client->ping_result(connect, clamp_ms(cfg.pingTimeout, 1, 300000));
        m.url_test = result.latency;
        m.connect_ms = result.connect_ms;
        m.error = result.error;
        m.version = result.version.empty() ? std::string("N/A") : result.version;
    } else {
        m.error = "configuration";
    }
    if (attempt == 0) m.first_error = m.error;
    m.total_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    m.timestamp = collector::local_timestamp();
    m.retries = attempt;
    m.status = std::string(classify_health(m));
    return m;
}

std::vector<NetworkMetrics> health_check(const std::vector<config::ParsedSlave>& slaves,
                                         const config::HealtCheckCfg& cfg, std::string_view invoker,
                                         std::string_view unsupported, bool tcp,
                                         const std::function<void(std::string)>& progress) {
    using Clock = std::chrono::steady_clock;
    using Item = std::tuple<std::size_t, const config::MiaoSpeedSlave*, NetworkMetrics>;
    std::vector<Item> pending;
    for (const auto& s : slaves)
        if (const auto* ms = miaospeed_slave(s)) pending.emplace_back(pending.size(), ms, NetworkMetrics::na());
    const std::size_t total = pending.size();
    std::vector<NetworkMetrics> metrics(total, NetworkMetrics::na());
    const auto started = Clock::now();
    auto next_tick = started + std::chrono::seconds(2);
    std::size_t done = 0;
    std::size_t alive = 0;
    const auto retries = static_cast<std::uint32_t>(std::clamp<std::int64_t>(cfg.pingRetries, 0, 5));

    for (std::uint32_t attempt = 0; attempt <= retries; ++attempt) {
        if (pending.empty()) break;
        auto limit = static_cast<std::size_t>(std::clamp<std::int64_t>(cfg.concurrency, 1, 128));
        if (attempt > 0) limit = std::clamp<std::size_t>(limit / 4, 1, 4);

        std::mutex mu;
        std::condition_variable cv;
        std::deque<Item> jobs(std::make_move_iterator(pending.begin()), std::make_move_iterator(pending.end()));
        pending.clear();
        std::size_t remaining = jobs.size();
        std::deque<Item> finished;

        auto worker = [&] {
            std::mt19937 rng(std::random_device{}());
            for (;;) {
                Item job;
                {
                    std::lock_guard lock(mu);
                    if (jobs.empty()) return;
                    job = std::move(jobs.front());
                    jobs.pop_front();
                }
                if (attempt > 0) {
                    std::uniform_int_distribution<int> delay(100, 400);
                    std::this_thread::sleep_for(std::chrono::milliseconds(delay(rng)));
                }
                auto& [i, slave, m] = job;
                m = probe_backend(*slave, std::move(m), attempt, cfg, invoker, unsupported, tcp);
                {
                    std::lock_guard lock(mu);
                    finished.push_back(std::move(job));
                }
                cv.notify_all();
            }
        };
        std::vector<std::thread> workers;
        const auto n = std::min(limit, remaining);
        workers.reserve(n);
        for (std::size_t w = 0; w < n; ++w) workers.emplace_back(worker);

        std::unique_lock lock(mu);
        while (remaining > 0) {
            if (!cv.wait_until(lock, next_tick, [&] { return !finished.empty(); })) {
                next_tick += std::chrono::seconds(2);
                const std::size_t active = std::min(remaining, limit);
                const std::size_t queued = total - done - active;
                const std::size_t percent = done * 100 / total;
                const double elapsed = std::chrono::duration<double>(Clock::now() - started).count();
                char secs[32];
                std::snprintf(secs, sizeof secs, "%.1f", elapsed);
                std::string text = repeat("▰", percent / 10) + repeat("▱", 10 - percent / 10) + " " +
                                   std::to_string(percent) + "% [" + std::to_string(done) + "/" +
                                   std::to_string(total) + "]\n✅ " + std::to_string(alive) + "  🔁 " +
                                   std::to_string(attempt) + "  🔍 " + std::to_string(active) + "  ⏳ " +
                                   std::to_string(queued) + "  " + secs + "s";
                lock.unlock();
                if (progress) progress(std::move(text));
                lock.lock();
                continue;
            }
            auto item = std::move(finished.front());
            finished.pop_front();
            --remaining;
            auto& [i, slave, m] = item;
            if (attempt < retries && is_transient(m.error)) {
                pending.push_back(std::move(item));
            } else {
                ++done;
                alive += m.available() ? 1 : 0;
                metrics[i] = std::move(m);
            }
        }
        lock.unlock();
        for (auto& t : workers) t.join();
    }
    return metrics;
}

}  // namespace koipy::bot
