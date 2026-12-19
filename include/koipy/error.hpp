// Port of utils/src/error.rs: the core error type and its Display texts.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>

namespace koipy {

// crate::Error. what() is the Rust Display text of the variant.
class Error : public std::runtime_error {
public:
    enum class Kind {
        Config,
        ConfigPath,
        ConfigParse,
        Yaml,
        Json,
        Io,
        Crypto,
        Subscription,
        Localization,
        Transport,
        Draw,
        Unsupported,
    };

    Error(Kind kind, std::string display, std::string detail)
        : std::runtime_error(std::move(display)), kind_(kind), detail_(std::move(detail)) {}

    Kind kind() const { return kind_; }
    // The variant payload without the Chinese prefix (e.g. the bare message).
    const std::string& detail() const { return detail_; }

    static Error config(const std::string& msg) { return {Kind::Config, "配置错误: " + msg, msg}; }
    static Error config_path(const std::string& msg) { return {Kind::ConfigPath, "配置路径错误: " + msg, msg}; }
    static Error yaml(const std::string& msg) { return {Kind::Yaml, "YAML 解析失败: " + msg, msg}; }
    static Error json(const std::string& msg) { return {Kind::Json, "JSON 解析失败: " + msg, msg}; }
    // `io(path, err)`; `os_error` is the errno value, rendered like std::io::Error.
    static Error io(const std::string& path, int os_error);
    static Error crypto(const std::string& msg) { return {Kind::Crypto, "加密操作失败: " + msg, msg}; }
    static Error subscription(const std::string& msg) { return {Kind::Subscription, "订阅解析失败: " + msg, msg}; }
    static Error localization(const std::string& msg) {
        return {Kind::Localization, "本地化资源错误: " + msg, msg};
    }
    static Error transport(const std::string& msg) { return {Kind::Transport, "传输层错误: " + msg, msg}; }
    static Error draw(const std::string& msg) { return {Kind::Draw, "绘图错误: " + msg, msg}; }
    static Error unsupported(const std::string& msg) { return {Kind::Unsupported, "不支持的输入: " + msg, msg}; }

private:
    Kind kind_;
    std::string detail_;
};

// error::ConfigParseError with its Display.
struct ConfigParseError {
    std::string message;
    std::string source;
    std::optional<std::size_t> line;
    std::optional<std::size_t> column;
    std::optional<std::string> snippet;

    std::string display() const;
    Error into_error() const { return Error(Error::Kind::ConfigParse, display(), message); }
};

// Rust std::io::Error Display for an OS error ("No such file or directory (os error 2)").
std::string io_error_text(int os_error);

}  // namespace koipy
