// Ported from bot/src/perf.rs tests.
#include "koipy/bot/perf.hpp"

#include <gtest/gtest.h>

using namespace koipy::bot;
using namespace koipy::bot::perf;
using std::chrono::milliseconds;
using std::chrono::seconds;

TEST(Perf, DurationUsesCompactUnits) {
    EXPECT_EQ(format_duration(milliseconds(842)), "842ms");
    EXPECT_EQ(format_duration(milliseconds(1234)), "1.23s");
    EXPECT_EQ(format_duration(milliseconds(72340)), "1m 12.34s");
    EXPECT_EQ(format_duration(seconds(3720)), "1h 2m");
}

TEST(Perf, BytesUseBinaryUnits) {
    EXPECT_EQ(format_bytes(512), "512B");
    EXPECT_EQ(format_bytes(1536), "1.5KiB");
    EXPECT_EQ(format_bytes(1887437), "1.8MiB");
    EXPECT_EQ(format_bytes(2ull * 1024 * 1024 * 1024), "2.00GiB");
}

TEST(Perf, OptionalValuesAreStable) {
    EXPECT_EQ(format_optional_duration(std::nullopt), "n/a");
    EXPECT_EQ(format_optional_percent(98.74), "98.7%");
    EXPECT_EQ(format_optional_bytes(std::nullopt), "n/a");
    EXPECT_EQ(format_optional_byte_delta(12), "12B");
    EXPECT_EQ(format_optional_byte_delta(-12), "-12B");
}

TEST(Perf, ReportOmitsMemoryWhenDisabled) {
    const auto report = format_report(RenderSource::Task, {2400, 1280}, 43, 1887437, milliseconds(842),
                                      Duration(milliseconds(831)), 98.7, std::nullopt, std::nullopt, std::nullopt,
                                      std::nullopt);
    EXPECT_EQ(report,
              "image render source=task|size=2400x1280|nodes=43|bytes=1.8MiB|elapsed=842ms|cpu=831ms|cpu_pct=98.7%");
}

TEST(Perf, ReportIncludesMemoryPeakWhenEnabled) {
    const auto report =
        format_report(RenderSource::Task, {2400, 1280}, 43, 1887437, milliseconds(842), Duration(milliseconds(831)),
                      98.7, std::uint64_t{191260262}, std::int64_t{13212058}, std::uint64_t{240543334},
                      std::int64_t{49283072});
    EXPECT_EQ(report,
              "image render source=task|size=2400x1280|nodes=43|bytes=1.8MiB|elapsed=842ms|cpu=831ms|cpu_pct=98.7%"
              "|rss=182.4MiB|rss_delta=12.6MiB|rss_peak=229.4MiB|rss_peak_delta=47.0MiB");
}

TEST(Perf, DisabledMemoryMonitorDoesNotStartSampler) {
    auto timer = RenderTimer::start(RenderSource::Task, false);
    EXPECT_FALSE(timer.memory_monitor_running());
}

// C++ additions.
TEST(Perf, VideoUsesItsOwnLabel) {
    const auto report = format_report(RenderSource::Video, {1, 2}, 3, 4, milliseconds(5), std::nullopt, std::nullopt,
                                      std::nullopt, std::nullopt, std::nullopt, std::nullopt);
    EXPECT_EQ(report, "video render source=video|size=1x2|nodes=3|bytes=4B|elapsed=5ms|cpu=n/a|cpu_pct=n/a");
}

TEST(Perf, EnabledMonitorReportsMemoryOnLinux) {
    auto timer = RenderTimer::start(RenderSource::Demo, true);
    if (!current_rss()) GTEST_SKIP() << "no RSS on this platform";
    EXPECT_TRUE(timer.memory_monitor_running());
    const auto report = timer.report({10, 20}, 1, 100);
    EXPECT_NE(report.find("image render source=demo|size=10x20|nodes=1|bytes=100B|elapsed="), std::string::npos);
    EXPECT_NE(report.find("|rss="), std::string::npos);
    EXPECT_NE(report.find("|rss_peak_delta="), std::string::npos);
    EXPECT_EQ(report.find("n/a|rss"), std::string::npos) << report;
    EXPECT_FALSE(timer.memory_monitor_running());
}

TEST(Perf, ThreadCpuTimeIsMeasured) {
    auto timer = RenderTimer::start(RenderSource::Task, false);
    volatile double sink = 0;
    for (int i = 0; i < 200000; ++i) sink = sink + i * 0.5;
    const auto report = timer.report({1, 1}, 0, 0);
    if (thread_cpu_time()) EXPECT_EQ(report.find("cpu=n/a"), std::string::npos) << report;
}
