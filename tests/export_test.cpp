// Unit tests for the image foundation: ports of the upstream tests in
// utils/src/export/{canvas,color,data,delivery,emoji,font,helper}.rs plus
// checks for the C++-only pieces (PNG codec, resize, overlay, zip reader).
#include <gtest/gtest.h>
#include <zlib.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unistd.h>

#include "koipy/error.hpp"
#include "koipy/export/canvas.hpp"
#include "koipy/export/emoji.hpp"
#include "koipy/export/font.hpp"
#include "koipy/export/image.hpp"
#include "koipy/export/table.hpp"

namespace ex = koipy::exporter;
namespace fs = std::filesystem;

namespace {

const fs::path kFontPath = fs::path(KOIPY_RESOURCES_DIR) / "alibaba-Regular.otf";

ex::KoiFont font38() { return ex::KoiFont::load(kFontPath, 38); }

fs::path temp_dir(const std::string& tag) {
    static std::atomic<int> counter{0};
    auto dir = fs::temp_directory_path() /
               ("koipy-export-" + tag + "-" + std::to_string(::getpid()) + "-" + std::to_string(counter++));
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

void write_file(const fs::path& p, const std::vector<std::uint8_t>& bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

void put16(std::vector<std::uint8_t>& v, std::uint32_t x) {
    v.push_back(std::uint8_t(x));
    v.push_back(std::uint8_t(x >> 8));
}
void put32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    put16(v, x & 0xFFFF);
    put16(v, x >> 16);
}

// Builds a minimal zip archive; `deflate` selects method 8 for every entry.
std::vector<std::uint8_t> make_zip(const std::vector<std::pair<std::string, std::string>>& files, bool use_deflate) {
    std::vector<std::uint8_t> out, central;
    for (const auto& [name, content] : files) {
        std::vector<std::uint8_t> data(content.begin(), content.end());
        if (use_deflate) {
            z_stream zs{};
            deflateInit2(&zs, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
            std::vector<std::uint8_t> buf(compressBound(uLong(content.size())) + 64);
            zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(content.data()));
            zs.avail_in = uInt(content.size());
            zs.next_out = buf.data();
            zs.avail_out = uInt(buf.size());
            deflate(&zs, Z_FINISH);
            buf.resize(zs.total_out);
            deflateEnd(&zs);
            data = buf;
        }
        auto crc = std::uint32_t(crc32(0, reinterpret_cast<const Bytef*>(content.data()), uInt(content.size())));
        const auto offset = std::uint32_t(out.size());
        const std::uint32_t method = use_deflate ? 8 : 0;
        put32(out, 0x04034b50);
        put16(out, 20), put16(out, 0), put16(out, method), put16(out, 0), put16(out, 0);
        put32(out, crc), put32(out, std::uint32_t(data.size())), put32(out, std::uint32_t(content.size()));
        put16(out, std::uint32_t(name.size())), put16(out, 0);
        out.insert(out.end(), name.begin(), name.end());
        out.insert(out.end(), data.begin(), data.end());
        put32(central, 0x02014b50);
        put16(central, 20), put16(central, 20), put16(central, 0), put16(central, method);
        put16(central, 0), put16(central, 0);
        put32(central, crc), put32(central, std::uint32_t(data.size())), put32(central, std::uint32_t(content.size()));
        put16(central, std::uint32_t(name.size())), put16(central, 0), put16(central, 0);
        put16(central, 0), put16(central, 0), put32(central, 0), put32(central, offset);
        central.insert(central.end(), name.begin(), name.end());
    }
    const auto cd_offset = std::uint32_t(out.size());
    out.insert(out.end(), central.begin(), central.end());
    put32(out, 0x06054b50);
    put16(out, 0), put16(out, 0), put16(out, std::uint32_t(files.size())), put16(out, std::uint32_t(files.size()));
    put32(out, std::uint32_t(central.size())), put32(out, cd_offset), put16(out, 0);
    return out;
}

// A fake twemoji tree with real (tiny) PNGs for a few code points.
fs::path fake_twemoji_resources() {
    auto dir = temp_dir("twemoji");
    auto assets = dir / "emoji" / "twemoji" / "assets" / "72x72";
    ex::RgbaImage red(8, 8, ex::Rgba{255, 0, 0, 255});
    for (const char* name : {"1f9ec.png", "34-20e3.png", "1f468-200d-2764-fe0f-200d-1f468.png", "23-20e3.png"})
        write_file(assets / name, ex::encode_png(red));
    return dir;
}

}  // namespace

// ---- canvas.rs ----

TEST(Canvas, FillAndGet) {
    ex::Canvas c(10, 10, {255, 255, 255, 255});
    c.fill_rect(2, 2, 4, 4, {255, 0, 0}, 255);
    EXPECT_EQ(c.get_pixel(3, 3), (ex::Rgba{255, 0, 0, 255}));
    EXPECT_EQ(c.get_pixel(1, 1), (ex::Rgba{255, 255, 255, 255}));
}

TEST(Canvas, LineWidthAlignmentMatchesPil) {
    ex::Canvas c(10, 20, {0, 0, 0, 255});
    c.line(0, 10, 9, 10, 3, {255, 255, 255});
    EXPECT_EQ(c.get_pixel(5, 9)[0], 255);
    EXPECT_EQ(c.get_pixel(5, 10)[0], 255);
    EXPECT_EQ(c.get_pixel(5, 11)[0], 255);
    EXPECT_EQ(c.get_pixel(5, 12)[0], 0);

    ex::Canvas c2(20, 10, {0, 0, 0, 255});
    c2.line(10, 0, 10, 9, 2, {255, 255, 255});
    EXPECT_EQ(c2.get_pixel(10, 5)[0], 255);
    EXPECT_EQ(c2.get_pixel(11, 5)[0], 255);
    EXPECT_EQ(c2.get_pixel(9, 5)[0], 0);
}

TEST(Canvas, GradientBlockVertical) {
    auto b = ex::Canvas::gradient_block(10, 100, {0, 0, 0}, {100, 0, 0}, 255);
    EXPECT_EQ(b.get(5, 0)[0], 0);
    EXPECT_EQ(b.get(5, 99)[0], 99);
}

TEST(Canvas, CBlockGradDisabledIsSolidAndOpaque) {
    auto b = ex::Canvas::c_block_grad(10, 50, {10, 20, 30}, {200, 100, 50}, 64, false);
    for (std::uint32_t y = 0; y < 50; ++y) EXPECT_EQ(b.get(3, y), (ex::Rgba{10, 20, 30, 255})) << y;
}

TEST(Canvas, CBlockGradEnabledKeepsGradientAndAlpha) {
    auto b = ex::Canvas::c_block_grad(10, 50, {10, 20, 30}, {200, 100, 50}, 64, true);
    EXPECT_EQ(b.get(3, 0), (ex::Rgba{10, 20, 30, 64}));
    EXPECT_GT(b.get(3, 49)[0], 10);
    EXPECT_EQ(b.get(3, 49)[3], 64);
}

TEST(Canvas, DrawStrRgbaWritesAlpha) {
    ex::Canvas c(200, 60, {255, 255, 255, 0});
    auto f = font38();
    c.draw_str_rgba(0, 0, "koipy", {0, 0, 0}, 32, f, f.ascent());
    std::uint8_t max_alpha = 0;
    for (std::uint32_t y = 0; y < c.height(); ++y)
        for (std::uint32_t x = 0; x < c.width(); ++x) max_alpha = std::max(max_alpha, c.get_pixel(x, y)[3]);
    EXPECT_EQ(max_alpha, 32);
}

TEST(Canvas, TextInkPositionMatchesPil) {
    ex::Canvas c(400, 200, {0, 0, 0, 0});
    auto f = font38();
    c.draw_str(10, 10, "测试ABC", {255, 255, 255}, f, f.ascent());
    std::int64_t x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
    for (std::uint32_t y = 0; y < c.height(); ++y)
        for (std::uint32_t x = 0; x < c.width(); ++x)
            if (c.get_pixel(x, y)[0] > 0) {
                x0 = std::min<std::int64_t>(x0, x), y0 = std::min<std::int64_t>(y0, y);
                x1 = std::max<std::int64_t>(x1, x), y1 = std::max<std::int64_t>(y1, y);
            }
    ASSERT_GE(x1, 0);
    EXPECT_LE(std::llabs(y0 - 20), 2) << y0;
    EXPECT_LE(std::llabs(y1 - 55), 2) << y1;
    EXPECT_LE(std::llabs(x1 - 155), 3) << x1;
    EXPECT_GE(x0, 10);
}

TEST(Canvas, TextDrawingPutsInk) {
    ex::Canvas c(400, 80, {255, 255, 255, 255});
    auto f = font38();
    c.draw_str(10, 10, "中", {0, 0, 0}, f, f.ascent());
    int dark = 0;
    for (std::uint32_t y = 0; y < c.height(); ++y)
        for (std::uint32_t x = 0; x < c.width(); ++x) dark += c.get_pixel(x, y)[0] < 128;
    EXPECT_GT(dark, 50);
}

TEST(Canvas, PasteMaskedKeepsDstAlpha) {
    ex::Canvas c(4, 4, {255, 255, 255, 200});
    ex::RgbaImage emoji(2, 2);
    emoji.put(0, 0, {0, 0, 0, 255});
    c.paste_masked(emoji, 0, 0);
    EXPECT_EQ(c.get_pixel(0, 0)[3], 200);
    EXPECT_EQ(c.get_pixel(0, 0)[0], 0);
    EXPECT_EQ(c.get_pixel(1, 0)[0], 255);
}

TEST(Canvas, RoundedReportPreservesAlphaAndClampsRadius) {
    ex::Canvas image(48, 60, {1, 2, 3, 180});
    image.round_corners(0);
    EXPECT_EQ(image.get_pixel(0, 0)[3], 180);
    image.round_corners(UINT32_MAX);
    for (auto [x, y] : {std::pair{0u, 0u}, {47u, 0u}, {0u, 59u}, {47u, 59u}}) EXPECT_EQ(image.get_pixel(x, y)[3], 0);
    EXPECT_EQ(image.get_pixel(24, 30)[3], 180);
    bool partial = false;
    for (std::uint32_t x = 0; x < 24; ++x) {
        auto a = image.get_pixel(x, 0)[3];
        partial |= a >= 1 && a < 180;
    }
    EXPECT_TRUE(partial);
}

TEST(Canvas, ReportPngEncodesTheConfiguredCornerAlpha) {
    for (auto [radius, alpha] : {std::pair{0u, 255}, {24u, 0}}) {
        auto bytes = ex::Canvas(100, 60, {10, 20, 30, 255}).report_png(radius);
        auto image = ex::decode_png(bytes);
        ASSERT_TRUE(image);
        EXPECT_EQ(image->get(0, 0)[3], alpha);
        EXPECT_EQ(image->get(24, 0)[3], 255);
    }
}

TEST(Canvas, DrawTextPastesEmojiAndFallsBackWithoutAsset) {
    auto res = fake_twemoji_resources();
    auto src = ex::EmojiSource::twemoji(res);
    auto f = font38();
    ex::TextOpts opts;
    opts.emoji_source = &src;
    ex::Canvas c(200, 60, {255, 255, 255, 255});
    c.draw_text(0, 0, "🧬", {0, 0, 0}, f, opts);
    // The emoji is pasted at the pen position, scaled to the font size.
    EXPECT_EQ(c.get_pixel(5, 5), (ex::Rgba{255, 0, 0, 255}));
    EXPECT_EQ(c.get_pixel(5, 50), (ex::Rgba{255, 255, 255, 255}));

    ex::Canvas plain(200, 60, {255, 255, 255, 255});
    plain.draw_text(0, 0, "🧬", {0, 0, 0}, f, ex::TextOpts{});
    EXPECT_NE(plain.get_pixel(5, 5), (ex::Rgba{255, 0, 0, 255}));
    fs::remove_all(res);
}

TEST(Canvas, FrameColorCyclesHue) {
    EXPECT_EQ(ex::frame_color(0, 0), (ex::Rgb{229, 45, 45}));
    EXPECT_EQ(ex::frame_color(10, 0), ex::frame_color(15, 1));
}

TEST(Canvas, QuantizeKeepsFlatImage) {
    ex::Canvas c(16, 16, {12, 200, 90, 255});
    c.quantize_256();
    auto px = c.get_pixel(3, 3);
    EXPECT_LE(std::abs(int(px[0]) - 12), 2);
    EXPECT_LE(std::abs(int(px[1]) - 200), 2);
    EXPECT_LE(std::abs(int(px[2]) - 90), 2);
}

// ---- image crate pieces ----

TEST(Image, PngRoundTrip) {
    ex::RgbaImage img(3, 2);
    img.put(0, 0, {1, 2, 3, 4});
    img.put(2, 1, {250, 251, 252, 253});
    auto back = ex::decode_png(ex::encode_png(img));
    ASSERT_TRUE(back);
    EXPECT_EQ(*back, img);
    EXPECT_FALSE(ex::decode_png(std::vector<std::uint8_t>{1, 2, 3}));
    EXPECT_THROW(ex::encode_png(ex::RgbaImage(0, 0)), koipy::Error);
}

// The encoder (png 0.18 adaptive filter + fdeflate) is checked byte for byte
// against upstream by the export_draw goldens; these cover the shapes the
// goldens do not: RGB, widths that are not a multiple of 8, and noise that
// takes the stored-block fallback across several 64 KiB blocks.
TEST(Image, PngRoundTripShapes) {
    std::uint32_t seed = 12345;
    auto next = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return std::uint8_t(seed >> 24);
    };
    for (auto [w, h] : {std::pair{1u, 1u}, {7u, 3u}, {13u, 9u}, {257u, 33u}}) {
        for (int kind = 0; kind < 3; ++kind) {
            ex::RgbaImage img(w, h);
            for (std::size_t i = 0; i < img.data.size(); ++i)
                img.data[i] = kind == 0 ? 0 : kind == 1 ? std::uint8_t((i * 7) / 5) : next();
            auto back = ex::decode_png(ex::encode_png(img));
            ASSERT_TRUE(back) << w << "x" << h << " kind " << kind;
            EXPECT_EQ(*back, img) << w << "x" << h << " kind " << kind;

            std::vector<std::uint8_t> rgb(std::size_t(w) * h * 3);
            for (auto& b : rgb) b = kind == 2 ? next() : std::uint8_t(kind);
            auto rgb_back = ex::decode_png(ex::encode_png_rgb(rgb, w, h));
            ASSERT_TRUE(rgb_back);
            for (std::size_t p = 0; p < std::size_t(w) * h; ++p) {
                ASSERT_EQ(rgb_back->data[p * 4], rgb[p * 3]);
                ASSERT_EQ(rgb_back->data[p * 4 + 1], rgb[p * 3 + 1]);
                ASSERT_EQ(rgb_back->data[p * 4 + 2], rgb[p * 3 + 2]);
                ASSERT_EQ(rgb_back->data[p * 4 + 3], 255);
            }
        }
    }
    // Noise does not compress, so the encoder falls back to stored blocks:
    // the file is a little larger than the raw rows.
    ex::RgbaImage noise(300, 200);
    for (auto& b : noise.data) b = next();
    auto png = ex::encode_png(noise);
    EXPECT_GT(png.size(), noise.data.size());
    EXPECT_LT(png.size(), noise.data.size() + noise.height + 200);
    auto back = ex::decode_png(png);
    ASSERT_TRUE(back);
    EXPECT_EQ(*back, noise);
    EXPECT_THROW(ex::encode_png_rgb({}, 0, 1), koipy::Error);
}

