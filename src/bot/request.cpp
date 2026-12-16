// Port of bot/src/miaospeed/request.rs and domain.rs.

#include "koipy/bot/request.hpp"

#include <algorithm>

#include "koipy/json_writer.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

namespace ms = koipy::miaospeed;

std::string backend_connection_key(std::string_view task_id, std::int64_t chat, std::int64_t msg) {
    if (!task_id.empty()) return std::string(task_id);
    return std::to_string(chat) + ":" + std::to_string(msg);
}

namespace {

std::string params_for(const types::ItemType& item) {
    const std::string& n = item.name;
    if (n == "SPEED_AVERAGE" || n == "SPEED_MAX" || n == "SPEED_PER_SECOND" || n == "USPEED_PER_SECOND" ||
        n == "USPEED_AVERAGE" || n == "USPEED_MAX" || n == "UDP_TYPE")
        return "0";
    if (n == "TEST_SCRIPT" || n == "GEOIP_INBOUND" || n == "GEOIP_OUTBOUND") return item.script ? item.script->name : "";
    return "";
}

std::optional<ms::MatrixType> matrix_type_for(std::string_view name) {
    using M = ms::MatrixType;
    static const std::pair<std::string_view, M> table[] = {
        {"TEST_SCRIPT", M::TestScript},
        {"TEST_PING_RTT", M::TestPingRtt},
        {"TEST_PING_MAX_RTT", M::TestPingMaxRtt},
        {"TEST_PING_MAX_CONN", M::TestPingMaxConn},
        {"TEST_PING_SD_RTT", M::TestPingSdRtt},
        {"TEST_PING_SD_CONN", M::TestPingSdConn},
        {"TEST_PING_CONN", M::TestPingConn},
        {"TEST_HTTP_CODE", M::TestHttpCode},
        {"TEST_PING_TOTAL_CONN", M::TestPingTotalConn},
        {"TEST_PING_TOTAL_RTT", M::TestPingTotalRtt},
        {"SPEED_AVERAGE", M::SpeedAverage},
        {"SPEED_MAX", M::SpeedMax},
        {"SPEED_PER_SECOND", M::SpeedPerSecond},
        {"USPEED_PER_SECOND", M::UspeedPerSecond},
        {"USPEED_AVERAGE", M::UspeedAverage},
        {"USPEED_MAX", M::UspeedMax},
        {"UDP_TYPE", M::UdpType},
        {"GEOIP_INBOUND", M::GeoipInbound},
        {"GEOIP_OUTBOUND", M::GeoipOutbound},
        {"TEST_PING_PACKET_LOSS", M::TestPingPacketLoss},
        {"TEST_HIJACK_DETECTION", M::TestHijackDetection},
    };
    for (const auto& [k, v] : table)
        if (k == name) return v;
    return std::nullopt;
}

std::string python_str_repr(std::string_view text) {
    char quote = (text.find('\'') != std::string_view::npos && text.find('"') == std::string_view::npos) ? '"' : '\'';
    std::string out(1, quote);
    for (char c : text) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c == quote) out += '\\';
                out += c;
        }
    }
    out += quote;
    return out;
}

ms::SlaveRuntimeOption runtime_for_merge(const SlaveRuntimeOption& r) {
    ms::SlaveRuntimeOption o;
    o.pingURL = r.pingURL;
    o.speedFiles = r.speedFiles;
    o.speedThreads = r.speedThreads;
    o.stunURL = r.stunURL;
    o.duration = r.duration;
    o.enableDNSInject = r.enableDNSInject;
    return o;
}

void append_scripts(ms::SlaveRequest& request, const std::vector<types::ItemType>& items) {
    for (const auto& item : items) {
        if (!item.script) continue;
        const auto& script = *item.script;
        if (!script.content.empty()) {
            ms::ScriptType t = types::is_geo_item(script.name) ? ms::ScriptType::Ip : ms::ScriptType::Media;
            request.Configs.Scripts.push_back(
                ms::Script{script.name, std::string(ms::script_type_str(t)), script.content, 0});
        } else if (!types::is_builtin_item(item.name)) {
            log::warn("Item: " + item.name + " has no script content. 测试项: " + item.name + " 没有脚本内容");
        }
    }
}

}  // namespace

