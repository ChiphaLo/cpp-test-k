// Port of utils/src/export/emoji.rs: emoji run splitting, local emoji asset
// lookup (Twemoji / OpenMoji) and the one-time Twemoji download.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace koipy::exporter {

bool is_emoji(std::string_view s);
std::size_t emoji_table_size();
std::size_t emoji_max_len();

struct Node {
    bool is_emoji = false;
    std::string content;
    bool operator==(const Node&) const = default;
};

std::vector<std::vector<Node>> to_nodes(std::string_view text);

class EmojiSource {
public:
    enum class Kind { Twemoji, Openmoji };
    static EmojiSource from_config_name(std::string_view name, const std::filesystem::path& resources_dir);
    static EmojiSource twemoji(const std::filesystem::path& resources_dir);
    static EmojiSource openmoji(const std::filesystem::path& resources_dir);

    std::optional<std::filesystem::path> get_file_path(std::string_view emoji) const;
    std::string_view kind_name() const;
    Kind kind() const { return kind_; }

private:
    EmojiSource(Kind k, std::filesystem::path dir) : kind_(k), assets_dir_(std::move(dir)) {}
    Kind kind_;
    std::filesystem::path assets_dir_;
};

inline constexpr std::string_view TWEMOJI_DOWNLOAD_URL =
    "https://github.com/twitter/twemoji/archive/refs/tags/v14.0.2.zip";

// Downloads and unpacks Twemoji into resources/emoji/twemoji unless it exists.
bool ensure_twemoji(const std::filesystem::path& resources_dir, std::optional<std::string> proxy);

// Unpacks a zip, dropping its top-level directory, into emoji_dir/twemoji.
// Returns an error message on failure.
std::optional<std::string> extract_twemoji_zip(const std::filesystem::path& zip_path,
                                               const std::filesystem::path& emoji_dir);

}  // namespace koipy::exporter
