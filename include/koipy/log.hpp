// Minimal leveled logging to stderr, standing in for the `tracing` crate.
#pragma once

#include <atomic>
#include <string_view>

namespace koipy::log {

enum class Level { Debug = 10, Info = 20, Warning = 30, Error = 40, Critical = 50, Disabled = 1000 };

// Messages below this level are dropped. Defaults to Info.
void set_level(Level level);
Level level();

void write(Level level, std::string_view message);
inline void debug(std::string_view m) { write(Level::Debug, m); }
inline void info(std::string_view m) { write(Level::Info, m); }
inline void warn(std::string_view m) { write(Level::Warning, m); }
inline void error(std::string_view m) { write(Level::Error, m); }

}  // namespace koipy::log
