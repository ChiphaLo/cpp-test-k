// Port of utils/src/export/canvas.rs.
#include "koipy/export/canvas.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>

#include "koipy/strutil.hpp"

namespace koipy::exporter {

namespace fs = std::filesystem;

struct ImageAsset {
    RgbaImage original;
    std::mutex mu;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::shared_ptr<const RgbaImage>> variants;
};

std::shared_ptr<ImageAsset> image_asset(const fs::path& path) {
    static std::mutex mu;
    static std::map<fs::path, std::shared_ptr<ImageAsset>> cache;
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = cache.find(path);
        if (it != cache.end()) return it->second;
    }
    auto decoded = load_png_file(path);
    if (!decoded) return nullptr;
    auto asset = std::make_shared<ImageAsset>();
    asset->original = std::move(*decoded);
    std::lock_guard<std::mutex> lock(mu);
    cache[path] = asset;
    return asset;
}

const RgbaImage& asset_original(const ImageAsset& asset) { return asset.original; }

std::shared_ptr<const RgbaImage> resized_asset(const std::shared_ptr<ImageAsset>& asset, std::uint32_t w,
                                               std::uint32_t h) {
    auto key = std::make_pair(std::max<std::uint32_t>(w, 1), std::max<std::uint32_t>(h, 1));
    {
        std::lock_guard<std::mutex> lock(asset->mu);
        auto it = asset->variants.find(key);
        if (it != asset->variants.end()) return it->second;
    }
    auto resized = std::make_shared<const RgbaImage>(resize_catmull_rom(asset->original, key.first, key.second));
    std::lock_guard<std::mutex> lock(asset->mu);
    asset->variants[key] = resized;
    return resized;
}

namespace {

// roundf for the values blending produces, without the libm call: for
// 0 <= v < 2^23 the fraction v - trunc(v) is exact, so comparing it with 0.5
// rounds half away from zero exactly as roundf does.
inline float round_half_away(float v) {
    if (!(v >= 0.0f && v < 8388608.0f)) return std::round(v);
    float t = float(std::int32_t(v));
    return v - t >= 0.5f ? t + 1.0f : t;
}

std::uint8_t blend_channel(std::uint8_t dst, std::uint8_t src, float cov) {
    float v = round_half_away(float(src) * cov + float(dst) * (1.0f - cov));
    return std::uint8_t(std::clamp(v, 0.0f, 255.0f));
}

// Writes `n` copies of `px` from `d`.
inline void fill_pixels(std::uint8_t* d, std::size_t n, const std::uint8_t px[4]) {
    std::uint32_t v;
    std::memcpy(&v, px, 4);
    for (std::size_t i = 0; i < n; ++i) std::memcpy(d + 4 * i, &v, 4);
}

struct Clip {
    std::int64_t x0, x1, y0, y1;
};
std::optional<Clip> clip_rect(std::int64_t dw, std::int64_t dh, std::int64_t sw, std::int64_t sh, std::int64_t x,
                              std::int64_t y) {
    Clip c{std::max<std::int64_t>(x, 0), std::min(x + sw, dw), std::max<std::int64_t>(y, 0), std::min(y + sh, dh)};
    if (c.x0 >= c.x1 || c.y0 >= c.y1) return std::nullopt;
    return c;
}

std::uint8_t sat_u8(double v) {  // Rust `f as u8`
    if (!(v > 0)) return 0;
    if (v >= 255.0) return 255;
    return std::uint8_t(v);
}

}  // namespace

Rgb frame_color(std::int64_t frame_idx, std::size_t chr_idx) {
    std::int64_t off = (frame_idx * 6 - std::int64_t(chr_idx) * 30) % 360;
    if (off < 0) off += 360;
    double hue = double(off) / 360.0;
    const double s = 0.8, v = 0.9;
    int i = int(std::floor(hue * 6.0));
    double f = hue * 6.0 - double(i);
    double p = v * (1.0 - s);
    double q = v * (1.0 - f * s);
    double t = v * (1.0 - (1.0 - f) * s);
    double r, g, b;
    switch (((i % 6) + 6) % 6) {
        case 0: r = v, g = t, b = p; break;
        case 1: r = q, g = v, b = p; break;
        case 2: r = p, g = v, b = t; break;
        case 3: r = p, g = q, b = v; break;
        case 4: r = t, g = p, b = v; break;
        default: r = v, g = p, b = q; break;
    }
    return {sat_u8(r * 255.0), sat_u8(g * 255.0), sat_u8(b * 255.0)};
}

