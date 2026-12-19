// Ported from utils/src/collector/netmetrics.rs tests, plus a loopback sample.
#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include <cmath>
#include <thread>

#include "koipy/collector/netmetrics.hpp"

using koipy::collector::classify_status;
using koipy::collector::finalize_metrics;
using koipy::types::NetworkStatus;

TEST(NetMetrics, StatusThresholds) {
    EXPECT_EQ(classify_status(0.0), NetworkStatus::INVAILD);
    EXPECT_EQ(classify_status(-5.0), NetworkStatus::INVAILD);
    EXPECT_EQ(classify_status(0.1), NetworkStatus::ALIVE);
    EXPECT_EQ(classify_status(300.0), NetworkStatus::ALIVE);
    EXPECT_EQ(classify_status(300.1), NetworkStatus::ALIVE2);
    EXPECT_EQ(classify_status(600.0), NetworkStatus::ALIVE2);
    EXPECT_EQ(classify_status(600.1), NetworkStatus::ALIVE3);
    EXPECT_EQ(classify_status(1000.0), NetworkStatus::ALIVE3);
    EXPECT_EQ(classify_status(1000.1), NetworkStatus::SLOW);
    EXPECT_EQ(classify_status(5000.0), NetworkStatus::SLOW);
    EXPECT_EQ(classify_status(5000.1), NetworkStatus::INVAILD);
}

TEST(NetMetrics, FinalizeMatchesPythonStatistics) {
    std::vector<double> rtts;
    for (int i = 1; i <= 10; ++i) rtts.push_back(i);
    auto m = finalize_metrics(rtts, 0, 10, "id1", "node", "2026-10-08T00:00:00");
    EXPECT_EQ(m.avg_rtt, 5.5);
    EXPECT_EQ(m.median_rtt, 5.5);
    EXPECT_EQ(m.min_rtt, 1.0);
    EXPECT_EQ(m.max_rtt, 10.0);
    EXPECT_EQ(m.status, NetworkStatus::ALIVE);
    EXPECT_EQ(m.packet_loss, 0.0);
    EXPECT_EQ(m.jitter, 1.0);
    EXPECT_LT(std::fabs(m.std_dev_rtt - 3.0276503540974917), 1e-9);
    EXPECT_EQ(m.percentile_95_rtt, 10.0);
    EXPECT_EQ(m.version, "N/A");
    EXPECT_EQ(m.url_test, -1.0);
    EXPECT_TRUE(m.is_present());
}

TEST(NetMetrics, PacketLossRounding) {
    std::vector<double> rtts;
    for (int i = 0; i < 7; ++i) rtts.push_back(i);
    auto m = finalize_metrics(rtts, 3, 10, std::nullopt, "n", "t");
    EXPECT_EQ(m.packet_loss, 30.0);
    EXPECT_EQ(m.successful_samples, 7);
    EXPECT_EQ(m.failed_samples, 3);
}

TEST(NetMetrics, SingleSampleHasZeroStdev) {
    auto m = finalize_metrics({5.0}, 1, 10, std::nullopt, "n", "t");
    EXPECT_EQ(m.std_dev_rtt, 0.0);
    EXPECT_EQ(m.jitter, 0.0);
    EXPECT_EQ(m.packet_loss, 50.0);
}

TEST(NetMetrics, SamplesALoopbackListener) {
    namespace asio = boost::asio;
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io, {asio::ip::make_address("127.0.0.1"), 0});
    auto port = acceptor.local_endpoint().port();
    auto m = koipy::collector::sample_endpoint("127.0.0.1", port, 3, std::chrono::milliseconds(1000), "s1",
                                               std::nullopt, std::chrono::milliseconds(0), 2);
    EXPECT_EQ(m.successful_samples, 3);
    EXPECT_EQ(m.failed_samples, 0);
    EXPECT_EQ(m.packet_loss, 0.0);
    EXPECT_EQ(m.id, "s1");
}

TEST(NetMetrics, StopsAfterConsecutiveFailures) {
    namespace asio = boost::asio;
    std::uint16_t port;
    {
        asio::io_context io;
        asio::ip::tcp::acceptor acceptor(io, {asio::ip::make_address("127.0.0.1"), 0});
        port = acceptor.local_endpoint().port();
    }
    auto m = koipy::collector::sample_endpoint("127.0.0.1", port, 10, std::chrono::milliseconds(500), std::nullopt,
                                               std::nullopt, std::chrono::milliseconds(0), 2);
    EXPECT_EQ(m.successful_samples, 0);
    EXPECT_EQ(m.failed_samples, 2);
}
