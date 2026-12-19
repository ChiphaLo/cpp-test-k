// Port of utils/src/logo/{mod,shadowsocks,vmess,wireguard,xray,hysteria,miu,
// ssh,sudoku,surge}.rs.
#include "koipy/export/logo.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <system_error>

#include "koipy/error.hpp"
#include "koipy/export/canvas.hpp"
#include "koipy/export/font.hpp"
#include "koipy/export/table.hpp"
#include "koipy/strutil.hpp"

namespace koipy::exporter::logo {

namespace fs = std::filesystem;
using Pt = std::pair<double, double>;
using PtF = std::pair<float, float>;

namespace {

constexpr std::string_view LOGO_CACHE_DIR = "image";
constexpr double RADS_PER_DEG = 3.14159265358979323846 / 180.0;

std::optional<std::string> owned(Opt v) { return v ? std::optional<std::string>(std::string(*v)) : std::nullopt; }
std::string bool_str(bool v) { return v ? "True" : "False"; }
Rgba opaque(Rgb c) { return {c[0], c[1], c[2], 255}; }
bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}
bool non_empty(Opt v) { return v && !v->empty(); }

const char* const SSH_PATHS[3] = {
#include "ssh_paths.inc"
};

}  // namespace

fs::path cache_file_path(const fs::path& logos_dir, std::string_view name,
                         const std::vector<std::pair<std::string, std::optional<std::string>>>& params) {
    std::vector<std::pair<std::string, std::string>> pairs;
    for (const auto& [k, v] : params)
        if (v) pairs.emplace_back(k, *v);
    std::stable_sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string out(name);
    for (const auto& [k, v] : pairs) {
        std::string value;
        for (char c : v) {
            if (c == '#' || c == '(' || c == ')') continue;
            value.push_back(c == ' ' || c == ',' ? '_' : c);
        }
        out += "_" + k + "_" + value;
    }
    return logos_dir / (out + ".png");
}

std::optional<std::pair<LogoKind, double>> resolve(std::string_view s) {
    auto has = [&](std::string_view n) { return s.find(n) != std::string_view::npos; };
    if (has("vless")) return std::pair{LogoKind::Xray, 1.0};
    if (has("hysteria")) return std::pair{LogoKind::Hysteria, 1.0};
    if (s == "shadowsocks" || s == "shadowsocksr") return std::pair{LogoKind::Shadowsocks, 1.0};
    if (s == "vmess") return std::pair{LogoKind::Vmess, 1.0};
    if (s == "wireguard") return std::pair{LogoKind::Wireguard, 1.0};
    if (s == "miu") return std::pair{LogoKind::Miu, 1.0};
    if (s == "ssh") return std::pair{LogoKind::Ssh, 1.0};
    if (s == "sudoku") return std::pair{LogoKind::Sudoku, 1.5};
    if (has("snell")) return std::pair{LogoKind::Surge, 1.5};
    return std::nullopt;
}

RgbaImage draw(LogoKind kind, const fs::path& res, Opt background, bool is_shadowsocksr) {
    switch (kind) {
        case LogoKind::Shadowsocks:
            if (is_shadowsocksr) return draw_shadowsocks(res, false, "#e482a3", std::nullopt);
            return draw_shadowsocks(res, false, std::nullopt, background);
        case LogoKind::Vmess: return draw_vmess(res, background);
        case LogoKind::Hysteria: return draw_hysteria(res, background);
        case LogoKind::Xray: return draw_xray(res, background, std::nullopt);
        case LogoKind::Wireguard: return draw_wireguard(res, background);
        case LogoKind::Miu: return draw_miu(res);
        case LogoKind::Ssh: return draw_ssh(res, false, std::nullopt);
        case LogoKind::Sudoku: return draw_sudoku(res, false);
        case LogoKind::Surge: return draw_surge(res, false, std::nullopt, background);
    }
    return draw_miu(res);
}