TEST(Image, ResizeSameSizeCopiesAndScalesSolidColor) {
    ex::RgbaImage img(4, 4, ex::Rgba{9, 8, 7, 255});
    EXPECT_EQ(ex::resize_catmull_rom(img, 4, 4), img);
    auto up = ex::resize_catmull_rom(img, 10, 3);
    EXPECT_EQ(up.width, 10u);
    EXPECT_EQ(up.height, 3u);
    EXPECT_EQ(up.get(9, 2), (ex::Rgba{9, 8, 7, 255}));
}

TEST(Image, ConstructorFillsEveryPixel) {
    for (auto px : {ex::Rgba{0, 0, 0, 0}, ex::Rgba{7, 7, 7, 7}, ex::Rgba{1, 2, 3, 4}, ex::Rgba{255, 0, 255, 128}}) {
        for (auto [w, h] : {std::pair{0u, 0u}, {1u, 1u}, {3u, 1u}, {5u, 7u}, {33u, 17u}}) {
            ex::RgbaImage img(w, h, px);
            ASSERT_EQ(img.data.size(), std::size_t(w) * h * 4);
            for (std::size_t i = 0; i < img.data.size(); ++i) ASSERT_EQ(img.data[i], px[i % 4]) << w << "x" << h;
        }
    }
}

