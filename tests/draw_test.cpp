// Unit tests for the report renderer's helpers (koi_draw.rs, config.rs).
#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <unistd.h>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <string>

#include "koipy/error.hpp"
#include "koipy/export/draw.hpp"
#include "koipy/export/metrics_draw.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/types/ipcheck.hpp"

namespace ex = koipy::exporter;

namespace {

// Sets TZ for one test and restores UTC afterwards.
struct ScopedTz {
    explicit ScopedTz(const char* tz) {
        ::setenv("TZ", tz, 1);
        ::tzset();
    }
    ~ScopedTz() {
        ::setenv("TZ", "UTC", 1);
        ::tzset();
    }
};

TEST(DrawHelpers, LocalTimeFollowsTimeZone) {
    {
        ScopedTz tz("UTC");
        EXPECT_EQ(ex::chrono_local_format(1765000000.5), "2025-12-06T05:46:40");
        EXPECT_EQ(ex::local_tz_name(), "UTC+00:00");
    }
    {
        // Same as the Rust renderer run in a fresh process with TZ=Asia/Singapore.
        ScopedTz tz("Asia/Singapore");
        EXPECT_EQ(ex::chrono_local_format(1765000000.5), "2025-12-06T13:46:40");
        EXPECT_EQ(ex::local_tz_name(), "UTC+08:00");
    }
    {
        ScopedTz tz("America/St_Johns");
        EXPECT_EQ(ex::local_tz_name().substr(0, 4), "UTC-");
    }
}

TEST(DrawHelpers, BadTimestampsFallBackToEpoch) {
    ScopedTz tz("UTC");
    EXPECT_EQ(ex::chrono_local_format(std::nan("")), "1970-01-01T00:00:00");
    EXPECT_EQ(ex::chrono_local_format(0.0), "1970-01-01T00:00:00");
}

TEST(DrawHelpers, BisectRightPlacesAfterEqualValues) {
    std::vector<double> v{0.0, 1.0, 10.0, 10.0, 50.0};
    EXPECT_EQ(ex::bisect_right(v, -1.0), 0u);
    EXPECT_EQ(ex::bisect_right(v, 0.0), 1u);
    EXPECT_EQ(ex::bisect_right(v, 10.0), 4u);
    EXPECT_EQ(ex::bisect_right(v, 99.0), 5u);
    EXPECT_EQ(ex::bisect_right({}, 1.0), 0u);
}

TEST(DrawHelpers, SafeAtofNeedsADigit) {
    EXPECT_FALSE(ex::safe_atof("N/A").has_value());
    EXPECT_FALSE(ex::safe_atof("").has_value());
    ASSERT_TRUE(ex::safe_atof("0").has_value());
    EXPECT_EQ(*ex::safe_atof("0"), 0.0);
    EXPECT_DOUBLE_EQ(*ex::safe_atof("12.5MB"), 12.5);
}

TEST(DrawHelpers, ProSpeedSamplesReadListsAndScalars) {
    EXPECT_EQ(ex::pro_speed_samples("['1.5', '2', \"N/A\", 3]"), (std::vector<double>{1.5, 2.0, 3.0}));
    EXPECT_EQ(ex::pro_speed_samples("  7.25 "), (std::vector<double>{7.25}));
    EXPECT_TRUE(ex::pro_speed_samples("[]").empty());
}

TEST(DrawHelpers, UnlockStatsGroupsUnlockedAndPending) {
    ex::InfoTable t;
    t.insert("Netflix", {ex::CellValue::make_scalar("解锁(美国)"), ex::CellValue::make_scalar("允许"),
                         ex::CellValue::make_scalar("待解(自制)"), ex::CellValue::make_scalar("失败"),
                         ex::CellValue::make_scalar("Low")});
    t.insert("nested", {ex::CellValue::make_nested({"a"})});
    auto stats = ex::unlock_stats(t);
    ASSERT_EQ(stats.size(), 1u);
    EXPECT_EQ(stats[0].first, "Netflix");
    using P = std::pair<std::string, std::int64_t>;
    EXPECT_EQ(stats[0].second, (std::vector<P>{{"解锁", 3}, {"待解", 1}, {"失败", 1}}));
}

TEST(DrawHelpers, ClockEmojiIsOneOfTwelve) {
    const std::string e = ex::clock_emoji_now();
    EXPECT_NE(std::string("🕛🕐🕑🕒🕓🕔🕕🕖🕗🕘🕙🕚").find(e), std::string::npos);
}

TEST(DrawConfig, UnsafeBackendNeedsAReadySlave) {
    ex::DrawConfig cfg;
    koipy::config::MiaoSpeedSlave s;
    s.tls = false;
    cfg.slavereq.slave = s;
    EXPECT_FALSE(cfg.is_unsafe_backend());
    cfg.slavereq.slave_ready = true;
    EXPECT_TRUE(cfg.is_unsafe_backend());
    cfg.slavereq.slave->tls = true;
    EXPECT_TRUE(cfg.is_unsafe_backend()) << "skipCertVerify defaults to true";
    cfg.slavereq.slave->skipCertVerify = false;
    EXPECT_FALSE(cfg.is_unsafe_backend());
    cfg.slavereq.slaves.push_back(s);
    EXPECT_TRUE(cfg.is_unsafe_backend()) << "any unsafe slave in a cluster counts";
}

TEST(DrawConfig, ExportLangReadsPackKeysWithPrefix) {
    ex::ExportLang lang;
    EXPECT_EQ(lang.Export_NodeName, "节点名称");
    EXPECT_EQ(lang.Export_Mutil_Backend, "集群后端");
}

TEST(KoiDraw, MissingPrimaryKeyIsAnError) {
    ex::DrawConfig cfg;
    ex::InfoTable t;
    t.insert("节点名称", {ex::CellValue::make_scalar("a")});
    auto font = ex::KoiFont::load(std::string(KOIPY_RESOURCES_DIR) + "/alibaba-Regular.otf", cfg.frontsize);
    try {
        ex::KoiDraw d(ex::KoiVariant::Koi, "Missing", t, cfg, ex::ExportLang{}, font);
        FAIL() << "expected an error";
    } catch (const koipy::Error& e) {
        EXPECT_NE(std::string(e.what()).find("Missing"), std::string::npos);
    }
}

}  // namespace

