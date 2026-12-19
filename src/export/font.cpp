// Port of utils/src/export/font.rs on FreeType, with ab_glyph's scaling and
// ab_glyph_rasterizer's coverage accumulation reproduced exactly.
#include "koipy/export/font.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <tuple>
#include <unordered_map>

#include "koipy/error.hpp"
#include "koipy/strutil.hpp"

namespace koipy::exporter {

namespace {

struct Pt {
    float x, y;
};
Pt lerp(float t, Pt a, Pt b) { return {a.x + t * (b.x - a.x), a.y + t * (b.y - a.y)}; }
float distance(Pt a, Pt b) {
    float dx = b.x - a.x, dy = b.y - a.y;
    return std::sqrt(dx * dx + dy * dy);
}

// ab_glyph_rasterizer::Rasterizer.
struct Rasterizer {
    std::size_t w, h;
    std::vector<float> a;
    Rasterizer(std::size_t w_, std::size_t h_) : w(w_), h(h_), a(w_ * h_ + 4, 0.0f) {}

    void line(Pt p0, Pt p1) {
        if (std::fabs(p0.y - p1.y) <= std::numeric_limits<float>::epsilon()) return;
        float dir;
        if (p0.y < p1.y) {
            dir = 1.0f;
        } else {
            dir = -1.0f;
            std::swap(p0, p1);
        }
        const float dxdy = (p1.x - p0.x) / (p1.y - p0.y);
        float x = p0.x;
        std::size_t y0 = p0.y < 0.0f ? 0 : std::size_t(p0.y);
        if (p0.y < 0.0f) x -= p0.y * dxdy;
        float c = std::ceil(p1.y);
        std::size_t yend = std::min(h, c < 0.0f ? std::size_t(0) : std::size_t(c));
        for (std::size_t y = y0; y < yend; ++y) {
            const std::size_t ls = y * w;
            const float dy = std::min(float(y + 1), p1.y) - std::max(float(y), p0.y);
            const float xn = x + dxdy * dy;
            const float d = dy * dir;
            const float x0 = x < xn ? x : xn, x1 = x < xn ? xn : x;
            const float x0f = std::floor(x0);
            const auto x0i = std::int64_t(x0f);
            const float x1c = std::ceil(x1);
            const auto x1i = std::int64_t(x1c);
            const std::int64_t lx = std::int64_t(ls) + x0i;
            if (lx < 0) continue;
            // Rust's `continue` on an out-of-range index also skips `x = xnext`.
            auto add = [&](std::size_t i, float v) {
                if (i < a.size()) {
                    a[i] += v;
                    return true;
                }
                return false;
            };
            bool ok = true;
            if (x1i <= x0i + 1) {
                const float xmf = 0.5f * (x + xn) - x0f;
                ok = add(std::size_t(lx), d - d * xmf) && add(std::size_t(lx) + 1, d * xmf);
            } else {
                const float s = 1.0f / (x1 - x0);
                const float x0fr = x0 - x0f;
                const float a0 = 0.5f * s * (1.0f - x0fr) * (1.0f - x0fr);
                const float x1fr = x1 - x1c + 1.0f;
                const float am = 0.5f * s * x1fr * x1fr;
                ok = add(std::size_t(lx), d * a0);
                if (ok) {
                    if (x1i == x0i + 2) {
                        ok = add(std::size_t(lx) + 1, d * (1.0f - a0 - am));
                    } else {
                        const float a1 = s * (1.5f - x0fr);
                        ok = add(std::size_t(lx) + 1, d * (a1 - a0));
                        for (std::int64_t xi = x0i + 2; ok && xi < x1i - 1; ++xi)
                            ok = add(ls + std::size_t(xi), d * s);
                        if (ok) {
                            const float a2 = a1 + float(x1i - x0i - 3) * s;
                            ok = add(ls + std::size_t(x1i - 1), d * (1.0f - a2 - am));
                        }
                    }
                }
                if (ok) ok = add(ls + std::size_t(x1i), d * am);
            }
            if (!ok) continue;
            x = xn;
        }
    }