TEST(Image, OverlayBlendsAndClips) {
    ex::RgbaImage dst(4, 4, ex::Rgba{0, 0, 0, 255});
    ex::RgbaImage top(2, 2, ex::Rgba{255, 255, 255, 128});
    ex::overlay(dst, top, 3, 3);
    auto px = dst.get(3, 3);
    EXPECT_GT(px[0], 120);
    EXPECT_LT(px[0], 135);
    EXPECT_EQ(dst.get(2, 2), (ex::Rgba{0, 0, 0, 255}));
    ex::overlay(dst, top, -5, -5);  // fully outside: no-op
}

// ---- font.rs ----

TEST(Font, ScaledMatchesPilEmSemantics) {
    auto f = font38();
    EXPECT_LE(std::abs(f.ascent() - 41.0f), 1.0f) << f.ascent();
    EXPECT_LE(std::abs(f.descent() + 13.0f), 1.0f) << f.descent();
    EXPECT_LE(std::abs(f.h_advance(U'中') - 38.0f), 1.0f);
}

TEST(Font, LoadsAndMeasures) {
    auto f = font38();
    auto w_cjk = f.text_width("节点名称");
    auto w_ascii = f.text_width("HTTP");
    EXPECT_GT(w_cjk, 100);
    EXPECT_GT(w_ascii, 40);
    EXPECT_LT(w_ascii, 200);
    EXPECT_EQ(f.font_size(), 38);
    EXPECT_EQ(f.text_width("节点名称"), w_cjk);
    EXPECT_EQ(f.with_size(20).font_size(), 20);
}

