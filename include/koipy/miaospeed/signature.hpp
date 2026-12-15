#pragma once

// Port of utils/src/miaospeed/signature.rs (the digest only; building and
// serialising SlaveRequest is not ported yet).

#include <string>
#include <string_view>

namespace koipy::miaospeed {

inline constexpr std::string_view DEFAULT_BUILD_TOKEN = "MIAOKO4|580JxAo049R|GEnERAl|1X571R930|T0kEN";

/// Miaospeed request digest: chained SHA-512, URL-safe base64 with padding.
std::string hash_ms(std::string_view build_token, std::string_view token, std::string_view request);

}  // namespace koipy::miaospeed