std::vector<Pt> get_bezier_points(Pt p0, Pt p1, Pt p2, Pt p3, double steps) {
    std::vector<Pt> points;
    const auto n = std::int64_t(steps);
    for (std::int64_t i = 0; i <= n; ++i) {
        const double t = double(i) / steps;
        const double u = 1.0 - t;
        const double u2 = u * u, u3 = u2 * u, t2 = t * t, t3 = t2 * t;
        points.emplace_back(u3 * p0.first + 3.0 * u2 * t * p1.first + 3.0 * u * t2 * p2.first + t3 * p3.first,
                            u3 * p0.second + 3.0 * u2 * t * p1.second + 3.0 * u * t2 * p2.second + t3 * p3.second);
    }
    return points;
}

namespace {

bool ascii_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool ascii_digit(char c) { return c >= '0' && c <= '9'; }

std::vector<std::string> tokenize(std::string_view s) {
    // The upstream walks chars; every byte that matters here is ASCII, and
    // non-ASCII bytes are skipped either way.
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (ascii_alpha(c)) {
            tokens.emplace_back(1, c);
            ++i;
            continue;
        }
        if (ascii_digit(c) || c == '-' || c == '.') {
            const std::size_t start = i;
            if (c == '-') ++i;
            const std::size_t digits_start = i;
            while (i < s.size() && ascii_digit(s[i])) ++i;
            const bool has_int = i > digits_start;
            if (i + 1 < s.size() && s[i] == '.' && ascii_digit(s[i + 1])) {
                ++i;
                while (i < s.size() && ascii_digit(s[i])) ++i;
                tokens.emplace_back(s.substr(start, i - start));
            } else if (has_int) {
                tokens.emplace_back(s.substr(start, i - start));
            } else {
                i = start + 1;
            }
            continue;
        }
        ++i;
    }
    return tokens;
}

bool all_alpha(const std::string& t) { return std::all_of(t.begin(), t.end(), ascii_alpha); }

}  // namespace

std::vector<std::vector<Pt>> parse_svg_path(std::string_view path_data) {
    const auto tokens = tokenize(path_data);
    std::vector<Pt> current_poly;
    std::vector<std::vector<Pt>> polygons;
    Pt current_pos{0.0, 0.0};
    // A flag plus a value rather than optional<Pt>: GCC -O2 reports a false
    // maybe-uninitialized for the optional here.
    bool has_control = false;
    Pt last_control{0.0, 0.0};
    std::size_t i = 0;
    char cmd = ' ';

    auto get_num = [&](std::size_t& idx) -> std::optional<double> {
        if (idx >= tokens.size()) return std::nullopt;
        const auto& val = tokens[idx];
        if (all_alpha(val)) return std::nullopt;
        ++idx;
        return rust_parse_f64(val).value_or(0.0);
    };
    auto upper_of = [](char c) { return (c >= 'a' && c <= 'z') ? char(c - 32) : c; };

    while (i < tokens.size()) {
        const std::size_t before = i;
        const auto& tok = tokens[i];
        if (tok.size() == 1 && ascii_alpha(tok[0])) {
            cmd = tok[0];
            ++i;
            const char u = upper_of(cmd);
            if (u != 'S' && u != 'C' && u != 'T' && u != 'Q') has_control = false;
        }
        const char upper = upper_of(cmd);
        const bool lower = cmd >= 'a' && cmd <= 'z';
        bool stop = false;
        auto rel = [&](double x, double y) { return lower ? Pt{x + current_pos.first, y + current_pos.second} : Pt{x, y}; };
        switch (upper) {
            case 'M':
            case 'L': {
                auto x = get_num(i);
                auto y = get_num(i);
                if (!x || !y) {
                    stop = true;
                    break;
                }
                current_pos = rel(*x, *y);
                if (upper == 'M') {
                    if (!current_poly.empty()) polygons.push_back(std::move(current_poly));
                    current_poly = {current_pos};
                    cmd = lower ? 'l' : 'L';
                } else {
                    current_poly.push_back(current_pos);
                }
                has_control = false;
                break;
            }
            case 'H': {
                auto x = get_num(i);
                if (!x) {
                    stop = true;
                    break;
                }
                current_pos = {lower ? *x + current_pos.first : *x, current_pos.second};
                current_poly.push_back(current_pos);
                has_control = false;
                break;
            }
            case 'V': {
                auto y = get_num(i);
                if (!y) {
                    stop = true;
                    break;
                }
                current_pos = {current_pos.first, lower ? *y + current_pos.second : *y};
                current_poly.push_back(current_pos);
                has_control = false;
                break;
            }
            case 'C': {
                std::optional<double> v[6];
                for (auto& n : v) n = get_num(i);
                if (!std::all_of(std::begin(v), std::end(v), [](const auto& n) { return n.has_value(); })) {
                    stop = true;
                    break;
                }
                const Pt c1 = rel(*v[0], *v[1]), c2 = rel(*v[2], *v[3]), end = rel(*v[4], *v[5]);
                auto pts = get_bezier_points(current_pos, c1, c2, end, 10.0);
                current_poly.insert(current_poly.end(), pts.begin() + 1, pts.end());
                current_pos = end;
                has_control = true, last_control = c2;
                break;
            }
            case 'S': {
                std::optional<double> v[4];
                for (auto& n : v) n = get_num(i);
                if (!std::all_of(std::begin(v), std::end(v), [](const auto& n) { return n.has_value(); })) {
                    stop = true;
                    break;
                }
                const Pt c2 = rel(*v[0], *v[1]), end = rel(*v[2], *v[3]);
                const Pt p0 = current_pos;
                const Pt c1 = has_control ? Pt{2.0 * p0.first - last_control.first,
                                                   2.0 * p0.second - last_control.second}
                                              : p0;
                auto pts = get_bezier_points(p0, c1, c2, end, 10.0);
                current_poly.insert(current_poly.end(), pts.begin() + 1, pts.end());
                current_pos = end;
                has_control = true, last_control = c2;
                break;
            }
            case 'Z':
                if (!current_poly.empty()) polygons.push_back(std::move(current_poly)), current_poly.clear();
                break;
            default: break;
        }
        if (stop) break;
        // The upstream loops forever on a stray number after Z or an unknown
        // command; stop there instead.
        if (i == before) break;
    }
    if (!current_poly.empty()) polygons.push_back(std::move(current_poly));
    return polygons;
}