Canvas::Canvas(std::uint32_t width, std::uint32_t height, Rgba rgba)
    : img_(std::max<std::uint32_t>(width, 1), std::max<std::uint32_t>(height, 1), rgba) {}

void Canvas::paste(const RgbaImage& src, std::int64_t x, std::int64_t y) {
    auto c = clip_rect(img_.width, img_.height, src.width, src.height, x, y);
    if (!c) return;
    for (std::int64_t dy = c->y0; dy < c->y1; ++dy)
        std::memcpy(img_.at(std::uint32_t(c->x0), std::uint32_t(dy)),
                    src.at(std::uint32_t(c->x0 - x), std::uint32_t(dy - y)), std::size_t(c->x1 - c->x0) * 4);
}

void Canvas::paste_masked(const RgbaImage& src, std::int64_t x, std::int64_t y) {
    auto c = clip_rect(img_.width, img_.height, src.width, src.height, x, y);
    if (!c) return;
    for (std::int64_t dy = c->y0; dy < c->y1; ++dy) {
        for (std::int64_t dx = c->x0; dx < c->x1; ++dx) {
            const auto* sp = src.at(std::uint32_t(dx - x), std::uint32_t(dy - y));
            auto* dp = img_.at(std::uint32_t(dx), std::uint32_t(dy));
            float cov = float(sp[3]) / 255.0f;
            if (cov <= 0.0f) continue;
            for (int k = 0; k < 3; ++k) dp[k] = blend_channel(dp[k], sp[k], cov);
        }
    }
}

void Canvas::fill_rect(std::int64_t x, std::int64_t y, std::int64_t w, std::int64_t h, Rgb rgb, std::uint8_t alpha) {
    auto c = clip_rect(img_.width, img_.height, w, h, x, y);
    if (!c) return;
    const std::uint8_t px[4] = {rgb[0], rgb[1], rgb[2], alpha};
    for (std::int64_t dy = c->y0; dy < c->y1; ++dy)
        fill_pixels(img_.at(std::uint32_t(c->x0), std::uint32_t(dy)), std::size_t(c->x1 - c->x0), px);
}

bool Canvas::is_health_status(std::string_view text) {
    return text == "🟩" || text == "🟨" || text == "🟧" || text == "🧊" || text == "❌" || text == "🔴" ||
           text == "⚠️" || text == "⚠" || text == "⏳";
}

