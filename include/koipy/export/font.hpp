// Port of utils/src/export/font.rs. Glyph outlines come from FreeType (unscaled,
// unhinted); scaling, pixel bounds and rasterisation follow ab_glyph 0.2 and
// ab_glyph_rasterizer 0.1 exactly, so coverage values match the Rust renderer.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace koipy::exporter {

struct FontData;  // parsed face, shared between sizes

// One rasterised glyph: coverage for pixel (ox + i % w, oy + i / w) is cov[i]
// (ab_glyph passes |acc|, which can exceed 1).
struct GlyphRaster {
    std::int64_t ox = 0;
    std::int64_t oy = 0;
    std::size_t w = 0;
    std::size_t h = 0;
    // Shared because the same coverage is reused whenever a glyph lands on the
    // same sub-pixel offset (outlined text draws one string thousands of times).
    std::shared_ptr<const std::vector<float>> cov;
};

// px_bounds of an outlined glyph.
struct PxRect {
    float min_x, min_y, max_x, max_y;
};

class KoiFont {
public:
    // Cached by path, like FONT_CACHE. Throws koipy::Error.
    static KoiFont load(const std::filesystem::path& path, std::int64_t size);
    static KoiFont from_bytes(std::vector<std::uint8_t> data, std::int64_t size);

    KoiFont with_size(std::int64_t size) const { return KoiFont(data_, size); }
    std::int64_t size() const { return size_; }
    std::int64_t font_size() const { return size_; }

    // PxScaleFont metrics.
    float ascent() const;
    float descent() const;
    float h_advance(char32_t ch) const;

    double text_length_f(std::string_view text) const;
    std::int64_t text_width(std::string_view text) const { return std::int64_t(text_length_f(text)); }
    std::pair<std::int64_t, std::int64_t> text_bbox_bottom_right(std::string_view text) const;

    // outline_glyph(..).px_bounds() for a glyph at (x, y); nullopt when the
    // glyph has no outline.
    std::optional<PxRect> px_bounds(char32_t ch, float x, float y) const;
    std::optional<GlyphRaster> rasterize(char32_t ch, float x, float y) const;

private:
    KoiFont(std::shared_ptr<FontData> d, std::int64_t size) : data_(std::move(d)), size_(size) {}
    std::shared_ptr<FontData> data_;
    std::int64_t size_ = 0;
};

}  // namespace koipy::exporter
