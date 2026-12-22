// Build metadata, the counterpart of koipy_core::VERSION and bot/build.rs.
#pragma once

namespace koipy {

inline constexpr const char* VERSION = "3.0.2";

// The commit and build time injected at configure time (KOIPY_COMMIT /
// KOIPY_BUILD_TIME / SOURCE_DATE_EPOCH, else git and the configure time);
// "unknown" when neither is known.
const char* build_commit();
const char* build_time();

}  // namespace koipy
