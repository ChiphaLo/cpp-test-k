#include "koipy/bot/results.hpp"

#include <algorithm>
#include <clocale>
#include <cmath>
#include <cwctype>
#include <locale.h>

#include "koipy/bot/geo.hpp"
#include "koipy/bot/request.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/localization/color.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

namespace ms = koipy::miaospeed;

ResultKeys ResultKeys::from_pack(const localization::LanguagePack& pack) {
    auto k = [&](std::string_view key, std::string_view fallback) { return pack.get_or(key, fallback); };
    ResultKeys r;
    r.node_name = k("Export_NodeName", "节点名称");
    r.type = k("Export_Type", "类型");
    r.thread = k("Export_Thread", "线程");
    r.http_s_delay = k("Export_Http-s-Delay", "HTTP(S)延迟");
    r.http_delay = k("Export_HttpDelay", "HTTP延迟");
    r.https_delay = k("Export_HttpsDelay", "HTTPS延迟");
    r.tls_rtt = k("Export_TlsRtt", "TLS RTT");
    r.delay_rtt = k("Export_DelayRtt", "延迟RTT");
    r.udp_type = k("Export_UDPType", "UDP类型");
    r.avg_speed = k("Export_AvgSpeed", "平均速度");
    r.up_avg_speed = k("Export_UpAvgSpeed", "平均上行速度");
    r.max_speed = k("Export_MaxSpeed", "最大速度");
    r.up_max_speed = k("Export_UpMaxSpeed", "最大上行速度");
    r.speed_per_second = k("Export_SpeedPerSecond", "每秒速度");
    r.up_speed_per_second = k("Export_UpSpeedPerSecond", "每秒上行速度");
    r.max_rtt = k("Export_MaxRtt", "MAX RTT");
    r.max_http = k("Export_MaxHttp", "MAX HTTP");
    r.rtt_std_dev = k("Export_RttStdDev", "RTT标准差");
    r.http_std_dev = k("Export_HttpStdDev", "HTTP标准差");
    r.total_rtt = k("Export_TotalRtt", "总RTT");
    r.total_http = k("Export_TotalHttp", "总HTTP");
    r.http_status_code = k("Export_HttpStatusCode", "HTTP状态码");
    r.packet_loss = k("Export_PacketLoss", "丢包率");
    r.hijack = k("Export_Hijack", "测速劫持");
    r.hijack_true = k("Export_Hijack-True", "✅未劫持");
    r.hijack_false = k("Export_Hijack-False", "❌被劫持");
    r.invalid = k("Export_Invalid", "无效字段");
    r.traffic_used = k("Export_TrafficUsed", "消耗流量");
    r.region = k("Export_Region", "地区");
    r.as_number = k("Export_AS", "AS编号");
    r.org = k("Export_Org", "组织");
    r.stack = k("Export_Stack", "栈");
    r.cluster = k("Export_Cluster", "簇");
    r.inbound_ip_range = k("Export_InboundIPRange", "入口ip段");
    r.inbound_address = k("Export_InboundAddress", "入口地址");
    r.detail_region = k("Export_DetailRegion", "详细地区");
    r.outbound_ip = k("Export_OutboundIP", "出口ip");
    r.outbound_node_name = k("Export_OutboundNodeName", "节点名称");
    r.outbound_count = k("Export_OutboundCount", "出口数量");
    r.entrance = k("Export_Entrance", "入口");
    r.backend = k("Export_Backend", "后端");
    r.mutil_backend = k("Export_Mutil-Backend", "集群后端");
    r.protocol_not_supported = k("Export_ProtocolNotSupported", "协议不支持");
    return r;
}

Value decode_matrix_payload(const std::optional<std::string>& payload) {
    if (!payload || payload->empty()) return Value::object();
    Value decoded;
    try {
        decoded = Value::parse(*payload);
    } catch (const std::exception& e) {
        throw BackendError(BackendErrorKind::Protocol, std::string("invalid matrix payload: ") + e.what());
    }
    return decoded.is_object() ? decoded : Value::object();
}

std::string value_text(const Value& v) { return v.is_string() ? v.get<std::string>() : to_json_string(v, false); }

