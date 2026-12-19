#include "koipy/bot/languages.hpp"

#include <filesystem>
#include <map>

#include "koipy/bot/state.hpp"
#include "koipy/log.hpp"

namespace koipy::bot {

namespace fs = std::filesystem;

std::vector<std::pair<std::string, std::optional<std::string>>> available_languages(const config::KoiConfig& config,
                                                                                    const std::string& base_dir) {
    std::map<std::string, std::optional<std::string>> table;
    table[BUILTIN_ZH_CN] = std::nullopt;
    fs::path en_us = fs::path(base_dir) / BUILTIN_EN_US_RESOURCE;
    std::error_code ec;
    if (fs::is_regular_file(en_us, ec)) {
        table[BUILTIN_EN_US] = en_us.string();
    } else {
        log::debug("内置 en-us 语言包不存在，跳过 path=" + en_us.string());
    }
    for (const auto& [code, relative] : config.translation.resources) {
        fs::path candidate(relative);
        table[code] = (candidate.is_absolute() ? candidate : fs::path(base_dir) / candidate).string();
    }
    return {table.begin(), table.end()};
}

bool is_available_language(const config::KoiConfig& config, const std::string& base_dir, const std::string& code) {
    for (const auto& [known, path] : available_languages(config, base_dir))
        if (known == code) return true;
    return false;
}

std::string language_base_dir(const AppState& state) {
    if (auto dir = state.resources_dir()) return *dir;
    if (auto dir = state.data_dir()) return *dir;
    return {};
}

bool refresh_language(AppState& state, const std::string& code) {
    auto config = state.config();
    std::optional<std::optional<std::string>> resource;
    for (auto& [known, path] : available_languages(*config, language_base_dir(state)))
        if (known == code) resource = path;
    if (!resource) return false;
    if (!*resource) {
        state.replace_language(builtin_language());
        return true;
    }
    try {
        localization::LanguagePack overlay = localization::LanguagePack::from_yaml_file(**resource);
        localization::LanguagePack pack = builtin_language();
        pack.merge_over(overlay);
        state.replace_language(std::move(pack));
        return true;
    } catch (const std::exception& err) {
        log::warn("语言包刷新失败 path=" + **resource + " error=" + err.what());
        return false;
    }
}

}  // namespace koipy::bot