namespace {

koipy::localization::LanguagePack zh_pack() {
    return koipy::localization::LanguagePack::from_yaml_file(std::string(KOIPY_RESOURCES_DIR) +
                                                             "/localization/zh-CN.yml");
}

koipy::types::NetworkMetricResult metrics_sample() {
    koipy::types::NetworkMetrics ok;
    ok.id = "s1";
    ok.name = "本地后端";
    ok.status = std::string(koipy::types::NetworkStatus::ALIVE);
    ok.version = "1.19";
    ok.min_rtt = 10.4;
    ok.avg_rtt = 12.6;
    ok.max_rtt = 15.1;
    ok.url_test = 33.7;
    ok.packet_loss = 0.0;
    koipy::types::NetworkMetrics unprobed;
    unprobed.id = "s2";
    unprobed.name = "反向端";
    unprobed.url_test = 88.0;
    unprobed.mark_unsupported("不支持");
    koipy::types::NetworkMetricResult r;
    r.metrics = {ok, unprobed};
    r.slaves = {koipy::Value{{"id", "s1"}}, koipy::Value{{"id", "s2"}}};
    return r;
}

// Upstream metrics_draw.rs tests.
TEST(MetricsDraw, ColumnsDropIdAndPercentile) {
    auto columns = ex::metric_columns(zh_pack());
    ASSERT_FALSE(columns.empty());
    EXPECT_EQ(columns[0].first, "name");
    for (const auto& [f, l] : columns) {
        EXPECT_NE(f, "id");
        EXPECT_NE(f, "percentile_95_rtt");
        if (f == "avg_rtt") EXPECT_EQ(l, "平均延迟");
        if (f == "timestamp") EXPECT_EQ(l, "timestamp");
    }
}

TEST(MetricsDraw, UnsupportedMarkReplacesNumericColumnsOnly) {
    auto [primary, table] = ex::metric_table(metrics_sample(), zh_pack());
    EXPECT_EQ(primary, "后端名称");
    EXPECT_EQ(table.get("平均延迟")->at(0).display(), "12.6ms");
    EXPECT_EQ(table.get("平均延迟")->at(1).display(), "不支持");
    EXPECT_EQ(table.get("真延迟")->at(1).display(), "88ms");
    EXPECT_EQ(table.get("丢包率")->at(0).display(), "0");
}

TEST(MetricsDraw, RetryOutcomesShowTheResult) {
    auto r = metrics_sample();
    r.metrics[0].retries = 1;
    r.metrics[1].retries = 2;
    r.metrics[1].error = "response_timeout";
    auto [primary, table] = ex::metric_table(r, zh_pack());
    EXPECT_EQ(table.get("复测结果")->at(0).display(), "1 ✅");
    EXPECT_EQ(table.get("复测结果")->at(1).display(), "2 ❌");
}

TEST(MetricsDraw, WarningIconIsCenteredAsOneBitmap) {
    // Upstream runs this with Twemoji installed; here a stand-in bitmap named
    // after U+26A0 plays that part.
    namespace fs = std::filesystem;
    const fs::path res = fs::temp_directory_path() / ("koipy-metrics-warn-" + std::to_string(::getpid()));
    fs::remove_all(res);
    fs::create_directories(res / "emoji/twemoji/assets/72x72");
    fs::copy_file(fs::path(KOIPY_RESOURCES_DIR) / "alibaba-Regular.otf", res / "alibaba-Regular.otf");
    fs::copy_file(fs::path(KOIPY_RESOURCES_DIR) / "image/6.png", res / "emoji/twemoji/assets/72x72/26a0.png");

    auto r = metrics_sample();
    r.metrics[1].status = "⚠️";
    ex::DrawConfig cfg;
    cfg.resources_dir = res;
    auto font = ex::KoiFont::load(res / "alibaba-Regular.otf", cfg.frontsize);
    ex::NetworkMetricsDraw draw(r, cfg, zh_pack(), font);
    EXPECT_FALSE(draw.draw().empty());
    const auto& k = draw.koidraw();
    EXPECT_EQ(k.get_mid(0, 140, "⚠️"), (140 - k.font.size()) / 2);
    fs::remove_all(res);

    // Without the bitmap the text's own width decides.
    cfg.resources_dir = KOIPY_RESOURCES_DIR;
    ex::NetworkMetricsDraw plain(r, cfg, zh_pack(), font);
    EXPECT_EQ(plain.koidraw().get_mid(0, 140, "⚠️"), (140 - plain.koidraw().text_width("⚠️")) / 2);
}

TEST(MetricsDraw, EmptyResultIsRejected) {
    koipy::types::NetworkMetricResult empty;
    ex::DrawConfig cfg;
    auto font = ex::KoiFont::load(std::string(KOIPY_RESOURCES_DIR) + "/alibaba-Regular.otf", 16);
    EXPECT_THROW(ex::NetworkMetricsDraw(empty, cfg, zh_pack(), font), koipy::Error);
}

TEST(MetricsDraw, RustDisplayNeverUsesExponents) {
    EXPECT_EQ(ex::rust_f64_display(1e21), "1000000000000000000000");
    EXPECT_EQ(ex::rust_f64_display(1e-7), "0.0000001");
    EXPECT_EQ(ex::rust_f64_display(-0.0), "-0");
    EXPECT_EQ(ex::rust_f64_display(0.1 + 0.2), "0.30000000000000004");
}

}  // namespace
