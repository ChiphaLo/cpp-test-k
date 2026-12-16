#include "koipy/export/anime.hpp"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "koipy/error.hpp"
#include "koipy/export/naming.hpp"

extern char** environ;

namespace koipy::exporter {
namespace {

// Rust's io::Error Display: "<strerror> (os error N)".
std::string os_error(int err) { return std::string(std::strerror(err)) + " (os error " + std::to_string(err) + ")"; }

// Writes everything, reporting EPIPE instead of dying from SIGPIPE.
void write_all(int fd, const std::vector<std::uint8_t>& bytes) {
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &block, &old);
    std::size_t off = 0;
    int err = 0;
    while (off < bytes.size()) {
        ssize_t n = ::write(fd, bytes.data() + off, bytes.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = errno;
            break;
        }
        off += static_cast<std::size_t>(n);
    }
    if (err == EPIPE) {
        // Discard the pending SIGPIPE before unblocking it.
        timespec zero{0, 0};
        sigtimedwait(&block, nullptr, &zero);
    }
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    if (err != 0) throw Error::draw("写入 ffmpeg 帧数据失败: " + os_error(err));
}

std::string strip_leading_stars(const std::string& s) {
    std::size_t i = 0;
    while (i < s.size() && s[i] == '*') ++i;
    return s.substr(i);
}

}  // namespace

std::vector<std::string> build_ffmpeg_args(std::uint32_t width, std::uint32_t height, std::uint32_t fps,
                                           const std::filesystem::path& video_path) {
    return {"-f",      "rawvideo", "-pix_fmt", "rgb24",
            "-s",      std::to_string(width) + "x" + std::to_string(height),
            "-r",      std::to_string(fps),
            "-i",      "pipe:",    "-c:v",     "libx264", "-preset", "veryfast", "-crf", "23",
            "-pix_fmt", "yuv420p", "-y",       "-y",      "-vf",     "scale=trunc(iw/2)*2:trunc(ih/2)*2",
            video_path.string()};
}

std::tuple<std::uint32_t, std::uint32_t, std::vector<std::uint8_t>> KoiAnimeDraw::render_frame_bytes(
    std::int64_t frame_index) const {
    Canvas canvas = inner_.render_frame(frame_index);
    finalize_tail(canvas, inner_.cfg.image.invert, inner_.cfg.image.compress);
    return {canvas.width(), canvas.height(), canvas.to_rgb()};
}

std::pair<std::filesystem::path, std::pair<std::uint32_t, std::uint32_t>> KoiAnimeDraw::draw_video_blocking(
    const std::filesystem::path& output_dir, std::uint32_t frames, std::uint32_t fps,
    const std::string& ffmpeg_program) const {
    const std::string video_name =
        next_export_time() + "-" + sanitize_file_stem(strip_leading_stars(inner_.cfg.slavereq.task_site)) + ".mp4";
    const std::filesystem::path video_save_path = output_dir / video_name;

    auto [width, height, first_frame] = render_frame_bytes(0);
    std::vector<std::string> args = build_ffmpeg_args(width, height, fps, video_save_path);

    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0) throw Error::draw("FFmpeg 进程未正确启动");
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[0], 0);
    posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(ffmpeg_program.c_str()));
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, ffmpeg_program.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(fds[0]);
    if (rc != 0) {
        ::close(fds[1]);
        throw Error::draw("系统找不到 FFmpeg 程序，请安装或检查环境变量");
    }

    auto reap = [pid] {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    };
    try {
        write_all(fds[1], first_frame);
        for (std::int64_t i = 1; i < static_cast<std::int64_t>(frames); ++i) {
            auto [w, h, bytes] = render_frame_bytes(i);
            (void)w;
            (void)h;
            write_all(fds[1], bytes);
        }
    } catch (...) {
        // Upstream drops the child handle here without waiting; reaping
        // avoids leaving a zombie and changes nothing the caller sees.
        ::close(fds[1]);
        reap();
        throw;
    }
    ::close(fds[1]);
    reap();
    return {video_save_path, {width, height}};
}

RgbaImage first_frame_rgba(const KoiDraw& draw) { return draw.render_frame(0).image(); }

}  // namespace koipy::exporter
