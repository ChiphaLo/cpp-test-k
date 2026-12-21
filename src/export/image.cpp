// Ports of image 0.25 (imageops::sample, imageops::overlay, Rgba::blend) and
// color_quant 1.1 (NeuQuant), png 0.18's PNG encoder (with fdeflate 0.3's fast
// compressor), and libpng based PNG decoding.
#include "koipy/export/image.hpp"

#include <png.h>
#include <zlib.h>

#if defined(__linux__)
#include <sys/mman.h>
#endif

#if defined(__x86_64__)
#include <immintrin.h>
#endif

#include <algorithm>
#include <bit>
#include <cerrno>
#include <cmath>
#include <csetjmp>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>

#include "koipy/error.hpp"

namespace koipy::exporter {

void reserve_pixels(std::vector<std::uint8_t>& buffer, std::size_t bytes) {
    buffer.reserve(bytes);
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    constexpr std::uintptr_t kHuge = std::uintptr_t(1) << 21;
    if (bytes < 2 * kHuge) return;
    // Only the 2 MiB-aligned part inside the allocation, and only memory not
    // yet written (reserve() above wrote nothing).
    const auto begin = reinterpret_cast<std::uintptr_t>(buffer.data()) + buffer.size();
    const auto end = reinterpret_cast<std::uintptr_t>(buffer.data()) + buffer.capacity();
    const std::uintptr_t lo = (begin + kHuge - 1) & ~(kHuge - 1), hi = end & ~(kHuge - 1);
    if (hi > lo) madvise(reinterpret_cast<void*>(lo), hi - lo, MADV_HUGEPAGE);
#endif
}

RgbaImage::RgbaImage(std::uint32_t w, std::uint32_t h) : width(w), height(h) {
    const std::size_t n = std::size_t(w) * h * 4;
    reserve_pixels(data, n);
    data.resize(n);
}

RgbaImage::RgbaImage(std::uint32_t w, std::uint32_t h, Rgba px) : width(w), height(h) {
    const std::size_t n = std::size_t(w) * h * 4;
    reserve_pixels(data, n);
    if (px[0] == px[1] && px[1] == px[2] && px[2] == px[3]) {
        data.assign(n, px[0]);
        return;
    }
    // Append a block of the pattern until full: one pass over the buffer,
    // where resize() would zero it first. n and the block are multiples of 4.
    std::array<std::uint8_t, 16384> block;
    for (std::size_t i = 0; i < block.size(); i += 4) std::memcpy(block.data() + i, px.data(), 4);
    while (data.size() < n) {
        std::size_t take = std::min(block.size(), n - data.size());
        data.insert(data.end(), block.data(), block.data() + take);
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

namespace {

// ---- PNG encoder ---------------------------------------------------------------
// image 0.25 encodes PNG with CompressionType::Fast and FilterType::Adaptive,
// which png 0.18 turns into an adaptive per-row filter plus fdeflate's
// "ultra fast" compressor: one fixed Huffman table tuned for filtered PNG data
// and runs of zero bytes as distance-1 matches. Both are ported here, so the
// encoded bytes match upstream's for the same pixels.
//
// fdeflate 0.3.7 and png 0.18.1 are MIT OR Apache-2.0.

// fdeflate's tables::HUFFMAN_LENGTHS (literal/length alphabet, 286 symbols).
constexpr std::uint8_t kFdeflateLengths[286] = {
    2, 3, 4, 5, 5, 6, 6, 7, 7, 7, 8, 8, 8, 8, 8, 9, 9, 9, 9, 9, 9, 9, 10, 10, 10, 10, 10, 10, 10,
    10, 10, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 10, 11, 10, 10, 10, 10, 10, 10,
    10, 10, 10, 9, 9, 9, 9, 9, 8, 9, 8, 8, 8, 8, 8, 7, 7, 7, 6, 6, 6, 5, 4, 3, 12, 12, 12, 9, 9,
    11, 10, 11, 11, 10, 11, 11, 11, 11, 11, 11, 12, 11, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 9,
};

struct FdeflateTables {
    std::uint16_t codes[286];       // bit-reversed canonical codes
    std::uint16_t len_symbol[256];  // match length 3..258 -> length symbol
    std::uint8_t len_extra[256];    // match length 3..258 -> extra bits
};

constexpr FdeflateTables make_fdeflate_tables() {
    FdeflateTables t{};
    std::uint32_t code = 0;
    for (int len = 1; len <= 16; ++len) {
        for (int i = 0; i < 286; ++i) {
            if (kFdeflateLengths[i] == len) {
                std::uint16_t rev = 0;
                for (int b = 0; b < len; ++b) rev = std::uint16_t(rev | (((code >> b) & 1u) << (len - 1 - b)));
                t.codes[i] = rev;
                ++code;
            }
        }
        code <<= 1;
    }
    // RFC 1951 3.2.5 length codes 257..285.
    constexpr int base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                              31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    constexpr int extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    for (int len = 3; len <= 258; ++len) {
        int s = 28;
        while (base[s] > len) --s;
        t.len_symbol[len - 3] = std::uint16_t(257 + s);
        t.len_extra[len - 3] = std::uint8_t(extra[s]);
    }
    return t;
}

constexpr FdeflateTables kFdeflate = make_fdeflate_tables();

// The lengths must form a complete prefix code (Kraft sum exactly 1).
constexpr bool fdeflate_lengths_complete() {
    std::uint64_t sum = 0;
    for (std::uint8_t len : kFdeflateLengths) sum += std::uint64_t(1) << (16 - len);
    return sum == (std::uint64_t(1) << 16);
}
static_assert(fdeflate_lengths_complete());

inline std::uint64_t load_le64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

void put_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(std::uint8_t(v >> 24));
    out.push_back(std::uint8_t(v >> 16));
    out.push_back(std::uint8_t(v >> 8));
    out.push_back(std::uint8_t(v));
}

// The encoder's hot loops are also compiled for AVX2 and picked at load time
// where the CPU has it (as the Rust encoder's simd-adler32 does); results are
// the same integers either way.
#if defined(__x86_64__) && defined(__ELF__) && (defined(__clang__) ? __clang_major__ >= 14 : defined(__GNUC__))
#define KOIPY_SIMD_CLONES __attribute__((target_clones("avx2", "default")))
#define KOIPY_AVX2 1
#else
#define KOIPY_SIMD_CLONES
#define KOIPY_AVX2 0
#endif

#if KOIPY_AVX2
bool cpu_has_avx2() {
    static const bool has = __builtin_cpu_supports("avx2");
    return has;
}

__attribute__((target("avx2"))) std::uint32_t hsum_epi32(__m256i v) {
    __m128i s = _mm_add_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0x4E));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0xB1));
    return std::uint32_t(_mm_cvtsi128_si32(s));
}