bool Canvas::draw_health_status(std::int64_t x, std::int64_t y, std::string_view status, std::int64_t size) {
    if (!is_health_status(status)) return false;
    size = std::clamp<std::int64_t>(size, 12, 96);
    const std::int64_t glyph = std::max<std::int64_t>(size * 2 / 3, 8);
    const std::int64_t left = x + (size - glyph) / 2;
    const std::int64_t top = y + (size - glyph) / 2;
    const std::int64_t center = left + glyph / 2;
    const bool warn = status == "⚠️" || status == "⚠";
    Rgb color = {224, 139, 43};
    if (status == "🟩") color = {83, 173, 85};
    else if (status == "🟨") color = {245, 190, 45};
    else if (status == "🟧") color = {244, 145, 52};
    else if (status == "🧊") color = {71, 171, 212};
    else if (status == "❌") color = {232, 55, 69};
    else if (status == "🔴") color = {225, 48, 65};
    else if (warn) color = {244, 174, 35};
    const std::int64_t thickness = std::max<std::int64_t>(glyph / 7, 2);
    if (status == "🟩" || status == "🟨" || status == "🟧") {
        fill_rect(left, top, glyph, glyph, color, 255);
    } else if (status == "🔴") {
        const std::int64_t radius = glyph / 2;
        for (std::int64_t dy = -radius; dy <= radius; ++dy) {
            const auto dx = static_cast<std::int64_t>(
                std::sqrt(static_cast<double>(std::max<std::int64_t>(radius * radius - dy * dy, 0))));
            fill_rect(center - dx, top + radius + dy, dx * 2 + 1, 1, color, 255);
        }
    } else if (status == "❌") {
        const std::int64_t inset = glyph / 5;
        line(left + inset, top + inset, left + glyph - 1 - inset, top + glyph - 1 - inset, thickness, color);
        line(left + glyph - 1 - inset, top + inset, left + inset, top + glyph - 1 - inset, thickness, color);
    } else if (warn) {
        for (std::int64_t row = 0; row < glyph; ++row) {
            const std::int64_t half = (row * glyph / 2) / glyph;
            fill_rect(center - half, top + glyph - 1 - row, half * 2 + 1, 1, color, 255);
        }
        const Rgb mark = {105, 75, 28};
        fill_rect(center - thickness / 2, top + glyph / 3, thickness, glyph / 4, mark, 255);
        fill_rect(center - thickness / 2, top + glyph * 2 / 3, thickness, thickness, mark, 255);
    } else if (status == "🧊") {
        const std::int64_t mid_y = top + glyph / 2;
        const std::int64_t inset = glyph / 7;
        line(center, top + inset, center, top + glyph - 1 - inset, thickness, color);
        line(left + inset, mid_y, left + glyph - 1 - inset, mid_y, thickness, color);
        line(left + inset + 1, top + inset, left + glyph - 2, top + glyph - 1 - inset, thickness, color);
        line(left + glyph - 2, top + inset, left + inset + 1, top + glyph - 1 - inset, thickness, color);
    } else {
        const std::int64_t inset = glyph / 5;
        line(left + inset, top + inset, center, top + glyph / 2, thickness, color);
        line(left + glyph - 1 - inset, top + inset, center, top + glyph / 2, thickness, color);
        line(center, top + glyph / 2, left + inset, top + glyph - 1 - inset, thickness, color);
        line(center, top + glyph / 2, left + glyph - 1 - inset, top + glyph - 1 - inset, thickness, color);
        line(left + inset, top + inset, left + glyph - 1 - inset, top + inset, thickness, color);
        line(left + inset, top + glyph - 1 - inset, left + glyph - 1 - inset, top + glyph - 1 - inset, thickness, color);
    }
    return true;
}

void Canvas::line(std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2, std::int64_t width, Rgb rgb) {
    width = std::max<std::int64_t>(width, 1);
    if (y1 == y2) {
        std::int64_t lo = y1 - (width - 1) / 2, hi = y1 + width / 2;
        auto [xa, xb] = std::minmax(x1, x2);
        fill_rect(xa, lo, xb - xa + 1, hi - lo + 1, rgb, 255);
    } else if (x1 == x2) {
        std::int64_t lo = x1 - (width - 1) / 2, hi = x1 + width / 2;
        auto [ya, yb] = std::minmax(y1, y2);
        fill_rect(lo, ya, hi - lo + 1, yb - ya + 1, rgb, 255);
    } else {
        std::int64_t steps = std::max<std::int64_t>(std::max(std::llabs(x2 - x1), std::llabs(y2 - y1)), 1);
        for (std::int64_t i = 0; i <= steps; ++i) {
            std::int64_t x = x1 + (x2 - x1) * i / steps;
            std::int64_t y = y1 + (y2 - y1) * i / steps;
            for (std::int64_t wy = 0; wy < width; ++wy) put(x, y + wy, rgb, 255);
        }
    }
}

void Canvas::put(std::int64_t x, std::int64_t y, Rgb rgb, std::uint8_t alpha) {
    if (x < 0 || y < 0 || x >= std::int64_t(img_.width) || y >= std::int64_t(img_.height)) return;
    img_.put(std::uint32_t(x), std::uint32_t(y), {rgb[0], rgb[1], rgb[2], alpha});
}