namespace {

std::string joined_values(const Value& value) {
    if (!value.is_array()) return "❌";
    std::string out;
    bool first = true;
    for (const auto& v : value) {
        if (!first) out += ',';
        first = false;
        out += value_text(v);
    }
    return out;
}

Value payload_value(const Value& payload, std::string_view key, Value fallback) {
    if (const Value* v = get(payload, key)) return *v;
    return fallback;
}

std::string payload_str(const Value& payload, std::string_view key) {
    const Value* v = get(payload, key);
    return v && v->is_string() ? v->get<std::string>() : std::string();
}

bool is_alphabetic(char32_t cp) {
    if (cp < 0x80) return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
    static locale_t loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", static_cast<locale_t>(nullptr));
    return loc && iswalpha_l(static_cast<wint_t>(cp), loc);
}

std::optional<std::string> parse_csv_rgb(std::string_view text) {
    const std::string csv_text(trim(replace_all(text, "，", ",")));
    std::string_view trimmed = trim(csv_text);
    std::string_view inner = trimmed;
    if (trimmed.starts_with('(') && trimmed.size() >= 2 && trimmed.ends_with(')'))
        inner = trim(trimmed.substr(1, trimmed.size() - 2));
    if (inner.find(',') == std::string_view::npos) return std::nullopt;
    for (char32_t cp : utf8_decode(inner))
        if (is_alphabetic(cp)) return std::nullopt;
    const auto parts = split(inner, ",");
    if (parts.size() < 3) return std::nullopt;
    std::int64_t values[3];
    for (int i = 0; i < 3; ++i) {
        std::string_view part = trim(parts[i]);
        if (part.empty()) return std::nullopt;
        auto value = rust_parse_f64(part);
        if (!value) return std::nullopt;
        // Rust `as i64` saturates and maps NaN to 0.
        std::int64_t v = 0;
        if (std::isnan(*value)) v = 0;
        else if (*value >= 9.2233720368547758e18) v = INT64_MAX;
        else if (*value <= -9.2233720368547758e18) v = INT64_MIN;
        else v = static_cast<std::int64_t>(*value);
        if (v < 0 || v > 255) return std::nullopt;
        values[i] = v;
    }
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", static_cast<int>(values[0]), static_cast<int>(values[1]),
                  static_cast<int>(values[2]));
    return std::string(buf);
}

bool reorder_rows(Value& values, const std::vector<std::size_t>& rows) {
    if (values.size() != rows.size()) return false;
    Value old = std::move(values);
    values = Value::array();
    for (std::size_t row : rows) {
        values.push_back(std::move(old[row]));
        old[row] = Value(nullptr);
    }
    return true;
}

}  // namespace

void append_column(Value& info, const std::string& key, Value value) {
    auto it = info.find(key);
    if (it == info.end()) {
        info[key] = Value::array({std::move(value)});
    } else if (it->is_array()) {
        it->push_back(std::move(value));
    }
}

std::optional<std::string> normalize_color(std::string_view raw) {
    std::string_view text = trim(raw);
    if (text.empty()) return std::nullopt;
    if (auto hex = parse_csv_rgb(text)) return hex;
    return localization::color::parse(text);
}

Value extract_script_style(const Value& payload) {
    Value style = Value::object();
    const Value* bg = get(payload, "Background");
    if (!bg || !bg->is_string()) return style;
    std::string_view t = trim(bg->get_ref<const std::string&>());
    if (t.empty()) return style;
    if (auto hex = normalize_color(t)) style["bg"] = *hex;
    return style;
}

void append_style_cell(Value& info, const std::string& key, Value style) {
    auto it = info.find(std::string(STYLE_KEY));
    if (it == info.end()) {
        info[std::string(STYLE_KEY)] = Value::object();
        it = info.find(std::string(STYLE_KEY));
    }
    if (!it->is_object()) return;
    auto cells = it->find(key);
    if (cells == it->end()) {
        (*it)[key] = Value::array();
        cells = it->find(key);
    }
    if (cells->is_array()) cells->push_back(std::move(style));
}

ResultAccumulator::ResultAccumulator(const ms::SlaveRequest& request, const std::vector<Value>& nodes)
    : request_(request), nodes_(nodes), keys_(ResultKeys::from_pack(builtin_language())),
      progress_rows_(nodes.size()) {
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const Value* name = get(nodes[i], "name");
        if (name && name->is_string() && !name->get_ref<const std::string&>().empty())
            positions_[name->get<std::string>()].push_back(i);
    }
}

void ResultAccumulator::set_geo(SlaveRuntimeOption runtime) {
    geo_ = true;
    geo_runtime_ = std::move(runtime);
}

Value ResultAccumulator::empty_result() const {
    Value info = Value::object();
    info[keys_.node_name] = Value::array();
    info[keys_.type] = Value::array();
    return info;
}

Value ResultAccumulator::take_final_result() {
    Value out = final_data_ ? std::move(*final_data_) : Value::object();
    final_data_.reset();
    return out;
}

