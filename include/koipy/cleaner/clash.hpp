#pragma once

// Port of utils/src/cleaner/clash.rs: loads a Clash YAML subscription, keeps the
// proxy types the backend supports, truncates long names and filters nodes.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/value.hpp"

namespace koipy::cleaner {

extern const std::vector<std::string_view> SUPPORT_PROXY_TYPE;

class ClashCleaner {
public:
    explicit ClashCleaner(std::optional<std::string_view> config = std::nullopt, bool strict_mode = false);

    static std::string notag(std::string_view config);
    static std::string read_raw_text(std::string_view data);
    static std::string read_raw_bytes(std::string_view data);
    static std::optional<std::string> extract_pass_info(std::string_view text);

    Value extras() const;
    void load(std::string_view data);
    // Parses subscription text; never treats it as a file path.
    void load_inline(std::string_view data);
    void check();
    void set_proxies(Value proxyinfo);
    void check_proxy();
    Value dns() const;
    Value hosts() const;
    Value get_proxies() const;
    std::optional<std::vector<std::string>> nodes_name() const;
    // Returns nodes_name() for invalid patterns, otherwise std::nullopt.
    std::optional<std::vector<std::string>> node_filter(std::string_view include, std::string_view exclude,
                                                        bool issave);
    // Validates both patterns before changing the node list; false when either is invalid.
    bool try_node_filter(std::string_view include, std::string_view exclude, bool issave);
    bool save(const std::string& save_path) const;

    Value yaml = Value::object();
    std::vector<std::string> unsupport_type;
    bool ignore_unsupport_proxy_type = true;
    std::optional<std::string> pass_info;
};

}  // namespace koipy::cleaner
