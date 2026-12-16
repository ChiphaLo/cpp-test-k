// Port of utils/src/logo/raster.rs and logo/contrast.rs.
#include <algorithm>
#include <cerrno>
#include <cfloat>
#include <cmath>
#include <system_error>

#include "koipy/error.hpp"
#include "koipy/export/logo.hpp"
#include "koipy/export/table.hpp"

namespace koipy::exporter::logo {

namespace fs = std::filesystem;

namespace {

// Rust `f as u32` (saturating, NaN to 0).
std::uint32_t sat_u32(double v) {
    if (!(v > 0)) return 0;
    if (v >= 4294967295.0) return UINT32_MAX;
    return std::uint32_t(v);
}

void put(RgbaImage& img, std::int64_t x, std::int64_t y, Rgba color) {
    if (x < 0 || y < 0 || x >= std::int64_t(img.width) || y >= std::int64_t(img.height)) return;
    img.put(std::uint32_t(x), std::uint32_t(y), color);
}

void quadrant(RgbaImage& img, std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2,
              std::int64_t radius, bool left, bool top, Rgba color) {
    const std::int64_t cx = left ? x1 + radius : x2 - radius;
    const std::int64_t cy = top ? y1 + radius : y2 - radius;
    for (std::int64_t y = y1; y < y2; ++y)
        for (std::int64_t x = x1; x < x2; ++x) {
            const auto dx = float(x - cx), dy = float(y - cy);
            if (std::sqrt(dx * dx + dy * dy) <= float(radius)) put(img, x, y, color);
        }
}

void hline(RgbaImage& img, std::int64_t x1, std::int64_t y, std::int64_t x2, Rgba c) {
    for (std::int64_t x = x1; x <= x2; ++x) put(img, x, y, c);
}
void vline(RgbaImage& img, std::int64_t x, std::int64_t y1, std::int64_t y2, Rgba c) {
    for (std::int64_t y = y1; y <= y2; ++y) put(img, x, y, c);
}

void arc_border(RgbaImage& img, std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2,
                std::int64_t radius, std::int64_t inset, Rgba color, bool left, bool top) {
    if (radius <= 0) return;
    const std::int64_t cx = left ? x2 - radius : x1 + radius;
    const std::int64_t cy = top ? y2 - radius : y1 + radius;
    const auto outer = float(radius - inset);
    const auto inner = float(std::max<std::int64_t>(radius - inset - 1, 0));
    for (std::int64_t y = y1; y < y2; ++y)
        for (std::int64_t x = x1; x < x2; ++x) {
            const auto dx = float(x - cx), dy = float(y - cy);
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist <= outer && dist > inner) put(img, x, y, color);
        }
}

void draw_rounded_border(RgbaImage& img, std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2,
                         std::int64_t radius, std::int64_t width, Rgba color) {
    for (std::int64_t i = 0; i < width; ++i) {
        const std::int64_t a = x1 + i, b = y1 + i, c = x2 - i, d = y2 - i;
        const std::int64_t r = std::max<std::int64_t>(radius - i, 0);
        hline(img, a + r, b, c - r, color);
        hline(img, a + r, d, c - r, color);
        vline(img, a, b + r, d - r, color);
        vline(img, c, b + r, d - r, color);
        arc_border(img, a, b, a + 2 * r, b + 2 * r, r, i, color, true, true);
        arc_border(img, c - 2 * r, b, c, b + 2 * r, r, i, color, false, true);
        arc_border(img, a, d - 2 * r, a + 2 * r, d, r, i, color, true, false);
        arc_border(img, c - 2 * r, d - 2 * r, c, d, r, i, color, false, false);
    }
}

double luminance(Rgb rgb) { return 0.2126 * double(rgb[0]) + 0.7152 * double(rgb[1]) + 0.0722 * double(rgb[2]); }

double average_logo_luminance(const RgbaImage& img) {
    double total = 0.0;
    std::int64_t total_alpha = 0;
    for (std::size_t i = 0; i < img.data.size(); i += 4) {
        const std::uint8_t a = img.data[i + 3];
        if (a == 0) continue;
        total += luminance({img.data[i], img.data[i + 1], img.data[i + 2]}) * double(a);
        total_alpha += a;
    }
    return total_alpha == 0 ? 0.0 : total / double(total_alpha);
}

}  // namespace