std::vector<Pt> arc_points(double cx, double cy, double radius, double start_deg, double end_deg, std::int64_t steps) {
    std::vector<Pt> points;
    for (std::int64_t index = 0; index <= steps; ++index) {
        const double deg = start_deg + (end_deg - start_deg) * double(index) / double(steps);
        const double rad = deg * RADS_PER_DEG;
        points.emplace_back(cx + radius * std::cos(rad), cy + radius * std::sin(rad));
    }
    return points;
}

std::vector<Pt> quad_points(Pt p0, Pt p1, Pt p2, std::int64_t steps) {
    std::vector<Pt> points;
    for (std::int64_t index = 0; index <= steps; ++index) {
        const double t = double(index) / double(steps);
        const double u = 1.0 - t;
        points.emplace_back(u * u * p0.first + 2.0 * u * t * p1.first + t * t * p2.first,
                            u * u * p0.second + 2.0 * u * t * p1.second + t * t * p2.second);
    }
    return points;
}

// ---- shadowsocks.rs ----

RgbaImage draw_shadowsocks(const fs::path& res, bool reverse, Opt color, Opt background) {
    const auto cache_file = cache_file_path(res / LOGO_CACHE_DIR, "shadowsocks",
                                            {{"background", owned(background)},
                                             {"color", owned(color)},
                                             {"reverse", bool_str(reverse)}});
    if (is_file(cache_file)) return raster::load_png(cache_file);

    std::string fill_color;
    if (non_empty(color)) {
        try {
            getrgb(*color);
        } catch (const Error&) {
            throw Error::draw("Invalid color format: " + std::string(*color) + ". Support hex and RGB strings.");
        }
        fill_color = std::string(*color);
    } else if (non_empty(background)) {
        Rgb rgb;
        try {
            rgb = getrgb(*background);
        } catch (const Error&) {
            throw Error::draw("Invalid background color format: " + std::string(*background) + ".");
        }
        const double lum = 0.2126 * double(rgb[0]) + 0.7152 * double(rgb[1]) + 0.0722 * double(rgb[2]);
        fill_color = lum > 128.0 ? "#000000" : "#FFFFFF";
    } else {
        fill_color = "#FFFFFF";
    }

    const double base_scale = 1000.0 / 150.0;
    const std::int64_t base_width = 1000;
    const auto base_height = std::int64_t(163.0 * base_scale);
    const double super_scale = 4.0;
    const double width = double(base_width) * super_scale, height = double(base_height) * super_scale;
    const double sc = base_scale * super_scale;
    const Rgba fill = opaque(getrgb(fill_color));
    auto scale_pt = [sc](Pt p) { return PtF{float(p.first * sc), float(p.second * sc)}; };

    const Pt p_l1{115.7, 119.8};
    const auto curve = get_bezier_points(p_l1, p_l1, {115.7 - 37.0, 119.8 - 10.5}, {115.7 - 50.5, 119.8 - 15.0}, 50.0);
    std::vector<PtF> pts1;
    pts1.push_back(scale_pt({139.7, 19.0}));
    for (const auto& p : curve) pts1.push_back(scale_pt(p));
    pts1.push_back(scale_pt({109.2, 51.2}));
    pts1.push_back(scale_pt({48.2, 99.4}));
    pts1.push_back(scale_pt({7.5, 86.0}));
    const std::vector<PtF> pts2{scale_pt({65.5, 116.3}), scale_pt({80.9, 121.3}), scale_pt({65.0, 145.0})};

    RgbaImage img{std::uint32_t(width), std::uint32_t(height)};
    raster::polygon(img, pts1, fill);
    raster::polygon(img, pts2, fill);
    img = raster::resize_lanczos(img, std::uint32_t(base_width), std::uint32_t(base_height));
    if (reverse) img = raster::mirror(img);
    raster::save_png(img, cache_file);
    return img;
}

