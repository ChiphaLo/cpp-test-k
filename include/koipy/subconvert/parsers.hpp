// Subscription and proxy-link parsers (port of subconvet/parsers.rs).
#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/subconvert/util.hpp"

namespace koipy::subconvert {

extern const std::vector<std::string> SUPPORTED_PROXY_TYPES;

class ParseError : public std::runtime_error {
public:
    enum class Kind { NotMatched, Invalid };
    ParseError(Kind kind, const std::string& message) : std::runtime_error(message), kind_(kind) {}
    Kind kind() const { return kind_; }

private:
    Kind kind_;
};

struct SubscriptionDocument {
    std::vector<Proxy> proxies;
    Value metadata = Value::object();
    std::vector<std::string> comments;
};

std::vector<std::string> split_csv(std::string_view value);

// True when `input` starts with a proxy-link scheme (http and https excluded).
bool is_proxy_link(std::string_view input);

class SubscriptionParser {
public:
    explicit SubscriptionParser(bool strict = false) : strict_(strict) {}
    // Throws ParseError when the line is not a recognised proxy.
    Proxy parse_line(std::string_view line) const;
    std::vector<Proxy> parse(std::string_view raw) const;
    SubscriptionDocument parse_document(std::string_view raw) const;

private:
    bool strict_;
};

std::vector<Proxy> parse_subscription(std::string_view raw, bool strict);
Proxy parse_line(std::string_view line);
std::vector<Proxy> parse_structured(std::string_view text);

}  // namespace koipy::subconvert
