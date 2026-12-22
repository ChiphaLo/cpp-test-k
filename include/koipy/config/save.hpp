// Port of utils/src/config/save.rs: persists configuration files and their backups.
#pragma once

#include <filesystem>
#include <functional>
#include <string_view>

namespace koipy::config {

// Writes `content` to `path`, first copying the previous contents to `path.backup`.
// Saves from the bot and the Web API are serialized. Throws koipy::Error on failure.
void write_config(const std::filesystem::path& path, std::string_view content);

namespace detail {

// Writes every byte to fd. Returns 0 or an errno value.
int write_all(int fd, std::string_view data);

// Runs `overwrite(content)`; on failure restores `previous` and returns the first error.
int overwrite_with_rollback(std::string_view content, std::string_view previous,
                            const std::function<int(std::string_view)>& overwrite);
// Rewrites an open file in place, keeping its inode. Returns 0 or an errno value.
int update_mount(int fd, std::string_view content, std::string_view previous);
// True when the open file sits on a different mount than its parent directory.
bool is_file_mount(const std::filesystem::path& path, int fd);

}  // namespace detail

}  // namespace koipy::config