std::vector<ms::SlaveRequestMatrixEntry> build_request_matrix(const std::vector<types::ItemType>* items) {
    std::vector<ms::SlaveRequestMatrixEntry> entries;
    if (!items) return entries;
    for (const auto& item : *items)
        if (auto t = matrix_type_for(item.name)) entries.push_back({*t, params_for(item)});
    return entries;
}

SlaveRuntimeOption resolve_runtime_options(const SlaveRuntimeOption& runtime, const config::RuntimeCfg* defaults) {
    SlaveRuntimeOption resolved = runtime;
    const config::RuntimeCfg fallback;
    const config::RuntimeCfg& d = defaults ? *defaults : fallback;
    if (!resolved.ipstack) resolved.ipstack = d.ipstack;
    if (!resolved.entrance) resolved.entrance = d.entrance;
    if (!resolved.output) resolved.output = std::string(OUTPUT_IMAGE);
    if (resolved.speedFiles.empty()) resolved.speedFiles = d.speedFiles.value_or(std::vector<std::string>{});
    if (!resolved.protectContent) resolved.protectContent = d.protectContent;
    if (!resolved.enableDNSInject) resolved.enableDNSInject = d.enableDNSInject;
    return resolved;
}

config::MiaoSpeedSlave normalize_slave(const config::MiaoSpeedSlave& slave) {
    config::MiaoSpeedSlave normalized = slave;
    if (!normalized.path || normalized.path->empty()) normalized.path = "/";
    return normalized;
}

std::string resolve_invoker(const config::MiaoSpeedSlave& slave, std::string_view default_invoker) {
    if (slave.invoker && !slave.invoker->empty()) return *slave.invoker;
    return std::string(default_invoker);
}

std::string python_repr(const Value& value) {
    switch (value.type()) {
        case Value::value_t::null: return "None";
        case Value::value_t::boolean: return value.get<bool>() ? "True" : "False";
        case Value::value_t::number_integer: return std::to_string(value.get<std::int64_t>());
        case Value::value_t::number_unsigned: return std::to_string(value.get<std::uint64_t>());
        case Value::value_t::number_float: return zmij_format(value.get<double>());
        case Value::value_t::string: return python_str_repr(value.get_ref<const std::string&>());
        case Value::value_t::array: {
            std::vector<std::string> parts;
            for (const auto& v : value) parts.push_back(python_repr(v));
            return "[" + join(parts, ", ") + "]";
        }
        case Value::value_t::object: {
            std::vector<std::string> parts;
            for (auto it = value.begin(); it != value.end(); ++it)
                parts.push_back(python_str_repr(it.key()) + ": " + python_repr(it.value()));
            return "{" + join(parts, ", ") + "}";
        }
        default: return "None";
    }
}

std::string node_to_payload(const Value& node) {
    return node.is_string() ? node.get<std::string>() : python_repr(node);
}

BuiltRequest MiaoSpeedRequestFactory::build(const TaskRequest& task_request, const config::MiaoSpeedSlave& slave,
                                            std::size_t backend_index, std::size_t backend_total,
                                            std::string_view app_version, std::string_view default_invoker) const {
    config::MiaoSpeedSlave normalized = normalize_slave(slave);
    ms::SlaveRequestConfigs source = ms::SlaveRequestConfigs::from_option(normalized.option);
    ms::SlaveRuntimeOption rt = runtime_for_merge(task_request.runtime);
    source.merge_runtime(&rt, &task_request.dns_conf, &task_request.hosts_conf);
    source.check();

    ms::SlaveRequest req;
    req.Basics = ms::SlaveRequestBasics{task_request.task.site, normalized.id.value_or(""), normalized.comment,
                                        resolve_invoker(normalized, default_invoker), std::string(app_version)};
    req.Options = ms::SlaveRequestOptions{"", build_request_matrix(&task_request.items)};
    req.Configs = source;
    req.Vendor = ms::VendorType::Clash;
    req.Extra = Value::object();
    for (std::size_t i = 0; i < task_request.proxies.size(); ++i)
        req.Nodes.push_back(ms::SlaveRequestNode{std::to_string(i), node_to_payload(task_request.proxies[i])});
    req.apply_extra(&task_request.extra);
    append_scripts(req, task_request.items);
    ms::SlaveRequestConfigs cfg = req.Configs;
    return BuiltRequest{
        BackendRunSpec{normalized, std::move(req), task_request.proxies,
                       BackendRunMetadata{backend_index, std::max<std::size_t>(backend_total, 1)}},
        std::move(cfg)};
}

}  // namespace koipy::bot