// Adler-32 over 32-byte blocks: psadbw gives the byte sums, maddubs with
// weights 32..1 the position-weighted sums (as zlib-ng and simd-adler32 do).
// Chunks of at most 5536 bytes keep every lane below 2^32.
__attribute__((target("avx2"))) void adler32_avx2(std::uint32_t& a, std::uint32_t& b, const std::uint8_t* p,
                                                  std::size_t n) {
    constexpr std::uint32_t kMod = 65521;
    constexpr std::size_t kNmax = 5536;
    const __m256i zero = _mm256_setzero_si256();
    const __m256i ones = _mm256_set1_epi16(1);
    const __m256i tap = _mm256_set_epi8(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22,
                                        23, 24, 25, 26, 27, 28, 29, 30, 31, 32);
    std::uint32_t s1 = a, s2 = b;
    while (n >= 32) {
        std::size_t blocks = std::min(n, kNmax) / 32;
        n -= blocks * 32;
        __m256i v_ps = _mm256_set_epi32(0, 0, 0, 0, 0, 0, 0, int(s1 * std::uint32_t(blocks)));
        __m256i v_s2 = _mm256_set_epi32(0, 0, 0, 0, 0, 0, 0, int(s2));
        __m256i v_s1 = zero;
        do {
            const __m256i bytes = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
            v_ps = _mm256_add_epi32(v_ps, v_s1);
            v_s1 = _mm256_add_epi32(v_s1, _mm256_sad_epu8(bytes, zero));
            v_s2 = _mm256_add_epi32(v_s2, _mm256_madd_epi16(_mm256_maddubs_epi16(bytes, tap), ones));
            p += 32;
        } while (--blocks);
        v_s2 = _mm256_add_epi32(v_s2, _mm256_slli_epi32(v_ps, 5));
        s1 = (s1 + hsum_epi32(v_s1)) % kMod;
        s2 = hsum_epi32(v_s2) % kMod;
    }
    for (; n > 0; --n) {
        s1 += *p++;
        s2 += s1;
    }
    a = s1 % kMod;
    b = s2 % kMod;
}

