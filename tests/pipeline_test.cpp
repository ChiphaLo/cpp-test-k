// Unit tests ported from the upstream #[test] functions in
// miaospeed/results.rs (recovery_tests) and backend/merge.rs.

#include <gtest/gtest.h>

#include <optional>

#include "koipy/bot/geo.hpp"
#include "koipy/bot/merge.hpp"
#include "koipy/bot/results.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/value.hpp"

using namespace koipy;
using namespace koipy::bot;
namespace ms = koipy::miaospeed;

namespace {

ms::SlaveResponse report(const std::string& name, const std::string& grouping, std::optional<int> ping) {
    Value matrices = Value::array();
    if (ping) {
        matrices.push_back(Value{{"Type", "TEST_PING_CONN"},
                                 {"Payload", to_json_string(Value{{"Value", *ping}}, false)}});
    }
    return ms::SlaveResponse::from_obj(Value{
        {"Progress",
         {{"Index", 0},
          {"Record", {{"Grouping", grouping}, {"ProxyInfo", {{"Name", name}, {"Type", "ss"}}}, {"Matrices", matrices}}}}}});
}

ResultKeys builtin_keys() { return ResultKeys::from_pack(builtin_language()); }

}  // namespace

TEST(ResultRecovery, VerifiesNodeIdentityAndRestoresSubscriptionOrder) {
    const auto request = ms::SlaveRequest::from_obj(
        Value{{"Nodes", Value::array({Value{{"Name", "0"}}, Value{{"Name", "1"}}, Value{{"Name", "2"}}})}});
    const std::vector<Value> nodes{Value{{"name", "same"}}, Value{{"name", "other"}}, Value{{"name", "same"}}};
    ResultAccumulator acc(request, nodes);
    acc.convert_progress(report("unknown", "0", 99));
    acc.convert_progress(report("same", "", 99));
    acc.convert_progress(report("same", "2", 30));
    acc.convert_progress(report("same", "2", 99));
    acc.convert_progress(report("other", "", 20));
    EXPECT_EQ(acc.completed_nodes(), 2U);
    EXPECT_FALSE(acc.try_recover_progress());
    acc.convert_progress(report("same", "0", 10));
    EXPECT_TRUE(acc.try_recover_progress());
    const Value data = acc.take_final_result();
    const auto keys = builtin_keys();
    EXPECT_EQ(data.at(keys.node_name), Value::array({"same", "other", "same"}));
    // Same rule as ResultAccumulator::http_delay_key: the default ping address is https.
    const std::string& ping = request.Configs.PingAddress;
    ASSERT_FALSE(ping.empty());
    const std::string& delay_key = ping.rfind("https://", 0) == 0 ? keys.https_delay : keys.http_delay;
    EXPECT_EQ(data.at(delay_key), Value::array({10, 20, 30}));
}

TEST(ResultRecovery, RejectsIncompleteColumnsAndGeoTasks) {
    const std::vector<Value> nodes{Value{{"name", "a"}}, Value{{"name", "b"}}};
    const auto request = ms::SlaveRequest::from_obj(Value(nullptr));
    {
        ResultAccumulator acc(request, nodes);
        acc.convert_progress(report("a", "", 10));
        acc.convert_progress(report("b", "", std::nullopt));
        EXPECT_FALSE(acc.try_recover_progress());
    }
    {
        ResultAccumulator acc(request, {nodes[0]});
        acc.set_geo(SlaveRuntimeOption{});
        acc.convert_progress(report("a", "", 10));
        EXPECT_FALSE(acc.try_recover_progress());
    }
}

namespace {

TaskResult make_result(const std::vector<std::string>& names, const std::vector<std::string>& types,
                       const std::vector<std::int64_t>& delay) {
    TaskResult r;
    r.data["节点名称"] = names;
    r.data["类型"] = types;
    r.data["HTTP延迟"] = delay;
    return r;
}

}  // namespace

TEST(BackendMerge, PreservesReferenceOrderAndAlignsRows) {
    const BackendResultMerger merger{builtin_keys()};
    const auto a = make_result({"n1", "n2"}, {"ss", "vmess"}, {100, 200});
    const auto b = make_result({"n2", "n1"}, {"vmess", "ss"}, {300, 400});
    const std::vector<Value> reference{Value{{"name", "n1"}, {"type", "ss"}}, Value{{"name", "n2"}, {"type", "vmess"}}};
    const auto merged = merger.merge({a, b}, {"A", "B"}, &reference);
    EXPECT_EQ(merged.data.at("节点名称").size(), 2U);
    const auto& delay = merged.data.at("HTTP延迟");
    EXPECT_EQ(delay.at(0), Value::array({100, 400}));
    EXPECT_EQ(delay.at(1), Value::array({200, 300}));
    EXPECT_EQ(merged.data.at("类型"), Value::array({"Shadowsocks", "Vmess"}));
    EXPECT_EQ(merged.data.at("version"), "Multi-Client");
}

TEST(BackendMerge, ErrorOnlyResultsCollectErrors) {
    const BackendResultMerger merger{builtin_keys()};
    const auto merged =
        merger.merge({TaskResult::error_result("后端 A 失败"), TaskResult::error_result("后端 B 失败")}, {"A", "B"},
                     nullptr);
    EXPECT_EQ(merged.data.at("error"), "后端 A 失败\n后端 B 失败");
    EXPECT_EQ(merged.data.at("_slave_names").size(), 2U);
}

TEST(BackendMerge, ScalarTrafficSums) {
    const BackendResultMerger merger{builtin_keys()};
    auto a = make_result({"n1"}, {"ss"}, {1});
    a.data["消耗流量"] = 10.5;
    a.data["version"] = "1.0";
    auto b = make_result({"n1"}, {"ss"}, {2});
    b.data["消耗流量"] = "31.5";
    b.data["version"] = "2.0";
    const auto merged = merger.merge({a, b}, {"A", "B"}, nullptr);
    EXPECT_EQ(merged.data.at("消耗流量"), Value(42));
    EXPECT_TRUE(merged.data.at("消耗流量").is_number_integer());
    EXPECT_EQ(merged.data.at("_backend_versions").size(), 2U);
}

TEST(BackendMerge, NormalizeProxyTypeMatchesPython) {
    EXPECT_EQ(geo::normalize_proxy_type("ss"), "Shadowsocks");
    EXPECT_EQ(geo::normalize_proxy_type("shadowsocksr"), "ShadowsocksR");
    EXPECT_EQ(geo::normalize_proxy_type("tuic"), "TUIC");
    EXPECT_EQ(geo::normalize_proxy_type("vless"), "VLESS");
    EXPECT_EQ(geo::normalize_proxy_type("http"), "HTTP");
    EXPECT_EQ(geo::normalize_proxy_type("socks5"), "SOCKS5");
    EXPECT_EQ(geo::normalize_proxy_type("anytls"), "AnyTLS");
    EXPECT_EQ(geo::normalize_proxy_type("vmess"), "Vmess");
    EXPECT_EQ(geo::normalize_proxy_type(Value(nullptr)), "");
}
