// Ports of the unit tests in utils/src/types/{cache,ipcheck,items,subinfo}.rs.

#include <gtest/gtest.h>

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "koipy/localization/pack.hpp"
#include "koipy/resolve.hpp"
#include "koipy/types/cache.hpp"
#include "koipy/types/ipcheck.hpp"
#include "koipy/types/items.hpp"
#include "koipy/types/subinfo.hpp"

namespace {

using namespace koipy::types;
using koipy::config::Script;

// --- LastUpdatedOrderedMap / TimedBoundedCache ---

TEST(LastUpdatedOrderedMap, EvictsOldestAndRefreshesOnReset) {
    LastUpdatedOrderedMap<std::string, int> map(2);
    map.insert("a", 1);
    map.insert("b", 2);
    EXPECT_EQ(map.keys(), (std::vector<std::string>{"a", "b"}));
    map.insert("c", 3);
    EXPECT_EQ(map.keys(), (std::vector<std::string>{"b", "c"}));
    map.insert("b", 20);
    EXPECT_EQ(map.keys(), (std::vector<std::string>{"c", "b"}));
    ASSERT_NE(map.get("b"), nullptr);
    EXPECT_EQ(*map.get("b"), 20);
    map.insert("d", 4);
    EXPECT_EQ(map.keys(), (std::vector<std::string>{"b", "d"}));
}

TEST(LastUpdatedOrderedMap, UnboundedKeepsEverything) {
    auto map = LastUpdatedOrderedMap<int, int>::unbounded();
    for (int i = 0; i < 1000; ++i) map.insert(i, i);
    EXPECT_EQ(map.size(), 1000u);
}

TEST(LastUpdatedOrderedMap, RemoveReturnsValue) {
    LastUpdatedOrderedMap<std::string, std::string> map(4);
    map.insert("k", "v");
    EXPECT_EQ(map.remove("k"), std::optional<std::string>("v"));
    EXPECT_EQ(map.remove("k"), std::nullopt);
}

TEST(LastUpdatedOrderedMap, PopOldestAndClear) {
    LastUpdatedOrderedMap<std::string, int> map(0);
    EXPECT_EQ(map.pop_oldest(), std::nullopt);
    map.insert("x", 1);
    map.insert("y", 2);
    auto oldest = map.pop_oldest();
    ASSERT_TRUE(oldest);
    EXPECT_EQ(oldest->first, "x");
    map.clear();
    EXPECT_TRUE(map.empty());
}

TEST(TimedBoundedCache, TtlExpiryIsStrictlyGreaterThan) {
    ManualClock clock(1000.0);
    TimedBoundedCache<std::string, int> cache(3, 10, clock.clock());
    cache.insert("a", 1);
    ASSERT_NE(cache.get("a"), nullptr);
    clock.set(1010.0);
    ASSERT_NE(cache.get("a"), nullptr) << "恰好等于 ttl 不应过期";
    clock.set(1010.1);
    EXPECT_EQ(cache.get("a"), nullptr) << "超过 ttl 应过期";
    EXPECT_FALSE(cache.contains("a"));
}

TEST(TimedBoundedCache, InsertTriggersCleanupLikePython) {
    ManualClock clock(1000.0);
    TimedBoundedCache<std::string, int> cache(10, 5, clock.clock());
    cache.insert("x", 1);
    clock.set(2000.0);
    cache.insert("y", 2);
    EXPECT_EQ(cache.keys(), (std::vector<std::string>{"y"})) << "写入前应清掉过期的 x";
    clock.set(2006.0);
    EXPECT_EQ(cache.cleanup(), 1u) << "y 在 2006 已过期";
    EXPECT_TRUE(cache.empty());
}

TEST(TimedBoundedCache, CleanupReturnsExpiredCountOnly) {
    ManualClock clock(0.0);
    TimedBoundedCache<std::string, int> cache(10, 5, clock.clock());
    cache.insert("a", 1);
    clock.set(3.0);
    cache.insert("b", 2);
    clock.set(6.0);
    EXPECT_EQ(cache.cleanup(), 1u);
    EXPECT_EQ(cache.keys(), (std::vector<std::string>{"b"}));
    EXPECT_EQ(cache.cleanup(), 0u);
}

TEST(TimedBoundedCache, TtlZeroNeverExpires) {
    ManualClock clock(0.0);
    TimedBoundedCache<std::string, int> cache(2, 0, clock.clock());
    cache.insert("k", 1);
    clock.set(9'999'999.0);
    ASSERT_NE(cache.get("k"), nullptr);
    EXPECT_EQ(*cache.get("k"), 1);
    EXPECT_EQ(cache.cleanup(), 0u);
}

TEST(TimedBoundedCache, PopIgnoresExpiryAndMissingReturnsNone) {
    ManualClock clock(0.0);
    TimedBoundedCache<std::string, int> cache(2, 1, clock.clock());
    cache.insert("e", 5);
    clock.set(9'999'999.0);
    EXPECT_EQ(cache.pop("e"), std::optional<int>(5)) << "pop 对过期项仍返回值";
    EXPECT_EQ(cache.pop("e"), std::nullopt);
    EXPECT_EQ(cache.pop("missing"), std::nullopt);
}

TEST(TimedBoundedCache, CapacityEvictionStillAppliesWithTtl) {
    ManualClock clock(0.0);
    TimedBoundedCache<std::string, int> cache(2, 3600, clock.clock());
    cache.insert("a", 1);
    cache.insert("b", 2);
    cache.insert("c", 3);
    EXPECT_EQ(cache.keys(), (std::vector<std::string>{"b", "c"}));
}

TEST(TimedBoundedCache, ContainsMissingIsFalse) {
    TimedBoundedCache<std::string, int> cache(4, 100);
    EXPECT_FALSE(cache.contains("nope"));
}

// --- CheckSlaveCache ---

TEST(CheckSlaveCache, HealthRecordsAreIndependentAndCountRounds) {
    ManualClock clock(100.0);
    CheckSlaveCache cache(clock.clock());
    NetworkMetrics a;
    a.id = "a";
    a.retries = 2;
    NetworkMetrics b;
    b.id = "b";
    b.url_test = 0.12;
    std::vector<NetworkMetrics> round{a, b};
    cache.record(round, 60);
    cache.record(a, 60);
    EXPECT_EQ(a.consecutive_failures, 2u);
    EXPECT_EQ(cache.snapshot(60).metrics.size(), 2u);
    EXPECT_TRUE(cache.snapshot(0).metrics.empty());
    *cache.recorded_at("b") -= 61.0;
    const auto fresh = cache.snapshot(60);
    ASSERT_EQ(fresh.metrics.size(), 1u);
    EXPECT_EQ(fresh.metrics[0].id, "a");
    for (const char* reason : {"busy", "configuration"}) {
        a.error = reason;
        cache.record(a, 60);
        EXPECT_EQ(a.consecutive_failures, 0u);
    }
    a.error.clear();
    a.url_test = 0.01;
    cache.record(a, 60);
    EXPECT_EQ(a.consecutive_failures, 0u);
    std::vector<NetworkMetrics> none;
    cache.record(none, 0);
    EXPECT_TRUE(cache.empty());
}

TEST(CheckSlaveCache, SkipsMetricsWithoutIdAndClampsTtl) {
    ManualClock clock(0.0);
    CheckSlaveCache cache(clock.clock());
    NetworkMetrics anonymous;
    cache.record(anonymous, 60);
    EXPECT_TRUE(cache.empty());
    NetworkMetrics m;
    m.id = "m";
    cache.record(m, 60);
    clock.set(86'399.0);
    EXPECT_EQ(cache.snapshot(1'000'000).metrics.size(), 1u) << "ttl 上限 86400 秒";
    clock.set(86'400.0);
    EXPECT_TRUE(cache.snapshot(1'000'000).metrics.empty());
    EXPECT_TRUE(cache.snapshot(-5).metrics.empty());
}

// --- TaskSessionRepository ---

struct MockSession {
    std::string id;
    mutable std::mutex mutex;
    std::optional<std::string> target;

    MockSession(std::string task_id, std::optional<std::string> target_key)
        : id(std::move(task_id)), target(std::move(target_key)) {}
    const std::string& task_id() const { return id; }
    std::optional<std::string> target_key() const {
        std::lock_guard lock(mutex);
        return target;
    }
    void set_target_key(std::optional<std::string> key) {
        std::lock_guard lock(mutex);
        target = std::move(key);
    }
};

std::shared_ptr<MockSession> session(const char* task_id, std::optional<std::string> target) {
    return std::make_shared<MockSession>(task_id, std::move(target));
}

using Repo = TaskSessionRepository<MockSession>;

TEST(TaskSessionRepository, KeyBuildersMatchPython) {
    EXPECT_EQ(Repo::chat_key(5, 9), "chat:5:9");
    EXPECT_EQ(Repo::chat_key(-100123, 9), "chat:-100123:9");
    EXPECT_EQ(Repo::inline_key("abc"), "inline:abc");
}

TEST(TaskSessionRepository, RegisterResolveAndUnregisterRoundtrip) {
    Repo repo(256, 1800);
    repo.register_session(session("t1", "k1"));
    EXPECT_TRUE(repo.resolve("t1", std::nullopt));
    EXPECT_TRUE(repo.resolve(std::nullopt, "k1"));
    EXPECT_EQ(repo.session_count(), 1u);
    EXPECT_EQ(repo.target_count(), 1u);
    repo.unregister("t1");
    EXPECT_EQ(repo.session_count(), 0u);
    EXPECT_EQ(repo.target_count(), 0u);
    EXPECT_FALSE(repo.resolve("t1", std::nullopt));
    EXPECT_FALSE(repo.resolve(std::nullopt, "k1"));
    EXPECT_FALSE(repo.resolve("nope", std::nullopt));
}

TEST(TaskSessionRepository, RebindMovesTargetAndDropsStale) {
    Repo repo(256, 1800);
    auto c1 = session("t1", "k1");
    repo.register_session(c1);
    EXPECT_TRUE(repo.rebind("t1", "k1", "k2"));
    EXPECT_EQ(c1->target_key(), std::optional<std::string>("k2"));
    EXPECT_TRUE(repo.resolve(std::nullopt, "k2"));
    EXPECT_FALSE(repo.resolve(std::nullopt, "k1")) << "旧目标应被摘除";
    EXPECT_FALSE(repo.rebind("missing", "k1", "k2"));
}

TEST(TaskSessionRepository, RebindToEmptyClearsTarget) {
    Repo repo(256, 1800);
    auto c1 = session("t1", "k1");
    repo.register_session(c1);
    EXPECT_TRUE(repo.rebind("t1", "k1", ""));
    EXPECT_EQ(c1->target_key(), std::nullopt);
    EXPECT_EQ(repo.target_count(), 0u);
    EXPECT_TRUE(repo.resolve("t1", std::nullopt));
}

TEST(TaskSessionRepository, ReRegisterWithNewTargetReplacesOldTarget) {
    Repo repo(256, 1800);
    repo.register_session(session("t1", "k1"));
    repo.register_session(session("t1", "k3"));
    EXPECT_TRUE(repo.resolve(std::nullopt, "k3"));
    EXPECT_FALSE(repo.resolve(std::nullopt, "k1"));
    EXPECT_EQ(repo.target_count(), 1u);
}

TEST(TaskSessionRepository, ResolveCleansDanglingTarget) {
    ManualClock clock(0.0);
    Repo repo(256, 10, clock.clock());
    repo.register_session(session("t1", "k1"));
    clock.set(11.0);
    EXPECT_FALSE(repo.resolve(std::nullopt, "k1"));
    EXPECT_EQ(repo.target_count(), 0u) << "悬空目标应被清理";
}

TEST(TaskSessionRepository, TtlExpiresSessions) {
    ManualClock clock(0.0);
    Repo repo(256, 10, clock.clock());
    repo.register_session(session("t1", "k1"));
    EXPECT_TRUE(repo.resolve("t1", std::nullopt));
    clock.set(11.0);
    EXPECT_FALSE(repo.resolve("t1", std::nullopt));
}

TEST(TaskSessionRepository, TrackGuardUnregistersOnDrop) {
    Repo repo(256, 1800);
    {
        auto guard = repo.track(session("t1", "k1"));
        EXPECT_EQ(repo.session_count(), 1u);
        EXPECT_EQ(guard.task_id(), "t1");
    }
    EXPECT_EQ(repo.session_count(), 0u);
    EXPECT_EQ(repo.target_count(), 0u);
}

// --- ipcheck ---

TEST(NetworkMetrics, NaDefaults) {
    const auto m = NetworkMetrics::na();
    EXPECT_EQ(m.status, NetworkStatus::DEAD);
    EXPECT_EQ(m.min_rtt, -1.0);
    EXPECT_EQ(m.url_test, -1.0);
    EXPECT_EQ(m.successful_samples, 0);
    EXPECT_FALSE(m.is_present());
    EXPECT_EQ(m, NetworkMetrics{});
}

TEST(NetworkMetrics, PresenceRequiresTimestampAndName) {
    auto m = NetworkMetrics::na();
    m.name = "x";
    EXPECT_FALSE(m.is_present());
    m.timestamp = "2026-10-08T00:00:00";
    EXPECT_TRUE(m.is_present());
}

TEST(NetworkMetrics, FormatMsAndUnsupported) {
    EXPECT_EQ(NetworkMetrics::format_ms(std::numeric_limits<double>::infinity()), "N/A");
    EXPECT_EQ(NetworkMetrics::format_ms(-0.5), "N/A");
    EXPECT_EQ(NetworkMetrics::format_ms(0.0), "0ms");
    EXPECT_EQ(NetworkMetrics::format_ms(0.001), "<0.01ms");
    EXPECT_EQ(NetworkMetrics::format_ms(12.5), "12.5ms");
    auto m = NetworkMetrics::na();
    m.mark_unsupported("udp").mark_unsupported("tcp");
    EXPECT_EQ(m.unsupported, std::optional<std::string>("tcp"));
}

TEST(NetworkMetricResult, TruthyNeedsMetricsAndSlaves) {
    NetworkMetricResult r;
    EXPECT_FALSE(r.is_truthy());
    r.metrics.push_back(NetworkMetrics::na());
    EXPECT_FALSE(r.is_truthy());
    r.slaves.push_back(koipy::Value::object());
    EXPECT_TRUE(r.is_truthy());
}

// --- items ---

TEST(Items, RegistryRanksMatchPython) {
    EXPECT_EQ(ItemType::from_name("TEST_PING_RTT").script->rank, -100);
    EXPECT_EQ(ItemType::from_name("TEST_PING_CONN").script->rank, -99);
    EXPECT_EQ(ItemType::from_name("UDP_TYPE").script->rank, 100);
    EXPECT_EQ(ItemType::from_name("TEST_PING_PACKET_LOSS").script->rank, 0);
}

TEST(Items, GeoipNotInRegistry) {
    EXPECT_FALSE(builtin_script_for("GEOIP_INBOUND"));
    EXPECT_FALSE(builtin_script_for("GEOIP_OUTBOUND"));
}

Script make_script(std::string_view type, std::string name, std::int64_t rank, std::string content = "") {
    Script s;
    s.type = std::string(type);
    s.name = std::move(name);
    s.rank = rank;
    s.content = std::move(content);
    return s;
}

TEST(Items, UnknownGofuncFallsBackToTestScriptName) {
    const auto item = ItemType::from_script(make_script(koipy::config::SCRIPT_TYPE_GOFUNC, "NOT_A_BUILTIN", 5));
    EXPECT_EQ(item.name, "TEST_SCRIPT") << "未知 gofunc 名不回改 name（原版行为）";
    EXPECT_EQ(item.script->name, "NOT_A_BUILTIN");
}

TEST(Items, KnownGofuncTakesScriptName) {
    const auto item = ItemType::from_script(make_script(koipy::config::SCRIPT_TYPE_GOFUNC, "SPEED_AVERAGE", -97));
    EXPECT_EQ(item.name, "SPEED_AVERAGE");
}

TEST(Items, GeoipGofuncForcesBuiltinContent) {
    const auto item = ItemType::from_script(
        make_script(koipy::config::SCRIPT_TYPE_GOFUNC, "GEOIP_INBOUND", 1, "should be replaced"));
    EXPECT_EQ(item.name, "GEOIP_INBOUND");
    EXPECT_EQ(item.script->content, default_geo_script());
}

TEST(Items, PresetsMatchPythonCatalog) {
    const auto all = BuiltinItemPresetCatalog::items("all");
    const std::vector<std::string_view> expected{"TEST_PING_RTT", "TEST_PING_CONN",   "TEST_PING_SD_RTT",
                                                 "TEST_PING_MAX_RTT", "SPEED_AVERAGE", "SPEED_MAX",
                                                 "SPEED_PER_SECOND",  "UDP_TYPE"};
    EXPECT_EQ(std::vector<std::string_view>(all.begin(), all.end()), expected);
    EXPECT_TRUE(BuiltinItemPresetCatalog::items("nope").empty());
    const auto analyze = BuiltinItemPresetCatalog::command_names("analyze");
    EXPECT_EQ(std::vector<std::string_view>(analyze.begin(), analyze.end()),
              (std::vector<std::string_view>{"GEOIP_INBOUND", "GEOIP_OUTBOUND"}));
}

TEST(Items, MergeItemsSortByRank) {
    std::vector<ItemType> items{ItemType::from_name("UDP_TYPE"), ItemType::from_name("TEST_PING_RTT")};
    sort_items_by_rank(items);
    EXPECT_EQ(items[0].name, "TEST_PING_RTT");
}

TEST(Items, BundledGeoipScriptDecodes) {
    const auto script = koipy::resolve_geoip_script(KOIPY_RESOURCES_DIR "/scripts/geo/geoip.js");
    EXPECT_FALSE(script.empty());
    EXPECT_EQ(koipy::resolve_geoip_script("/nonexistent/geoip.js"), "");
}

// --- subinfo ---

TEST(SubInfo, FromObjAccumulatesUsedAndRemain) {
    const auto info = SubInfo::from_obj(
        koipy::Value{{"upload", 10.0}, {"download", 20.0}, {"total", 1000.0}, {"expire", 1700000000.0}});
    EXPECT_EQ(info.upload, 10.0);
    EXPECT_EQ(info.used, 30.0);
    EXPECT_EQ(info.remain, 970.0);
    EXPECT_EQ(info.site, std::nullopt);
    EXPECT_EQ(info.update_interval, std::nullopt);
}

TEST(SubInfo, FromObjIgnoresUnknownAndMissing) {
    const auto info = SubInfo::from_obj(koipy::Value{{"upload", 5.0}, {"unknown_key", 1.0}});
    EXPECT_EQ(info.upload, 5.0);
    EXPECT_EQ(info.used, 5.0);
    EXPECT_EQ(info.remain, 0.0);
}

TEST(SubInfo, FromObjTakesSiteAndInterval) {
    const auto info = SubInfo::from_obj(koipy::Value{{"site", "https://a.com"}, {"update_interval", 24}});
    EXPECT_EQ(info.site, std::optional<std::string>("https://a.com"));
    EXPECT_EQ(info.update_interval, std::optional<std::int64_t>(24));
}

TEST(SubInfo, ExpiredSemantics) {
    SubInfo info;
    EXPECT_FALSE(info.expired_at(1000.0));
    info.expire = -1.0;
    EXPECT_FALSE(info.expired_at(1000.0));
    info.expire = 999.0;
    EXPECT_TRUE(info.expired_at(1000.0));
    info.expire = 1001.0;
    EXPECT_FALSE(info.expired_at(1000.0));
}

TEST(SubInfo, GetUintUnits) {
    EXPECT_EQ(SubInfo::get_uint(0.0), std::make_pair(std::string("B"), 0.0));
    EXPECT_EQ(SubInfo::get_uint(1023.0), std::make_pair(std::string("B"), 1023.0));
    EXPECT_EQ(SubInfo::get_uint(1024.0), std::make_pair(std::string("KiB"), 1.0));
    EXPECT_EQ(SubInfo::get_uint(1536.0), std::make_pair(std::string("KiB"), 1.5));
    EXPECT_EQ(SubInfo::get_uint(1073741824.0), std::make_pair(std::string("GiB"), 1.0));
}

TEST(SubInfo, DiffSplitsDaysHoursMinutes) {
    SubInfo info;
    info.expire = 24.0 * 60.0 * 60.0 + 2.0 * 60.0 * 60.0 + 30.0 * 60.0;
    EXPECT_EQ(info.diff_at(0.0), std::make_tuple(1.0, 2.0, 30.0));
}

TEST(SubInfo, DayDiffSeries) {
    EXPECT_EQ(SubInfo{}.day_diff(), std::nullopt);
    EXPECT_EQ(SubInfo{}.hour_diff(), std::nullopt);
    EXPECT_EQ(SubInfo{}.minute_diff(), std::nullopt);
    SubInfo info;
    info.expire = 4.0e12;
    EXPECT_GT(*info.day_diff(), 1000);
}

TEST(SubInfo, ExpireStateAndExpstr) {
    SubInfo info;
    EXPECT_EQ(info.expire_state().kind, ExpireState::Kind::Permanent);
    EXPECT_EQ(info.expstr(), "长期有效");
    info.expire = 1.0;
    EXPECT_EQ(info.expire_state().kind, ExpireState::Kind::Expired);
    EXPECT_EQ(info.expstr(), "已过期");
    info.expire = unix_now() + 86400.0 * 400;
    EXPECT_EQ(info.expire_state().kind, ExpireState::Kind::Until);
    const auto text = info.expstr();
    EXPECT_EQ(text.size(), 19u) << text;
    EXPECT_EQ(text[4], '-');
}

TEST(SubInfo, PrettyStrCountsDownToExpiry) {
    SubInfo info;
    info.expire = unix_now() + 2 * 86400.0 + 3 * 3600.0 + 600.0;
    const auto text = info.pretty_str(koipy::localization::LanguagePack{});
    EXPECT_NE(text.find("剩余(2天3小时9分钟)"), std::string::npos) << text;
}

}  // namespace
