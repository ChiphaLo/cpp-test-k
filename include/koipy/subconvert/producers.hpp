// Subscription exporters and the convert() entry point (port of producers.rs / converter.rs).
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/subconvert/parsers.hpp"

namespace koipy::subconvert {

// SubConvertError: Parse / UnsupportedTarget. Parser errors propagate as ParseError.
class SubConvertError : public std::runtime_error {
public:
    enum class Kind { Parse, UnsupportedTarget };
    SubConvertError(Kind kind, const std::string& message) : std::runtime_error(message), kind_(kind) {}
    Kind kind() const { return kind_; }

private:
    Kind kind_;
};

extern const std::vector<std::string> CLASHMETA_TARGETS;
extern const std::vector<std::string> JSON_TARGETS;

std::string normalize_target(const std::optional<std::string>& target);
Proxy producer_normalize_proxy(const Proxy& proxy);
Proxy producer_normalize_proxy(Proxy&& proxy);
std::string py_str(const Value& value);
std::string produce_clashmeta(const std::vector<Proxy>& proxies, const Value* metadata);
std::string produce_json(const std::vector<Proxy>& proxies);
// As above, consuming the proxies instead of copying each one.
std::string produce_clashmeta(std::vector<Proxy>&& proxies, const Value* metadata);
std::string produce_json(std::vector<Proxy>&& proxies);
std::string produce(const std::vector<Proxy>& proxies, const std::optional<std::string>& target,
                    const Value* metadata);

class SubscriptionConverter {
public:
    explicit SubscriptionConverter(std::string target = "ClashMeta", bool strict = false)
        : target_(std::move(target)), parser_(strict) {}
    std::vector<Proxy> parse(std::string_view raw) const { return parser_.parse(raw); }
    std::string produce(const std::vector<Proxy>& proxies, const Value* metadata) const;
    std::string convert(std::string_view raw) const;

private:
    std::string target_;
    SubscriptionParser parser_;
};

std::string convert(std::string_view raw, const std::string& target, bool strict);
// Lossy UTF-8 decoding with a leading BOM stripped.
std::string ensure_text(std::string_view raw);

// Convenience wrappers kept for parity with converter.rs.
inline std::string clashmeta_of(const std::vector<Proxy>& proxies, const Value* metadata) {
    return produce_clashmeta(proxies, metadata);
}
inline std::string json_of(const std::vector<Proxy>& proxies) { return produce_json(proxies); }

}  // namespace koipy::subconvert
