#include "koipy/types/subinfo.hpp"

#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <limits>

#include "koipy/localization/pack.hpp"
#include "koipy/strutil.hpp"

namespace koipy::types {
namespace {

// serde_json Value::as_f64 / str::parse::<f64> on the trimmed string.
std::optional<double> as_f64(const Value& value) {
    if (value.is_number()) return value.get<double>();
    if (value.is_string()) return rust_parse_f64(trim(value.get_ref<const std::string&>()));
    return std::nullopt;
}

std::optional<std::int64_t> as_i64(const Value& value) {
    if (value.is_number_integer() && !value.is_number_unsigned()) return value.get<std::int64_t>();
    if (value.is_number_unsigned()) {
        const auto u = value.get<std::uint64_t>();
        if (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            return static_cast<std::int64_t>(u);
        return rust_f64_as_i64(static_cast<double>(u));
    }
    if (value.is_number_float()) return rust_f64_as_i64(value.get<double>());
    if (value.is_string()) return parse_i64(trim(value.get_ref<const std::string&>()));
    return std::nullopt;
}

// Rust `{:.N}`: printf rounding, but Rust spells NaN as "NaN".
std::string fixed(double value, int precision) {
    if (std::isnan(value)) return "NaN";
    char buf[400];
    std::snprintf(buf, sizeof buf, "%.*f", precision, value);
    return buf;
}

// chrono's `%Y`: four digits, with an explicit sign outside 0..=9999.
std::string chrono_year(long long year) {
    char buf[32];
    if (year >= 0 && year <= 9999) {
        std::snprintf(buf, sizeof buf, "%04lld", year);
    } else if (year > 9999) {
        std::snprintf(buf, sizeof buf, "+%lld", year);
    } else {
        std::snprintf(buf, sizeof buf, "-%04lld", -year);
    }
    return buf;
}

}  // namespace

std::int64_t rust_f64_as_i64(double value) {
    if (std::isnan(value)) return 0;
    if (value >= 9223372036854775808.0) return std::numeric_limits<std::int64_t>::max();
    if (value <= -9223372036854775808.0) return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(value);
}

double unix_now() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

double py_round(double value) {
    const double floored = std::floor(value);
    const double diff = value - floored;
    if (std::fabs(diff - 0.5) < DBL_EPSILON) {
        return std::fmod(floored, 2.0) == 0.0 ? floored : floored + 1.0;
    }
    return std::round(value);  // f64::round: half away from zero
}

double py_round1(double value) { return py_round(value * 10.0) / 10.0; }

SubInfo SubInfo::from_obj(const Value& obj) {
    SubInfo info;
    if (obj.is_object()) {
        auto number = [&](const char* key, double& out) {
            auto it = obj.find(key);
            if (it == obj.end()) return;
            if (auto v = as_f64(*it)) out = *v;
        };
        number("upload", info.upload);
        number("download", info.download);
        number("total", info.total);
        number("used", info.used);
        number("remain", info.remain);
        number("expire", info.expire);
        if (auto it = obj.find("site"); it != obj.end() && it->is_string()) info.site = it->get<std::string>();
        if (auto it = obj.find("update_interval"); it != obj.end()) {
            // DictCFG 兼容规则：None 保持默认；数字/数字字符串可接受。
            if (auto n = as_i64(*it)) info.update_interval = *n;
        }
    }
    if (info.upload != 0.0) info.used += info.upload;
    if (info.download != 0.0) info.used += info.download;
    if (info.total != 0.0) info.remain = info.total - info.used;
    return info;
}

bool SubInfo::expired_at(double now) const {
    if (expire <= 0.0) return false;
    return 0.0 < expire && expire < now;
}

bool SubInfo::expired() const { return expired_at(unix_now()); }

std::tuple<double, double, double> SubInfo::diff_at(double now) const {
    constexpr double DAY = 24.0 * 60.0 * 60.0;
    constexpr double HOUR = 60.0 * 60.0;
    const double abs_delta = std::fabs(expire - now);
    const double days = std::floor(abs_delta / DAY);
    double remaining = std::fmod(abs_delta, DAY);  // Rust `%` on f64 is fmod
    const double hours = std::floor(remaining / HOUR);
    remaining = std::fmod(remaining, HOUR);
    const double minutes = std::floor(remaining / 60.0);
    return {days, hours, minutes};
}

std::optional<std::int64_t> SubInfo::day_diff() const {
    if (expire <= 0.0) return std::nullopt;
    return rust_f64_as_i64(std::get<0>(diff_at(unix_now())));
}

std::optional<std::int64_t> SubInfo::hour_diff() const {
    if (expire <= 0.0) return std::nullopt;
    return rust_f64_as_i64(std::get<1>(diff_at(unix_now())));
}

std::optional<std::int64_t> SubInfo::minute_diff() const {
    if (expire <= 0.0) return std::nullopt;
    return rust_f64_as_i64(std::get<2>(diff_at(unix_now())));
}

double SubInfo::format_upload() const { return py_round(get_uint(upload).second); }
double SubInfo::format_download() const { return py_round(get_uint(download).second); }
double SubInfo::format_total() const { return py_round(get_uint(total).second); }
double SubInfo::format_used() const { return py_round1(get_uint(used).second); }
double SubInfo::format_remain() const { return py_round(get_uint(total - used).second); }

std::pair<std::string, double> SubInfo::get_uint(double value) {
    static constexpr const char* UNITS[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB", "ZiB", "YiB"};
    const char* unit = UNITS[0];
    for (std::size_t i = 1; i < std::size(UNITS); ++i) {
        if (value >= 1024.0) {
            value /= 1024.0;
            unit = UNITS[i];
        } else {
            break;
        }
    }
    return {unit, value};
}

ExpireState SubInfo::expire_state() const {
    if (expire <= 0.0) return {ExpireState::Kind::Permanent, 0.0};
    if (expired()) return {ExpireState::Kind::Expired, 0.0};
    return {ExpireState::Kind::Until, expire};
}

std::string SubInfo::expstr() const {
    if (expire <= 0.0) return "长期有效";
    if (expired()) return "已过期";
    // chrono::Local.timestamp_opt(expire as i64, 0).single(): chrono only
    // represents years up to ±262143, beyond that it yields nothing.
    const std::int64_t secs = rust_f64_as_i64(expire);
    if (secs > 8210266876799LL) return "";
    const std::time_t t = static_cast<std::time_t>(secs);
    std::tm tm{};
    if (localtime_r(&t, &tm) == nullptr) return "";
    const long long year = static_cast<long long>(tm.tm_year) + 1900;
    if (year > 262143) return "";
    char rest[32];
    std::snprintf(rest, sizeof rest, "-%02d-%02d %02d:%02d:%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
                  tm.tm_sec);
    return chrono_year(year) + rest;
}

std::string SubInfo::pretty_str(const localization::LanguagePack& lang) const {
    auto t = [&](std::string_view key, std::string_view fallback) { return lang.get_or(key, fallback); };
    std::string s;
    const std::string site_text = site && !site->empty() ? *site : t("subinfo16", "无法获取");
    s += t("SubInfo_site", "🌐官网：") + site_text + "\n";
    if (update_interval && *update_interval != 0) {
        s += t("SubInfo_update_interval", "♻️更新间隔：") + std::to_string(*update_interval) + t("hour", "小时") + "\n";
    }
    auto as_int = [](double v) { return std::to_string(rust_f64_as_i64(v)); };
    s += t("SubInfo_upload", "⬆️已用上行：") + as_int(format_upload()) + " " + get_uint(upload).first + "\n";
    s += t("SubInfo_download", "⬇️已用下行：") + as_int(format_download()) + " " + get_uint(download).first + "\n";
    s += t("SubInfo_total", "💧总流量：") + as_int(format_total()) + " " + get_uint(total).first + "\n";
    s += t("SubInfo_used", "🚗总共使用：") + fixed(format_used(), 1) + " " + get_uint(used).first + "\n";
    s += t("SubInfo_remain", "⏳剩余流量：") + as_int(format_remain()) + " " + get_uint(total - used).first + "\n";
    s += t("SubInfo_expire", "⏱️过期时间：") + expstr() + " ";
    if (auto days = day_diff()) {
        s += t("subinfo4", "剩余(") + std::to_string(*days) + t("day", "天") + std::to_string(hour_diff().value_or(0)) +
             t("hour", "小时") + std::to_string(minute_diff().value_or(0)) + t("minute", "分钟") + t("subinfo5", ")") +
             "\n";
    } else {
        s += t("subinfo4", "剩余(") + "∞" + t("day", "天") + t("subinfo5", ")") + "\n";
    }
    return s;
}

}  // namespace koipy::types
