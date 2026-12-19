#include "koipy/config/model.hpp"

#include <stdexcept>

#include "koipy/strutil.hpp"

namespace koipy::config {

std::optional<std::string_view> sort_alias(std::string_view raw) {
    struct Entry {
        std::string_view key;
        std::string_view value;
    };
    static constexpr Entry kTable[] = {
        {"订阅原序", SORT_ORIGIN},
        {"HTTP升序", SORT_HTTP},
        {"HTTP降序", SORT_HTTP_R},
        {"平均速度升序", SORT_AVERAGE_SPEED},
        {"平均速度降序", SORT_AVERAGE_SPEED_R},
        {"最大速度升序", SORT_MAX_SPEED},
        {"最大速度降序", SORT_MAX_SPEED_R},
        {"RTT升序", SORT_RTT},
        {"RTT降序", SORT_RTT_R},
        {"origin", SORT_ORIGIN},
        {"o", SORT_ORIGIN},
        {"rh", SORT_HTTP_R},
        {"rhttp", SORT_HTTP_R},
        {"h", SORT_HTTP},
        {"http", SORT_HTTP},
        {"as", SORT_AVERAGE_SPEED},
        {"aspeed", SORT_AVERAGE_SPEED},
        {"ras", SORT_AVERAGE_SPEED_R},
        {"arspeed", SORT_AVERAGE_SPEED_R},
        {"raspeed", SORT_AVERAGE_SPEED_R},
        {"ms", SORT_MAX_SPEED},
        {"mspeed", SORT_MAX_SPEED},
        {"rms", SORT_MAX_SPEED_R},
        {"rmspeed", SORT_MAX_SPEED_R},
        {"mrspeed", SORT_MAX_SPEED_R},
        {"rtt", SORT_RTT},
        {"rrtt", SORT_RTT_R},
    };
    for (const auto& entry : kTable) {
        if (entry.key == raw) {
            return entry.value;
        }
    }
    return std::nullopt;
}

bool SubConverterCfg::islocal() const {
    // Rust uses Unicode to_lowercase(); "builtin" is ASCII so ASCII folding
    // gives the same answer for every input that can equal it... except for
    // characters whose lowercase is ASCII (e.g. the Kelvin sign). Documented.
    return ascii_lower(mode) == "builtin";
}

namespace {

void require(bool ok, const char* field, const char* expected) {
    if (!ok) {
        throw std::invalid_argument(std::string("subconverter.") + field + ": invalid type, expected " + expected);
    }
}

}  // namespace

SubConverterCfg SubConverterCfg::from_value(const Value& value) {
    SubConverterCfg cfg;
    if (value.is_null()) {
        return cfg;
    }
    require(value.is_object(), "", "a map");
    if (auto it = value.find("enable"); it != value.end() && !it->is_null()) {
        require(it->is_boolean(), "enable", "a boolean");
        cfg.enable = it->get<bool>();
    }
    if (auto it = value.find("mode"); it != value.end() && !it->is_null()) {
        require(it->is_string(), "mode", "a string");
        cfg.mode = it->get<std::string>();
    }
    if (auto it = value.find("template"); it != value.end() && !it->is_null()) {
        require(it->is_object(), "template", "a map");
        if (auto b = it->find("backend"); b != it->end() && !b->is_null()) {
            require(b->is_string(), "template.backend", "a string");
            cfg.template_.backend = b->get<std::string>();
        }
    }
    if (auto it = value.find("defaults"); it != value.end()) {
        cfg.defaults = *it;
    }
    return cfg;
}

}  // namespace koipy::config
