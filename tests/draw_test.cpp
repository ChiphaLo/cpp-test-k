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
#include "koipy/export/anime.hpp"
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

    // Without the bitmap the status is drawn natively in the same square (upstream 5db69cc).
    cfg.resources_dir = KOIPY_RESOURCES_DIR;
    ex::NetworkMetricsDraw plain(r, cfg, zh_pack(), font);
    EXPECT_EQ(plain.koidraw().get_mid(0, 140, "⚠️"), (140 - plain.koidraw().font.size()) / 2);
    const auto png = plain.draw();
    const auto img = ex::decode_png(png);
    ASSERT_TRUE(img);
    bool native = false;
    for (std::uint32_t y = 0; y < img->height && !native; ++y)
        for (std::uint32_t x = 0; x < img->width && !native; ++x) {
            const auto* p = img->at(x, y);
            native = p[0] == 244 && p[1] == 174 && p[2] == 35;
        }
    EXPECT_TRUE(native) << "the warning marker renders without emoji assets";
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

namespace {

ex::KoiDraw anime_sample(const std::filesystem::path& res) {
    ex::DrawConfig cfg;
    cfg.resources_dir = res;
    cfg.slavereq.task_site = "**订阅/A";
    ex::InfoTable t;
    t.insert("节点名称", {ex::CellValue::make_scalar("a"), ex::CellValue::make_scalar("b")});
    t.insert("平均速度", {ex::CellValue::make_scalar("1MB"), ex::CellValue::make_scalar("2MB")});
    t.insert("每秒速度", {ex::CellValue::make_nested({"1MB", "2MB"}), ex::CellValue::make_nested({"3MB"})});
    auto font = ex::KoiFont::load(res / "alibaba-Regular.otf", cfg.frontsize);
    return ex::KoiDraw(ex::KoiVariant::Koi, "节点名称", t, cfg, ex::ExportLang{}, font);
}

bool on_path(const char* program) {
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::string p(path);
    std::size_t start = 0;
    while (start <= p.size()) {
        std::size_t end = p.find(':', start);
        if (end == std::string::npos) end = p.size();
        if (::access((p.substr(start, end - start) + "/" + program).c_str(), X_OK) == 0) return true;
        start = end + 1;
    }
    return false;
}

// Upstream anime.rs test.
TEST(Anime, FfmpegArgsMatchPythonPipeline) {
    std::vector<std::string> want{"-f",      "rawvideo", "-pix_fmt", "rgb24",  "-s",      "1920x1080",
                                  "-r",      "30",       "-i",       "pipe:",  "-c:v",    "libx264",
                                  "-preset", "veryfast", "-crf",     "23",     "-pix_fmt", "yuv420p",
                                  "-y",      "-y",       "-vf",      "scale=trunc(iw/2)*2:trunc(ih/2)*2",
                                  "out.mp4"};
    EXPECT_EQ(ex::build_ffmpeg_args(1920, 1080, 30, "out.mp4"), want);
}

TEST(Anime, FramesAreRgb24) {
    ex::KoiAnimeDraw anime(anime_sample(KOIPY_RESOURCES_DIR));
    auto [w, h, rgb] = anime.render_frame_bytes(0);
    EXPECT_EQ(rgb.size(), std::size_t(w) * h * 3);
    auto first = ex::first_frame_rgba(anime.inner());
    EXPECT_EQ(first.width, w);
    EXPECT_EQ(first.height, h);
}

TEST(Anime, MissingFfmpegIsReported) {
    ex::KoiAnimeDraw anime(anime_sample(KOIPY_RESOURCES_DIR));
    try {
        anime.draw_video_blocking(std::filesystem::temp_directory_path(), 2, 30, "/nonexistent/koipy-ffmpeg");
        FAIL() << "expected an error";
    } catch (const koipy::Error& e) {
        EXPECT_NE(std::string(e.what()).find("系统找不到 FFmpeg 程序"), std::string::npos) << e.what();
    }
}

TEST(Anime, EncoderThatStopsReadingIsAnErrorNotACrash) {
    if (!on_path("true")) GTEST_SKIP() << "no true on PATH";
    ex::KoiAnimeDraw anime(anime_sample(KOIPY_RESOURCES_DIR));
    try {
        anime.draw_video_blocking(std::filesystem::temp_directory_path(), 3, 30, "true");
        FAIL() << "expected an error";
    } catch (const koipy::Error& e) {
        EXPECT_NE(std::string(e.what()).find("写入 ffmpeg 帧数据失败: Broken pipe (os error 32)"), std::string::npos)
            << e.what();
    }
}

TEST(Anime, EncodesAnMp4WithFfmpeg) {
    if (!on_path("ffmpeg")) GTEST_SKIP() << "ffmpeg is not installed";
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("koipy-anime-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    ex::KoiAnimeDraw anime(anime_sample(KOIPY_RESOURCES_DIR));
    auto [path, size] = anime.draw_video_blocking(dir, 6, 30);
    EXPECT_EQ(path.parent_path(), dir);
    const std::string name = path.filename().string();
    EXPECT_EQ(name.substr(name.size() - 4), ".mp4");
    EXPECT_NE(name.find("-订阅-A.mp4"), std::string::npos) << name;
    auto [w, h, rgb] = anime.render_frame_bytes(0);
    EXPECT_EQ(size, std::make_pair(w, h));
    ASSERT_TRUE(fs::exists(path));
    EXPECT_GT(fs::file_size(path), 0u);
    fs::remove_all(dir);
}

}  // namespace

// ---------------------------------------------------------------------------
// Text and emoji centered by measured bounds (upstream 23e360a)
// ---------------------------------------------------------------------------

namespace {

namespace fs = std::filesystem;

ex::InfoTable single_node(const std::string& text) {
    ex::InfoTable t;
    t.insert("节点名称", {ex::CellValue::make_scalar(text)});
    return t;
}

// Resources with the report font and a stand-in turtle sprite whose top half
// is transparent padding, like the Twemoji turtle.
fs::path centering_resources() {
    const fs::path res = fs::temp_directory_path() / ("koipy-centering-" + std::to_string(::getpid()));
    fs::remove_all(res);
    fs::create_directories(res / "emoji/twemoji/assets/72x72");
    fs::copy_file(fs::path(KOIPY_RESOURCES_DIR) / "alibaba-Regular.otf", res / "alibaba-Regular.otf");
    ex::RgbaImage sprite(72, 72);
    for (std::uint32_t y = 30; y < 66; ++y)
        for (std::uint32_t x = 6; x < 66; ++x) {
            auto* p = sprite.at(x, y);
            p[0] = 30, p[1] = 90, p[2] = 40, p[3] = 255;
        }
    const auto png = ex::encode_png(sprite);
    std::FILE* f = std::fopen((res / "emoji/twemoji/assets/72x72/1f422.png").c_str(), "wb");
    std::fwrite(png.data(), 1, png.size(), f);
    std::fclose(f);
    return res;
}

ex::DrawConfig centering_cfg(const fs::path& res) {
    ex::DrawConfig cfg;
    cfg.image.emoji.enable = true;
    cfg.resources_dir = res;
    cfg.clock_emoji_override = "🕐";
    cfg.tz_override = "TZMASK";
    cfg.slavereq.task_name = "差分任务";
    cfg.slavereq.task_site = "example.com";
    return cfg;
}

std::pair<std::int64_t, std::int64_t> ink_bounds(const ex::Canvas& img, std::int64_t left, std::int64_t right,
                                                 std::int64_t top, std::int64_t height) {
    std::int64_t first = -1, last = -1;
    for (std::int64_t dy = 0; dy < height; ++dy) {
        for (std::int64_t x = left; x < right; ++x) {
            if (img.get_pixel(std::uint32_t(x), std::uint32_t(top + dy))[0] < 210) {
                if (first < 0) first = dy;
                last = dy;
                break;
            }
        }
    }
    return {first, last + 1};
}

void expect_centered(std::pair<std::int64_t, std::int64_t> ink, std::int64_t height) {
    EXPECT_GE(ink.first, 0);
    EXPECT_LE(std::abs(ink.first + ink.second - height), 3) << "ink " << ink.first << ".." << ink.second
                                                             << " within " << height;
}

TEST(TextCentering, TextAndEmojiCenterAndShiftIndependently) {
    const fs::path res = centering_resources();
    auto font = ex::KoiFont::load(res / "alibaba-Regular.otf", 38);
    auto render = [&](std::int64_t height, std::int32_t font_offset, std::int32_t emoji_offset) {
        auto cfg = centering_cfg(res);
        cfg.linespace = height;
        cfg.image.fontOffsetY = font_offset;
        cfg.image.emojiOffsetY = emoji_offset;
        ex::KoiDraw draw(ex::KoiVariant::Koi, "节点名称", single_node("Hg中 🐢"), cfg, ex::ExportLang{}, font);
        const ex::Canvas img = draw.render();
        EXPECT_EQ(draw.cfg.linespace, height);
        const std::int64_t left = draw.width_list[0] + 10;
        const std::int64_t split = left + font.text_width("Hg中 ");
        return std::make_pair(ink_bounds(img, left, split, 2 * height, height),
                              ink_bounds(img, split, split + font.size(), 2 * height, height));
    };
    for (std::int64_t height : {65, 90}) {
        auto [text, emoji] = render(height, 0, 0);
        expect_centered(text, height);
        expect_centered(emoji, height);
        auto shifted_text = render(height, 5, 0);
        EXPECT_EQ(shifted_text.first, std::make_pair(text.first + 5, text.second + 5));
        EXPECT_EQ(shifted_text.second, emoji);
        auto shifted_emoji = render(height, 0, -4);
        EXPECT_EQ(shifted_emoji.first, text);
        EXPECT_EQ(shifted_emoji.second, std::make_pair(emoji.first - 4, emoji.second - 4));
    }
    fs::remove_all(res);
}

TEST(TextCentering, MultilineCellsAndBackendNamesExpandRows) {
    auto font = ex::KoiFont::load(fs::path(KOIPY_RESOURCES_DIR) / "alibaba-Regular.otf", 38);
    const std::string text = "Hg中 ✅\nHg中 ✅";
    auto cfg = centering_cfg(KOIPY_RESOURCES_DIR);
    ex::KoiDraw draw(ex::KoiVariant::Koi, "节点名称", single_node(text), cfg, ex::ExportLang{}, font);
    const ex::Canvas img = draw.render();
    const std::int64_t height = draw.cfg.linespace;
    EXPECT_GT(height, 65);
    std::int64_t left = draw.width_list[0] + 10;
    auto bounds = ink_bounds(img, left, left + 100, 2 * height, height);
    expect_centered(bounds, height);
    EXPECT_GE(bounds.first, 2);
    EXPECT_LE(bounds.second, height - 2);
    EXPECT_GT(bounds.second - bounds.first, 65);

    ex::ProDraw pro(ex::ProVariant::KoiPro, "节点名称", single_node("Hg中"), cfg, ex::ExportLang{}, font,
                    {text, "B"});
    EXPECT_EQ(pro.inner.cfg.linespace, height);
    left = pro.inner.width_list[0] + 10;
    expect_centered(ink_bounds(pro.render(), left, left + 100, 2 * height, 2 * height), 2 * height);
}

TEST(TextCentering, TopologyRemovesTwoMeasuredInboundFooterRows) {
    auto font = ex::KoiFont::load(fs::path(KOIPY_RESOURCES_DIR) / "alibaba-Regular.otf", 38);
    auto cfg = centering_cfg(KOIPY_RESOURCES_DIR);
    ex::ExportLang lang;
    ex::InfoTable inbound;
    inbound.insert("地区", {ex::CellValue::make_scalar("香港\n香港\n香港")});
    ex::InfoTable outbound;
    outbound.insert("入口", {ex::CellValue::make_scalar("1")});
    auto composed = ex::TopoDraw::render(cfg, lang, font, inbound, outbound);
    ex::KoiDraw draw(ex::KoiVariant::TopoInbound, "地区", inbound, cfg, lang, font);
    EXPECT_GT(draw.cfg.linespace, cfg.linespace);
    EXPECT_EQ(std::int64_t(composed.canvas.height()), 3 * draw.cfg.linespace + 5 * cfg.linespace);
}

}  // namespace