// Sum of min(x, -x) over bytes: psadbw against zero adds them up 8 at a time.
__attribute__((target("avx2"))) std::uint64_t filter_cost_avx2(const std::uint8_t* p, std::size_t n) {
    const __m256i zero = _mm256_setzero_si256();
    __m256i acc = zero;
    std::size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i));
        const __m256i m = _mm256_min_epu8(v, _mm256_sub_epi8(zero, v));
        acc = _mm256_add_epi64(acc, _mm256_sad_epu8(m, zero));
    }
    alignas(32) std::uint64_t lanes[4];
    _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), acc);
    std::uint64_t sum = lanes[0] + lanes[1] + lanes[2] + lanes[3];
    for (; i < n; ++i) {
        std::uint8_t v = p[i], neg = std::uint8_t(0u - v);
        sum += v < neg ? v : neg;
    }
    return sum;
}
#endif

// Adler-32 (RFC 1950), written so the compiler can vectorise it: within each
// run of up to kNmax bytes, per-position column sums over 32-byte blocks give
// both sums in one pass. zlib's adler32 is byte at a time.
void adler32_update(std::uint32_t& a_, std::uint32_t& b_, const std::uint8_t* p, std::size_t n) {
#if KOIPY_AVX2
    if (cpu_has_avx2()) return adler32_avx2(a_, b_, p, n);
#endif
        constexpr std::uint32_t kMod = 65521;
        constexpr std::size_t kBlock = 32;
        constexpr std::size_t kNmax = 5536;  // multiple of 32; zlib's NMAX is 5552
        while (n > 0) {
            std::size_t take = std::min(n, kNmax);
            n -= take;
            std::size_t blocks = take / kBlock;
            // For block k (0-based) and byte i in it, the byte is followed by
            // (blocks - k - 1) * 32 + (32 - i) updates of b.
            std::uint32_t col[kBlock] = {};
            std::uint32_t prefix = 0;  // sum over blocks of the bytes before them
            std::uint32_t running = 0;
            for (std::size_t k = 0; k < blocks; ++k) {
                prefix += running;
                std::uint32_t block_sum = 0;
                for (std::size_t i = 0; i < kBlock; ++i) {
                    col[i] += p[i];
                    block_sum += p[i];
                }
                running += block_sum;
                p += kBlock;
            }
            std::uint32_t weighted = 0;
            for (std::size_t i = 0; i < kBlock; ++i) weighted += std::uint32_t(kBlock - i) * col[i];
            std::uint64_t b = b_ + std::uint64_t(blocks) * kBlock * a_ + std::uint64_t(prefix) * kBlock + weighted;
            a_ += running;
            b_ = std::uint32_t(b % kMod);
            for (std::size_t rest = take - blocks * kBlock; rest > 0; --rest) {
                a_ += *p++;
                b_ += a_;
            }
            a_ %= kMod;
            b_ %= kMod;
        }
}

class Adler32 {
public:
    void update(const std::uint8_t* p, std::size_t n) { adler32_update(a_, b_, p, n); }
    std::uint32_t value() const { return (b_ << 16) | a_; }

private:
    std::uint32_t a_ = 1, b_ = 0;
};

// fdeflate::Compressor. Appends to `out`; callers reserve room per row with
// reserve_for().
class FastDeflate {
public:
    explicit FastDeflate(std::vector<std::uint8_t>& out) : out_(out) {
        static constexpr std::uint8_t kHeader[54] = {
            120, 1,   237, 192, 3,   160, 36,  89,  150, 198, 241, 255, 119, 238, 141, 200, 204, 167,
            114, 75,  99,  174, 109, 219, 182, 109, 219, 182, 109, 219, 182, 109, 105, 140, 158, 150,
            74,  175, 158, 50,  51,  34,  238, 249, 118, 183, 106, 122, 166, 135, 59,  107, 213, 15,
        };
        reserve_for(64);
        std::memcpy(cursor(), kHeader, 53);
        len_ += 53;
        write_bits(kHeader[53], 5);
    }
    ~FastDeflate() { out_.resize(len_); }
    FastDeflate(const FastDeflate&) = delete;
    FastDeflate& operator=(const FastDeflate&) = delete;

    // Room for `n` more input bytes: at most 12 bits each, plus a flush.
    void reserve_for(std::size_t n) {
        std::size_t need = len_ + n * 12 / 8 + 64;
        if (out_.size() < need) out_.resize(std::max(need, out_.size() * 2));
    }