// ---- vmess.rs / wireguard.rs ----

namespace {
RgbaImage bundled_logo(const fs::path& res, const char* file, const char* label, Opt background) {
    const auto path = res / LOGO_CACHE_DIR / file;
    if (!is_file(path))
        throw Error::draw(std::string(label) + " logo not found. It should be in the " + path.string());
    return ensure_contrast(raster::load_png(path), background);
}
}  // namespace

RgbaImage draw_vmess(const fs::path& res, Opt background) { return bundled_logo(res, "v2ray.png", "Vmess", background); }
RgbaImage draw_wireguard(const fs::path& res, Opt background) {
    return bundled_logo(res, "Wireguard.png", "WireGuard", background);
}

// ---- xray.rs ----

RgbaImage draw_xray(const fs::path& res, Opt background, Opt color) {
    const std::string fill_color =
        non_empty(color) ? std::string(*color) : pick_contrast_color_safe(background, "#000000", "#FFFFFF", "#000000");
    const auto cache_file =
        cache_file_path(res / LOGO_CACHE_DIR, "xray", {{"background", owned(background)}, {"color", fill_color}});
    if (is_file(cache_file)) return raster::load_png(cache_file);

    static const double shapes[4][8] = {
        {530.0, 530.0, 900.0, 530.0, 650.0, 650.0, 530.0, 1000.0},
        {470.0, 530.0, 470.0, 900.0, 350.0, 650.0, 0.0, 530.0},
        {530.0, 470.0, 530.0, 100.0, 650.0, 350.0, 1000.0, 470.0},
        {470.0, 470.0, 100.0, 470.0, 350.0, 350.0, 470.0, 0.0},
    };
    const Rgba fill = opaque(getrgb(fill_color));
    RgbaImage img(1000, 1000);
    for (const auto& s : shapes) {
        std::vector<PtF> poly;
        for (int k = 0; k < 8; k += 2) poly.emplace_back(float(s[k]), float(s[k + 1]));
        raster::polygon(img, poly, fill);
    }
    raster::save_png(img, cache_file);
    return img;
}

// ---- hysteria.rs ----