TEST(Font, RejectsMalformedData) {
    EXPECT_THROW(ex::KoiFont::from_bytes({1, 2, 3, 4}, 38), koipy::Error);
}

// ---- color.rs ----

TEST(Color, GetrgbStrictHex) {
    EXPECT_EQ(ex::getrgb("#ffffff"), (ex::Rgb{255, 255, 255}));
    EXPECT_EQ(ex::getrgb("#E1E1E1"), (ex::Rgb{225, 225, 225}));
    EXPECT_THROW(ex::getrgb("ffffff"), koipy::Error);
    EXPECT_THROW(ex::getrgb("#fff"), koipy::Error);
    EXPECT_THROW(ex::getrgb("#gggggg"), koipy::Error);
}

TEST(Color, NormalizeColorCsvForms) {
    using ex::color_resolver::normalize_color;
    EXPECT_EQ(normalize_color("225,21,210"), "#e115d2");
    EXPECT_EQ(normalize_color("(225, 21, 210)"), "#e115d2");
    EXPECT_EQ(normalize_color("225，21，210"), "#e115d2");
}

TEST(Color, NormalizeColorMisc) {
    using ex::color_resolver::normalize_color;
    EXPECT_EQ(normalize_color("#FF0000"), "#ff0000");
    EXPECT_EQ(normalize_color("FF0000"), "#ff0000");
    EXPECT_EQ(normalize_color("red"), "#ff0000");
    EXPECT_EQ(normalize_color("notacolor"), std::nullopt);
    EXPECT_EQ(normalize_color("  "), std::nullopt);
    EXPECT_EQ(normalize_color("256,0,0"), std::nullopt);
}