namespace raster {

void polygon(RgbaImage& img, const std::vector<std::pair<float, float>>& pts, Rgba color) {
    if (pts.size() < 2) return;
    const std::uint32_t w = img.width, h = img.height;
    float lo = FLT_MAX, hi = -FLT_MAX;
    for (const auto& p : pts) lo = std::fmin(lo, p.second), hi = std::fmax(hi, p.second);
    const float min_y = std::fmax(std::floor(lo), 0.0f);
    const float max_y = std::fmin(std::ceil(hi), float(h));
    std::vector<float> xs;
    for (std::uint32_t py = sat_u32(min_y); py < sat_u32(max_y); ++py) {
        const float cy = float(py) + 0.5f;
        xs.clear();
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const auto [x1, y1] = pts[i];
            const auto [x2, y2] = pts[(i + 1) % pts.size()];
            if (y1 == y2) continue;
            if (cy >= std::fmin(y1, y2) && cy < std::fmax(y1, y2)) xs.push_back(x1 + (cy - y1) / (y2 - y1) * (x2 - x1));
        }
        std::stable_sort(xs.begin(), xs.end(), [](float a, float b) { return a < b; });
        for (std::size_t i = 0; i + 1 < xs.size(); i += 2) {
            const std::uint32_t x0 = sat_u32(std::fmax(std::ceil(xs[i]), 0.0f));
            const std::int64_t fl = std::isnan(xs[i + 1]) ? 0 : std::int64_t(std::floor(xs[i + 1]));
            const std::int64_t x1 = std::min<std::int64_t>(fl, std::int64_t(w) - 1);
            const auto last = std::uint32_t(std::max<std::int64_t>(x1, 0));
            for (std::uint64_t x = x0; x <= last; ++x)
                if (std::int64_t(x) < std::int64_t(w)) img.put(std::uint32_t(x), py, color);
        }
    }
}

void ellipse(RgbaImage& img, double x1, double y1, double x2, double y2, Rgba color) {
    const double cx = (x1 + x2) / 2.0, cy = (y1 + y2) / 2.0;
    const double rx = std::fabs((x2 - x1) / 2.0), ry = std::fabs((y2 - y1) / 2.0);
    if (rx <= 0.0 || ry <= 0.0) return;
    const std::uint32_t min_x = sat_u32(std::fmax(std::floor(cx - rx), 0.0));
    const std::uint32_t max_x = sat_u32(std::fmin(std::ceil(cx + rx), double(img.width)));
    const std::uint32_t min_y = sat_u32(std::fmax(std::floor(cy - ry), 0.0));
    const std::uint32_t max_y = sat_u32(std::fmin(std::ceil(cy + ry), double(img.height)));
    for (std::uint32_t py = min_y; py < max_y; ++py) {
        const double dy = (double(py) + 0.5 - cy) / ry;
        for (std::uint32_t px = min_x; px < max_x; ++px) {
            const double dx = (double(px) + 0.5 - cx) / rx;
            if (dx * dx + dy * dy <= 1.0) img.put(px, py, color);
        }
    }
}

void line(RgbaImage& img, const std::vector<std::pair<double, double>>& points, double width, Rgba color) {
    if (points.size() < 2) return;
    const double half = std::fmax(width / 2.0, 0.0);
    for (std::size_t s = 0; s + 1 < points.size(); ++s) {
        const auto [x1, y1] = points[s];
        const auto [x2, y2] = points[s + 1];
        const std::uint32_t min_x = sat_u32(std::fmax(std::floor(std::fmin(x1, x2) - half), 0.0));
        const std::uint32_t max_x = sat_u32(std::fmin(std::ceil(std::fmax(x1, x2) + half), double(img.width)));
        const std::uint32_t min_y = sat_u32(std::fmax(std::floor(std::fmin(y1, y2) - half), 0.0));
        const std::uint32_t max_y = sat_u32(std::fmin(std::ceil(std::fmax(y1, y2) + half), double(img.height)));
        const double dx = x2 - x1, dy = y2 - y1;
        const double len2 = dx * dx + dy * dy;
        for (std::uint32_t py = min_y; py < max_y; ++py)
            for (std::uint32_t px = min_x; px < max_x; ++px) {
                const double fx = double(px) + 0.5, fy = double(py) + 0.5;
                const double t = len2 > 0.0 ? std::clamp(((fx - x1) * dx + (fy - y1) * dy) / len2, 0.0, 1.0) : 0.0;
                const double ex = fx - (x1 + t * dx), ey = fy - (y1 + t * dy);
                if (ex * ex + ey * ey <= half * half) img.put(px, py, color);
            }
    }
}

void rounded_rectangle(RgbaImage& img, std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2,
                       std::int64_t radius, std::optional<Rgba> fill, std::optional<Rgba> outline,
                       std::int64_t width) {
    radius = std::max<std::int64_t>(radius, 0);
    if (fill) {
        const Rgba c = *fill;
        fill_rect(img, x1 + radius, y1, x2 - radius, y2, c);
        fill_rect(img, x1, y1 + radius, x2, y2 - radius, c);
        quadrant(img, x1, y1, x1 + radius, y1 + radius, radius, true, true, c);
        quadrant(img, x2 - radius, y1, x2, y1 + radius, radius, false, true, c);
        quadrant(img, x1, y2 - radius, x1 + radius, y2, radius, true, false, c);
        quadrant(img, x2 - radius, y2 - radius, x2, y2, radius, false, false, c);
    }
    if (outline) draw_rounded_border(img, x1, y1, x2, y2, radius, std::max<std::int64_t>(width, 1), *outline);
}