RgbaImage draw_hysteria(const fs::path& res, Opt background) {
    const std::string color2 = pick_contrast_color_safe(background, "#000000", "#FFFFFF", "#000000");
    const auto cache_file =
        cache_file_path(res / LOGO_CACHE_DIR, "hysteria", {{"background", owned(background)}, {"color2", color2}});
    if (is_file(cache_file)) return raster::load_png(cache_file);

    const std::int64_t base_width = 442, base_height = 323;
    const double scale = 8.0;
    const Rgba c2 = opaque(getrgb(color2));
    const Rgba c1 = opaque(getrgb("#ffbc00"));
    static const std::vector<std::vector<double>> polys_black = {
        {72.8, 140.45, 60.1, 285.55, 102.51, 285.55, 111.5, 182.86, 111.54, 182.86, 115.21, 140.45, 72.8, 140.45},
        {124.16, 37.75, 81.76, 37.75, 76.19, 101.36, 118.59, 101.36, 124.16, 37.75},
        {318.36, 285.56, 360.44, 285.56, 366.01, 221.95, 323.9, 221.95, 318.36, 285.56},
        {382.09, 37.76, 340.0, 37.76, 329.16, 161.66, 221.09, 161.66, 206.95, 323.31, 292.78, 201.84, 438.67, 201.84,
         442.19, 161.66, 371.25, 161.66, 382.09, 37.76},
    };
    static const std::vector<double> poly_orange = {149.41, 121.47, 3.52,   121.47, 0.0,   161.66,
                                                    221.09, 161.66, 235.23, 0.0,    149.41, 121.47};
    auto scale_points = [scale](const std::vector<double>& list) {
        std::vector<PtF> out;
        for (std::size_t k = 0; k + 1 < list.size(); k += 2)
            out.emplace_back(float(list[k] * scale), float(list[k + 1] * scale));
        return out;
    };
    RgbaImage img(std::uint32_t(double(base_width) * scale), std::uint32_t(double(base_height) * scale));
    for (const auto& p : polys_black) raster::polygon(img, scale_points(p), c2);
    raster::polygon(img, scale_points(poly_orange), c1);
    img = raster::resize_lanczos(img, std::uint32_t(base_width), std::uint32_t(base_height));
    raster::save_png(img, cache_file);
    return img;
}

// ---- miu.rs ----

namespace {
void miu_stroke(RgbaImage& img, const std::vector<Pt>& points, double width, Rgba color) {
    const double radius = width / 2.0;
    for (const auto& [x, y] : points) raster::ellipse(img, x - radius, y - radius, x + radius, y + radius, color);
    raster::line(img, points, width, color);
}
}  // namespace

RgbaImage draw_miu(const fs::path& res) {
    const auto cache_file = cache_file_path(res / LOGO_CACHE_DIR, "miu", {});
    if (is_file(cache_file)) return raster::load_png(cache_file);

    constexpr std::int64_t VIEWBOX = 512;
    constexpr double scale = 8.0, CORNER_RADIUS = 112.0, STROKE_WIDTH = 40.0, TRIANGLE_STROKE_WIDTH = 12.0;
    constexpr double OFFSET_X = -13.0, OFFSET_Y = -14.0;
    const auto size = std::uint32_t(double(VIEWBOX) * scale);
    RgbaImage img(size, size, Rgba{255, 255, 255, 0});
    const Rgba bg = opaque(getrgb("#F2793D"));
    const Rgba fg = opaque(getrgb("#FFFFFF"));
    raster::rounded_rectangle(img, 0, 0, std::int64_t(size) - 1, std::int64_t(size) - 1,
                              std::int64_t(CORNER_RADIUS * scale), bg, std::nullopt, 0);
    auto pt = [&](double x, double y) { return Pt{(x + OFFSET_X) * scale, (y + OFFSET_Y) * scale}; };
    const double stroke_width = STROKE_WIDTH * scale;

    miu_stroke(img, {pt(196.0, 204.0), pt(196.0, 400.0)}, stroke_width, fg);

    std::vector<Pt> arch{pt(196.0, 204.0), pt(196.0, 296.0)};
    for (const auto& [x, y] : arc_points(256.0, 296.0, 60.0, 180.0, 0.0, 120)) arch.push_back(pt(x, y));
    arch.push_back(pt(316.0, 204.0));
    miu_stroke(img, arch, stroke_width, fg);

    std::vector<Pt> tail;
    for (const auto& [x, y] : quad_points({316.0, 296.0}, {316.0, 348.0}, {360.0, 348.0}, 60)) tail.push_back(pt(x, y));
    miu_stroke(img, tail, stroke_width, fg);

    const double triangle_stroke = TRIANGLE_STROKE_WIDTH * scale;
    const Pt triangles[2][3] = {{{182.0, 204.0}, {182.0, 134.0}, {210.0, 204.0}},
                                {{330.0, 204.0}, {330.0, 134.0}, {302.0, 204.0}}};
    for (const auto& corners : triangles) {
        std::vector<Pt> pts;
        std::vector<PtF> ptsf;
        for (const auto& [x, y] : corners) {
            pts.push_back(pt(x, y));
            ptsf.emplace_back(float(pts.back().first), float(pts.back().second));
        }
        raster::polygon(img, ptsf, fg);
        auto closed = pts;
        closed.push_back(pts[0]);
        miu_stroke(img, closed, triangle_stroke, fg);
    }
    img = raster::resize_lanczos(img, VIEWBOX, VIEWBOX);
    raster::save_png(img, cache_file);
    return img;
}