TEST(Color, ResolveBackgroundFallback) {
    koipy::config::Color fallback;
    fallback.value = "#bee47e";
    fallback.alpha = 128;
    koipy::Value empty = koipy::Value::object();
    auto got = ex::color_resolver::resolve_background_color(empty, "k", 0, fallback, std::nullopt);
    EXPECT_EQ(got.value, "#bee47e");
    EXPECT_EQ(got.alpha, 128);
}

// ---- data.rs ----

TEST(Data, PickRepresentative) {
    using ex::CellValue;
    EXPECT_EQ(CellValue::make_scalar("x").pick_representative(), "x");
    EXPECT_EQ(CellValue::make_nested({"N/A", "-", "3.2ms"}).pick_representative(), "3.2ms");
    EXPECT_EQ(CellValue::make_nested({"N/A", ""}).pick_representative(), "N/A");
    EXPECT_EQ(CellValue::make_scalar("-").pick_representative(), "-");
    EXPECT_EQ(CellValue::make_scalar("").pick_representative(), std::nullopt);
    EXPECT_EQ(CellValue::make_nested({}).pick_representative(), std::nullopt);
}

TEST(Data, PickCompareNormalizesPlaceholders) {
    EXPECT_EQ(ex::CellValue::make_scalar("N/A").pick_compare(), "-");
    EXPECT_EQ(ex::CellValue::make_scalar("ok").pick_compare(), "ok");
}