RgbaImage Canvas::color_block(std::int64_t w, std::int64_t h, Rgb rgb) {
    return RgbaImage(std::uint32_t(std::max<std::int64_t>(w, 0)), std::uint32_t(std::max<std::int64_t>(h, 0)),
                     Rgba{rgb[0], rgb[1], rgb[2], 255});
}

RgbaImage Canvas::c_block_grad(std::int64_t w, std::int64_t h, Rgb start, Rgb end, std::uint8_t alpha,
                               bool enable_grad) {
    if (!enable_grad) return color_block(w, h, start);
    return gradient_block(w, h, start, end, alpha);
}

void Canvas::draw_block(std::int64_t x, std::int64_t y, std::int64_t w, std::int64_t h, Rgb start, Rgb end,
                        std::uint8_t alpha, bool enable_grad) {
    if (!enable_grad) {
        fill_rect(x, y, w, h, start, 255);
        return;
    }
    // alpha_composite(gradient_block(...), x, y) without building the block:
    // overlay()'s bounds, and each row's pixel computed as gradient_block
    // does.
    const std::int64_t tw = std::uint32_t(std::max<std::int64_t>(w, 0));
    const std::int64_t th = std::uint32_t(std::max<std::int64_t>(h, 0));
    if (tw == 0 || th == 0) return;
    const std::int64_t bw = img_.width, bh = img_.height;
    if (x > bw || y > bh || x + tw <= 0 || y + th <= 0) return;
    const auto max_x = std::clamp<std::int64_t>(x + tw, 0, bw);
    const auto max_y = std::clamp<std::int64_t>(y + th, 0, bh);
    const auto ox = std::clamp<std::int64_t>(x, 0, bw);
    const auto oy = std::clamp<std::int64_t>(y, 0, bh);
    const auto ty = std::clamp<std::int64_t>(-y, 0, th);
    if (alpha == 0 || max_x <= ox) return;
    auto chan = [](std::uint8_t s, std::uint8_t e, float t) {
        float v = float(s) + (float(e) - float(s)) * t;
        return std::uint8_t(std::int64_t(v) & 0xFF);
    };
    const std::size_t n = std::size_t(max_x - ox);
    for (std::int64_t j = 0; j < max_y - oy; ++j) {
        float t = float(ty + j) / float(th);
        const std::uint8_t px[4] = {chan(start[0], end[0], t), chan(start[1], end[1], t), chan(start[2], end[2], t),
                                    alpha};
        std::uint8_t* d = img_.at(std::uint32_t(ox), std::uint32_t(oy + j));
        if (alpha == 255) {
            fill_pixels(d, n, px);
        } else {
            for (std::size_t i = 0; i < n; ++i) blend_pixel(d + 4 * i, px);
        }
    }
}

RgbaImage Canvas::gradient_block(std::int64_t w64, std::int64_t h64, Rgb start, Rgb end, std::uint8_t alpha) {
    auto w = std::uint32_t(std::max<std::int64_t>(w64, 0)), h = std::uint32_t(std::max<std::int64_t>(h64, 0));
    RgbaImage img(w, h);
    if (w == 0 || h == 0) return img;
    auto chan = [](std::uint8_t s, std::uint8_t e, float t) {
        float v = float(s) + (float(e) - float(s)) * t;
        // `as i64 as u8`: truncate, then wrap.
        return std::uint8_t(std::int64_t(v) & 0xFF);
    };
    for (std::uint32_t y = 0; y < h; ++y) {
        float t = float(y) / float(h);
        Rgba px{chan(start[0], end[0], t), chan(start[1], end[1], t), chan(start[2], end[2], t), alpha};
        for (std::uint32_t x = 0; x < w; ++x) img.put(x, y, px);
    }
    return img;
}

// ---------------------------------------------------------------- text.rs

