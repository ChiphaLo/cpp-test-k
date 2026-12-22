// Port of utils/src/config/save.rs.

#include "koipy/config/save.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>

#include "koipy/error.hpp"
#include "koipy/log.hpp"

namespace koipy::config {

namespace fs = std::filesystem;

namespace detail {

int write_all(int fd, std::string_view data) {
    while (!data.empty()) {
        const ssize_t n = ::write(fd, data.data(), data.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            return errno;
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return 0;
}

namespace {

std::optional<long long> mount_id(int fd) {
    std::ifstream in("/proc/self/fdinfo/" + std::to_string(fd));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.starts_with("mnt_id:")) continue;
        try {
            return std::stoll(line.substr(7));
        } catch (const std::exception&) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

}  // namespace

int overwrite_with_rollback(std::string_view content, std::string_view previous,
                            const std::function<int(std::string_view)>& overwrite) {
    if (const int err = overwrite(content)) {
        if (const int rollback = overwrite(previous))
            log::error("Config restore failed; recover from the backup rollback=" + std::to_string(rollback));
        return err;
    }
    return 0;
}

int update_mount(int fd, std::string_view content, std::string_view previous) {
    // Keep the mounted inode and truncate only after the new bytes are written.
    return overwrite_with_rollback(content, previous, [fd](std::string_view data) -> int {
        if (::lseek(fd, 0, SEEK_SET) < 0) return errno;
        if (const int err = write_all(fd, data)) return err;
        if (::ftruncate(fd, static_cast<off_t>(data.size())) != 0) return errno;
        if (::fsync(fd) != 0) return errno;
        return 0;
    });
}

bool is_file_mount(const fs::path& path, int fd) {
    const fs::path parent = path.has_parent_path() ? path.parent_path() : fs::path(".");
    const int dir = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return false;
    const auto parent_id = mount_id(dir);
    ::close(dir);
    const auto file_id = mount_id(fd);
    return file_id && parent_id && *file_id != *parent_id;
}

}  // namespace detail

namespace {

std::string random_suffix() {
    static std::mutex mu;
    static std::mt19937_64 rng{std::random_device{}()};
    std::lock_guard lock(mu);
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(rng()));
    return buf;
}

// Renames a staged file over `path`; a single-file bind mount is rewritten in place.
int install(const fs::path& tmp, const fs::path& path, std::string_view content,
            const std::optional<std::string>& original) {
    if (::rename(tmp.c_str(), path.c_str()) == 0) return 0;
    const int err = errno;
#ifdef __linux__
    struct stat st {};
    if (err == EBUSY && original && ::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) return errno;
        if (detail::is_file_mount(path, fd)) {
            ::unlink(tmp.c_str());
            const int rc = detail::update_mount(fd, content, *original);
            ::close(fd);
            return rc;
        }
        ::close(fd);
    }
#endif
    return err;
}

void replace(const fs::path& path, std::string_view content, const std::optional<std::string>& original) {
    const fs::path tmp = path.parent_path() / (".koipy.tmp-" + random_suffix());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) throw Error::io(tmp.string(), errno);
    int err = detail::write_all(fd, content);
    if (err == 0 && ::fsync(fd) != 0) err = errno;
    ::close(fd);
    if (err != 0) {
        ::unlink(tmp.c_str());
        throw Error::io(tmp.string(), err);
    }
    if (const int rc = install(tmp, path, content, original)) {
        ::unlink(tmp.c_str());
        throw Error::io(path.string(), rc);
    }
}

}  // namespace

void write_config(const fs::path& path, std::string_view content) {
    // Serialize the backup and replacement across bot and Web API saves.
    static std::mutex save_mutex;
    std::lock_guard lock(save_mutex);
    std::optional<std::string> original;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        std::string bytes;
        char buf[65536];
        ssize_t n = 0;
        while ((n = ::read(fd, buf, sizeof buf)) > 0) bytes.append(buf, static_cast<std::size_t>(n));
        const int err = n < 0 ? errno : 0;
        ::close(fd);
        if (err != 0) throw Error::io(path.string(), err);
        original = std::move(bytes);
        replace(fs::path(path.string() + ".backup"), *original, std::nullopt);
    } else if (errno != ENOENT) {
        throw Error::io(path.string(), errno);
    }
    replace(path, content, original);
}

}  // namespace koipy::config