TEST(Data, TableOrderPreserved) {
    ex::InfoTable t;
    t.insert("a", {ex::CellValue::make_scalar("1")});
    t.insert("b", {ex::CellValue::make_scalar("2")});
    t.insert_after("a", "c", {ex::CellValue::make_scalar("3")});
    EXPECT_EQ(t.keys(), (std::vector<std::string>{"a", "c", "b"}));
    auto removed = t.remove("c");
    ASSERT_TRUE(removed);
    EXPECT_EQ(removed->size(), 1u);
    EXPECT_EQ(t.size(), 2u);
}

// ---- delivery.rs ----

TEST(Delivery, ForceDocumentWins) { EXPECT_TRUE(ex::requires_document(std::pair{10u, 10u}, true, "2500x3500")); }

TEST(Delivery, UnknownOrZeroSizeIsDocument) {
    EXPECT_TRUE(ex::requires_document(std::nullopt, false, "2500x3500"));
    EXPECT_TRUE(ex::requires_document(std::pair{0u, 100u}, false, "2500x3500"));
}

TEST(Delivery, BelowThresholdIsPhoto) {
    EXPECT_FALSE(ex::requires_document(std::pair{1200u, 900u}, false, "2500x3500"));
    EXPECT_TRUE(ex::requires_document(std::pair{2500u, 900u}, false, "2500x3500"));
    EXPECT_TRUE(ex::requires_document(std::pair{1200u, 3500u}, false, "2500x3500"));
}

TEST(Delivery, InvalidThresholdFallsBackToDefault) {
    EXPECT_FALSE(ex::requires_document(std::pair{1000u, 1000u}, false, "not-a-size"));
    EXPECT_TRUE(ex::requires_document(std::pair{3000u, 1000u}, false, "not-a-size"));
}

// ---- helper.rs ----

TEST(Helper, AtofBasic) {
    EXPECT_EQ(ex::atof("12.34"), 12.34);
    EXPECT_EQ(ex::atof("-3.5ms"), -3.5);
    EXPECT_EQ(ex::atof("  42"), 42.0);
    EXPECT_EQ(ex::atof("N/A"), 0.0);
    EXPECT_EQ(ex::atof("12.34.56"), 12.34);
    EXPECT_EQ(ex::atof("+7"), 7.0);
    EXPECT_EQ(ex::atof("abc12"), 0.0);
}

TEST(Helper, CountContinuousBasic) {
    std::vector<int> v{1, 1, 2, 1};
    EXPECT_EQ(ex::count_continuous_elements(v, 0), (std::pair<std::size_t, std::size_t>{0, 1}));
    EXPECT_EQ(ex::count_continuous_elements(v, 1), (std::pair<std::size_t, std::size_t>{1, 0}));
    EXPECT_EQ(ex::count_continuous_elements(v, 2), (std::pair<std::size_t, std::size_t>{0, 0}));
    EXPECT_EQ(ex::count_continuous_elements(std::vector<int>{}, 0), (std::pair<std::size_t, std::size_t>{0, 0}));
}

// ---- emoji.rs ----

TEST(Emoji, TableLoaded) {
    EXPECT_GT(ex::emoji_table_size(), 4600u);
    EXPECT_GE(ex::emoji_max_len(), 8u);
}

