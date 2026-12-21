// Ports of image 0.25 (imageops::sample, imageops::overlay, Rgba::blend) and
// color_quant 1.1 (NeuQuant), plus libpng based PNG I/O.
#include "koipy/export/image.hpp"

#include <png.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>

#include "koipy/error.hpp"

namespace koipy::exporter {

RgbaImage::RgbaImage(std::uint32_t w, std::uint32_t h, Rgba px) : width(w), height(h) {
    const std::size_t n = std::size_t(w) * h * 4;
    if (px[0] == px[1] && px[1] == px[2] && px[2] == px[3]) {
        data.assign(n, px[0]);
        return;
    }
    // Fill one pixel, then keep doubling the filled prefix.
    data.resize(n);
    if (n == 0) return;
    std::memcpy(data.data(), px.data(), 4);
    for (std::size_t filled = 4; filled < n;) {
        std::size_t take = std::min(filled, n - filled);
        std::memcpy(data.data() + filled, data.data(), take);
        filled += take;
    }
}

namespace {

// bc_cubic_spline(x, 0.0, 0.5). powi expands to plain multiplies.
float catmullrom_kernel(float x) {
    const float b = 0.0f, c = 0.5f;
    float a = std::fabs(x);
    float k;
    if (a < 1.0f) {
        k = (12.0f - 9.0f * b - 6.0f * c) * (a * a * a) + (-18.0f + 12.0f * b + 6.0f * c) * (a * a) + (6.0f - 2.0f * b);
    } else if (a < 2.0f) {
        k = (-b - 6.0f * c) * (a * a * a) + (6.0f * b + 30.0f * c) * (a * a) + (-12.0f * b - 48.0f * c) * a +
            (8.0f * b + 24.0f * c);
    } else {
        k = 0.0f;
    }
    return k / 6.0f;
}

struct Weights {
    std::uint32_t left;
    std::vector<float> ws;
};

std::vector<Weights> sample_weights(std::uint32_t size, std::uint32_t new_size) {
    const float support = 2.0f;
    std::vector<Weights> out;
    out.reserve(new_size);
    float ratio = float(size) / float(new_size);
    float sratio = ratio < 1.0f ? 1.0f : ratio;
    float src_support = support * sratio;
    for (std::uint32_t o = 0; o < new_size; ++o) {
        float input = (float(o) + 0.5f) * ratio;
        auto left = std::int64_t(std::floor(input - src_support));
        left = std::clamp<std::int64_t>(left, 0, std::int64_t(size) - 1);
        auto right = std::int64_t(std::ceil(input + src_support));
        right = std::clamp<std::int64_t>(right, left + 1, std::int64_t(size));
        input = input - 0.5f;
        Weights w{std::uint32_t(left), {}};
        float sum = 0.0f;
        for (std::int64_t i = left; i < right; ++i) {
            float v = catmullrom_kernel((float(i) - input) / sratio);
            w.ws.push_back(v);
            sum += v;
        }
        for (auto& v : w.ws) v /= sum;
        out.push_back(std::move(w));
    }
    return out;
}

std::uint8_t float_nearest_u8(float v) {
    v = std::clamp(v, 0.0f, 255.0f);
    return std::uint8_t(std::round(v));
}

}  // namespace

RgbaImage resize_catmull_rom(const RgbaImage& src, std::uint32_t nw, std::uint32_t nh) {
    if (src.width == 0 || src.height == 0) return RgbaImage(nw, nh);
    if (nw == src.width && nh == src.height) return src;
    const std::uint32_t w = src.width, h = src.height;
    // vertical_sample into f32
    std::vector<float> tmp(std::size_t(w) * nh * 4);
    auto vw = sample_weights(h, nh);
    for (std::uint32_t oy = 0; oy < nh; ++oy) {
        const auto& wt = vw[oy];
        for (std::uint32_t x = 0; x < w; ++x) {
            float t[4] = {0, 0, 0, 0};
            for (std::size_t i = 0; i < wt.ws.size(); ++i) {
                const auto* p = src.at(x, wt.left + std::uint32_t(i));
                for (int c = 0; c < 4; ++c) t[c] += float(p[c]) * wt.ws[i];
            }
            float* d = &tmp[(std::size_t(oy) * w + x) * 4];
            for (int c = 0; c < 4; ++c) d[c] = t[c];
        }
    }
    // horizontal_sample back to u8
    RgbaImage out(nw, nh);
    if (nh == 0) return out;
    auto hw = sample_weights(w, nw);
    for (std::uint32_t ox = 0; ox < nw; ++ox) {
        const auto& wt = hw[ox];
        for (std::uint32_t y = 0; y < nh; ++y) {
            float t[4] = {0, 0, 0, 0};
            for (std::size_t i = 0; i < wt.ws.size(); ++i) {
                const float* p = &tmp[(std::size_t(y) * w + wt.left + i) * 4];
                for (int c = 0; c < 4; ++c) t[c] += p[c] * wt.ws[i];
            }
            auto* d = out.at(ox, y);
            for (int c = 0; c < 4; ++c) d[c] = float_nearest_u8(t[c]);
        }
    }
    return out;
}

void blend_pixel(std::uint8_t* bg, const std::uint8_t* fg) {
    if (fg[3] == 0) return;
    if (fg[3] == 255) {
        std::memcpy(bg, fg, 4);
        return;
    }
    const float m = 255.0f;
    float br = bg[0] / m, bgc = bg[1] / m, bb = bg[2] / m, ba = bg[3] / m;
    float fr = fg[0] / m, fgc = fg[1] / m, fb = fg[2] / m, fa = fg[3] / m;
    float af = ba + fa - ba * fa;
    if (af == 0.0f) return;
    float orr = fr * fa + br * ba * (1.0f - fa);
    float og = fgc * fa + bgc * ba * (1.0f - fa);
    float ob = fb * fa + bb * ba * (1.0f - fa);
    orr /= af;
    og /= af;
    ob /= af;
    bg[0] = std::uint8_t(m * orr);
    bg[1] = std::uint8_t(m * og);
    bg[2] = std::uint8_t(m * ob);
    bg[3] = std::uint8_t(m * af);
}

void overlay(RgbaImage& bottom, const RgbaImage& top, std::int64_t x, std::int64_t y) {
    const std::int64_t bw = bottom.width, bh = bottom.height, tw = top.width, th = top.height;
    if (x > bw || y > bh || x + tw <= 0 || y + th <= 0) return;
    auto max_x = std::clamp<std::int64_t>(x + tw, 0, bw);
    auto max_y = std::clamp<std::int64_t>(y + th, 0, bh);
    auto ox = std::clamp<std::int64_t>(x, 0, bw);
    auto oy = std::clamp<std::int64_t>(y, 0, bh);
    auto tx = std::clamp<std::int64_t>(-x, 0, tw);
    auto ty = std::clamp<std::int64_t>(-y, 0, th);
    for (std::int64_t j = 0; j < max_y - oy; ++j)
        for (std::int64_t i = 0; i < max_x - ox; ++i)
            blend_pixel(bottom.at(std::uint32_t(ox + i), std::uint32_t(oy + j)),
                        top.at(std::uint32_t(tx + i), std::uint32_t(ty + j)));
}

// ---- NeuQuant ----------------------------------------------------------------

namespace {
constexpr int kRadiusDec = 30;
constexpr int kAlphaBiasShift = 10;
constexpr int kInitAlpha = 1 << kAlphaBiasShift;
constexpr double kGamma = 1024.0;
constexpr double kBeta = 1.0 / kGamma;
constexpr double kBetaGamma = kBeta * kGamma;
constexpr std::size_t kPrimes[4] = {499, 491, 478, 503};
int clamp255(int a) { return a < 0 ? 0 : (a > 255 ? 255 : a); }
// f64::round() as i32 (saturating).
int round_i32(double v) {
    double r = std::round(v);
    if (std::isnan(r)) return 0;
    if (r >= 2147483647.0) return std::numeric_limits<int>::max();
    if (r <= -2147483648.0) return std::numeric_limits<int>::min();
    return int(r);
}
}  // namespace

NeuQuant::NeuQuant(int samplefac, std::size_t colors, const std::vector<std::uint8_t>& pixels)
    : netindex_(256, 0), samplefac_(samplefac), netsize_(colors) {
    double freq = 1.0 / double(netsize_);
    for (std::size_t i = 0; i < netsize_; ++i) {
        double tmp = double(i) * 256.0 / double(netsize_);
        double a = i < 16 ? double(i) * 16.0 : 255.0;
        network_.push_back({tmp, tmp, tmp, a});
        colormap_.push_back({0, 0, 0, 255});
        freq_.push_back(freq);
        bias_.push_back(0.0);
    }
    learn(pixels);
    build_colormap();
    build_netindex();
}

std::size_t NeuQuant::index_of(const std::uint8_t* p) const { return search_netindex(p[2], p[1], p[0], p[3]); }

std::vector<std::uint8_t> NeuQuant::color_map_rgba() const {
    std::vector<std::uint8_t> m;
    m.reserve(netsize_ * 4);
    for (const auto& c : colormap_) {
        m.push_back(std::uint8_t(c.r));
        m.push_back(std::uint8_t(c.g));
        m.push_back(std::uint8_t(c.b));
        m.push_back(std::uint8_t(c.a));
    }
    return m;
}

void NeuQuant::alter_neighbour(double alpha, int rad, int i, Neuron q) {
    int lo = std::max(i - rad, 0);
    int hi = std::min(i + rad, int(netsize_));
    int j = i + 1, k = i - 1, qq = 0;
    while (j < hi || k > lo) {
        double rad_sq = double(rad) * double(rad);
        double a = (alpha * (rad_sq - double(qq) * double(qq))) / rad_sq;
        ++qq;
        if (j < hi) {
            auto& p = network_[std::size_t(j)];
            p.b -= a * (p.b - q.b);
            p.g -= a * (p.g - q.g);
            p.r -= a * (p.r - q.r);
            p.a -= a * (p.a - q.a);
            ++j;
        }
        if (k > lo) {
            auto& p = network_[std::size_t(k)];
            p.b -= a * (p.b - q.b);
            p.g -= a * (p.g - q.g);
            p.r -= a * (p.r - q.r);
            p.a -= a * (p.a - q.a);
            --k;
        }
    }
}

int NeuQuant::contest(double b, double g, double r, double a) {
    double bestd = std::numeric_limits<double>::max();
    double bestbiasd = bestd;
    int bestpos = -1, bestbiaspos = -1;
    for (std::size_t i = 0; i < netsize_; ++i) {
        double biased = bestbiasd + bias_[i];
        const auto& n = network_[i];
        double dist = std::fabs(n.b - b);
        dist += std::fabs(n.r - r);
        if (dist < bestd || dist < biased) {
            dist += std::fabs(n.g - g);
            dist += std::fabs(n.a - a);
            if (dist < bestd) {
                bestd = dist;
                bestpos = int(i);
            }
            double biasdist = dist - bias_[i];
            if (biasdist < bestbiasd) {
                bestbiasd = biasdist;
                bestbiaspos = int(i);
            }
        }
        freq_[i] -= kBeta * freq_[i];
        bias_[i] += kBetaGamma * freq_[i];
    }
    if (bestpos >= 0) {
        freq_[std::size_t(bestpos)] += kBeta;
        bias_[std::size_t(bestpos)] -= kBetaGamma;
    }
    return bestbiaspos < 0 ? 0 : bestbiaspos;
}

void NeuQuant::learn(const std::vector<std::uint8_t>& pixels) {
    int initrad = int(netsize_) / 8;
    const int radiusbiasshift = 6;
    const int radiusbias = 1 << radiusbiasshift;
    int bias_radius = initrad * radiusbias;
    int alphadec = 30 + ((samplefac_ - 1) / 3);
    std::size_t lengthcount = pixels.size() / 4;
    std::size_t samplepixels = lengthcount / std::size_t(samplefac_);
    std::size_t n_cycles = (netsize_ >> 1) <= 100 ? 100 : (netsize_ >> 1);
    std::size_t delta = samplepixels / n_cycles;
    if (delta == 0) delta = 1;
    int alpha = kInitAlpha;
    int rad = bias_radius >> radiusbiasshift;
    if (rad <= 1) rad = 0;
    std::size_t pos = 0;
    std::size_t step = kPrimes[3];
    for (auto p : kPrimes) {
        if (lengthcount % p != 0) {
            step = p;
            break;
        }
    }
    std::size_t i = 0;
    while (i < samplepixels) {
        const auto* p = &pixels[4 * pos];
        double r = p[0], g = p[1], b = p[2], a = p[3];
        int j = contest(b, g, r, a);
        double al = (1.0 * double(alpha)) / double(kInitAlpha);
        auto& n = network_[std::size_t(j)];
        n.b -= al * (n.b - b);
        n.g -= al * (n.g - g);
        n.r -= al * (n.r - r);
        n.a -= al * (n.a - a);
        if (rad > 0) alter_neighbour(al, rad, j, Neuron{r, g, b, a});
        pos += step;
        while (pos >= lengthcount) pos -= lengthcount;
        ++i;
        if (i % delta == 0) {
            alpha -= alpha / alphadec;
            bias_radius -= bias_radius / kRadiusDec;
            rad = bias_radius >> radiusbiasshift;
            if (rad <= 1) rad = 0;
        }
    }
}

void NeuQuant::build_colormap() {
    for (std::size_t i = 0; i < netsize_; ++i) {
        colormap_[i].b = clamp255(round_i32(network_[i].b));
        colormap_[i].g = clamp255(round_i32(network_[i].g));
        colormap_[i].r = clamp255(round_i32(network_[i].r));
        colormap_[i].a = clamp255(round_i32(network_[i].a));
    }
}

void NeuQuant::build_netindex() {
    std::size_t previouscol = 0, startpos = 0;
    for (std::size_t i = 0; i < netsize_; ++i) {
        std::size_t smallpos = i;
        auto smallval = std::size_t(colormap_[i].g);
        for (std::size_t j = i + 1; j < netsize_; ++j) {
            if (std::size_t(colormap_[j].g) < smallval) {
                smallpos = j;
                smallval = std::size_t(colormap_[j].g);
            }
        }
        if (i != smallpos) std::swap(colormap_[i], colormap_[smallpos]);
        if (smallval != previouscol) {
            netindex_[previouscol] = (startpos + i) >> 1;
            for (std::size_t j = previouscol + 1; j < smallval; ++j) netindex_[j] = i;
            previouscol = smallval;
            startpos = i;
        }
    }
    std::size_t max_netpos = netsize_ - 1;
    netindex_[previouscol] = (startpos + max_netpos) >> 1;
    for (std::size_t j = previouscol + 1; j < 256; ++j) netindex_[j] = max_netpos;
}

std::size_t NeuQuant::search_netindex(std::uint8_t b, std::uint8_t g, std::uint8_t r, std::uint8_t a) const {
    int bestd = 1 << 30;
    std::size_t best = 0;
    std::size_t i = netindex_[g];
    std::size_t j = i > 0 ? i - 1 : 0;
    while (i < netsize_ || j > 0) {
        if (i < netsize_) {
            const auto& p = colormap_[i];
            int e = p.g - int(g);
            int dist = e * e;
            if (dist >= bestd) break;
            e = p.b - int(b);
            dist += e * e;
            if (dist < bestd) {
                e = p.r - int(r);
                dist += e * e;
                if (dist < bestd) {
                    e = p.a - int(a);
                    dist += e * e;
                    if (dist < bestd) {
                        bestd = dist;
                        best = i;
                    }
                }
            }
            ++i;
        }
        if (j > 0) {
            const auto& p = colormap_[j];
            int e = p.g - int(g);
            int dist = e * e;
            if (dist >= bestd) break;
            e = p.b - int(b);
            dist += e * e;
            if (dist < bestd) {
                e = p.r - int(r);
                dist += e * e;
                if (dist < bestd) {
                    e = p.a - int(a);
                    dist += e * e;
                    if (dist < bestd) {
                        bestd = dist;
                        best = j;
                    }
                }
            }
            --j;
        }
    }
    return best;
}

// ---- PNG ---------------------------------------------------------------------
// libpng reports errors by longjmp, so the libpng calls live in functions whose
// locals are all trivially destructible.

namespace {

struct WriteBuf {
    unsigned char* data;
    std::size_t len;
    std::size_t cap;
    bool oom;
};

void png_write_mem(png_structp png, png_bytep src, png_size_t len) {
    auto* b = static_cast<WriteBuf*>(png_get_io_ptr(png));
    if (b->len + len > b->cap) {
        std::size_t cap = std::max(b->cap * 2, b->len + len + 4096);
        auto* grown = static_cast<unsigned char*>(std::realloc(b->data, cap));
        if (!grown) {
            b->oom = true;
            png_error(png, "out of memory");
        }
        b->data = grown;
        b->cap = cap;
    }
    std::memcpy(b->data + b->len, src, len);
    b->len += len;
}
void png_flush_noop(png_structp) {}
void png_warn_ignore(png_structp, png_const_charp) {}

// Returns false on a libpng error.
bool encode_raw(const std::uint8_t* px, std::uint32_t w, std::uint32_t h, int color_type, int bpp, WriteBuf* out) {
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, png_warn_ignore);
    if (!png) return false;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_write_struct(&png, nullptr);
        return false;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        return false;
    }
    png_set_write_fn(png, out, png_write_mem, png_flush_noop);
    png_set_IHDR(png, info, w, h, 8, color_type, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (std::uint32_t y = 0; y < h; ++y)
        png_write_row(png, const_cast<png_bytep>(px + std::size_t(y) * w * std::size_t(bpp)));
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    return true;
}

std::vector<std::uint8_t> encode(const std::uint8_t* px, std::uint32_t w, std::uint32_t h, int color_type, int bpp) {
    WriteBuf buf{nullptr, 0, 0, false};
    bool ok = encode_raw(px, w, h, color_type, bpp, &buf);
    std::vector<std::uint8_t> out;
    if (ok) out.assign(buf.data, buf.data + buf.len);
    std::free(buf.data);
    if (!ok) throw Error::draw(buf.oom ? "PNG 编码失败: out of memory" : "PNG 编码失败");
    return out;
}

struct ReadCursor {
    const std::uint8_t* data;
    std::size_t len;
    std::size_t pos;
};
void png_read_mem(png_structp png, png_bytep dst, png_size_t len) {
    auto* c = static_cast<ReadCursor*>(png_get_io_ptr(png));
    if (c->pos + len > c->len) png_error(png, "truncated");
    std::memcpy(dst, c->data + c->pos, len);
    c->pos += len;
}

// On success *out holds a malloc'd RGBA8 buffer the caller frees.
bool decode_raw(ReadCursor* cur, png_uint_32* ow, png_uint_32* oh, unsigned char** out) {
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, png_warn_ignore);
    if (!png) return false;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        return false;
    }
    unsigned char* volatile pixels = nullptr;
    png_bytep* volatile rows = nullptr;
    if (setjmp(png_jmpbuf(png))) {
        std::free(pixels);
        std::free(rows);
        png_destroy_read_struct(&png, &info, nullptr);
        return false;
    }
    png_set_read_fn(png, cur, png_read_mem);
    png_set_user_limits(png, 0x7fffffffu / 8u, 0x7fffffffu / 8u);
    png_read_info(png, info);
    png_uint_32 w = 0, h = 0;
    int depth = 0, ctype = 0;
    png_get_IHDR(png, info, &w, &h, &depth, &ctype, nullptr, nullptr, nullptr);
    if (depth == 16) png_set_scale_16(png);
    if (ctype == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (ctype == PNG_COLOR_TYPE_GRAY && depth < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (ctype == PNG_COLOR_TYPE_GRAY || ctype == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
    png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    png_set_interlace_handling(png);
    png_read_update_info(png, info);
    if (png_get_rowbytes(png, info) != std::size_t(w) * 4) png_error(png, "unexpected row size");
    pixels = static_cast<unsigned char*>(std::malloc(std::size_t(w) * h * 4 + 1));
    rows = static_cast<png_bytep*>(std::malloc(sizeof(png_bytep) * (h + 1)));
    if (!pixels || !rows) png_error(png, "out of memory");
    for (png_uint_32 y = 0; y < h; ++y) rows[y] = pixels + std::size_t(y) * w * 4;
    png_read_image(png, rows);
    std::free(rows);
    png_destroy_read_struct(&png, &info, nullptr);
    *ow = w;
    *oh = h;
    *out = pixels;
    return true;
}

}  // namespace

std::vector<std::uint8_t> encode_png(const RgbaImage& img) {
    if (img.width == 0 || img.height == 0) throw Error::draw("PNG 编码失败: Zero width not allowed");
    return encode(img.data.data(), img.width, img.height, PNG_COLOR_TYPE_RGBA, 4);
}

std::vector<std::uint8_t> encode_png_rgb(const std::vector<std::uint8_t>& rgb, std::uint32_t w, std::uint32_t h) {
    if (w == 0 || h == 0) throw Error::draw("PNG 编码失败: Zero width not allowed");
    return encode(rgb.data(), w, h, PNG_COLOR_TYPE_RGB, 3);
}

std::optional<RgbaImage> decode_png(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 8 || png_sig_cmp(bytes.data(), 0, 8) != 0) return std::nullopt;
    ReadCursor cur{bytes.data(), bytes.size(), 0};
    png_uint_32 w = 0, h = 0;
    unsigned char* px = nullptr;
    if (!decode_raw(&cur, &w, &h, &px)) return std::nullopt;
    RgbaImage img;
    img.width = w;
    img.height = h;
    img.data.assign(px, px + std::size_t(w) * h * 4);
    std::free(px);
    return img;
}

std::optional<RgbaImage> load_png_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return decode_png(bytes);
}

void save_png_file(const RgbaImage& img, const std::filesystem::path& path) {
    auto bytes = encode_png(img);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw Error::io(path.string(), errno);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    if (!out) throw Error::io(path.string(), errno);
}

}  // namespace koipy::exporter
