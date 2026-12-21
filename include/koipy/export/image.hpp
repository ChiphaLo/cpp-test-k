// RGBA8 image buffer plus the image-crate operations the report renderer uses:
// CatmullRom resize, overlay (src-over), NeuQuant quantisation and PNG I/O.
// Each one is a port of the image 0.25 / color_quant 1.1 code, so results match
// the Rust renderer pixel for pixel.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace koipy::exporter {

using Rgba = std::array<std::uint8_t, 4>;

// Reserves `bytes` in `buffer` for pixel data. On Linux a buffer of a few
// megabytes or more is also marked for transparent huge pages before it is
// first written, which cuts the page faults of a large report image by about
// 500 times; elsewhere, or where the kernel declines, it is a plain reserve.
void reserve_pixels(std::vector<std::uint8_t>& buffer, std::size_t bytes);
using Rgb = std::array<std::uint8_t, 3>;

struct RgbaImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> data;  // row-major RGBA, 4 bytes per pixel

    RgbaImage() = default;
    // RgbaImage::new: transparent black.
    RgbaImage(std::uint32_t w, std::uint32_t h);
    // RgbaImage::from_pixel.
    RgbaImage(std::uint32_t w, std::uint32_t h, Rgba px);

    bool empty() const { return width == 0 || height == 0; }
    std::uint8_t* at(std::uint32_t x, std::uint32_t y) { return data.data() + (std::size_t(y) * width + x) * 4; }
    const std::uint8_t* at(std::uint32_t x, std::uint32_t y) const {
        return data.data() + (std::size_t(y) * width + x) * 4;
    }
    Rgba get(std::uint32_t x, std::uint32_t y) const {
        const auto* p = at(x, y);
        return {p[0], p[1], p[2], p[3]};
    }
    void put(std::uint32_t x, std::uint32_t y, Rgba px) {
        auto* p = at(x, y);
        p[0] = px[0];
        p[1] = px[1];
        p[2] = px[2];
        p[3] = px[3];
    }
    bool operator==(const RgbaImage&) const = default;
};

// image::imageops::resize(.., FilterType::CatmullRom). Same size copies.
RgbaImage resize_catmull_rom(const RgbaImage& src, std::uint32_t w, std::uint32_t h);

// image::imageops::overlay: Rgba::blend for each overlapping pixel.
void overlay(RgbaImage& bottom, const RgbaImage& top, std::int64_t x, std::int64_t y);

// Rgba<u8>::blend (src-over in f32, truncating back to u8).
void blend_pixel(std::uint8_t* bottom, const std::uint8_t* top);

// color_quant::NeuQuant.
class NeuQuant {
public:
    NeuQuant(int samplefac, std::size_t colors, const std::vector<std::uint8_t>& pixels);
    std::size_t index_of(const std::uint8_t* pixel) const;
    std::vector<std::uint8_t> color_map_rgba() const;

private:
    struct Neuron {
        double r, g, b, a;
    };
    struct Color {
        int r, g, b, a;
    };
    void learn(const std::vector<std::uint8_t>& pixels);
    int contest(double b, double g, double r, double a);
    void alter_neighbour(double alpha, int rad, int i, Neuron q);
    void build_colormap();
    void build_netindex();
    std::size_t search_netindex(std::uint8_t b, std::uint8_t g, std::uint8_t r, std::uint8_t a) const;

    std::vector<Neuron> network_;
    std::vector<Color> colormap_;
    std::vector<std::size_t> netindex_;
    std::vector<double> bias_;
    std::vector<double> freq_;
    int samplefac_;
    std::size_t netsize_;
};

// PNG encoding (8-bit RGBA) and decoding (any PNG, expanded to RGBA8 like
// DynamicImage::to_rgba8). Decoding returns nullopt on any failure.
std::vector<std::uint8_t> encode_png(const RgbaImage& img);
std::vector<std::uint8_t> encode_png_rgb(const std::vector<std::uint8_t>& rgb, std::uint32_t w, std::uint32_t h);
std::optional<RgbaImage> decode_png(const std::vector<std::uint8_t>& bytes);
std::optional<RgbaImage> load_png_file(const std::filesystem::path& path);
// Throws koipy::Error on I/O failure.
void save_png_file(const RgbaImage& img, const std::filesystem::path& path);

}  // namespace koipy::exporter