TEST(Emoji, TokenizeMixedText) {
    auto nodes = ex::to_nodes("版本=2.0 🧬测试");
    ASSERT_EQ(nodes.size(), 1u);
    const auto& line = nodes[0];
    ASSERT_EQ(line.size(), 3u);
    EXPECT_EQ(line[0].content, "版本=2.0 ");
    EXPECT_FALSE(line[0].is_emoji);
    EXPECT_EQ(line[1].content, "🧬");
    EXPECT_TRUE(line[1].is_emoji);
    EXPECT_EQ(line[2].content, "测试");
}

TEST(Emoji, TokenizeSequenceEmojis) {
    auto nodes = ex::to_nodes("4️⃣");
    ASSERT_EQ(nodes.size(), 1u);
    EXPECT_TRUE(nodes[0][0].is_emoji);
    EXPECT_EQ(nodes[0][0].content, "4️⃣");
}

TEST(Emoji, PlainTextSingleNode) {
    auto nodes = ex::to_nodes("节点名称|类型|HTTP(S)延迟");
    ASSERT_EQ(nodes[0].size(), 1u);
    EXPECT_FALSE(nodes[0][0].is_emoji);
}

TEST(Emoji, TableCoversUnqualifiedKeycaps) {
    EXPECT_TRUE(ex::is_emoji("4⃣"));
    EXPECT_TRUE(ex::is_emoji("#⃣"));
    auto nodes = ex::to_nodes("4⃣");
    ASSERT_EQ(nodes[0].size(), 1u);
    EXPECT_TRUE(nodes[0][0].is_emoji);
}

TEST(Emoji, TwemojiLookupWithFallbackAndAssetIndex) {
    auto res = fake_twemoji_resources();
    auto src = ex::EmojiSource::twemoji(res);
    auto p = src.get_file_path("🧬");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->filename(), "1f9ec.png");
    auto keycap = src.get_file_path("4️⃣");
    ASSERT_TRUE(keycap);
    EXPECT_EQ(keycap->filename(), "34-20e3.png");
    EXPECT_FALSE(src.get_file_path("Å"));
    auto family = src.get_file_path("👨‍❤‍👨");
    ASSERT_TRUE(family);
    EXPECT_EQ(family->filename(), "1f468-200d-2764-fe0f-200d-1f468.png");
    auto bare = src.get_file_path("4⃣");
    ASSERT_TRUE(bare);
    EXPECT_EQ(bare->filename(), "34-20e3.png");
    fs::remove_all(res);
}

namespace {

// Files that make a Twemoji tree count as complete.
std::vector<std::pair<std::string, std::string>> complete_twemoji_entries(const std::string& prefix) {
    std::vector<std::pair<std::string, std::string>> entries;
    for (const char* name : {"1f600.png", "2705.png", "274c.png", "26a0.png"})
        entries.emplace_back(prefix + "assets/72x72/" + name, std::string(300, 'P'));
    for (std::size_t i = 0; i < ex::MIN_TWEMOJI_ASSETS; ++i)
        entries.emplace_back(prefix + "assets/72x72/" + std::to_string(i) + ".png", "a");
    return entries;
}

void write_complete_twemoji(const fs::path& emoji_dir) {
    for (const auto& [name, body] : complete_twemoji_entries("twemoji/")) {
        fs::create_directories((emoji_dir / name).parent_path());
        write_file(emoji_dir / name, std::vector<std::uint8_t>(body.begin(), body.end()));
    }
}

}  // namespace

TEST(Emoji, EnsureTwemojiShortCircuitsWhenPresent) {
    auto dir = temp_dir("present");
    write_complete_twemoji(dir / "emoji");
    EXPECT_TRUE(ex::twemoji_is_complete(dir / "emoji"));
    EXPECT_TRUE(ex::ensure_twemoji(dir, std::nullopt));
    fs::remove_all(dir);
}

TEST(Emoji, IncompleteTwemojiDirectoryIsRejected) {
    auto dir = temp_dir("incomplete");
    fs::create_directories(dir / "emoji" / "twemoji");
    EXPECT_FALSE(ex::twemoji_is_complete(dir / "emoji"));
    fs::remove_all(dir);
}

