// Port of utils/src/logo: protocol logos drawn into report cells, cached as
// PNG files under resources/image.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/export/image.hpp"

namespace koipy::exporter::logo {

// logo/raster.rs
namespace raster {
void polygon(RgbaImage& img, const std::vector<std::pair<float, float>>& pts, Rgba color);
void ellipse(RgbaImage& img, double x1, double y1, double x2, double y2, Rgba color);
void line(RgbaImage& img, const std::vector<std::pair<double, double>>& points, double width, Rgba color);
void rounded_rectangle(RgbaImage& img, std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2,
                       std::int64_t radius, std::optional<Rgba> fill, std::optional<Rgba> outline,
                       std::int64_t width);
void fill_rect(RgbaImage& img, std::int64_t x1, std::int64_t y1, std::int64_t x2, std::int64_t y2, Rgba color);
RgbaImage max_filter_alpha(const RgbaImage& img, std::uint32_t size);
RgbaImage vertical_gradient(std::uint32_t width, std::uint32_t height, Rgba top, Rgba bottom);
RgbaImage mirror(const RgbaImage& img);
RgbaImage resize_lanczos(const RgbaImage& img, std::uint32_t w, std::uint32_t h);
RgbaImage load_png(const std::filesystem::path& path);
void save_png(const RgbaImage& img, const std::filesystem::path& path);
}  // namespace raster

// logo/contrast.rs
bool is_light_color(std::string_view color);  // throws on an invalid color
std::string pick_contrast_color(std::string_view background, std::string_view light, std::string_view dark);
std::string pick_contrast_color_safe(std::optional<std::string_view> background, std::string_view def,
                                     std::string_view light, std::string_view dark);
RgbaImage add_contrast_outline(const RgbaImage& img, std::string_view background);
RgbaImage ensure_contrast(const RgbaImage& img, std::optional<std::string_view> background);

// logo/ssh.rs
std::vector<std::pair<double, double>> get_bezier_points(std::pair<double, double> p0, std::pair<double, double> p1,
                                                         std::pair<double, double> p2, std::pair<double, double> p3,
                                                         double steps);
std::vector<std::vector<std::pair<double, double>>> parse_svg_path(std::string_view path_data);

// logo/miu.rs helpers
std::vector<std::pair<double, double>> arc_points(double cx, double cy, double radius, double start_deg,
                                                  double end_deg, std::int64_t steps);
std::vector<std::pair<double, double>> quad_points(std::pair<double, double> p0, std::pair<double, double> p1,
                                                   std::pair<double, double> p2, std::int64_t steps);

using Opt = std::optional<std::string_view>;
RgbaImage draw_shadowsocks(const std::filesystem::path& res, bool reverse, Opt color, Opt background);
RgbaImage draw_vmess(const std::filesystem::path& res, Opt background);
RgbaImage draw_wireguard(const std::filesystem::path& res, Opt background);
RgbaImage draw_xray(const std::filesystem::path& res, Opt background, Opt color);
RgbaImage draw_hysteria(const std::filesystem::path& res, Opt background);
RgbaImage draw_miu(const std::filesystem::path& res);
RgbaImage draw_ssh(const std::filesystem::path& res, bool reverse, Opt color);
RgbaImage draw_sudoku(const std::filesystem::path& res, bool reverse);
// Renders the Sudoku plane directly at `size` without the disk cache.
RgbaImage render_sudoku(std::uint32_t size);
RgbaImage draw_surge(const std::filesystem::path& res, bool reverse, Opt color, Opt background);

// logo/mod.rs
enum class LogoKind { Shadowsocks, Vmess, Hysteria, Xray, Wireguard, Miu, Ssh, Sudoku, Surge };
std::optional<std::pair<LogoKind, double>> resolve(std::string_view content_lower);
RgbaImage draw(LogoKind kind, const std::filesystem::path& resources_dir, Opt background, bool is_shadowsocksr);
std::filesystem::path cache_file_path(const std::filesystem::path& logos_dir, std::string_view name,
                                      const std::vector<std::pair<std::string, std::optional<std::string>>>& params);

}  // namespace koipy::exporter::logo