void TextBounds::include(TextBounds other) {
    if (top == bottom) {
        *this = other;
    } else if (other.top < other.bottom) {
        top = std::min(top, other.top);
        bottom = std::max(bottom, other.bottom);
    }
}

namespace {

bool is_ascii(std::string_view text) {
    for (unsigned char c : text) {
        if (c >= 0x80) return false;
    }
    return true;
}

std::string_view strip_cr(std::string_view text) {
    if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
    return text;
}

std::optional<TextSprite> load_sprite(const EmojiSource& source, std::string_view text, std::uint32_t width) {
    auto path = source.get_file_path(text);
    if (!path) return std::nullopt;
    auto asset = image_asset(*path);
    if (!asset) return std::nullopt;
    const auto& orig = asset->original;
    const float height =
        std::ceil(float(orig.height) / float(std::max<std::uint32_t>(orig.width, 1)) * float(width));
    auto bitmap = resized_asset(asset, width, std::uint32_t(height));
    std::optional<std::int64_t> top;
    std::int64_t last = 0;
    for (std::uint32_t y = 0; y < bitmap->height; ++y) {
        const std::uint8_t* row = bitmap->at(0, y);
        bool any = false;
        for (std::uint32_t x = 0; x < bitmap->width; ++x) {
            if (row[x * 4 + 3] != 0) {
                any = true;
                break;
            }
        }
        if (!any) continue;
        if (!top) top = y;
        last = y;
    }
    if (!top) return std::nullopt;
    return TextSprite{std::move(bitmap), TextBounds{*top, last + 1}};
}

std::int64_t block_height(const std::vector<TextLine>& lines, std::int64_t spacing) {
    std::int64_t sum = 0;
    for (const auto& l : lines) sum += l.height;
    const std::int64_t gaps = lines.empty() ? 0 : std::int64_t(lines.size()) - 1;
    return sum + gaps * spacing;
}

}  // namespace

TextBounds TextMetrics::bounds(const KoiFont& font, std::string_view text) {
    TextBounds out;
    for (char32_t ch : utf8_decode(text)) {
        auto it = glyphs_.find(ch);
        if (it == glyphs_.end()) {
            TextBounds glyph;
            if (auto rect = font.px_bounds(ch, 0.0f, 0.0f)) {
                glyph = TextBounds{std::int64_t(rect->min_y), std::int64_t(rect->max_y)};
            }
            it = glyphs_.emplace(ch, glyph).first;
        }
        out.include(it->second);
    }
    return out;
}

std::vector<TextLine> TextMetrics::lines(std::string_view text, const KoiFont& font, const TextOpts& opts) {
    if (is_ascii(text) && text.find('\n') == std::string_view::npos) {
        std::string_view body = strip_cr(text);
        TextBounds b = bounds(font, body);
        TextLine line;
        line.runs.push_back(TextRun{TextRun::Kind::Text, std::string(body), {}, {}});
        line.text = b;
        line.height = b.height();
        return {std::move(line)};
    }
    std::vector<TextLine> out;
    for (auto& nodes : to_nodes(text)) {
        TextLine line;
        for (auto& node : nodes) {
            if (node.is_emoji) {
                auto it = sprites_.find(node.content);
                if (it == sprites_.end()) {
                    std::optional<TextSprite> sprite;
                    if (opts.emoji_source) {
                        sprite = load_sprite(*opts.emoji_source, node.content,
                                             std::uint32_t(std::max<std::int64_t>(font.size(), 1)));
                    }
                    it = sprites_.emplace(node.content, std::move(sprite)).first;
                }
                if (it->second) {
                    line.height = std::max(line.height, it->second->bounds.height());
                    line.runs.push_back(TextRun{TextRun::Kind::Emoji, {}, *it->second, {}});
                } else {
                    TextBounds b = bounds(font, node.content);
                    line.height = std::max(line.height, b.height());
                    line.runs.push_back(TextRun{TextRun::Kind::Fallback, std::move(node.content), {}, b});
                }
            } else {
                line.text.include(bounds(font, node.content));
                line.runs.push_back(TextRun{TextRun::Kind::Text, std::move(node.content), {}, {}});
            }
        }
        line.height = std::max(line.height, line.text.height());
        if (line.height == 0) line.height = font.size();
        out.push_back(std::move(line));
    }
    return out;
}