// ---- ssh.rs ----

RgbaImage draw_ssh(const fs::path& res, bool reverse, Opt color) {
    const auto cache_file =
        cache_file_path(res / LOGO_CACHE_DIR, "ssh", {{"color", owned(color)}, {"reverse", bool_str(reverse)}});
    if (is_file(cache_file)) return raster::load_png(cache_file);

    std::string text_color = "#FFFFFF";
    if (non_empty(color)) {
        try {
            getrgb(*color);
            text_color = std::string(*color);
        } catch (const Error&) {
        }
    }
    const double v_width = 270.93332, v_height = 270.93332;
    const std::int64_t scale_size = 1000;
    const double super_scale = 4.0;
    const double width = double(scale_size) * super_scale, height = double(scale_size) * super_scale;
    const double sx = 0.26459082, sy = 0.26490621, tx = -13.684176, ty = 24.697131;
    const double fsx = width / v_width, fsy = height / v_height;
    const Rgba fg = opaque(getrgb(text_color));
    RgbaImage img{std::uint32_t(width), std::uint32_t(height), opaque(getrgb("#323330"))};
    for (const char* d : SSH_PATHS)
        for (const auto& poly : parse_svg_path(d)) {
            std::vector<PtF> np;
            for (const auto& [px, py] : poly)
                np.emplace_back(float((px * sx + tx) * fsx), float((py * sy + ty) * fsy));
            if (!np.empty()) raster::polygon(img, np, fg);
        }
    img = raster::resize_lanczos(img, std::uint32_t(scale_size), std::uint32_t(scale_size));
    if (reverse) img = raster::mirror(img);
    raster::save_png(img, cache_file);
    return img;
}

// ---- sudoku.rs ----

namespace {
void draw_star(RgbaImage& surface, Pt center, double r, Rgb color, double rotation) {
    std::vector<PtF> pts;
    for (int i = 0; i < 10; ++i) {
        const double angle = (rotation + double(i) * 36.0) * RADS_PER_DEG;
        const double dist = i % 2 == 0 ? r : r * 0.5;
        pts.emplace_back(float(center.first + std::cos(angle) * dist), float(center.second + std::sin(angle) * dist));
    }
    raster::polygon(surface, pts, opaque(color));
}
}  // namespace

