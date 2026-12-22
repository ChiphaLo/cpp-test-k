// Port of utils/src/config/loader.rs: finds the config file and resolves
// Telegram credentials.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "koipy/config/model.hpp"

namespace koipy::config {

// Where a configuration came from, for logs and error messages.
struct ConfigSource {
    enum class Kind { File, Environment };
    Kind kind = Kind::Environment;
    std::string path;  // set for Kind::File

    static ConfigSource file(std::string p) { return {Kind::File, std::move(p)}; }
    static ConfigSource environment() { return {Kind::Environment, {}}; }
    std::string display() const;
    bool operator==(const ConfigSource&) const = default;
};

struct LoadedConfig {
    std::optional<std::string> path;
    ConfigSource source;
    KoiConfig config;
};

// config.yaml, config.yaml.backup, config.yml under `dir`, in search order.
std::vector<std::string> default_candidates(const std::string& dir);
LoadedConfig load_file(const std::string& path);
// The first candidate that is a regular file, else load_from_env().
LoadedConfig load_from_dir(const std::string& dir);
// Searches the directories in order; a candidate that exists but is not a
// regular file, or cannot be checked, is an error.
LoadedConfig load_from_dirs(const std::vector<std::string>& dirs);
// KOIPY_LICENSE + KOIPY_BOT_TOKEN (+ optional KOIPY_API_ID / KOIPY_API_HASH).
LoadedConfig load_from_env();

inline constexpr std::int32_t DEFAULT_APP_ID = 12700000 + 6503;
inline constexpr const char* DEFAULT_APP_HASH = "4344a75f9ae9d1d03f577b61e7313884";

struct BotCredentials {
    std::int32_t api_id = 0;
    std::string api_hash;
    std::string bot_token;

    static BotCredentials from_config(const BotCfg& bot);
    std::string redacted_token() const;
    bool operator==(const BotCredentials&) const = default;
};

// `123456:AA...xyz` -> `123456:***xyz`; short or odd tokens become `***`.
std::string redact_token(std::string_view token);

}  // namespace koipy::config
