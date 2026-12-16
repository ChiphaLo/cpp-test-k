#include "koipy/collector/netmetrics.hpp"

#include <algorithm>
#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <cmath>
#include <ctime>
#include <limits>
#include <numeric>
#include <thread>

#include "koipy/types/subinfo.hpp"

namespace koipy::collector {

namespace {

double mean(const std::vector<double>& values) {
    return std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
}

double sample_std_dev(const std::vector<double>& values, double avg) {
    double sum_sq = 0.0;
    for (const double v : values) sum_sq += (v - avg) * (v - avg);
    return std::sqrt(sum_sq / static_cast<double>(values.size() - 1));
}

// f64::total_cmp order for the finite values a sample can hold.
std::vector<double> sorted_copy(const std::vector<double>& values) {
    std::vector<double> sorted = values;
    std::sort(sorted.begin(), sorted.end());
    return sorted;
}

double percentile_95(const std::vector<double>& rtts) {
    const auto sorted = sorted_copy(rtts);
    const auto index = static_cast<std::size_t>(static_cast<double>(sorted.size()) * 0.95);
    return sorted[index];
}

// Resolves and connects within `timeout`; true when a connection was made.
bool tcp_connect(const std::string& host, std::uint16_t port, std::chrono::milliseconds timeout) {
    namespace asio = boost::asio;
    using asio::ip::tcp;
    asio::io_context ioc;
    tcp::resolver resolver(ioc);
    tcp::socket socket(ioc);
    asio::steady_timer timer(ioc);
    bool connected = false;
    bool finished = false;
    timer.expires_after(timeout);
    timer.async_wait([&](const boost::system::error_code& ec) {
        if (ec || finished) return;
        finished = true;
        resolver.cancel();
        boost::system::error_code ignored;
        socket.close(ignored);
    });
    resolver.async_resolve(host, std::to_string(port),
                           [&](const boost::system::error_code& ec, const tcp::resolver::results_type& results) {
                               if (ec || finished) return;
                               asio::async_connect(socket, results,
                                                   [&](const boost::system::error_code& cec, const tcp::endpoint&) {
                                                       if (finished) return;
                                                       finished = true;
                                                       connected = !cec;
                                                       timer.cancel();
                                                   });
                           });
    ioc.run();
    return connected;
}

}  // namespace

std::string_view classify_status(double avg_rtt) {
    if (0.0 < avg_rtt && avg_rtt <= 300.0) return types::NetworkStatus::ALIVE;
    if (300.0 < avg_rtt && avg_rtt <= 600.0) return types::NetworkStatus::ALIVE2;
    if (600.0 < avg_rtt && avg_rtt <= 1000.0) return types::NetworkStatus::ALIVE3;
    if (1000.0 < avg_rtt && avg_rtt <= 5000.0) return types::NetworkStatus::SLOW;
    return types::NetworkStatus::INVAILD;
}

types::NetworkMetrics finalize_metrics(const std::vector<double>& rtts, std::size_t failed_attempts,
                                       std::size_t num_samples, std::optional<std::string_view> sid,
                                       std::string_view name, std::string_view timestamp) {
    types::NetworkMetrics m = types::NetworkMetrics::na();
    m.id = std::string(sid.value_or(""));
    m.name = std::string(name);
    m.timestamp = std::string(timestamp);
    if (rtts.empty()) {
        m.failed_samples = static_cast<std::int64_t>(failed_attempts == 0 ? num_samples : failed_attempts);
        m.packet_loss = 100.0;
        return m;
    }
    const auto sorted = sorted_copy(rtts);
    m.median_rtt = (sorted[(sorted.size() - 1) / 2] + sorted[sorted.size() / 2]) / 2.0;
    m.avg_rtt = mean(rtts);
    m.status = std::string(classify_status(m.avg_rtt));
    m.version = "N/A";
    m.min_rtt = std::numeric_limits<double>::infinity();
    m.max_rtt = -std::numeric_limits<double>::infinity();
    for (const double v : rtts) {
        m.min_rtt = std::fmin(m.min_rtt, v);
        m.max_rtt = std::fmax(m.max_rtt, v);
    }
    m.url_test = -1.0;
    m.packet_loss = types::py_round1(static_cast<double>(failed_attempts) /
                                     static_cast<double>(rtts.size() + failed_attempts) * 100.0);
    std::vector<double> jitter_values;
    for (std::size_t i = 1; i < rtts.size(); ++i) jitter_values.push_back(std::fabs(rtts[i] - rtts[i - 1]));
    m.jitter = jitter_values.empty() ? 0.0 : mean(jitter_values);
    m.successful_samples = static_cast<std::int64_t>(rtts.size());
    m.failed_samples = static_cast<std::int64_t>(failed_attempts);
    m.std_dev_rtt = rtts.size() > 1 ? sample_std_dev(rtts, m.avg_rtt) : 0.0;
    m.percentile_95_rtt = percentile_95(rtts);
    return m;
}

std::string local_timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &local);
    return buf;
}

types::NetworkMetrics sample_endpoint(const std::string& host, std::uint16_t port, std::size_t num_samples,
                                      std::chrono::milliseconds timeout, std::optional<std::string_view> sid,
                                      std::optional<std::string_view> name, std::chrono::milliseconds interval,
                                      std::size_t max_failures) {
    const std::string label = name ? std::string(*name) : host + ":" + std::to_string(port);
    std::vector<double> rtts;
    std::size_t failed_attempts = 0;
    std::size_t consecutive_failures = 0;
    for (std::size_t index = 0; index < num_samples; ++index) {
        if (index > 0 && interval.count() > 0) std::this_thread::sleep_for(interval);
        const auto start = std::chrono::steady_clock::now();
        if (tcp_connect(host, port, timeout)) {
            rtts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            consecutive_failures = 0;
        } else {
            failed_attempts += 1;
            consecutive_failures += 1;
            if (consecutive_failures >= max_failures) break;
        }
    }
    return finalize_metrics(rtts, failed_attempts, num_samples, sid, label, local_timestamp());
}

types::NetworkMetrics measure_network_metrics(const std::string& host, std::uint16_t port, std::size_t num_samples,
                                              double timeout_secs, std::optional<std::string_view> sid,
                                              std::optional<std::string_view> name) {
    return sample_endpoint(host, port, num_samples,
                           std::chrono::milliseconds(static_cast<std::int64_t>(timeout_secs * 1000.0)), sid, name,
                           std::chrono::milliseconds(100), MAX_CONSECUTIVE_FAILURES);
}

}  // namespace koipy::collector
