// Port of utils/src/export/canvas.rs: compositing, shapes and text drawing on
// an RGBA canvas.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <string_view>
#include <vector>

#include "koipy/export/emoji.hpp"
#include "koipy/export/font.hpp"
#include "koipy/export/image.hpp"

namespace koipy::exporter {

// Decoded image cache (image_asset / resized_asset).
struct ImageAsset;
std::shared_ptr<ImageAsset> image_asset(const std::filesystem::path& path);
const RgbaImage& asset_original(const ImageAsset& asset);
std::shared_ptr<const RgbaImage> resized_asset(const std::shared_ptr<ImageAsset>& asset, std::uint32_t w,
                                               std::uint32_t h);

struct TextOpts {
    const EmojiSource* emoji_source = nullptr;
    std::int64_t font_offset_y = 0;
    std::int64_t emoji_offset_x = 0;
    std::int64_t emoji_offset_y = 0;
    bool invert_emoji = false;
    std::int64_t frame_index = -1;
    std::int64_t spacing = 4;
};

Rgb frame_color(std::int64_t frame_idx, std::size_t chr_idx);

// Port of export/text.rs: vertical bounds of text and emoji, measured per line.
struct TextBounds {
    std::int64_t top = 0;
    std::int64_t bottom = 0;
    void include(TextBounds other);
    std::int64_t height() const { return bottom - top; }
    std::int64_t origin(std::int64_t center) const { return center - top - height() / 2; }
};

struct TextSprite {
    std::shared_ptr<const RgbaImage> bitmap;
    TextBounds bounds;
};

struct TextRun {
    enum class Kind { Text, Emoji, Fallback } kind = Kind::Text;
    std::string text;
    TextSprite sprite;
    TextBounds bounds;
};

struct TextLine {
    std::vector<TextRun> runs;
    TextBounds text;
    std::int64_t height = 0;
};

// Caches glyph and sprite measurements for one report font and emoji provider.
class TextMetrics {
public:
    TextBounds bounds(const KoiFont& font, std::string_view text);
    std::vector<TextLine> lines(std::string_view text, const KoiFont& font, const TextOpts& opts);
    std::int64_t height(std::string_view text, const KoiFont& font, const TextOpts& opts);

private:
    std::unordered_map<char32_t, TextBounds> glyphs_;
    std::unordered_map<std::string, std::optional<TextSprite>> sprites_;
};

class Canvas {
public:
    Canvas(std::uint32_t width, std::uint32_t height, Rgba rgba);
    explicit Canvas(RgbaImage img) : img_(std::move(img)) {}

    std::uint32_t width() const { return img_.width; }
    std::uint32_t height() const { return img_.height; }
    Rgba get_pixel(std::uint32_t x, std::uint32_t y) const { return img_.get(x, y); }
    const RgbaImage& image() const { return img_; }
    RgbaImage& image() { return img_; }
    RgbaImage into_image() && { return std::move(img_); }

    void paste(const RgbaImage& src, std::int64_t x, std::int64_t y);
    void paste_masked(const RgbaImage& src, std::int64_t x, std::int64_t y);
    void alpha_composite(const RgbaImage& src, std::int64_t x, std::int64_t y) { overlay(img_, src, x, y); }
    void fill_rect(std::int64_t x, std::int64_t y, std::int64_t w, std::int64_t h, Rgb rgb, std::uint8_t alpha);
    void line(std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2, std::int64_t width, Rgb rgb);

    // Health report status markers drawn without emoji assets.
    static bool is_health_status(std::string_view text);
    bool draw_health_status(std::int64_t x, std::int64_t y, std::string_view status, std::int64_t size);

    static RgbaImage color_block(std::int64_t w, std::int64_t h, Rgb rgb);
    static RgbaImage c_block_grad(std::int64_t w, std::int64_t h, Rgb start, Rgb end, std::uint8_t alpha,
                                  bool enable_grad);
    static RgbaImage gradient_block(std::int64_t w, std::int64_t h, Rgb start, Rgb end, std::uint8_t alpha);
    void draw_block(std::int64_t x, std::int64_t y, std::int64_t w, std::int64_t h, Rgb start, Rgb end,
                    std::uint8_t alpha, bool enable_grad);

    void draw_text(std::int64_t x, std::int64_t y, std::string_view text, Rgb fill, const KoiFont& font,
                   const TextOpts& opts);
    // Centers each line on `center`, text and emoji by their own measured bounds.
    void draw_centered(std::int64_t x, std::int64_t center, std::string_view text, Rgb fill, const KoiFont& font,
                       const TextOpts& opts, TextMetrics& metrics);
    void draw_str(std::int64_t x, std::int64_t y, std::string_view text, Rgb fill, const KoiFont& font, float ascent);
    void draw_str_rgba(std::int64_t x, std::int64_t y, std::string_view text, Rgb fill, std::uint8_t alpha,
                       const KoiFont& font, float ascent);

    std::vector<std::uint8_t> to_rgb() const;
    void invert_rgb();
    void quantize_256();
    void round_corners(std::uint32_t radius);
    std::vector<std::uint8_t> to_png() const { return encode_png(img_); }
    std::vector<std::uint8_t> report_png(std::uint32_t radius) {
        round_corners(radius);
        return to_png();
    }
    void save_png(const std::filesystem::path& path) const { save_png_file(img_, path); }

private:
    void paint_lines(std::int64_t x, std::int64_t top, const std::vector<TextLine>& lines, Rgb fill,
                     const KoiFont& font, const TextOpts& opts, bool centered);
    void put(std::int64_t x, std::int64_t y, Rgb rgb, std::uint8_t alpha);
    RgbaImage img_;
};

}  // namespace koipy::exporter

namespace koipy::exporter {
// koi_draw::rotate_bilinear: rotates with bilinear sampling and expands bounds.
RgbaImage rotate_bilinear(const RgbaImage& src, float angle_deg, Rgba fill);
}  // namespace koipy::exporter
