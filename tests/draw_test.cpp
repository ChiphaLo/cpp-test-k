// Unit tests for the report renderer's helpers (koi_draw.rs, config.rs).
#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <string>

#include "koipy/error.hpp"
#include "koipy/export/draw.hpp"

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
