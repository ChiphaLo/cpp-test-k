// Port of utils/src/cleaner/result.rs.

#include "koipy/cleaner/result.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <vector>

#include "koipy/config/model.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"

namespace koipy::cleaner {

namespace {

const char* const BYTE_UNITS[6] = {"B", "KB", "MB", "GB", "TB", "PB"};
const char* const BIT_UNITS[6] = {"bps", "Kbps", "Mbps", "Gbps", "Tbps", "Pbps"};

std::optional<double> as_f64(const Value& v) {
    if (v.is_number()) return v.get<double>();
    return std::nullopt;
}

bool py_truthy(const Value& v) {
    switch (v.type()) {
        case Value::value_t::null: return false;
        case Value::value_t::boolean: return v.get<bool>();
        case Value::value_t::number_integer:
        case Value::value_t::number_unsigned:
        case Value::value_t::number_float: return v.get<double>() != 0.0;
        case Value::value_t::string: return !v.get_ref<const std::string&>().empty();
        default: return !v.empty();
    }
}

std::string py_capitalize(std::string_view s) {
    std::u32string cps = utf8_decode(s);
    if (cps.empty()) return {};
    std::string first;
    utf8_append(first, cps[0]);
    std::string rest = utf8_encode(std::u32string_view(cps).substr(1));
    return unicode_uppercase(first) + unicode_lowercase(rest);
}

double to_number(const Value& v) {
    if (v.is_number()) return v.get<double>();
    if (v.is_boolean()) return v.get<bool>() ? 1.0 : 0.0;
    if (v.is_string()) return rust_parse_f64(trim(v.get_ref<const std::string&>())).value_or(0.0);
    return 0.0;
}

std::int64_t py_int(const Value& v) {
    if (v.is_number()) return static_cast<std::int64_t>(std::trunc(v.get<double>()));
    if (v.is_boolean()) return v.get<bool>() ? 1 : 0;
    if (v.is_string()) return parse_i64(trim(v.get_ref<const std::string&>())).value_or(0);
    return 0;
}

int cmp_json(const Value& a, const Value& b) {
    auto x = as_f64(a), y = as_f64(b);
    if (x && y) return *x < *y ? -1 : (*x > *y ? 1 : 0);
    int c = result_py_str(a).compare(result_py_str(b));
    return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

std::string padding_rtt_one(const Value& value) {
    if (value.is_string()) {
        const std::string& s = value.get_ref<const std::string&>();
        std::string digits(trim(s));
        if (auto dot = digits.find('.'); dot != std::string::npos) digits.erase(dot, 1);
        bool is_digits = !digits.empty() && std::all_of(digits.begin(), digits.end(),
                                                        [](unsigned char c) { return c >= '0' && c <= '9'; });
        if (!is_digits) {
            std::string lower = unicode_lowercase(s);
            return lower.ends_with("ms") ? lower : s;
        }
    }
    std::string rendered = unicode_lowercase(result_py_str(value));
    return rendered.ends_with("ms") ? rendered : rendered + "ms";
}

Value float_value(double v) { return std::isfinite(v) ? Value(v) : Value(nullptr); }

}  // namespace

std::string result_py_str(const Value& value) {
    switch (value.type()) {
        case Value::value_t::null: return "None";
        case Value::value_t::boolean: return value.get<bool>() ? "True" : "False";
        case Value::value_t::string: return value.get<std::string>();
        case Value::value_t::number_integer: return std::to_string(value.get<std::int64_t>());
        case Value::value_t::number_unsigned: return std::to_string(value.get<std::uint64_t>());
        case Value::value_t::number_float: return zmij_format(value.get<double>());
        case Value::value_t::array: {
            std::vector<std::string> parts;
            for (const auto& i : value) parts.push_back(i.is_string() ? "'" + result_py_str(i) + "'" : result_py_str(i));
            return "[" + join(parts, ", ") + "]";
        }
        case Value::value_t::object: {
            std::vector<std::string> parts;
            for (auto it = value.begin(); it != value.end(); ++it)
                parts.push_back("'" + it.key() + "': " + result_py_str(it.value()));
            return "{" + join(parts, ", ") + "}";
        }
        default: return "None";
    }
}

std::string normalize_proxy_type(const Value& value) {
    std::string raw_type = py_truthy(value) ? result_py_str(value) : std::string();
    std::string t = unicode_lowercase(raw_type);
    if (t == "ss") return "Shadowsocks";
    if (t == "ssr" || t == "shadowsocksr") return "ShadowsocksR";
    if (t == "tuic") return "TUIC";
    if (t == "vless") return "VLESS";
    if (t == "anytls") return "AnyTLS";
    if (t.starts_with("http") || t.starts_with("socks")) return unicode_uppercase(raw_type);
    return py_capitalize(raw_type);
}

ResultCleaner::ResultCleaner(std::shared_ptr<const localization::LanguagePack> lang, std::string_view speed_format)
    : lang_(std::move(lang)) {
    speed_format_ = config::speed_format_from_str(speed_format);
    if (speed_format_ == config::SPEED_FORMAT_BYTE_BINARY) {
        base_ = 1024.0, resize_ = 1.0, size_units_ = BYTE_UNITS;
    } else if (speed_format_ == config::SPEED_FORMAT_BIT_BINARY) {
        base_ = 1024.0, resize_ = 8.0, size_units_ = BIT_UNITS;
    } else if (speed_format_ == config::SPEED_FORMAT_BIT_DECIMAL) {
        base_ = 1000.0, resize_ = 8.0, size_units_ = BIT_UNITS;
    } else {
        base_ = 1000.0, resize_ = 1.0, size_units_ = BYTE_UNITS;
    }
}

std::string ResultCleaner::k(std::string_view key, std::string_view fallback) const {
    return lang_ ? lang_->get_or(key, fallback) : std::string(fallback);
}

Value ResultCleaner::start(Value data, std::string_view sort_str) const {
    convert_proxy_typename(data);
    sort(data, sort_str);
    padding(data);
    koipy_summary(data);
    return data;
}

std::string ResultCleaner::format_size(double size) const {
    if (size == 0.0) return std::string("0") + size_units_[0];
    if (speed_format_ == config::SPEED_FORMAT_BIT_BINARY || speed_format_ == config::SPEED_FORMAT_BIT_DECIMAL)
        size *= 8.0;
    std::size_t i = 0;
    while (size >= base_ && i < 5) {
        size /= base_;
        ++i;
    }
    std::vector<char> buf(std::snprintf(nullptr, 0, "%.2f", size) + 1);
    std::snprintf(buf.data(), buf.size(), "%.2f", size);
    return std::string(buf.data()) + size_units_[i];
}

void ResultCleaner::convert_proxy_typename(Value& data) const {
    std::string key = k("Export_Type", "类型");
    auto it = data.find(key);
    if (it == data.end() || !it->is_array()) return;
    Value mapped = Value::array();
    for (const auto& t : *it) mapped.push_back(normalize_proxy_type(t));
    *it = std::move(mapped);
}

void ResultCleaner::sort(Value& data, std::string_view sort_str) const {
    std::string http_key = k("Export_HttpDelay", "HTTP延迟");
    if (!data.contains(http_key)) http_key = k("Export_HttpsDelay", "HTTPS延迟");
    std::string_view c = config::sort_alias(sort_str).value_or(config::SORT_ORIGIN);
    if (c == config::SORT_HTTP_R) sort_by_item(data, http_key, true);
    else if (c == config::SORT_HTTP) sort_by_item(data, http_key, false);
    else if (c == config::SORT_AVERAGE_SPEED_R) sort_by_item(data, k("Export_AvgSpeed", "平均速度"), true);
    else if (c == config::SORT_AVERAGE_SPEED) sort_by_item(data, k("Export_AvgSpeed", "平均速度"), false);
    else if (c == config::SORT_MAX_SPEED) sort_by_item(data, k("Export_MaxSpeed", "最大速度"), false);
    else if (c == config::SORT_MAX_SPEED_R) sort_by_item(data, k("Export_MaxSpeed", "最大速度"), true);
    else if (c == config::SORT_RTT || c == config::SORT_RTT_R) {
        std::string delay_rtt = k("Export_DelayRtt", "延迟RTT");
        std::string key = data.contains(delay_rtt) ? delay_rtt : std::string("TLS RTT");
        sort_by_item(data, key, c == config::SORT_RTT_R);
    }
}

void ResultCleaner::sort_by_item(Value& data, const std::string& item, bool reverse) const {
    auto found = data.find(item);
    if (found == data.end() || !found->is_array()) return;
    Value keys = *found;

    const std::string rtt_keys[] = {
        k("Export_Http-s-Delay", "HTTP(S)延迟"), k("Export_HttpsDelay", "HTTPS延迟"),
        k("Export_HttpDelay", "HTTP延迟"),       k("Export_DelayRtt", "延迟RTT"),
        k("Export_TlsRtt", "TLS RTT"),           k("Export_MaxRtt", "MAX RTT"),
    };
    if (!reverse && std::find(std::begin(rtt_keys), std::end(rtt_keys), item) != std::end(rtt_keys)) {
        for (auto& key : keys)
            if (key.is_number() && key.get<double>() == 0.0) key = 999999;
    }

    const std::size_t n = keys.size();
    std::vector<std::pair<std::string, Value>> detached;
    for (auto it = data.begin(); it != data.end(); ++it)
        if (!(it->is_array() && it->size() == n)) detached.emplace_back(it.key(), *it);
    // serde_json Map::remove with preserve_order is a swap_remove.
    for (const auto& [key, _] : detached) swap_remove_key(data, key);

    if (n > 0) {
        std::vector<std::size_t> order(n);
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            int c = cmp_json(keys[a], keys[b]);
            return reverse ? c > 0 : c < 0;
        });
        for (auto it = data.begin(); it != data.end(); ++it) {
            if (!it->is_array()) continue;
            Value reordered = Value::array();
            for (std::size_t i : order) reordered.push_back((*it)[i]);
            *it = std::move(reordered);
        }
        for (auto& [key, v] : detached) data[key] = std::move(v);
        auto styles = data.find(std::string(CELL_STYLE_KEY));
        if (styles != data.end() && styles->is_object()) {
            for (auto it = styles->begin(); it != styles->end(); ++it) {
                if (!it->is_array() || it->size() != n) continue;
                Value reordered = Value::array();
                for (std::size_t i : order) reordered.push_back((*it)[i]);
                *it = std::move(reordered);
            }
        }
    } else {
        for (auto& [key, v] : detached) data[key] = std::move(v);
    }
}

