// Ported from utils/src/collector/sub.rs tests, plus local fetches.
#include <gtest/gtest.h>

#include <boost/asio.hpp>

#include <thread>

#include "koipy/collector/sub.hpp"

using namespace koipy;
using collector::SubCollector;
using collector::SubConfigResult;
using Headers = std::vector<std::pair<std::string, std::string>>;

TEST(SubCollector, DefaultHeadersWithoutConfig) {
    SubCollector c("https://sub.example.com/token", nullptr);
    EXPECT_EQ(c.headers, (Headers{{"user-agent", std::string(collector::DEFAULT_SUB_UA)}}));
    EXPECT_EQ(c.cvt_url, "");
}

TEST(SubCollector, UserAgentOverrideReplacesHeaders) {
    config::KoiConfig config;
    config.network.userAgent = "Custom/1.0";
    SubCollector c("https://a.com/sub", &config);
    EXPECT_EQ(c.headers, (Headers{{"user-agent", "Custom/1.0"}}));
}

TEST(SubCollector, AgePublicKeyHeaderInjection) {
    config::KoiConfig config;
    config.subscription.age.enable = true;
    config.subscription.age.publicKey = " pk1 ";
    config.subscription.age.publicKeyHeader = " X-Age-Public-Key ";
    SubCollector c("https://a.com/sub", &config);
    EXPECT_EQ(c.headers, (Headers{{"user-agent", std::string(collector::DEFAULT_SUB_UA)}, {"X-Age-Public-Key", "pk1"}}));
}

TEST(SubCollector, AgeWithoutKeyNoInjection) {
    config::KoiConfig config;
    config.subscription.age.enable = true;
    SubCollector c("https://a.com/sub", &config);
    EXPECT_EQ(c.headers.size(), 1u);
}

TEST(SubCollector, CvtUrlPassthroughWithTarget) {
    SubCollector c("http://127.0.0.1:25500/sub?target=ClashMeta&url=x", nullptr);
    EXPECT_EQ(c.cvt_url, "http://127.0.0.1:25500/sub?target=ClashMeta&url=x");
}

TEST(SubCollector, CvtUrlRenderedWithSubconverter) {
    config::KoiConfig config;
    config.subconverter.enable = true;
    config.subconverter.mode = "subconverter";
    config.subconverter.template_.backend = "http://127.0.0.1:25500/sub?target=$Target&url=$EncodedURL";
    SubCollector c("https://sub.example.com/token", &config);
    EXPECT_TRUE(c.cvt_url.starts_with("http://127.0.0.1:25500/sub?target=clash&url=https%3A//")) << c.cvt_url;
}

TEST(SubCollector, LocalTargetFromDefaults) {
    SubCollector c("https://a.com/sub", nullptr);
    EXPECT_EQ(c.local_subconvet_target(), "ClashMeta");
    config::SubConverterCfg conf;
    conf.defaults = Value{{"target", "JSON"}};
    c.subcvt_conf = conf;
    EXPECT_EQ(c.local_subconvet_target(), "JSON");
}

TEST(SubCollector, UserinfoParsing) {
    auto info = collector::parse_userinfo_header("upload=1234; download= 4567 ;total=100000;expire=1700000000");
    EXPECT_EQ(info.upload, 1234.0);
    EXPECT_EQ(info.download, 4567.0);
    EXPECT_EQ(info.used, 5801.0);
    EXPECT_EQ(info.remain, 94199.0);
    EXPECT_EQ(info.expire, 1700000000.0);
}

TEST(SubCollector, UserinfoEdgeCases) {
    EXPECT_EQ(collector::parse_userinfo_header("garbage; upload=5").upload, 5.0);
    EXPECT_EQ(collector::parse_userinfo_header("upload=").upload, 0.0);
    EXPECT_EQ(collector::parse_userinfo_header("").upload, 0.0);
    EXPECT_THROW(collector::parse_userinfo_header("upload=abc"), collector::CollectorError);
}

