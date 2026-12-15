// Port of utils/src/types/subinfo.rs: subscription traffic and expiry.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

#include "koipy/serde.hpp"
#include "koipy/value.hpp"

namespace koipy::localization {
class LanguagePack;
}

namespace koipy::types {

// The three shapes of `expstr`: Permanent (「长期有效」), Expired (「已过期」),
// or Until(expire).
struct ExpireState {
    enum class Kind { Permanent, Expired, Until } kind = Kind::Permanent;
    double until = 0.0;
    bool operator==(const ExpireState&) const = default;
};

// Traffic counters and expiration settings for a subscription.
struct SubInfo {
    static constexpr const char* serde_name = "SubInfo";

    double upload = 0.0;
    double download = 0.0;
    double total = 0.0;
    double used = 0.0;
    double remain = 0.0;
    double expire = 0.0;
    std::optional<std::string> site;
    std::optional<std::int64_t> update_interval;

    bool operator==(const SubInfo&) const = default;

    // Parses subscription details from an object (numbers or numeric strings).
    static SubInfo from_obj(const Value& obj);

    bool expired_at(double now) const;
    bool expired() const;
    // (days, hours, minutes) between expire and now, by absolute value.
    std::tuple<double, double, double> diff_at(double now) const;
    std::optional<std::int64_t> day_diff() const;
    std::optional<std::int64_t> hour_diff() const;
    std::optional<std::int64_t> minute_diff() const;

    double format_upload() const;
    double format_download() const;
    double format_total() const;
    double format_used() const;
    double format_remain() const;

    // Scales a byte count; returns (unit, value).
    static std::pair<std::string, double> get_uint(double value);

    ExpireState expire_state() const;
    // 「长期有效」, 「已过期」, or the local time "%Y-%m-%d %H:%M:%S".
    std::string expstr() const;
    std::string pretty_str(const localization::LanguagePack& lang) const;

    template <class V>
    void serde_fields(V& v) {
        v("upload", upload);
        v("download", download);
        v("total", total);
        v("used", used);
        v("remain", remain);
        v("expire", expire);
        v("site", site);
        v("update_interval", update_interval);
    }
};

// Python's round(): ties to even.
double py_round(double value);
// Rounds to one decimal place using ties to even.
double py_round1(double value);
// Rust `f as i64`: saturating, NaN → 0.
std::int64_t rust_f64_as_i64(double value);
// Seconds since the Unix epoch.
double unix_now();

}  // namespace koipy::types