void fill_rect(RgbaImage& img, std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2, Rgba color) {
    // Clip first: equivalent to calling put() for every pixel.
    x1 = std::max<std::int64_t>(x1, 0), y1 = std::max<std::int64_t>(y1, 0);
    x2 = std::min<std::int64_t>(x2, img.width), y2 = std::min<std::int64_t>(y2, img.height);
    for (std::int64_t y = y1; y < y2; ++y)
        for (std::int64_t x = x1; x < x2; ++x) img.put(std::uint32_t(x), std::uint32_t(y), color);
}

RgbaImage max_filter_alpha(const RgbaImage& img, std::uint32_t size) {
    const auto w = std::int64_t(img.width), h = std::int64_t(img.height);
    const auto k = std::int64_t(size / 2);
    RgbaImage out(img.width, img.height);
    for (std::int64_t y = 0; y < h; ++y)
        for (std::int64_t x = 0; x < w; ++x) {
            std::uint8_t m = 0;
            for (std::int64_t dy = -k; dy <= k; ++dy)
                for (std::int64_t dx = -k; dx <= k; ++dx) {
                    const std::int64_t sx = x + dx, sy = y + dy;
                    if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                    m = std::max(m, img.at(std::uint32_t(sx), std::uint32_t(sy))[3]);
                }
            const auto* p = img.at(std::uint32_t(x), std::uint32_t(y));
            out.put(std::uint32_t(x), std::uint32_t(y), {p[0], p[1], p[2], m});
        }
    return out;
}

RgbaImage vertical_gradient(std::uint32_t width, std::uint32_t height, Rgba top, Rgba bottom) {
    RgbaImage img(std::max<std::uint32_t>(width, 1), std::max<std::uint32_t>(height, 1));
    for (std::uint32_t y = 0; y < img.height; ++y) {
        const double t = double(y) / double(std::max<std::uint32_t>(height, 1));
        auto blend = [t](std::uint8_t a, std::uint8_t b) {
            const double v = std::round(double(a) * (1.0 - t) + double(b) * t);
            return std::uint8_t(std::clamp(v, 0.0, 255.0));
        };
        const Rgba px{blend(top[0], bottom[0]), blend(top[1], bottom[1]), blend(top[2], bottom[2]),
                      blend(top[3], bottom[3])};
        for (std::uint32_t x = 0; x < img.width; ++x) img.put(x, y, px);
    }
    return img;
}

RgbaImage mirror(const RgbaImage& img) {
    RgbaImage out(img.width, img.height);
    for (std::uint32_t y = 0; y < img.height; ++y)
        for (std::uint32_t x = 0; x < img.width; ++x) out.put(img.width - 1 - x, y, img.get(x, y));
    return out;
}

RgbaImage resize_lanczos(const RgbaImage& img, std::uint32_t w, std::uint32_t h) {
    return resize_catmull_rom(img, std::max<std::uint32_t>(w, 1), std::max<std::uint32_t>(h, 1));
}

RgbaImage load_png(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) throw Error::io(path.string(), ENOENT);
    auto img = load_png_file(path);
    if (!img) throw Error::io(path.string(), EINVAL);
    return std::move(*img);
}

void save_png(const RgbaImage& img, const fs::path& path) { save_png_file(img, path); }

}  // namespace raster

bool is_light_color(std::string_view color) { return luminance(getrgb(color)) > 128.0; }

std::string pick_contrast_color(std::string_view background, std::string_view light, std::string_view dark) {
    return std::string(is_light_color(background) ? dark : light);
}

std::string pick_contrast_color_safe(std::optional<std::string_view> background, std::string_view def,
                                     std::string_view light, std::string_view dark) {
    if (!background || background->empty()) return std::string(def);
    try {
        return pick_contrast_color(*background, light, dark);
    } catch (const Error&) {
        return std::string(def);
    }
}

RgbaImage add_contrast_outline(const RgbaImage& img, std::string_view background) {
    const std::int64_t stroke =
        std::max<std::int64_t>(std::int64_t(double(std::min(img.width, img.height)) * 0.008), 1);
    const auto kernel = std::uint32_t(stroke * 2 + 1);
    const RgbaImage expanded = raster::max_filter_alpha(img, kernel);
    const Rgb oc = getrgb(pick_contrast_color(background, "#FFFFFF", "#000000"));
    RgbaImage base(img.width, img.height);
    for (std::size_t i = 0; i < img.data.size(); i += 4) {
        const std::int64_t d = std::max<std::int64_t>(std::int64_t(expanded.data[i + 3]) - img.data[i + 3], 0);
        base.data[i] = oc[0];
        base.data[i + 1] = oc[1];
        base.data[i + 2] = oc[2];
        base.data[i + 3] = std::uint8_t(std::min<std::int64_t>(std::int64_t(double(d) * 1.6), 255));
    }
    overlay(base, img, 0, 0);
    return base;
}

RgbaImage ensure_contrast(const RgbaImage& img, std::optional<std::string_view> background) {
    if (!background || background->empty()) return img;
    double bg_lum;
    try {
        bg_lum = luminance(getrgb(*background));
    } catch (const Error&) {
        return img;
    }
    if (std::fabs(bg_lum - average_logo_luminance(img)) < 80.0) return add_contrast_outline(img, *background);
    return img;
}

}  // namespace koipy::exporter::logo
