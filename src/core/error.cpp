#include "koipy/error.hpp"

#include <cstring>

namespace koipy {

std::string io_error_text(int os_error) {
    // Rust capitalizes nothing: std::io::Error shows strerror text + " (os error N)".
    return std::string(std::strerror(os_error)) + " (os error " + std::to_string(os_error) + ")";
}

Error Error::io(const std::string& path, int os_error) {
    std::string source = io_error_text(os_error);
    return {Kind::Io, "文件读写失败 " + path + ": " + source, source};
}

std::string ConfigParseError::display() const {
    std::string location = source;
    if (line) {
        location += ": 第 " + std::to_string(*line) + " 行";
        if (column) location += "，第 " + std::to_string(*column) + " 列";
    }
    std::string out = "配置文件解析失败 (" + location + "): " + message;
    if (snippet) out += "\n\n" + *snippet;
    return out;
}

}  // namespace koipy