namespace {

// Serves `responses` in order, one per connection, on a loopback port.
class TinyServer {
public:
    explicit TinyServer(std::vector<std::string> responses)
        : acceptor_(io_, {boost::asio::ip::make_address("127.0.0.1"), 0}), responses_(std::move(responses)) {
        thread_ = std::thread([this] {
            for (const auto& reply : responses_) {
                boost::asio::ip::tcp::socket socket(io_);
                acceptor_.accept(socket);
                boost::asio::streambuf request;
                boost::system::error_code ec;
                boost::asio::read_until(socket, request, "\r\n\r\n", ec);
                {
                    std::istream in(&request);
                    std::string line;
                    std::getline(in, line);
                    std::lock_guard lock(mu_);
                    requests_.push_back(line);
                    for (std::string h; std::getline(in, h) && h != "\r";) headers_.push_back(h);
                }
                boost::asio::write(socket, boost::asio::buffer(reply), ec);
                socket.shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);
            }
        });
    }
    ~TinyServer() {
        if (thread_.joinable()) thread_.join();
    }
    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + path;
    }
    std::vector<std::string> requests() {
        std::lock_guard lock(mu_);
        return requests_;
    }
    std::vector<std::string> headers() {
        std::lock_guard lock(mu_);
        return headers_;
    }

private:
    boost::asio::io_context io_;
    boost::asio::ip::tcp::acceptor acceptor_;
    std::vector<std::string> responses_;
    std::mutex mu_;
    std::vector<std::string> requests_, headers_;
    std::thread thread_;
};

std::string http(int status, const std::string& body, const std::string& extra = "") {
    return "HTTP/1.1 " + std::to_string(status) + " X\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nConnection: close\r\n" + extra + "\r\n" + body;
}

}  // namespace

TEST(SubCollector, DownloadsWithTheConfiguredUserAgent) {
    TinyServer server({http(200, "proxies: []\n")});
    config::KoiConfig config;
    config.network.userAgent = "Custom/1.0";
    SubCollector c(server.url("/sub"), &config);
    EXPECT_EQ(c.get_sub_config(), SubConfigResult::of("proxies: []\n"));
    bool saw = false;
    for (const auto& h : server.headers())
        if (h.find("Custom/1.0") != std::string::npos) saw = true;
    EXPECT_TRUE(saw);
}

TEST(SubCollector, FallsBackToTheRawUrlWhenConversionFails) {
    TinyServer server({http(500, "no"), http(200, "raw body")});
    SubCollector c(server.url("/raw"), nullptr);
    config::SubConverterCfg conf;
    conf.enable = true;
    conf.mode = "subconverter";
    c.subcvt_conf = conf;
    c.cvt_url = server.url("/cvt");
    EXPECT_EQ(c.get_sub_config(), SubConfigResult::of("raw body"));
    const auto requests = server.requests();
    ASSERT_EQ(requests.size(), 2u);
    EXPECT_NE(requests[0].find("/cvt"), std::string::npos);
    EXPECT_NE(requests[1].find("/raw"), std::string::npos);
}

TEST(SubCollector, NonSuccessWithoutConversionFails) {
    // cvt_url starts empty, so upstream asks the raw URL a second time before giving up.
    TinyServer server({http(404, "gone"), http(404, "gone")});
    SubCollector c(server.url("/sub"), nullptr);
    EXPECT_EQ(c.get_sub_config(), SubConfigResult::failed());
    EXPECT_EQ(server.requests().size(), 2u);
}

TEST(SubCollector, RefusedConnectionFails) {
    std::uint16_t port;
    {
        boost::asio::io_context io;
        boost::asio::ip::tcp::acceptor a(io, {boost::asio::ip::make_address("127.0.0.1"), 0});
        port = a.local_endpoint().port();
    }
    SubCollector c("http://127.0.0.1:" + std::to_string(port) + "/sub", nullptr);
    EXPECT_EQ(c.get_sub_config(), SubConfigResult::failed());
}

TEST(SubCollector, ReadsTrafficHeaders) {
    TinyServer server({http(200, "", "subscription-userinfo: upload=1; download=2; total=10; expire=0\r\n"
                                     "Profile-Web-Page-Url: https://panel.example\r\n"
                                     "Profile-Update-Interval: 24\r\n")});
    SubCollector c(server.url("/sub"), nullptr);
    auto info = c.get_sub_traffic();
    ASSERT_TRUE(info);
    EXPECT_EQ(info->used, 3.0);
    EXPECT_EQ(info->site, std::optional<std::string>("https://panel.example"));
    EXPECT_EQ(info->update_interval, std::optional<std::int64_t>(24));
}
