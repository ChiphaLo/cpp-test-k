// Ports of the unit tests in upstream utils/src/logo/*.rs. Pixel-exact
// comparisons against the Rust renderer live in tests/golden/export_logo.json.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <unistd.h>

#include "koipy/error.hpp"
#include "koipy/export/logo.hpp"

namespace lg = koipy::exporter::logo;
namespace rs = koipy::exporter::logo::raster;
using koipy::exporter::Rgba;
using koipy::exporter::RgbaImage;
namespace fs = std::filesystem;

namespace {

Rgba px(const RgbaImage& img, std::uint32_t x, std::uint32_t y) {
    const auto* p = img.at(x, y);
    return {p[0], p[1], p[2], p[3]};
}

const Rgba kClear{0, 0, 0, 0};

}  // namespace

TEST(LogoRaster, PolygonFillsInterior) {
    RgbaImage img{10, 10};
    rs::polygon(img, {{2.0f, 2.0f}, {8.0f, 2.0f}, {8.0f, 8.0f}, {2.0f, 8.0f}}, {255, 0, 0, 255});
    EXPECT_EQ(px(img, 5, 5), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(px(img, 1, 5), kClear);
    EXPECT_EQ(px(img, 5, 1), kClear);
}

TEST(LogoRaster, MirrorFlips) {
    RgbaImage img{2, 1};
    img.put(0, 0, {255, 0, 0, 255});
    const auto m = rs::mirror(img);
    EXPECT_EQ(px(m, 1, 0), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(px(m, 0, 0), kClear);
}

TEST(LogoRaster, MaxFilterDilatesAlpha) {
    RgbaImage img{5, 5};
    img.put(2, 2, {0, 0, 0, 255});
    const auto d = rs::max_filter_alpha(img, 3);
    EXPECT_EQ(px(d, 1, 1)[3], 255);
    EXPECT_EQ(px(d, 0, 0)[3], 0);
}

TEST(LogoRaster, GradientInterpolates) {
    const auto g = rs::vertical_gradient(2, 10, {0, 0, 0, 255}, {100, 0, 0, 255});
    const int mid = px(g, 0, 5)[0];
    EXPECT_GE(mid, 45);
    EXPECT_LE(mid, 55);
}

TEST(LogoRaster, EllipseFillsDisc) {
    RgbaImage img{20, 20};
    rs::ellipse(img, 5.0, 5.0, 15.0, 15.0, {255, 0, 0, 255});
    EXPECT_EQ(px(img, 10, 10), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(px(img, 6, 10), (Rgba{255, 0, 0, 255}));
    EXPECT_EQ(px(img, 5, 5), kClear);
    EXPECT_EQ(px(img, 0, 0), kClear);
}

TEST(LogoRaster, LineStrokesSegment) {
    RgbaImage img{20, 20};
    rs::line(img, {{2.0, 10.0}, {18.0, 10.0}}, 4.0, {0, 255, 0, 255});
    EXPECT_EQ(px(img, 10, 10), (Rgba{0, 255, 0, 255}));
    EXPECT_EQ(px(img, 10, 8), (Rgba{0, 255, 0, 255}));
    EXPECT_EQ(px(img, 10, 12), kClear);
}

TEST(LogoRaster, RoundedRectangleRoundsCorners) {
    RgbaImage img{20, 20};
    rs::rounded_rectangle(img, 0, 0, 19, 19, 6, Rgba{0, 0, 255, 255}, std::nullopt, 0);
    EXPECT_EQ(px(img, 0, 0)[3], 0);
    EXPECT_EQ(px(img, 19, 19)[3], 0);
    EXPECT_EQ(px(img, 10, 0), (Rgba{0, 0, 255, 255}));
    EXPECT_EQ(px(img, 10, 10), (Rgba{0, 0, 255, 255}));
}

TEST(LogoRaster, LoadPngMissingFileThrows) {
    EXPECT_THROW(rs::load_png("/nonexistent/koipy/logo.png"), koipy::Error);
}

TEST(LogoContrast, LightDarkPicking) {
    EXPECT_TRUE(lg::is_light_color("#FFFFFF"));
    EXPECT_FALSE(lg::is_light_color("#000000"));
    EXPECT_EQ(lg::pick_contrast_color("#FFFFFF", "#FFFFFF", "#000000"), "#000000");
    EXPECT_EQ(lg::pick_contrast_color_safe(std::nullopt, "#123456", "#FFFFFF", "#000000"), "#123456");
    EXPECT_EQ(lg::pick_contrast_color_safe(std::string_view(""), "#abcdef", "#FFFFFF", "#000000"), "#abcdef");
    EXPECT_EQ(lg::pick_contrast_color_safe(std::string_view("not-a-color"), "#abc", "#FFFFFF", "#000000"), "#abc");
    EXPECT_THROW(lg::is_light_color("not-a-color"), koipy::Error);
}

TEST(LogoContrast, OutlineKeepsSizeAndAddsRing) {
    RgbaImage img{20, 20};
    rs::fill_rect(img, 5, 5, 15, 15, {0, 0, 0, 255});
    const auto outlined = lg::add_contrast_outline(img, "#FFFFFF");
    EXPECT_EQ(outlined.width, 20u);
    EXPECT_EQ(outlined.height, 20u);
    EXPECT_GT(px(outlined, 4, 10)[3], 0);
    EXPECT_EQ(px(outlined, 10, 10), (Rgba{0, 0, 0, 255}));
}

TEST(LogoGeometry, ArcAndQuadPointCounts) {
    EXPECT_EQ(lg::arc_points(0.0, 0.0, 1.0, 180.0, 0.0, 120).size(), 121u);
    EXPECT_EQ(lg::quad_points({0.0, 0.0}, {1.0, 1.0}, {2.0, 0.0}, 60).size(), 61u);
    const auto a = lg::arc_points(256.0, 296.0, 60.0, 180.0, 0.0, 120);
    EXPECT_NEAR(a[0].first, 196.0, 1e-9);
    EXPECT_NEAR(a[0].second, 296.0, 1e-9);
    EXPECT_NEAR(a[120].first, 316.0, 1e-9);
    EXPECT_NEAR(a[120].second, 296.0, 1e-9);
}

TEST(LogoGeometry, BezierMatchesPythonForm) {
    const auto pts = lg::get_bezier_points({0.0, 0.0}, {1.0, 1.0}, {2.0, 0.0}, {3.0, 3.0}, 10.0);
    ASSERT_EQ(pts.size(), 11u);
    EXPECT_EQ(pts[0], (std::pair<double, double>{0.0, 0.0}));
    EXPECT_EQ(pts[10], (std::pair<double, double>{3.0, 3.0}));
}

TEST(LogoGeometry, ParseBasicSvgPath) {
    const auto polys = lg::parse_svg_path("M 10 10 L 20 10 L 20 20 Z M 30 30 l 5 5 L 40 40");
    ASSERT_EQ(polys.size(), 2u);
    using P = std::vector<std::pair<double, double>>;
    EXPECT_EQ(polys[0], (P{{10.0, 10.0}, {20.0, 10.0}, {20.0, 20.0}}));
    EXPECT_EQ(polys[1], (P{{30.0, 30.0}, {35.0, 35.0}, {40.0, 40.0}}));
}

TEST(LogoGeometry, ParseHVCS) {
    const auto polys = lg::parse_svg_path("M 0 0 h 10 v 10 H 5 c 1 1 2 2 3 3 s 1 1 2 2");
    ASSERT_FALSE(polys.empty());
    EXPECT_EQ(polys[0][1], (std::pair<double, double>{10.0, 0.0}));
    EXPECT_EQ(polys[0][2], (std::pair<double, double>{10.0, 10.0}));
    EXPECT_EQ(polys[0][3], (std::pair<double, double>{5.0, 10.0}));
    EXPECT_EQ(polys[0].size(), 4u + 10u + 10u);
}

TEST(LogoGeometry, ParseStopsOnStrayNumbers) {
    // Upstream would spin forever on a command that consumes no token; the
    // port stops instead.
    EXPECT_NO_THROW(lg::parse_svg_path("M 1 2 Q"));
    EXPECT_NO_THROW(lg::parse_svg_path("1 2 3"));
}

TEST(LogoKind, ResolveMatchesPythonChain) {
    using K = lg::LogoKind;
    using R = std::optional<std::pair<K, double>>;
    EXPECT_EQ(lg::resolve("vless/tcp"), (R{{K::Xray, 1.0}}));
    EXPECT_EQ(lg::resolve("hysteria2"), (R{{K::Hysteria, 1.0}}));
    EXPECT_EQ(lg::resolve("shadowsocks"), (R{{K::Shadowsocks, 1.0}}));
    EXPECT_EQ(lg::resolve("shadowsocksr"), (R{{K::Shadowsocks, 1.0}}));
    EXPECT_EQ(lg::resolve("vmess"), (R{{K::Vmess, 1.0}}));
    EXPECT_EQ(lg::resolve("wireguard"), (R{{K::Wireguard, 1.0}}));
    EXPECT_EQ(lg::resolve("miu"), (R{{K::Miu, 1.0}}));
    EXPECT_EQ(lg::resolve("ssh"), (R{{K::Ssh, 1.0}}));
    EXPECT_EQ(lg::resolve("sudoku"), (R{{K::Sudoku, 1.5}}));
    EXPECT_EQ(lg::resolve("snell-v4"), (R{{K::Surge, 1.5}}));
    EXPECT_EQ(lg::resolve("trojan"), std::nullopt);
    EXPECT_EQ(lg::resolve("xray-vless"), (R{{K::Xray, 1.0}}));
}

TEST(LogoKind, CacheNameMatchesPython) {
    const fs::path dir = "/tmp/img";
    EXPECT_EQ(lg::cache_file_path(dir, "xray", {{"background", "#aed0ee"}, {"color", "#000000"}}),
              dir / "xray_background_aed0ee_color_000000.png");
    EXPECT_EQ(lg::cache_file_path(dir, "shadowsocks",
                                  {{"background", std::nullopt}, {"color", std::nullopt}, {"reverse", "True"}}),
              dir / "shadowsocks_reverse_True.png");
}

TEST(LogoDraw, MiuMatchesPythonSize) {
    const auto res = fs::temp_directory_path() / ("koipy-logo-test-" + std::to_string(::getpid()));
    fs::remove_all(res);
    fs::create_directories(res / "image");
    const auto img = lg::draw_miu(res);
    fs::remove_all(res);
    ASSERT_EQ(img.width, 512u);
    ASSERT_EQ(img.height, 512u);
    std::size_t opaque = 0;
    for (std::size_t i = 3; i < img.data.size(); i += 4) opaque += img.data[i] > 0;
    EXPECT_GT(opaque, 100000u);
    const auto top = px(img, 256, 10);
    EXPECT_GT(top[3], 200);
    EXPECT_LT(std::abs(int(top[0]) - 0xF2), 12);
    EXPECT_LT(std::abs(int(top[1]) - 0x79), 12);
    EXPECT_EQ(px(img, 0, 0)[3], 0);
    EXPECT_EQ(px(img, 511, 511)[3], 0);
}