    void write_data(const std::uint8_t* data, std::size_t len) {
        reserve_for(len);
        adler_.update(data, len);
        std::uint32_t run = 0;
        std::size_t full = len / 8 * 8;
        for (std::size_t i = 0; i < full; i += 8) {
            const std::uint8_t* chunk = data + i;
            std::uint64_t v = load_le64(chunk);
            if (v == 0) {
                run += 8;
                continue;
            }
            if (run > 0) {
                std::uint32_t run_extra = std::uint32_t(std::countr_zero(v)) / 8;
                write_run(run + run_extra);
                run = 0;
                if (run_extra > 0) {
                    run = std::uint32_t(std::countl_zero(v)) / 8;
                    for (std::uint32_t k = run_extra; k < 8 - run; ++k) literal(chunk[k]);
                    continue;
                }
            }
            std::uint32_t run_start = std::uint32_t(std::countl_zero(v)) / 8;
            if (run_start > 0) {
                for (std::uint32_t k = 0; k < 8 - run_start; ++k) literal(chunk[k]);
                run = run_start;
                continue;
            }
            std::uint8_t n0 = kFdeflateLengths[chunk[0]], n1 = kFdeflateLengths[chunk[1]];
            std::uint8_t n2 = kFdeflateLengths[chunk[2]], n3 = kFdeflateLengths[chunk[3]];
            write_bits(std::uint64_t(kFdeflate.codes[chunk[0]]) | (std::uint64_t(kFdeflate.codes[chunk[1]]) << n0) |
                           (std::uint64_t(kFdeflate.codes[chunk[2]]) << (n0 + n1)) |
                           (std::uint64_t(kFdeflate.codes[chunk[3]]) << (n0 + n1 + n2)),
                       n0 + n1 + n2 + n3);
            std::uint8_t n4 = kFdeflateLengths[chunk[4]], n5 = kFdeflateLengths[chunk[5]];
            std::uint8_t n6 = kFdeflateLengths[chunk[6]], n7 = kFdeflateLengths[chunk[7]];
            write_bits(std::uint64_t(kFdeflate.codes[chunk[4]]) | (std::uint64_t(kFdeflate.codes[chunk[5]]) << n4) |
                           (std::uint64_t(kFdeflate.codes[chunk[6]]) << (n4 + n5)) |
                           (std::uint64_t(kFdeflate.codes[chunk[7]]) << (n4 + n5 + n6)),
                       n4 + n5 + n6 + n7);
        }
        if (run > 0) write_run(run);
        for (std::size_t i = full; i < len; ++i) literal(data[i]);
    }

    void finish() {
        reserve_for(0);
        literal_symbol(256);
        if (nbits_ % 8 != 0) write_bits(0, 8 - nbits_ % 8);
        for (unsigned i = 0; i < nbits_ / 8; ++i) out_[len_++] = std::uint8_t(buffer_ >> (8 * i));
        buffer_ = 0;
        nbits_ = 0;
        std::uint32_t a = adler_.value();
        for (int shift = 24; shift >= 0; shift -= 8) out_[len_++] = std::uint8_t(a >> shift);
    }

private:
    std::uint8_t* cursor() { return out_.data() + len_; }

    void write_bits(std::uint64_t bits, unsigned n) {
        buffer_ |= bits << nbits_;
        nbits_ += n;
        if (nbits_ >= 64) {
            std::uint8_t* p = cursor();
            for (int i = 0; i < 8; ++i) p[i] = std::uint8_t(buffer_ >> (8 * i));
            len_ += 8;
            nbits_ -= 64;
            unsigned shift = n - nbits_;
            buffer_ = shift >= 64 ? 0 : bits >> shift;
        }
    }
    void literal_symbol(unsigned sym) { write_bits(kFdeflate.codes[sym], kFdeflateLengths[sym]); }
    void literal(std::uint8_t b) { literal_symbol(b); }

    void write_run(std::uint32_t run) {
        literal(0);
        run -= 1;
        while (run >= 258) {
            write_bits(kFdeflate.codes[285], kFdeflateLengths[285] + 1u);
            run -= 258;
        }
        if (run > 4) {
            unsigned sym = kFdeflate.len_symbol[run - 3];
            write_bits(kFdeflate.codes[sym], kFdeflateLengths[sym]);
            unsigned len_extra = kFdeflate.len_extra[run - 3];
            std::uint64_t extra = (run - 3) & ((1u << len_extra) - 1u);
            write_bits(extra, len_extra + 1);
        } else {
            write_bits(0, run * kFdeflateLengths[0]);
        }
    }