Value ResultAccumulator::convert_result(const ms::SlaveResponse& response) {
    Value info = empty_result();
    for (const auto& slot : sort_slots(response.Result.Results)) {
        append_column(info, keys_.node_name, slot.ProxyInfo.Name.value_or(""));
        append_column(info, keys_.type, slot.ProxyInfo.Type.value_or(""));
        apply_matrices(info, slot.Matrices);
    }
    append_metadata(info, response.MiaoSpeedVersion, request_.Configs.DownloadThreading);
    final_data_ = info;
    return info;
}

const Value& ResultAccumulator::convert_progress(const ms::SlaveResponse& response) {
    const auto& record = response.Progress.Record;
    auto position = progress_position(record);
    if (!position || progress_rows_[*position]) return progress_data;
    progress_rows_[*position] = completed_nodes_;
    ++completed_nodes_;
    Value info = std::move(progress_data);
    progress_data = Value::object();
    append_column(info, keys_.node_name, record.ProxyInfo.Name.value_or(""));
    append_column(info, keys_.type, record.ProxyInfo.Type.value_or(""));
    apply_matrices(info, record.Matrices);
    append_metadata(info, response.MiaoSpeedVersion, request_.Configs.DownloadThreading);
    progress_data = std::move(info);
    return progress_data;
}

std::optional<std::size_t> ResultAccumulator::progress_position(const ms::SlaveEntrySlot& record) const {
    if (!record.ProxyInfo.Name) return std::nullopt;
    auto it = positions_.find(*record.ProxyInfo.Name);
    if (it == positions_.end()) return std::nullopt;
    const auto& candidates = it->second;
    if (candidates.size() == 1) return candidates[0];
    if (record.Grouping.empty()) return std::nullopt;
    std::optional<std::size_t> found;
    for (std::size_t index : candidates) {
        if (index < request_.Nodes.size() && request_.Nodes[index].Name == record.Grouping) {
            if (found) return std::nullopt;
            found = index;
        }
    }
    return found;
}

bool ResultAccumulator::try_recover_progress() {
    const std::size_t total = nodes_.size();
    if (geo_ || total == 0 || completed_nodes_ != total) return false;
    std::vector<std::size_t> rows;
    for (const auto& r : progress_rows_) {
        if (!r) return false;
        rows.push_back(*r);
    }
    Value data = progress_data;
    for (auto it = data.begin(); it != data.end(); ++it) {
        if (it->is_array() && !reorder_rows(*it, rows)) return false;
        if (it.key() == STYLE_KEY && it->is_object()) {
            for (auto& values : *it)
                if (values.is_array() && !reorder_rows(values, rows)) return false;
        }
    }
    final_data_ = std::move(data);
    return true;
}

void ResultAccumulator::convert_geo_result(const Value& data) {
    std::vector<Value> raw_slots;
    if (const Value* r = data.is_object() ? get(data, "Result") : nullptr; r && r->is_object())
        if (const Value* res = get(*r, "Results"); res && res->is_array()) raw_slots.assign(res->begin(), res->end());
    Value info = geo::cleaning_geo(raw_slots, geo_runtime_, keys_);
    const Value* v = data.is_object() ? get(data, "MiaoSpeedVersion") : nullptr;
    append_metadata(info, v && v->is_string() ? v->get<std::string>() : std::string(),
                    request_.Configs.DownloadThreading);
    final_data_ = std::move(info);
}

void ResultAccumulator::apply_matrices(Value& info, const std::vector<ms::MatrixResponse>& matrices) {
    for (const auto& matrix : matrices) {
        Value payload;
        try {
            payload = decode_matrix_payload(matrix.Payload);
        } catch (const std::exception& err) {
            log::warn(std::string("invalid matrix payload: ") + err.what());
            continue;
        }
        if (payload.empty()) {
            if (matrix.Type == ms::MatrixType::Invalid) {
                ++invalid_matrix_count_;
                const std::string key = keys_.invalid + std::to_string(invalid_matrix_count_);
                Value dashes = Value::array();
                for (std::size_t i = 0; i < nodes_.size(); ++i) dashes.push_back("-");
                info[key] = std::move(dashes);
            }
            continue;
        }
        if (!matrix.Type) continue;
        dispatch(info, *matrix.Type, payload);
    }
}

