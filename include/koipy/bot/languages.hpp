// Port of available_languages / is_available_language / refresh_language in bot/src/telegram/mod.rs.
#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "koipy/config/model.hpp"

namespace koipy::bot {

class AppState;

inline constexpr const char* BUILTIN_ZH_CN = "zh_CN";
inline constexpr const char* BUILTIN_EN_US = "en_us";
inline constexpr const char* BUILTIN_EN_US_RESOURCE = "resources/localization/en-us.yml";

// Sorted by code; a null path means the embedded zh-CN pack.
std::vector<std::pair<std::string, std::optional<std::string>>> available_languages(const config::KoiConfig& config,
                                                                                    const std::string& base_dir);
bool is_available_language(const config::KoiConfig& config, const std::string& base_dir, const std::string& code);
// The directory language resources resolve against: resources_dir, else data_dir, else "".
std::string language_base_dir(const AppState& state);
// Swaps in the pack for `code`; false when it is unknown or fails to load.
bool refresh_language(AppState& state, const std::string& code);

}  // namespace koipy::bot
