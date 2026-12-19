// Animated result reports encoded as MP4 through FFmpeg
// (upstream utils/src/export/anime.rs).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "koipy/export/draw.hpp"

namespace koipy::exporter {

// Arguments for `ffmpeg` reading raw RGB24 frames from stdin. The repeated
// "-y" is upstream's.
std::vector<std::string> build_ffmpeg_args(std::uint32_t width, std::uint32_t height, std::uint32_t fps,
                                           const std::filesystem::path& video_path);

class KoiAnimeDraw {
public:
    explicit KoiAnimeDraw(KoiDraw inner) : inner_(std::move(inner)) {}

    const KoiDraw& inner() const { return inner_; }
    bool is_anime() const { return true; }

    // One frame after inversion and compression, as width, height and RGB24 bytes.
    std::tuple<std::uint32_t, std::uint32_t, std::vector<std::uint8_t>> render_frame_bytes(std::int64_t frame_index) const;

    // Pipes `frames` frames into `ffmpeg` (found on PATH, or `ffmpeg_program`
    // when given) and waits for it. Returns the MP4 path and the frame size.
    // Throws Error::draw when FFmpeg cannot be started or stops reading.
    std::pair<std::filesystem::path, std::pair<std::uint32_t, std::uint32_t>> draw_video_blocking(
        const std::filesystem::path& output_dir, std::uint32_t frames, std::uint32_t fps,
        const std::string& ffmpeg_program = "ffmpeg") const;

private:
    KoiDraw inner_;
};

// The first frame as RGBA, for previews and tests.
RgbaImage first_frame_rgba(const KoiDraw& draw);

}  // namespace koipy::exporter