RgbaImage draw_sudoku(const fs::path& res, bool reverse) {
    const auto cache_file = cache_file_path(res / LOGO_CACHE_DIR, "sudoku", {{"reverse", bool_str(reverse)}});
    if (is_file(cache_file)) return raster::load_png(cache_file);

    const std::int64_t base_size = 250;
    const double scale = 8.0;
    const std::int64_t width = base_size * 8, height = base_size * 8;
    RgbaImage img{std::uint32_t(width), std::uint32_t(height)};

    const auto grid_size = std::int64_t(130.0 * scale);
    RgbaImage grid{std::uint32_t(grid_size), std::uint32_t(grid_size)};
    const Rgb pink = getrgb("#FFB7C5"), blue = getrgb("#A0D8EF");
    const Rgba white{255, 255, 255, 255};
    raster::rounded_rectangle(grid, 0, 0, grid_size - 1, grid_size - 1, std::int64_t(15.0 * scale), white,
                              opaque(blue), std::int64_t(8.0 * scale));
    const auto off = std::int64_t(5.0 * scale), cw = std::int64_t(60.0 * scale), r8 = std::int64_t(8.0 * scale);
    raster::rounded_rectangle(grid, off, off, off + cw, off + cw, r8, opaque(pink), std::nullopt, 0);
    raster::rounded_rectangle(grid, off + cw, off, off + cw * 2, off + cw, r8, opaque(blue), std::nullopt, 0);
    raster::rounded_rectangle(grid, off, off + cw, off + cw, off + cw * 2, r8, opaque(blue), std::nullopt, 0);
    raster::rounded_rectangle(grid, off + cw, off + cw, off + cw * 2, off + cw * 2, r8, opaque(pink), std::nullopt, 0);
    const auto line_w = std::int64_t(6.0 * scale);
    raster::fill_rect(grid, off + cw, off, off + cw + line_w, off + cw * 2, white);
    raster::fill_rect(grid, off, off + cw, off + cw * 2, off + cw + line_w, white);

    const RgbaImage rotated = rotate_bilinear(grid, 5.0f, Rgba{0, 0, 0, 0});
    overlay(img, rotated, (width - std::int64_t(rotated.width)) / 2, (height - std::int64_t(rotated.height)) / 2);

    const KoiFont font = KoiFont::load(res / "alibaba-Regular.otf", std::int64_t(40.0 * scale));
    const std::string text = "SUDOKU";
    const auto [bw, bh] = font.text_bbox_bottom_right(text);
    const std::int64_t tx = (width - bw) / 2, ty = (height - bh) / 2;
    const auto stroke_w = std::int64_t(4.0 * scale);
    const Rgb stroke = getrgb("#FFB7C5");
    Canvas canvas(std::move(img));
    const float ascent = font.ascent();
    for (std::int64_t dy = -stroke_w; dy <= stroke_w; ++dy)
        for (std::int64_t dx = -stroke_w; dx <= stroke_w; ++dx)
            if (dx * dx + dy * dy <= stroke_w * stroke_w) canvas.draw_str(tx + dx, ty + dy, text, stroke, font, ascent);
    canvas.draw_str(tx, ty, text, {255, 255, 255}, font, ascent);
    img = std::move(canvas).into_image();

    draw_star(img, {double(width) / 2.0 - 70.0 * scale, double(height) / 2.0 - 50.0 * scale}, 20.0 * scale,
              getrgb("#FFD700"), -5.0);
    img = raster::resize_lanczos(img, 1000, 1000);
    if (reverse) img = raster::mirror(img);
    raster::save_png(img, cache_file);
    return img;
}

// ---- surge.rs ----

RgbaImage draw_surge(const fs::path& res, bool reverse, Opt color, Opt background) {
    const auto cache_file = cache_file_path(res / LOGO_CACHE_DIR, "surge",
                                            {{"background", owned(background)},
                                             {"color", owned(color)},
                                             {"reverse", bool_str(reverse)}});
    if (is_file(cache_file)) return raster::load_png(cache_file);

    const std::uint32_t width = 1000, height = 1000;
    std::string c1 = "#2D1E5F", c2 = "#9E6CC3";
    if (non_empty(background)) {
        try {
            if (!is_light_color(*background)) c1 = "#8D72FF", c2 = "#E4D8FF";
        } catch (const Error&) {
        }
    }
    const RgbaImage fill_img = non_empty(color)
                                   ? RgbaImage(width, height, opaque(getrgb(*color)))
                                   : raster::vertical_gradient(width, height, opaque(getrgb(c1)), opaque(getrgb(c2)));
    RgbaImage mask(width, height);
    const std::int64_t bars[5][4] = {{20, 55, 8, 15}, {33, 45, 8, 35}, {46, 26, 8, 48}, {59, 20, 8, 35}, {72, 30, 8, 15}};
    for (const auto& b : bars)
        raster::rounded_rectangle(mask, b[0] * 10, b[1] * 10, (b[0] + b[2]) * 10, (b[1] + b[3]) * 10, 40,
                                  Rgba{255, 255, 255, 255}, std::nullopt, 0);
    RgbaImage result(width, height, Rgba{0, 0, 0, 0});
    for (std::size_t i = 0; i < mask.data.size(); i += 4) {
        const float cov = float(mask.data[i + 3]) / 255.0f;
        if (cov <= 0.0f) continue;
        for (int k = 0; k < 4; ++k) result.data[i + k] = std::uint8_t(float(fill_img.data[i + k]) * cov);
    }
    if (reverse) result = raster::mirror(result);
    raster::save_png(result, cache_file);
    return result;
}

}  // namespace koipy::exporter::logo
