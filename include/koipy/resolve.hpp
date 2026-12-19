// Port of utils/src/resolve.rs: the bundled (XOR-obfuscated) GeoIP script.
#pragma once

#include <string>
#include <string_view>

namespace koipy {

// Decodes the GeoIP script at `path`, or returns "" on any failure.
std::string resolve_geoip_script(std::string_view path);

}  // namespace koipy
