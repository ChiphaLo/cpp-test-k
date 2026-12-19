// Port of bot/src/demo.rs: the sample report behind the "示例图" button.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "koipy/config/model.hpp"

namespace koipy::bot {

// The protocols the sample rows cycle through.
const std::vector<std::string>& demo_protocols();

// The seeded generator for the sample numbers; range() is inclusive.
class DemoLcg {
public:
    explicit DemoLcg(std::uint64_t seed) : state_(seed) {}
    std::int64_t range(std::int64_t lo, std::int64_t hi);

private:
    std::uint64_t state_;
};

// Draws the sample report with the configured colours; throws on a missing font.
std::vector<std::uint8_t> render_demo_png(const config::KoiConfig& config, const std::filesystem::path& resources_dir);

}  // namespace koipy::bot