std::int64_t TextMetrics::height(std::string_view text, const KoiFont& font, const TextOpts& opts) {
    if (is_ascii(text) && text.find('\n') == std::string_view::npos) return bounds(font, text).height();
    return block_height(lines(text, font, opts), opts.spacing);
}

void Canvas::draw_text(std::int64_t x, std::int64_t y, std::string_view text, Rgb fill, const KoiFont& font,
                       const TextOpts& opts) {
    TextMetrics metrics;
    paint_lines(x, y, metrics.lines(text, font, opts), fill, font, opts, false);
}

void Canvas::draw_centered(std::int64_t x, std::int64_t center, std::string_view text, Rgb fill,
                           const KoiFont& font, const TextOpts& opts, TextMetrics& metrics) {
    if (opts.frame_index < 0 && is_ascii(text) && text.find('\n') == std::string_view::npos) {
        std::string_view body = strip_cr(text);
        const std::int64_t baseline = metrics.bounds(font, body).origin(center) + opts.font_offset_y;
        draw_str(x, baseline, body, fill, font, 0.0f);
        return;
    }
    auto lines = metrics.lines(text, font, opts);
    const std::int64_t top = center - block_height(lines, opts.spacing) / 2;
    paint_lines(x, top, lines, fill, font, opts, true);
}

void Canvas::paint_lines(std::int64_t x, std::int64_t top, const std::vector<TextLine>& lines, Rgb fill,
                         const KoiFont& font, const TextOpts& opts, bool centered) {
    const float ascent = centered ? 0.0f : font.ascent();
    for (const auto& line : lines) {
        std::int64_t pen = x;
        const std::int64_t center = top + line.height / 2;
        const std::int64_t y = (centered ? line.text.origin(center) : top) + opts.font_offset_y;
        auto emoji_y = [&](TextBounds b) { return (centered ? b.origin(center) : top) + opts.emoji_offset_y; };
        for (const auto& run : line.runs) {
            switch (run.kind) {
                case TextRun::Kind::Text:
                    if (opts.frame_index >= 0) {
                        std::size_t idx = 0;
                        for (char32_t ch : utf8_decode(run.text)) {
                            std::string one;
                            utf8_append(one, ch);
                            draw_str(pen, y, one, frame_color(opts.frame_index, idx), font, ascent);
                            pen += std::int64_t(font.h_advance(ch));
                            ++idx;
                        }
                    } else {
                        draw_str(pen, y, run.text, fill, font, ascent);
                        pen += font.text_width(run.text);
                    }
                    break;
                case TextRun::Kind::Fallback:
                    draw_str(pen, emoji_y(run.bounds), run.text, fill, font, ascent);
                    pen += font.text_width(run.text);
                    break;
                case TextRun::Kind::Emoji: {
                    const std::int64_t left = pen + opts.emoji_offset_x;
                    const std::int64_t ey = emoji_y(run.sprite.bounds);
                    if (opts.invert_emoji) {
                        RgbaImage inv = *run.sprite.bitmap;
                        for (std::size_t i = 0; i < inv.data.size(); i += 4) {
                            inv.data[i] = 255 - inv.data[i];
                            inv.data[i + 1] = 255 - inv.data[i + 1];
                            inv.data[i + 2] = 255 - inv.data[i + 2];
                        }
                        paste_masked(inv, left, ey);
                    } else {
                        paste_masked(*run.sprite.bitmap, left, ey);
                    }
                    pen += std::int64_t(run.sprite.bitmap->width);
                    break;
                }
            }
        }
        top += opts.spacing + (centered ? line.height : font.size());
    }
}

