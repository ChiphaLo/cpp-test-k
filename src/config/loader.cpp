#include "koipy/config/loader.hpp"

#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "koipy/error.hpp"
#include "koipy/strutil.hpp"

namespace koipy::config {

namespace fs = std::filesystem;

std::string ConfigSource::display() const {
    return kind == Kind::File ? path : std::string("环境变量 KOIPY_LICENSE + KOIPY_BOT_TOKEN");
}

std::vector<std::string> default_candidates(const std::string& dir) {
    fs::path base(dir);
    return {(base / "config.yaml").string(), (base / "config.yaml.backup").string(), (base / "config.yml").string()};
}

namespace {

std::string read_text(const std::string& path) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) throw Error::io(path, EISDIR);
    std::ifstream in(path, std::ios::binary);
    if (!in) throw Error::io(path, errno ? errno : ENOENT);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    std::string text = buffer.str();
    // read_to_string rejects invalid UTF-8 with InvalidData.
    if (!is_valid_utf8(text)) {
        throw Error(Error::Kind::Io, "文件读写失败 " + path + ": stream did not contain valid UTF-8",
                    "stream did not contain valid UTF-8");
    }
    return text;
}

std::optional<std::string> env_nonblank(const char* name) {
    const char* raw = std::getenv(name);
    if (!raw) return std::nullopt;
    std::string value(raw);
    if (trim(value).empty()) return std::nullopt;
    return value;
}

// Rust i64::from_str: optional sign, ASCII digits only.
std::optional<std::int64_t> rust_parse_i64(std::string_view text) {
    if (!text.empty() && text.front() == '+') text.remove_prefix(1);
    if (text.empty() || text == "-") return std::nullopt;
    std::int64_t out = 0;
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    if (ec != std::errc() || ptr != text.data() + text.size()) return std::nullopt;
    return out;
}

}  // namespace

LoadedConfig load_file(const std::string& path) {
    std::string text = read_text(path);
    LoadedConfig loaded;
    loaded.path = path;
    loaded.source = ConfigSource::file(path);
    loaded.config = KoiConfig::from_yaml_str_named(text, path);
    return loaded;
}

LoadedConfig load_from_dir(const std::string& dir) { return load_from_dirs({dir}); }

LoadedConfig load_from_dirs(const std::vector<std::string>& dirs) {
    for (const auto& dir : dirs) {
        for (const auto& candidate : default_candidates(dir)) {
            std::error_code ec;
            const auto status = fs::status(candidate, ec);
            if (ec) {
                if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) continue;
                throw Error::io(candidate, ec.value());
            }
            if (status.type() == fs::file_type::not_found) continue;
            if (status.type() == fs::file_type::regular) return load_file(candidate);
            throw Error::config_path(candidate + " 不是普通文件");
        }
    }
    return load_from_env();
}

LoadedConfig load_from_env() {
    auto license = env_nonblank("KOIPY_LICENSE");
    auto token = env_nonblank("KOIPY_BOT_TOKEN");
    if (!license || !token) {
        throw Error::config(
            "未找到配置文件，且 KOIPY_LICENSE / KOIPY_BOT_TOKEN 未同时设置。"
            "请在当前目录放置 config.yaml（可参考 resources/config.example.yaml）");
    }
    LoadedConfig loaded;
    loaded.source = ConfigSource::environment();
    loaded.config.license = *license;
    loaded.config.bot.bot_token = *token;
    if (const char* id = std::getenv("KOIPY_API_ID")) loaded.config.bot.api_id = rust_parse_i64(trim(id));
    loaded.config.bot.api_hash = env_nonblank("KOIPY_API_HASH");
    return loaded;
}

BotCredentials BotCredentials::from_config(const BotCfg& bot) {
    std::string token(trim(bot.bot_token.value_or("")));
    if (token.empty()) throw Error::config("缺少连接 Telegram 所需的配置项: bot.bot-token");
    std::string hash = bot.api_hash ? std::string(trim(*bot.api_hash)) : std::string();
    if (hash.empty()) hash = DEFAULT_APP_HASH;
    std::int64_t id = bot.api_id && *bot.api_id != 0 ? *bot.api_id : DEFAULT_APP_ID;
    // `as i32` wraps.
    return {static_cast<std::int32_t>(static_cast<std::uint32_t>(id)), hash, token};
}

std::string BotCredentials::redacted_token() const { return redact_token(bot_token); }

std::string redact_token(std::string_view token) {
    std::string_view trimmed = trim(token);
    auto colon = trimmed.find(':');
    if (colon != std::string_view::npos) {
        std::string_view id = trimmed.substr(0, colon);
        std::string_view secret = trimmed.substr(colon + 1);
        // Byte slicing in Rust panics off a char boundary; tokens are ASCII.
        if (secret.size() > 8) return std::string(id) + ":***" + std::string(secret.substr(secret.size() - 4));
    }
    if (trimmed.size() > 8) return "***" + std::string(trimmed.substr(trimmed.size() - 4));
    return "***";
}

}  // namespace koipy::config