void ResultCleaner::padding(Value& data) const {
    for (const std::string& key : {k("Export_HttpsDelay", "HTTPS延迟"), k("Export_HttpDelay", "HTTP延迟"),
                                   k("Export_TlsRtt", "TLS RTT"), k("Export_DelayRtt", "延迟RTT"),
                                   k("Export_MaxRtt", "MAX RTT")}) {
        auto it = data.find(key);
        if (it == data.end() || !it->is_array()) continue;
        Value padded = Value::array();
        for (const auto& r : *it) padded.push_back(padding_rtt_one(r));
        *it = std::move(padded);
    }
    for (const std::string& key : {k("Export_AvgSpeed", "平均速度"), k("Export_UpAvgSpeed", "平均上行速度"),
                                   k("Export_UpMaxSpeed", "最大上行速度"), k("Export_MaxSpeed", "最大速度")}) {
        auto it = data.find(key);
        if (it == data.end() || !it->is_array()) continue;
        Value mapped = Value::array();
        for (const auto& a : *it) mapped.push_back(format_size(as_f64(a).value_or(0.0)));
        *it = std::move(mapped);
    }

    std::string sps = k("Export_SpeedPerSecond", "每秒速度");
    std::string usps = k("Export_UpSpeedPerSecond", "每秒上行速度");
    if (data.contains(sps) || data.contains(usps)) {
        calc_used(data);
        double scale = resize_ / std::pow(base_, 2);
        for (const std::string& key : {sps, usps}) {
            auto it = data.find(key);
            if (it == data.end() || !it->is_array()) continue;
            for (auto& row : *it) {
                if (!row.is_array()) continue;
                for (auto& p : row)
                    if (p.is_number()) p = float_value(p.get<double>() * scale);
            }
        }
    }

    std::string packet_loss = k("Export_PacketLoss", "丢包率");
    auto it = data.find(packet_loss);
    if (it != data.end() && it->is_array()) {
        Value mapped = Value::array();
        for (const auto& i : *it) mapped.push_back(std::to_string(py_int(i)) + "%");
        *it = std::move(mapped);
    }
}