    std::vector<std::uint8_t>& out_;
    std::size_t len_ = 0;
    std::uint64_t buffer_ = 0;
    unsigned nbits_ = 0;
    Adler32 adler_;
};

// fdeflate::StoredOnlyCompressor::compressed_size.
std::size_t stored_size(std::size_t raw) {
    constexpr std::size_t kMax = 65535;
    return ((raw == 0 ? 0 : raw - 1) / kMax) * (kMax + 5) + (raw % kMax + 5) + 6;
}

// fdeflate::StoredOnlyCompressor, fed the unfiltered rows.
std::vector<std::uint8_t> stored_zlib(const std::uint8_t* px, std::size_t row_len, std::uint32_t h) {
    constexpr std::size_t kMax = 65535;
    std::vector<std::uint8_t> out{0x78, 0x01};
    std::size_t header_at = out.size();
    out.resize(out.size() + 5);
    std::size_t block = 0;
    Adler32 adler;
    auto set_header = [&](std::size_t at, std::size_t size, bool last) {
        out[at] = last ? 1 : 0;
        out[at + 1] = std::uint8_t(size & 0xFF);
        out[at + 2] = std::uint8_t((size >> 8) & 0xFF);
        out[at + 3] = std::uint8_t(~size & 0xFF);
        out[at + 4] = std::uint8_t((~size >> 8) & 0xFF);
    };
    auto write = [&](const std::uint8_t* d, std::size_t n) {
        adler.update(d, n);
        while (n > 0) {
            if (block == kMax) {
                set_header(header_at, kMax, false);
                header_at = out.size();
                out.resize(out.size() + 5);
                block = 0;
            }
            std::size_t take = std::min(n, kMax - block);
            out.insert(out.end(), d, d + take);
            block += take;
            d += take;
            n -= take;
        }
    };
    const std::uint8_t zero = 0;
    for (std::uint32_t y = 0; y < h; ++y) {
        write(&zero, 1);
        write(px + std::size_t(y) * row_len, row_len);
    }
    set_header(header_at, block, true);
    put_be32(out, adler.value());
    return out;
}

// Sum of |byte as i8|. |x as i8| as an unsigned byte is min(x, -x), and 32 of
// them fit in 16 bits, which keeps the loop vectorisable.
std::uint64_t filter_cost(const std::uint8_t* p, std::size_t n) {
#if KOIPY_AVX2
    if (cpu_has_avx2()) return filter_cost_avx2(p, n);
#endif
    std::uint64_t sum = 0;
    std::size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        std::uint16_t acc = 0;
        for (std::size_t k = 0; k < 32; ++k) {
            std::uint8_t v = p[i + k], neg = std::uint8_t(0u - v);
            acc = std::uint16_t(acc + (v < neg ? v : neg));
        }
        sum += acc;
    }
    for (; i < n; ++i) {
        std::uint8_t v = p[i], neg = std::uint8_t(0u - v);
        sum += v < neg ? v : neg;
    }
    return sum;
}

// The PNG Paeth predictor in 16-bit arithmetic with selects, which vectorises.
inline std::uint8_t paeth(std::uint8_t a, std::uint8_t b, std::uint8_t c) {
    std::int16_t pa = std::int16_t(std::abs(std::int16_t(b) - std::int16_t(c)));
    std::int16_t pb = std::int16_t(std::abs(std::int16_t(a) - std::int16_t(c)));
    std::int16_t pc = std::int16_t(std::abs(std::int16_t(a) + std::int16_t(b) - 2 * std::int16_t(c)));
    std::uint8_t b_or_c = pb <= pc ? b : c;
    return pa <= pb && pa <= pc ? a : b_or_c;
}

enum RowFilter : std::uint8_t { kSub = 1, kUp = 2, kAvg = 3, kPaeth = 4 };