    void quad(Pt p0, Pt p1, Pt p2) {
        const float devx = p0.x - 2.0f * p1.x + p2.x, devy = p0.y - 2.0f * p1.y + p2.y;
        const float devsq = devx * devx + devy * devy;
        if (devsq < 0.333f) {
            line(p0, p2);
            return;
        }
        const float tol = 3.0f;
        const std::size_t n = 1 + std::size_t(std::floor(std::sqrt(std::sqrt(tol * devsq))));
        Pt p = p0;
        const float nr = 1.0f / float(n);
        float t = 0.0f;
        for (std::size_t i = 0; i + 1 < n; ++i) {
            t += nr;
            Pt pn = lerp(t, lerp(t, p0, p1), lerp(t, p1, p2));
            line(p, pn);
            p = pn;
        }
        line(p, p2);
    }

    void cubic(Pt p0, Pt p1, Pt p2, Pt p3, int n = 0) {
        const float f2 = 0.35f * 0.35f;
        const float ll = distance(p0, p1) + distance(p1, p2) + distance(p2, p3);
        const float sl = distance(p0, p3);
        const float fs = ll * ll - sl * sl;
        if (n < 16 && fs > f2) {
            Pt p01 = lerp(0.5f, p0, p1), p12 = lerp(0.5f, p1, p2), p23 = lerp(0.5f, p2, p3);
            Pt pa = lerp(0.5f, p01, p12), pb = lerp(0.5f, p12, p23), mp = lerp(0.5f, pa, pb);
            cubic(p0, p01, pa, mp, n + 1);
            cubic(mp, pb, p23, p3, n + 1);
        } else {
            line(p0, p3);
        }
    }
};

struct Curve {
    int kind;  // 0 line, 1 quad, 2 cubic
    Pt p[4];
};

struct Outline {
    std::vector<Curve> curves;
    float x_min, y_min, x_max, y_max;  // truncated to i16 values
};

struct GlyphInfo {
    float advance = 0.0f;  // unscaled
    std::optional<Outline> outline;
};

// OutlineCurveBuilder plus ttf-parser's RectF bbox (control points included).
struct Builder {
    std::vector<Curve> curves;
    Pt last{0, 0};
    Pt mv{0, 0};
    bool has_move = false;
    float bx0 = std::numeric_limits<float>::max(), by0 = std::numeric_limits<float>::max();
    float bx1 = std::numeric_limits<float>::lowest(), by1 = std::numeric_limits<float>::lowest();
    void ext(Pt p) {
        bx0 = std::min(bx0, p.x);
        by0 = std::min(by0, p.y);
        bx1 = std::max(bx1, p.x);
        by1 = std::max(by1, p.y);
    }
    void close() {
        if (has_move) {
            curves.push_back({0, {last, mv, {}, {}}});
            has_move = false;
        }
    }
};

Pt cv(const FT_Vector* v) { return {float(v->x), float(v->y)}; }
int ft_move(const FT_Vector* to, void* u) {
    auto* b = static_cast<Builder*>(u);
    b->close();
    b->last = cv(to);
    b->mv = b->last;
    b->has_move = true;
    b->ext(b->last);
    return 0;
}
int ft_line(const FT_Vector* to, void* u) {
    auto* b = static_cast<Builder*>(u);
    Pt p = cv(to);
    b->curves.push_back({0, {b->last, p, {}, {}}});
    b->last = p;
    b->ext(p);
    return 0;
}
int ft_conic(const FT_Vector* c1, const FT_Vector* to, void* u) {
    auto* b = static_cast<Builder*>(u);
    Pt p1 = cv(c1), p = cv(to);
    b->curves.push_back({1, {b->last, p1, p, {}}});
    b->last = p;
    b->ext(p1);
    b->ext(p);
    return 0;
}
int ft_cubic(const FT_Vector* c1, const FT_Vector* c2, const FT_Vector* to, void* u) {
    auto* b = static_cast<Builder*>(u);
    Pt p1 = cv(c1), p2 = cv(c2), p = cv(to);
    b->curves.push_back({2, {b->last, p1, p2, p}});
    b->last = p;
    b->ext(p1);
    b->ext(p2);
    b->ext(p);
    return 0;
}

// i16::try_num_from(f32): truncation, None outside the i16 range.
std::optional<float> to_i16(float v) {
    if (!(v > -32769.0f && v < 32768.0f)) return std::nullopt;
    return std::trunc(v);
}

}  // namespace

struct FontData {
    std::vector<std::uint8_t> bytes;
    FT_Library lib = nullptr;
    FT_Face face = nullptr;
    float units_per_em = 1000.0f;
    float asc = 0.0f, desc = 0.0f;
    std::mutex mu;
    std::unordered_map<char32_t, std::shared_ptr<const GlyphInfo>> glyphs;
    // Coverage keyed by everything rasterize() feeds the rasterizer, so a hit
    // is the same computation's result; bounded so it cannot grow forever.
    std::map<std::tuple<char32_t, std::int64_t, std::uint32_t, std::uint32_t, std::size_t, std::size_t>,
             std::shared_ptr<const std::vector<float>>>
        coverage;