void ResultAccumulator::dispatch(Value& info, ms::MatrixType type, const Value& payload) {
    using T = ms::MatrixType;
    auto joined = [&](std::string_view key) {
        const Value* v = get(payload, key);
        return v ? joined_values(*v) : std::string();
    };
    switch (type) {
        case T::TestPingConn: append_column(info, http_delay_key(), payload_value(payload, "Value", 0)); break;
        case T::TestPingRtt: {
            const std::string address = unicode_lowercase(request_.Configs.PingAddress);
            const std::string& key = address.find("https") != std::string::npos ? keys_.tls_rtt : keys_.delay_rtt;
            append_column(info, key, payload_value(payload, "Value", 0));
            break;
        }
        case T::TestScript: {
            const std::string key = payload_str(payload, "Key");
            if (key.empty() || key == keys_.http_s_delay || key == keys_.http_delay) return;
            append_column(info, key, payload_value(payload, "Text", "N/A"));
            append_style_cell(info, key, extract_script_style(payload));
            break;
        }
        case T::UdpType: append_column(info, keys_.udp_type, payload_value(payload, "Value", "")); break;
        case T::SpeedAverage: append_column(info, keys_.avg_speed, payload_value(payload, "Value", 0)); break;
        case T::UspeedAverage: append_column(info, keys_.up_avg_speed, payload_value(payload, "Value", 0)); break;
        case T::SpeedMax: append_column(info, keys_.max_speed, payload_value(payload, "Value", 0)); break;
        case T::UspeedMax: append_column(info, keys_.up_max_speed, payload_value(payload, "Value", 0)); break;
        case T::SpeedPerSecond:
            append_column(info, keys_.speed_per_second, payload_value(payload, "Speeds", Value::array()));
            break;
        case T::UspeedPerSecond:
            append_column(info, keys_.up_speed_per_second, payload_value(payload, "Speeds", Value::array()));
            break;
        case T::TestPingMaxRtt: append_column(info, keys_.max_rtt, payload_value(payload, "Value", -1)); break;
        case T::TestPingMaxConn: append_column(info, keys_.max_http, payload_value(payload, "Value", -1)); break;
        case T::TestPingSdRtt: append_column(info, keys_.rtt_std_dev, payload_value(payload, "Value", -1)); break;
        case T::TestPingSdConn: append_column(info, keys_.http_std_dev, payload_value(payload, "Value", -1)); break;
        case T::TestPingTotalRtt: append_column(info, keys_.total_rtt, joined("Values")); break;
        case T::TestPingTotalConn: append_column(info, keys_.total_http, joined("Values")); break;
        case T::TestHttpCode: append_column(info, keys_.http_status_code, joined("Values")); break;
        case T::TestPingPacketLoss:
            append_column(info, keys_.packet_loss, payload_value(payload, "Value", -1));
            break;
        case T::TestHijackDetection: {
            const std::string speed_ip = payload_str(payload, "SpeedIP");
            const std::string real_ip = payload_str(payload, "RealIP");
            Value value = speed_ip.empty() || real_ip.empty() ? Value("N/A")
                          : speed_ip == real_ip              ? Value(keys_.hijack_true)
                                                             : Value(keys_.hijack_false);
            append_column(info, keys_.hijack, std::move(value));
            break;
        }
        default: break;
    }
}

std::string ResultAccumulator::http_delay_key() const {
    const std::string& ping_address = request_.Configs.PingAddress;
    if (!ping_address.empty()) {
        const auto scheme = ping_address.substr(0, ping_address.find("://"));
        return scheme == "https" ? keys_.https_delay : keys_.http_delay;
    }
    return keys_.http_s_delay;
}

std::vector<ms::SlaveEntrySlot> ResultAccumulator::sort_slots(const std::vector<ms::SlaveEntrySlot>& slots) const {
    std::map<std::string, std::vector<std::size_t>> order;
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        const Value* name = get(nodes_[i], "name");
        order[name && name->is_string() ? name->get<std::string>() : std::string()].push_back(i);
    }
    std::map<std::string, std::size_t> occurrences;
    std::vector<std::pair<std::size_t, const ms::SlaveEntrySlot*>> keyed;
    for (const auto& slot : slots) {
        const std::string name = slot.ProxyInfo.Name.value_or("");
        const std::size_t occ = occurrences[name]++;
        auto it = order.find(name);
        const std::size_t index = it != order.end() && occ < it->second.size() ? it->second[occ] : nodes_.size();
        keyed.emplace_back(index, &slot);
    }
    std::stable_sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<ms::SlaveEntrySlot> out;
    for (const auto& [_, slot] : keyed) out.push_back(*slot);
    return out;
}

void ResultAccumulator::append_metadata(Value& info, const std::string& version, std::int64_t threading) const {
    info[keys_.thread] = threading;
    info["version"] = version;
}

}  // namespace koipy::bot
