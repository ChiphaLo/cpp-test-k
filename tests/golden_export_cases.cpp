// Golden ops for image rendering (tests/golden/export_*.json). Images are
// compared by size and an FNV-1a 64 hash of their RGBA bytes, which the Rust
// oracle computes the same way.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <unistd.h>

#include "koipy/export/canvas.hpp"
#include "koipy/export/font.hpp"
#include "koipy/export/logo.hpp"
#include "koipy/value.hpp"

using koipy::Value;
namespace ex = koipy::exporter;
namespace fs = std::filesystem;

std::optional<Value> run_export_case(const std::string& op, const Value& c);
std::optional<Value> run_draw_case(const std::string& op, const Value& c);

namespace {

std::string fnv1a(const std::vector<std::uint8_t>& bytes) {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    for (auto b : bytes) {
        h ^= b;
        h *= 0x100000001b3ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

Value summary(const ex::RgbaImage& img) { return Value{{"w", img.width}, {"h", img.height}, {"fnv", fnv1a(img.data)}}; }

std::optional<std::string> opt_str(const Value& c, const char* key) {
    auto it = c.find(key);
    if (it == c.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

std::int64_t num(const Value& c, const char* key, std::int64_t def) {
    auto it = c.find(key);
    return it != c.end() && it->is_number_integer() ? it->get<std::int64_t>() : def;
}

ex::Rgb rgb_of(const Value& c, const char* key, ex::Rgb def) {
    auto it = c.find(key);
    if (it == c.end() || !it->is_array() || it->size() < 3) return def;
    return {std::uint8_t((*it)[0].get<int>()), std::uint8_t((*it)[1].get<int>()), std::uint8_t((*it)[2].get<int>())};
}

const fs::path kResources = KOIPY_RESOURCES_DIR;

fs::path temp_resources() {
    static std::atomic<int> n{0};
    auto dir = fs::temp_directory_path() / ("koipy-golden-res-" + std::to_string(::getpid()) + "-" + std::to_string(n++));
    fs::remove_all(dir);
    fs::create_directories(dir / "image");
    fs::copy_file(kResources / "alibaba-Regular.otf", dir / "alibaba-Regular.otf");
    for (const char* f : {"v2ray.png", "Wireguard.png"}) fs::copy_file(kResources / "image" / f, dir / "image" / f);
    return dir;
}

const char* kind_name(ex::logo::LogoKind k) {
    using K = ex::logo::LogoKind;
    switch (k) {
        case K::Shadowsocks: return "Shadowsocks";
        case K::Vmess: return "Vmess";
        case K::Hysteria: return "Hysteria";
        case K::Xray: return "Xray";
        case K::Wireguard: return "Wireguard";
        case K::Miu: return "Miu";
        case K::Ssh: return "Ssh";
        case K::Sudoku: return "Sudoku";
        case K::Surge: return "Surge";
    }
    return "?";
}

Value logo_case(const Value& c) {
    namespace lg = ex::logo;
    const auto res = temp_resources();
    const auto bg = opt_str(c, "background");
    const auto color = opt_str(c, "color");
    const bool reverse = c.value("reverse", false);
    const std::string kind = c.value("kind", "");
    auto view = [](const std::optional<std::string>& s) -> lg::Opt {
        return s ? lg::Opt(*s) : std::nullopt;
    };
    auto draw = [&]() -> ex::RgbaImage {
        if (kind == "shadowsocks") return lg::draw_shadowsocks(res, reverse, view(color), view(bg));
        if (kind == "vmess") return lg::draw_vmess(res, view(bg));
        if (kind == "wireguard") return lg::draw_wireguard(res, view(bg));
        if (kind == "xray") return lg::draw_xray(res, view(bg), view(color));
        if (kind == "hysteria") return lg::draw_hysteria(res, view(bg));
        if (kind == "miu") return lg::draw_miu(res);
        if (kind == "ssh") return lg::draw_ssh(res, reverse, view(color));
        if (kind == "sudoku") return lg::draw_sudoku(res, reverse);
        if (kind == "surge") return lg::draw_surge(res, reverse, view(color), view(bg));
        throw std::runtime_error("unknown logo " + kind);
    };
    struct Cleanup {
        fs::path p;
        ~Cleanup() { fs::remove_all(p); }
    } cleanup{res};
    const auto img = draw();
    if (kind == "shadowsocks" || kind == "xray" || kind == "ssh") {
        if (!(draw() == img)) throw std::runtime_error("cached logo differs");
    }
    std::vector<std::string> files;
    for (const auto& e : fs::directory_iterator(res / "image")) files.push_back(e.path().filename().string());
    std::sort(files.begin(), files.end());
    return Value{{"image", summary(img)}, {"files", files}};
}

}  // namespace

std::optional<Value> run_export_case(const std::string& op, const Value& c) {
    if (op == "logo") return logo_case(c);
    if (op == "logo_resolve") {
        Value out = Value::array();
        for (const auto& n : c.at("names")) {
            auto r = ex::logo::resolve(n.get<std::string>());
            out.push_back(r ? Value::array({kind_name(r->first), r->second}) : Value(nullptr));
        }
        return out;
    }
    if (op == "svg_path") {
        Value out = Value::array();
        for (const auto& poly : ex::logo::parse_svg_path(c.value("input", ""))) {
            Value p = Value::array();
            for (const auto& [x, y] : poly) p.push_back(Value::array({x, y}));
            out.push_back(p);
        }
        return out;
    }
    if (op == "draw_text") {
        const auto font = ex::KoiFont::load(kResources / "alibaba-Regular.otf", num(c, "size", 38));
        ex::Canvas canvas(std::uint32_t(num(c, "w", 400)), std::uint32_t(num(c, "h", 120)), {255, 255, 255, 255});
        ex::TextOpts opts;
        opts.frame_index = num(c, "frame", -1);
        opts.spacing = num(c, "spacing", 4);
        const std::string text = c.value("text", "");
        canvas.draw_text(num(c, "x", 0), num(c, "y", 0), text, rgb_of(c, "fill", {0, 0, 0}), font, opts);
        if (c.contains("alpha"))
            canvas.draw_str_rgba(0, 0, c.value("rgba_text", "koipy"), {10, 20, 30},
                                 std::uint8_t(c.at("alpha").get<int>()), font, font.ascent());
        if (c.value("quantize", false)) canvas.quantize_256();
        if (c.contains("round")) canvas.round_corners(c.at("round").get<std::uint32_t>());
        const auto [bw, bh] = font.text_bbox_bottom_right(text);
        return Value{{"image", summary(canvas.image())},
                     {"width", font.text_width(text)},
                     {"bbox", Value::array({bw, bh})}};
    }
    return run_draw_case(op, c);
}