    ~FontData() {
        if (face) FT_Done_Face(face);
        if (lib) FT_Done_FreeType(lib);
    }

    std::shared_ptr<const GlyphInfo> glyph(char32_t ch) {
        std::lock_guard<std::mutex> lock(mu);
        auto it = glyphs.find(ch);
        if (it != glyphs.end()) return it->second;
        auto info = std::make_shared<GlyphInfo>();
        FT_UInt gid = FT_Get_Char_Index(face, FT_ULong(ch));
        if (FT_Load_Glyph(face, gid, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) == 0) {
            info->advance = float(face->glyph->metrics.horiAdvance);
            if (face->glyph->format == FT_GLYPH_FORMAT_OUTLINE && face->glyph->outline.n_points > 0) {
                Builder b;
                FT_Outline_Funcs fns{ft_move, ft_line, ft_conic, ft_cubic, 0, 0};
                if (FT_Outline_Decompose(&face->glyph->outline, &fns, &b) == 0) {
                    b.close();
                    auto x0 = to_i16(b.bx0), y0 = to_i16(b.by0), x1 = to_i16(b.bx1), y1 = to_i16(b.by1);
                    if (x0 && y0 && x1 && y1 && *x0 < *x1 && *y0 < *y1)
                        info->outline = Outline{std::move(b.curves), *x0, *y0, *x1, *y1};
                }
            }
        }
        glyphs.emplace(ch, info);
        return info;
    }
};

namespace {

std::shared_ptr<FontData> parse_font(std::vector<std::uint8_t> bytes) {
    auto d = std::make_shared<FontData>();
    d->bytes = std::move(bytes);
    if (FT_Init_FreeType(&d->lib) != 0) throw Error::draw("字体加载失败: FreeType 初始化失败");
    if (FT_New_Memory_Face(d->lib, d->bytes.data(), FT_Long(d->bytes.size()), 0, &d->face) != 0)
        throw Error::draw("字体加载失败: Font data is malformed");
    auto* face = d->face;
    if (face->units_per_EM > 0) d->units_per_em = float(face->units_per_EM);
    auto* hhea = static_cast<TT_HoriHeader*>(FT_Get_Sfnt_Table(face, FT_SFNT_HHEA));
    auto* os2 = static_cast<TT_OS2*>(FT_Get_Sfnt_Table(face, FT_SFNT_OS2));
    if (os2 && os2->version == 0xFFFF) os2 = nullptr;
    auto pick = [&](bool ascender) -> std::int16_t {
        if (os2 && (os2->fsSelection & (1u << 7)))
            return ascender ? os2->sTypoAscender : os2->sTypoDescender;
        std::int16_t v = hhea ? (ascender ? hhea->Ascender : hhea->Descender) : 0;
        if (v == 0 && os2) {
            v = ascender ? os2->sTypoAscender : os2->sTypoDescender;
            if (v == 0) v = ascender ? std::int16_t(os2->usWinAscent) : std::int16_t(-std::int16_t(os2->usWinDescent));
        }
        return v;
    };
    d->asc = float(pick(true));
    d->desc = float(pick(false));
    return d;
}

std::vector<std::uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw Error::io(path.string(), errno ? errno : ENOENT);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::mutex g_cache_mu;
std::map<std::filesystem::path, std::shared_ptr<FontData>>& font_cache() {
    static std::map<std::filesystem::path, std::shared_ptr<FontData>> cache;
    return cache;
}

struct Scale {
    float hs, vs;
};

Scale scale_of(const FontData& d, std::int64_t size) {
    float height = d.asc - d.desc;
    float px = (d.units_per_em > 0.0f && height > 0.0f) ? float(size) * height / d.units_per_em : float(size);
    // PxScaleFont::scale_factor: scale / height_unscaled.
    return {px / height, px / height};
}

}  // namespace

KoiFont KoiFont::load(const std::filesystem::path& path, std::int64_t size) {
    {
        std::lock_guard<std::mutex> lock(g_cache_mu);
        auto it = font_cache().find(path);
        if (it != font_cache().end()) return KoiFont(it->second, size);
    }
    auto data = parse_font(read_file(path));
    std::lock_guard<std::mutex> lock(g_cache_mu);
    font_cache()[path] = data;
    return KoiFont(data, size);
}

KoiFont KoiFont::from_bytes(std::vector<std::uint8_t> data, std::int64_t size) {
    return KoiFont(parse_font(std::move(data)), size);
}

float KoiFont::ascent() const { return scale_of(*data_, size_).vs * data_->asc; }
float KoiFont::descent() const { return scale_of(*data_, size_).vs * data_->desc; }
float KoiFont::h_advance(char32_t ch) const { return scale_of(*data_, size_).hs * data_->glyph(ch)->advance; }

double KoiFont::text_length_f(std::string_view text) const {
    const auto s = scale_of(*data_, size_);
    double total = 0.0;
    for (char32_t ch : utf8_decode(text)) total += double(s.hs * data_->glyph(ch)->advance);
    return total;
}

std::optional<PxRect> KoiFont::px_bounds(char32_t ch, float x, float y) const {
    auto g = data_->glyph(ch);
    if (!g->outline) return std::nullopt;
    const auto s = scale_of(*data_, size_);
    const auto& o = *g->outline;
    const float xt = std::trunc(x), xf = x - xt, yt = std::trunc(y), yf = y - yt;
    // Outline bounds: min = (x_min, y_max), max = (x_max, y_min); scaled by (hs, -vs).
    PxRect r{};
    r.min_x = std::floor(o.x_min * s.hs + xf) + xt;
    r.min_y = std::floor(o.y_max * -s.vs + yf) + yt;
    r.max_x = std::ceil(o.x_max * s.hs + xf) + xt;
    r.max_y = std::ceil(o.y_min * -s.vs + yf) + yt;
    return r;
}

std::pair<std::int64_t, std::int64_t> KoiFont::text_bbox_bottom_right(std::string_view text) const {
    const auto s = scale_of(*data_, size_);
    float pen = 0.0f, right = 0.0f;
    for (char32_t ch : utf8_decode(text)) {
        if (auto b = px_bounds(ch, 0.0f, 0.0f)) right = std::max(right, pen + b->max_x);
        pen += s.hs * data_->glyph(ch)->advance;
    }
    float bottom = ascent() - descent();
    return {std::int64_t(right), std::int64_t(bottom)};
}

std::optional<GlyphRaster> KoiFont::rasterize(char32_t ch, float x, float y) const {
    auto g = data_->glyph(ch);
    if (!g->outline) return std::nullopt;
    auto bounds = px_bounds(ch, x, y);
    const auto s = scale_of(*data_, size_);
    GlyphRaster out;
    out.w = std::size_t(bounds->max_x - bounds->min_x);
    out.h = std::size_t(bounds->max_y - bounds->min_y);
    out.ox = std::int64_t(bounds->min_x);
    out.oy = std::int64_t(bounds->min_y);
    const Pt off{x - bounds->min_x, y - bounds->min_y};
    auto bits = [](float f) {
        std::uint32_t u;
        std::memcpy(&u, &f, sizeof u);
        return u;
    };
    const auto key = std::make_tuple(ch, size_, bits(off.x), bits(off.y), out.w, out.h);
    {
        std::lock_guard<std::mutex> lock(data_->mu);
        auto it = data_->coverage.find(key);
        if (it != data_->coverage.end()) {
            out.cov = it->second;
            return out;
        }
    }
    auto up = [&](Pt p) { return Pt{p.x * s.hs + off.x, p.y * -s.vs + off.y}; };
    Rasterizer r(out.w, out.h);
    for (const auto& c : g->outline->curves) {
        if (c.kind == 0)
            r.line(up(c.p[0]), up(c.p[1]));
        else if (c.kind == 1)
            r.quad(up(c.p[0]), up(c.p[1]), up(c.p[2]));
        else
            r.cubic(up(c.p[0]), up(c.p[1]), up(c.p[2]), up(c.p[3]));
    }
    auto cov = std::make_shared<std::vector<float>>(out.w * out.h);
    float acc = 0.0f;
    for (std::size_t i = 0; i < out.w * out.h; ++i) {
        acc += r.a[i];
        (*cov)[i] = std::fabs(acc);
    }
    out.cov = cov;
    std::lock_guard<std::mutex> lock(data_->mu);
    if (data_->coverage.size() >= 1024) data_->coverage.clear();
    data_->coverage.emplace(key, std::move(cov));
    return out;
}

}  // namespace koipy::exporter