TEST(Emoji, EnsureTwemojiInstallsLocalArchive) {
    auto dir = temp_dir("local");
    auto entries = complete_twemoji_entries("twemoji-14.0.2/");
    fs::create_directories(dir / "emoji");
    write_file(dir / "emoji" / "twemoji-14.0.2.zip", make_zip(entries, true));
    EXPECT_TRUE(ex::ensure_twemoji(dir, std::nullopt));
    EXPECT_TRUE(ex::twemoji_is_complete(dir / "emoji"));
    EXPECT_TRUE(fs::exists(dir / "emoji" / "twemoji-14.0.2.zip"));
    fs::remove_all(dir);
}

TEST(Emoji, ExtractStripsTopLevelDir) {
    for (bool deflate : {false, true}) {
        auto dir = temp_dir("zip");
        auto zip_path = dir / "twemoji.zip";
        auto entries = complete_twemoji_entries("twemoji-14.0.2/");
        entries.emplace_back("twemoji-14.0.2/", "");
        entries.emplace_back("twemoji-14.0.2/../evil.png", "x");
        entries.emplace_back("twemoji-14.0.2/a:b.png", "x");
        write_file(zip_path, make_zip(entries, deflate));
        auto emoji_dir = dir / "emoji";
        fs::create_directories(emoji_dir);
        auto err = ex::extract_twemoji_zip(zip_path, emoji_dir);
        ASSERT_FALSE(err) << *err;
        auto out = emoji_dir / "twemoji" / "assets" / "72x72" / "1f600.png";
        ASSERT_TRUE(fs::is_regular_file(out)) << deflate;
        EXPECT_EQ(fs::file_size(out), 300u);
        EXPECT_FALSE(fs::exists(emoji_dir / "evil.png"));
        EXPECT_FALSE(fs::exists(dir / "evil.png"));
        EXPECT_FALSE(fs::exists(emoji_dir / "twemoji" / "a:b.png"));
        fs::remove_all(dir);
    }
}

TEST(Emoji, ExtractRejectsIncompleteArchive) {
    auto dir = temp_dir("partial");
    write_file(dir / "t.zip", make_zip({{"twemoji-14.0.2/assets/72x72/1f600.png", "x"}}, false));
    auto err = ex::extract_twemoji_zip(dir / "t.zip", dir / "emoji");
    ASSERT_TRUE(err);
    EXPECT_EQ(*err, "解压后的 Twemoji 资源不完整");
    fs::remove_all(dir);
}

TEST(Emoji, ExtractRejectsGarbage) {
    auto dir = temp_dir("bad");
    write_file(dir / "bad.zip", {1, 2, 3, 4, 5});
    EXPECT_TRUE(ex::extract_twemoji_zip(dir / "bad.zip", dir / "emoji"));
    fs::remove_all(dir);
}

// Port of health_status_markers_draw_without_emoji_assets (upstream 5db69cc).
TEST(Canvas, HealthStatusMarkersDrawWithoutEmojiAssets) {
    const char* statuses[] = {"🟩", "🟨", "🟧", "🧊", "❌", "🔴", "⚠️", "⏳"};
    ex::Canvas canvas(320, 64, ex::Rgba{255, 255, 255, 255});
    for (std::size_t i = 0; i < std::size(statuses); ++i) {
        EXPECT_TRUE(ex::Canvas::is_health_status(statuses[i]));
        EXPECT_TRUE(canvas.draw_health_status(static_cast<std::int64_t>(i) * 40, 0, statuses[i], 32));
    }
    EXPECT_FALSE(canvas.draw_health_status(0, 0, "✅", 32));
    const ex::Rgb colors[] = {{83, 173, 85},  {245, 190, 45}, {244, 145, 52}, {71, 171, 212},
                              {232, 55, 69},  {225, 48, 65},  {244, 174, 35}, {224, 139, 43}};
    for (const auto& color : colors) {
        bool found = false;
        for (std::uint32_t y = 0; y < canvas.height() && !found; ++y)
            for (std::uint32_t x = 0; x < canvas.width() && !found; ++x) {
                const auto p = canvas.get_pixel(x, y);
                found = p[0] == color[0] && p[1] == color[1] && p[2] == color[2];
            }
        EXPECT_TRUE(found) << int(color[0]) << "," << int(color[1]) << "," << int(color[2]);
    }
}