void Canvas::draw_str(std::int64_t x, std::int64_t y, std::string_view text, Rgb fill, const KoiFont& font,
                      float ascent) {
    float pen_x = float(x);
    const float baseline = float(y) + ascent;
    const auto w = std::int64_t(img_.width), h = std::int64_t(img_.height);
    for (char32_t ch : utf8_decode(text)) {
        if (auto g = font.rasterize(ch, pen_x, baseline)) {
            // Same pixels and order as walking cov[] linearly, minus the ones
            // outside the image; a pixel already equal to fill stays equal.
            const auto gw = std::int64_t(g->w), gh = std::int64_t(g->h);
            const std::int64_t r0 = std::max<std::int64_t>(0, -g->oy), r1 = std::min(gh, h - g->oy);
            const std::int64_t c0 = std::max<std::int64_t>(0, -g->ox), c1 = std::min(gw, w - g->ox);
            const float* cov = g->cov->data();
            for (std::int64_t row = r0; c0 < c1 && row < r1; ++row) {
                const float* crow = cov + row * gw;
                auto* d = img_.at(std::uint32_t(g->ox + c0), std::uint32_t(g->oy + row));
                for (std::int64_t col = c0; col < c1; ++col, d += 4) {
                    const float c = crow[col];
                    if (c <= 0.0f) continue;
                    if (d[0] == fill[0] && d[1] == fill[1] && d[2] == fill[2]) continue;
                    if (c == 1.0f) {
                        // blend_channel(d, fill, 1.0) is fill; skips three roundf calls.
                        d[0] = fill[0];
                        d[1] = fill[1];
                        d[2] = fill[2];
                        continue;
                    }
                    for (int k = 0; k < 3; ++k) d[k] = blend_channel(d[k], fill[k], c);
                }
            }
        }
        pen_x += font.h_advance(ch);
    }
}

void Canvas::draw_str_rgba(std::int64_t x, std::int64_t y, std::string_view text, Rgb fill, std::uint8_t alpha,
                           const KoiFont& font, float ascent) {
    float pen_x = float(x);
    const float baseline = float(y) + ascent;
    const auto w = std::int64_t(img_.width), h = std::int64_t(img_.height);
    for (char32_t ch : utf8_decode(text)) {
        if (auto g = font.rasterize(ch, pen_x, baseline)) {
            for (std::size_t i = 0; i < g->w * g->h; ++i) {
                float c = (*g->cov)[i];
                if (c <= 0.0f) continue;
                std::int64_t px = g->ox + std::int64_t(i % g->w), py = g->oy + std::int64_t(i / g->w);
                if (px < 0 || py < 0 || px >= w || py >= h) continue;
                float sa = std::clamp(c * float(alpha), 0.0f, 255.0f);
                if (sa <= 0.0f) continue;
                auto* d = img_.at(std::uint32_t(px), std::uint32_t(py));
                float da = float(d[3]);
                float out_a = sa + da * (1.0f - sa / 255.0f);
                if (out_a <= 0.0f) continue;
                for (int k = 0; k < 3; ++k) {
                    float b = (float(fill[k]) * sa + float(d[k]) * da * (1.0f - sa / 255.0f)) / out_a;
                    d[k] = std::uint8_t(std::clamp(std::round(b), 0.0f, 255.0f));
                }
                d[3] = std::uint8_t(std::clamp(std::round(out_a), 0.0f, 255.0f));
            }
        }
        pen_x += font.h_advance(ch);
    }
}

std::vector<std::uint8_t> Canvas::to_rgb() const {
    std::vector<std::uint8_t> out(std::size_t(img_.width) * img_.height * 3);
    for (std::size_t i = 0, j = 0; i < img_.data.size(); i += 4, j += 3) {
        out[j] = img_.data[i];
        out[j + 1] = img_.data[i + 1];
        out[j + 2] = img_.data[i + 2];
    }
    return out;
}

void Canvas::invert_rgb() {
    for (std::size_t i = 0; i < img_.data.size(); i += 4) {
        img_.data[i] = 255 - img_.data[i];
        img_.data[i + 1] = 255 - img_.data[i + 1];
        img_.data[i + 2] = 255 - img_.data[i + 2];
    }
}

