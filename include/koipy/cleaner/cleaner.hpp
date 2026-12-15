#pragma once

// Port of utils/src/cleaner/mod.rs: command-argument helpers, subscription URL
// extraction, converter URL templating and address masking.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/config/model.hpp"
#include "koipy/value.hpp"

namespace koipy::cleaner {

struct ArgCleaner {
    /// Trims, splits on `sep` and drops empty pieces. `nullopt` → empty.
    static std::vector<std::string> getarg(std::optional<std::string_view> text, std::string_view sep);
    /// Splits `text` (or `instance_text` when `text` is absent) on spaces.
    static std::optional<std::vector<std::string>> getall(std::optional<std::string_view> instance_text,
                                                          std::optional<std::string_view> text);
    static std::optional<std::vector<std::string>> remove_standalone_mention(std::optional<std::string_view> text,
                                                                             std::optional<std::string_view> username);
    static std::optional<std::vector<std::string>> remove_standalone_mentions(
        std::optional<std::string_view> text, const std::vector<std::string>& usernames);
};

/// Finds an http(s) URL in `text`, or builds a converter URL from a protocol link.
std::optional<std::string> parse_url(std::string_view text, const config::SubConverterCfg* subcvtconf = nullptr);

/// Display name for a subscription: "*.*.tld" or "ID-<sha1 prefix>".
std::string parse_site(std::string_view suburl);

/// Authority part of a URL, keeping case and userinfo.
std::string netloc_of(std::string_view url);

/// Parses `?key=value&...` options after a command into an ordered JSON object.
Value parse_command_option(std::string_view command);

std::string protocol_join(std::string_view protocol_link, const config::SubConverterCfg& subcvtconf);
std::string sub_convert(std::string_view suburl, const config::SubConverterCfg& subcvtconf);

/// Replaces IPv4, IPv6 and domain names with "***".
std::string hide_sensitive_address(std::string_view text);

/// Absolute paths, or relative paths whose components are ".", ".." or identifiers.
bool is_valid_path(std::string_view path);

}  // namespace koipy::cleaner
