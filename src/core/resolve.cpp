#include "koipy/resolve.hpp"

#include <fstream>
#include <iterator>

#include "koipy/config/model.hpp"
#include "koipy/log.hpp"
#include "koipy/safe/safe.hpp"
#include "koipy/strutil.hpp"

namespace koipy {

std::string resolve_geoip_script(std::string_view path) {
    std::ifstream in{std::string(path), std::ios::binary};
    if (!in) {
        if (path == config::DEFAULT_GEOIP_PATH) {
            log::warn("GeoIP script not found at " + std::string(path) + " ,Please download it .");
        }
        return "";
    }
    const std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) return "";  // a directory or unreadable file: std::fs::read errors, no warning
    if (content.empty()) return "";
    std::string plain = safe::xor_text(content, safe::gen_xor_key());
    // String::from_utf8(..).unwrap_or_default()
    return is_valid_utf8(plain) ? plain : std::string();
}

}  // namespace koipy
