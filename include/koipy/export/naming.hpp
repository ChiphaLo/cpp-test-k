// Port of the file-naming helpers in utils/src/export/mod.rs and the duration
// format in utils/src/export/config.rs.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace koipy::exporter {

// Replaces characters Windows rejects in file names, trims trailing spaces and
// dots, caps the stem at 111 bytes and prefixes reserved device names with "_".
std::string sanitize_file_stem(std::string_view input);

// Local "YYYY-MM-DDTHH-MM-SS.mmm", never the same label twice in a row.
std::string next_export_time();

std::string format_duration_bare(std::int64_t total_secs);
std::string format_duration(std::int64_t total_secs);

}  // namespace koipy::exporter