void Canvas::quantize_256() {
    NeuQuant nq(10, 256, img_.data);
    auto cmap = nq.color_map_rgba();
    RgbaImage out(img_.width, img_.height);
    for (std::size_t i = 0; i < img_.data.size(); i += 4) {
        std::size_t idx = nq.index_of(&img_.data[i]);
        std::memcpy(&out.data[i], &cmap[idx * 4], 4);
    }
    img_ = std::move(out);
}

void Canvas::round_corners(std::uint32_t radius) {
    const std::uint32_t w = img_.width, h = img_.height;
    const std::uint32_t r = std::min({radius, w / 2, h / 2});
    for (std::uint32_t y = 0; y < r; ++y) {
        double dy = double(r - y) - 0.5;
        for (std::uint32_t x = 0; x < r; ++x) {
            double dx = double(r - x) - 0.5;
            double coverage = std::clamp(double(r) + 0.5 - std::hypot(dx, dy), 0.0, 1.0);
            if (coverage >= 1.0) break;
            const std::uint32_t pts[4][2] = {{x, y}, {w - 1 - x, y}, {x, h - 1 - y}, {w - 1 - x, h - 1 - y}};
            for (const auto& p : pts) {
                auto* a = img_.at(p[0], p[1]) + 3;
                *a = std::uint8_t(std::round(double(*a) * coverage));
            }
        }
    }
}

}  // namespace koipy::exporter

namespace koipy::exporter {

RgbaImage rotate_bilinear(const RgbaImage& src, float angle_deg, Rgba fill) {
    const float w = float(src.width), h = float(src.height);
    const float theta = angle_deg * (3.14159265358979323846f / 180.0f);
    const float sin_t = std::sin(theta), cos_t = std::cos(theta);
    auto to_u32 = [](float v) { return v >= 4294967295.0f ? UINT32_MAX : std::uint32_t(v); };
    const std::uint32_t nw = to_u32(std::max(std::ceil(w * std::fabs(cos_t) + h * std::fabs(sin_t)), 1.0f));
    const std::uint32_t nh = to_u32(std::max(std::ceil(w * std::fabs(sin_t) + h * std::fabs(cos_t)), 1.0f));
    const float cx_in = w / 2.0f, cy_in = h / 2.0f;
    const float cx_out = float(nw) / 2.0f, cy_out = float(nh) / 2.0f;
    RgbaImage out(nw, nh, fill);
    auto sample = [&](std::int64_t px, std::int64_t py) -> Rgba {
        if (px < 0 || py < 0 || px >= std::int64_t(w) || py >= std::int64_t(h)) return fill;
        return src.get(std::uint32_t(px), std::uint32_t(py));
    };
    for (std::uint32_t oy = 0; oy < nh; ++oy) {
        for (std::uint32_t ox = 0; ox < nw; ++ox) {
            const float dx = float(ox) - cx_out, dy = float(oy) - cy_out;
            const float sx = cos_t * dx + sin_t * dy + cx_in;
            const float sy = -sin_t * dx + cos_t * dy + cy_in;
            if (sx < -1.0f || sy < -1.0f || sx > w || sy > h) continue;
            const float x0 = std::floor(sx), y0 = std::floor(sy);
            const float fx = sx - x0, fy = sy - y0;
            const auto ix = std::int64_t(x0), iy = std::int64_t(y0);
            const Rgba p00 = sample(ix, iy), p10 = sample(ix + 1, iy), p01 = sample(ix, iy + 1),
                       p11 = sample(ix + 1, iy + 1);
            Rgba mixed{};
            for (int c = 0; c < 4; ++c) {
                const float top = float(p00[c]) * (1.0f - fx) + float(p10[c]) * fx;
                const float bot = float(p01[c]) * (1.0f - fx) + float(p11[c]) * fx;
                mixed[c] = std::uint8_t(std::clamp(std::round(top * (1.0f - fy) + bot * fy), 0.0f, 255.0f));
            }
            out.put(ox, oy, mixed);
        }
    }
    return out;
}

}  // namespace koipy::exporter
