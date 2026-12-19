// Unit tests for the Miaospeed request/response types (utils/src/miaospeed/types.rs).
// The recorded Python fixtures that upstream's differential tests read are not in
// the upstream repository, so the scenarios here are rebuilt from those tests'
// case names; tests/golden/miaospeed.json covers the same paths against the Rust code.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "koipy/error.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/miaospeed/reverse.hpp"
#include "koipy/miaospeed/signature.hpp"
#include "koipy/miaospeed/types.hpp"

namespace {

using namespace koipy;
using namespace koipy::miaospeed;

std::string check_error(SlaveRequestConfigs cfg) {
    try {
        cfg.check();
    } catch (const Error& e) {
        std::string msg = e.what();
        const std::string prefix = "配置错误: ";
        return msg.rfind(prefix, 0) == 0 ? msg.substr(prefix.size()) : msg;
    }
    return "";
}

TEST(MiaospeedConfigs, CheckRejectsOutOfRangeValues) {
    SlaveRequestConfigs cfg;
    EXPECT_EQ(check_error(cfg), "");
    cfg.DownloadDuration = 121;
    EXPECT_EQ(check_error(cfg), "DownloadDuration should be between 1 and 120");
    cfg = {};
    cfg.DownloadDuration = 0;
    EXPECT_EQ(check_error(cfg), "DownloadDuration should be between 1 and 120");
    cfg = {};
    cfg.DownloadThreading = 257;
    EXPECT_EQ(check_error(cfg), "DownloadThreading should be between 1 and 256");
    cfg = {};
    cfg.UploadDuration = 121;
    EXPECT_EQ(check_error(cfg), "UploadDuration should be between 1 and 120");
    cfg = {};
    cfg.UploadThreading = 65;
    EXPECT_EQ(check_error(cfg), "UploadThreading should be between 1 and 64");
    cfg = {};
    cfg.PingAverageOver = 1000;
    EXPECT_EQ(check_error(cfg), "PingAverageOver should be between 1 and 999");
    cfg = {};
    cfg.TaskRetry = -1;
    EXPECT_EQ(check_error(cfg), "TaskRetry should be between 0 and 10");
    cfg = {};
    cfg.TaskTimeout = 999;
    EXPECT_EQ(check_error(cfg), "TaskTimeout should be between 1000 and 300000");
    cfg = {};
    cfg.DownloadURL = "DYNAMIC:ALL";
    cfg.ApiVersion = 2;
    EXPECT_EQ(check_error(cfg), "Dynamic download URL is not supported in Miaospeed API v2(AirportR/miaospeed)");
}

TEST(MiaospeedConfigs, CheckAppliesVersionPatch) {
    SlaveRequestConfigs v1;
    v1.check();
    EXPECT_EQ(v1.patch, VersionPatch::V1);
    const auto wire1 = v1.to_wire_value();
    EXPECT_FALSE(wire1.contains("ApiVersion"));
    EXPECT_FALSE(wire1.contains("UploadURL"));

    SlaveRequestConfigs v2;
    v2.ApiVersion = 2;
    v2.check();
    EXPECT_EQ(v2.patch, VersionPatch::V2);
    const auto wire2 = v2.to_wire_value();
    EXPECT_TRUE(wire2.contains("ApiVersion"));
    EXPECT_FALSE(wire2.contains("UploadURL"));

    SlaveRequestConfigs v3;
    v3.ApiVersion = 3;
    v3.check();
    EXPECT_EQ(v3.patch, VersionPatch::Unpatched);
    EXPECT_TRUE(v3.to_wire_value().contains("UploadURL"));
}

TEST(MiaospeedConfigs, MergeRuntimeOverridesAndPicksSpeedFile) {
    SlaveRequestConfigs cfg;
    cfg.DownloadURL = "DYNAMIC:ALL";
    SlaveRuntimeOption rt;
    rt.speedThreads = 8;
    rt.pingURL = "http://example.com/204";
    rt.duration = 15;
    rt.stunURL = "udp://stun.example.com:3478";
    rt.speedFiles = {"http://a", "http://b", "http://c"};
    std::size_t seen = 0;
    cfg.merge_runtime(&rt, nullptr, nullptr, [&](std::size_t n) {
        seen = n;
        return std::size_t{4};
    });
    EXPECT_EQ(seen, 3u);
    EXPECT_EQ(cfg.DownloadURL, "http://b");  // 4 % 3
    EXPECT_EQ(cfg.DownloadThreading, 8);
    EXPECT_EQ(cfg.DownloadDuration, 15);
    EXPECT_EQ(cfg.PingAddress, "http://example.com/204");
    EXPECT_EQ(cfg.STUNURL, "udp://stun.example.com:3478");

    // Zero values and a fixed URL leave the defaults alone.
    SlaveRequestConfigs fixed;
    SlaveRuntimeOption zero;
    zero.speedThreads = 0;
    zero.duration = 0;
    zero.speedFiles = {"http://a"};
    fixed.merge_runtime(&zero, nullptr, nullptr);
    EXPECT_EQ(fixed, SlaveRequestConfigs{});
}

TEST(MiaospeedConfigs, DnsInjectionPrependsOneToken) {
    const Value dns = Value::parse(R"({"nameserver":["1.1.1.1"]})");
    SlaveRequestConfigs cfg;
    cfg.DNSServers = {Value("8.8.4.4"), Value("  8.8.4.4  "), Value("")};
    SlaveRuntimeOption rt;
    rt.enableDNSInject = true;
    cfg.merge_runtime(&rt, &dns, nullptr);
    ASSERT_EQ(cfg.DNSServers.size(), 2u);
    EXPECT_TRUE(MihomoDnsInjector::is_token(cfg.DNSServers[0]));
    EXPECT_EQ(cfg.DNSServers[1], Value("8.8.4.4"));

    // Running it again keeps a single token.
    cfg.merge_runtime(&rt, &dns, nullptr);
    EXPECT_EQ(cfg.DNSServers.size(), 2u);

    // A non-mapping DNS config cannot be encoded, so no token is added.
    const Value bad("not-a-dict");
    SlaveRequestConfigs other;
    other.merge_runtime(&rt, &bad, nullptr);
    EXPECT_TRUE(other.DNSServers.empty());
    EXPECT_TRUE(MihomoDnsInjector::is_token(Value("MIHOMO://x")));
    EXPECT_FALSE(MihomoDnsInjector::is_token(Value(1)));
}

TEST(MiaospeedRequest, ExtraIsCanonicalAndGatedByApiVersion) {
    SlaveRequest req;
    const Value extra = Value::parse(R"({"b":{"y":1,"x":2},"a":[{"d":1,"c":2}]})");
    req.Configs.ApiVersion = 2;
    req.apply_extra(&extra);
    EXPECT_TRUE(req.Extra.empty());

    req.Configs.ApiVersion = 3;
    req.apply_extra(&extra);
    EXPECT_EQ(req.Configs.ApiVersion, EXTRA_MIN_API_VERSION);
    EXPECT_EQ(to_json_string(req.Extra, false), R"({"a":[{"c":2,"d":1}],"b":{"x":2,"y":1}})");
    EXPECT_TRUE(req.payload_wire_value().contains("Extra"));
}

TEST(MiaospeedRequest, SignRequestMatchesSignedWith) {
    SlaveRequest req;
    req.Basics.ID = "task-1";
    const auto a = sign_request(req, "token", DEFAULT_BUILD_TOKEN);
    const auto b = req.signed_with("token", DEFAULT_BUILD_TOKEN);
    EXPECT_EQ(a.Challenge, b.Challenge);
    EXPECT_EQ(a.RandomSequence, "random");
    EXPECT_FALSE(a.Challenge.empty());
    EXPECT_NE(a.Challenge, req.signed_with("other", DEFAULT_BUILD_TOKEN).Challenge);
    // to_json escapes HTML characters like Go's encoder.
    req.Basics.ID = "<&>";
    EXPECT_NE(req.to_json().find("\\u003c\\u0026\\u003e"), std::string::npos);
}

TEST(JsonWriter, FloatsUseZmijExponentSign) {
    EXPECT_EQ(zmij_format(1e21), "1e+21");
    EXPECT_EQ(zmij_format(1e-7), "1e-7");
    EXPECT_EQ(zmij_format(1.5e16), "1.5e+16");
    EXPECT_EQ(zmij_format(1e15), "1000000000000000.0");
    EXPECT_EQ(zmij_format(0.00001), "0.00001");
    EXPECT_EQ(ryu_format(1e21), "1e21");  // serde_yaml still uses ryu
}

TEST(MiaospeedReverse, TimestampDrift) {
    ReverseHello h;
    h.Timestamp = 100;
    EXPECT_DOUBLE_EQ(*h.timestamp_drift(130.5), 30.5);
    h.Timestamp = " -20 ";
    EXPECT_DOUBLE_EQ(*h.timestamp_drift(10.0), 30.0);
    h.Timestamp = "1.5";
    EXPECT_FALSE(h.timestamp_drift(10.0));
    h.Timestamp = "-";
    EXPECT_FALSE(h.timestamp_drift(10.0));
    h.Timestamp = 2.5;
    EXPECT_DOUBLE_EQ(*h.timestamp_drift(3.0), 0.5);
    h.Timestamp = nullptr;
    EXPECT_FALSE(h.timestamp_drift());
    h.Timestamp = Value(std::uint64_t{18446744073709551615ULL});
    EXPECT_TRUE(h.timestamp_drift().has_value());
    EXPECT_TRUE(ReverseHello::from_obj(Value::parse(R"({"Role":"control"})")).is_control());
}

}  // namespace
