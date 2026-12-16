// Ported from bot/src/miaospeed/health.rs tests, plus status classification.
#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include "koipy/bot/health.hpp"

using namespace koipy;

namespace {
config::ParsedSlave miaospeed(const std::string& id, std::optional<std::string> address) {
    config::MiaoSpeedSlave s;
    s.id = id;
    s.address = std::move(address);
    s.token = "test";
    s.tls = false;
    return s;
}
}  // namespace

TEST(Health, RetriesOnlyTransientErrorsAndPreservesOrder) {
    namespace asio = boost::asio;
    asio::io_context io;
    asio::ip::tcp::acceptor listener(io, {asio::ip::make_address("127.0.0.1"), 0});
    const auto port = listener.local_endpoint().port();
    std::vector<config::ParsedSlave> slaves{miaospeed("slow", "127.0.0.1:" + std::to_string(port)),
                                            miaospeed("invalid", std::nullopt)};
    config::HealtCheckCfg cfg;
    cfg.pingRetries = 1;
    cfg.connectTimeout = 50;
    auto results = bot::health_check(slaves, cfg, "100", "-", false, nullptr);
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0].id, "slow");
    EXPECT_EQ(results[0].first_error, "connect_timeout");
    EXPECT_EQ(results[0].retries, 1u);
    EXPECT_EQ(results[1].error, "configuration");
    EXPECT_EQ(results[1].retries, 0u);
    EXPECT_EQ(results[1].status, types::NetworkStatus::INVAILD);
    EXPECT_EQ(results[1].unsupported, std::optional<std::string>("-"));
}

TEST(Health, ClassifiesProbeResults) {
    types::NetworkMetrics m;
    m.error = "busy";
    EXPECT_EQ(bot::classify_health(m), "⏳");
    m.error = "handshake";
    EXPECT_EQ(bot::classify_health(m), "⚠️");
    m.error = "connect_timeout";
    EXPECT_EQ(bot::classify_health(m), types::NetworkStatus::DEAD);
    m.successful_samples = 3;
    EXPECT_EQ(bot::classify_health(m), "⚠️");

    types::NetworkMetrics ok;
    ok.url_test = 120;
    ASSERT_TRUE(ok.available());
    EXPECT_EQ(bot::classify_health(ok), types::NetworkStatus::ALIVE);
    ok.retries = 1;
    EXPECT_EQ(bot::classify_health(ok), types::NetworkStatus::ALIVE2);
    ok.retries = 0;
    ok.url_test = 700;
    EXPECT_EQ(bot::classify_health(ok), types::NetworkStatus::ALIVE3);
    ok.url_test = 1500;
    EXPECT_EQ(bot::classify_health(ok), types::NetworkStatus::SLOW);
}