KOIPY_SIMD_CLONES
void apply_filter(RowFilter f, std::size_t bpp, std::size_t n, const std::uint8_t* prev, const std::uint8_t* cur, std::uint8_t* out) {
    switch (f) {
        case kUp:
            for (std::size_t i = 0; i < n; ++i) out[i] = std::uint8_t(cur[i] - prev[i]);
            break;
        case kSub:
            for (std::size_t i = 0; i < bpp; ++i) out[i] = cur[i];
            for (std::size_t i = bpp; i < n; ++i) out[i] = std::uint8_t(cur[i] - cur[i - bpp]);
            break;
        case kAvg:
            for (std::size_t i = 0; i < bpp; ++i) out[i] = std::uint8_t(cur[i] - (prev[i] >> 1));
            for (std::size_t i = bpp; i < n; ++i)
                out[i] = std::uint8_t(cur[i] - ((unsigned(cur[i - bpp]) + unsigned(prev[i])) >> 1));
            break;
        case kPaeth:
            for (std::size_t i = 0; i < bpp; ++i) out[i] = std::uint8_t(cur[i] - prev[i]);
            for (std::size_t i = bpp; i < n; ++i)
                out[i] = std::uint8_t(cur[i] - paeth(cur[i - bpp], prev[i], prev[i - bpp]));
            break;
    }
}

// png 0.18 filter::adaptive_filter: Up, Sub, Avg, Paeth in that order, the
// lowest sum of |byte as i8| wins (a later filter wins ties), zero cost stops.
// Fills both buffers' byte 0 with their filter; returns the one that won.
std::uint8_t* adaptive_filter(std::size_t bpp, std::size_t n, const std::uint8_t* prev, const std::uint8_t* cur,
                              std::uint8_t* best_row, std::uint8_t* scratch_row) {
    std::uint64_t best = std::numeric_limits<std::uint64_t>::max();
    for (RowFilter f : {kUp, kSub, kAvg, kPaeth}) {
        scratch_row[0] = f;
        apply_filter(f, bpp, n, prev, cur, scratch_row + 1);
        std::uint64_t cost = filter_cost(scratch_row + 1, n);
        if (cost <= best) {
            best = cost;
            std::swap(best_row, scratch_row);
            if (cost == 0) break;
        }
    }
    return best_row;
}

std::vector<std::uint8_t> zlib_image_data(const std::uint8_t* px, std::uint32_t w, std::uint32_t h, std::size_t bpp) {
    const std::size_t n = std::size_t(w) * bpp;
    std::vector<std::uint8_t> zeros(n, 0), row_a(n + 1), row_b(n + 1);
    std::vector<std::uint8_t> out;
    {
        FastDeflate deflate(out);
        const std::uint8_t* prev = zeros.data();
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint8_t* cur = px + std::size_t(y) * n;
            const std::uint8_t* row = adaptive_filter(bpp, n, prev, cur, row_a.data(), row_b.data());
            deflate.write_data(row, n + 1);
            prev = cur;
        }
        deflate.finish();
    }
    if (out.size() > stored_size((n + 1) * std::size_t(h))) return stored_zlib(px, n, h);
    return out;
}

void put_chunk(std::vector<std::uint8_t>& png, const char type[4], const std::uint8_t* data, std::size_t len) {
    put_be32(png, std::uint32_t(len));
    std::size_t type_at = png.size();
    png.insert(png.end(), type, type + 4);
    if (len) png.insert(png.end(), data, data + len);
    put_be32(png, std::uint32_t(crc32_z(0L, png.data() + type_at, len + 4)));
}

std::vector<std::uint8_t> encode(const std::uint8_t* px, std::uint32_t w, std::uint32_t h, int color_type, int bpp) {
    try {
        std::vector<std::uint8_t> idat = zlib_image_data(px, w, h, std::size_t(bpp));
        std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        png.reserve(idat.size() + 64);
        std::uint8_t ihdr[13] = {std::uint8_t(w >> 24), std::uint8_t(w >> 16), std::uint8_t(w >> 8), std::uint8_t(w),
                                 std::uint8_t(h >> 24), std::uint8_t(h >> 16), std::uint8_t(h >> 8), std::uint8_t(h),
                                 8, std::uint8_t(color_type), 0, 0, 0};
        put_chunk(png, "IHDR", ihdr, sizeof ihdr);
        constexpr std::size_t kMaxIdat = 0x7FFFFFFF;
        for (std::size_t at = 0; at < idat.size(); at += kMaxIdat)
            put_chunk(png, "IDAT", idat.data() + at, std::min(kMaxIdat, idat.size() - at));
        put_chunk(png, "IEND", nullptr, 0);
        return png;
    } catch (const std::bad_alloc&) {
        throw Error::draw("PNG 编码失败: out of memory");
    }
}

// ---- PNG decoder ---------------------------------------------------------------
// libpng reports errors by longjmp, so the libpng calls live in functions whose
// locals are all trivially destructible.

void png_warn_ignore(png_structp, png_const_charp) {}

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