void ResultCleaner::calc_used(Value& data) const {
    std::string traffic_key = k("Export_TrafficUsed", "消耗流量");
    auto tk = data.find(traffic_key);
    double base = tk != data.end() ? to_number(*tk) : 0.0;
    double used = 0.0;
    for (const std::string& key : {k("Export_SpeedPerSecond", "每秒速度"), k("Export_UpSpeedPerSecond", "每秒上行速度")}) {
        auto it = data.find(key);
        if (it == data.end() || !it->is_array()) continue;
        for (const auto& row : *it) {
            if (row.is_array()) {
                for (const auto& p : row) used += to_number(p);
            } else {
                used += to_number(row);
            }
        }
    }
    data[traffic_key] = float_value(base + used);
}

void ResultCleaner::koipy_summary(Value& data) const {
    std::string udp_key = k("Export_UDPType", "UDP类型");
    std::string node_key = k("Export_NodeName", "节点名称");
    if (!data.contains(udp_key) || !data.contains(node_key)) return;
    auto names = data.find(k("Export_Type", "类型"));
    if (names == data.end() || !names->is_array()) return;
    auto udpts = data.find(udp_key);
    if (!udpts->is_array()) return;
    std::string unsupported = k("Export_ProtocolNotSupported", "协议不支持");
    Value names_copy = *names;
    for (std::size_t i = 0; i < udpts->size(); ++i) {
        if (i < names_copy.size() && unicode_lowercase(result_py_str(names_copy[i])) == "sudoku")
            (*udpts)[i] = unsupported;
    }
}

}  // namespace koipy::cleaner
