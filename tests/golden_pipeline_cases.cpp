// Golden-case runner for the speed-test pipeline: result accumulation,
// topology tables, multi-backend merging and progress text.
#include <optional>
#include <string>
#include <vector>

#include "koipy/bot/geo.hpp"
#include "koipy/bot/merge.hpp"
#include "koipy/bot/results.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/value.hpp"

using koipy::Value;
namespace bot = koipy::bot;
namespace ms = koipy::miaospeed;

std::optional<Value> run_view_case(const std::string& op, const Value& c);

namespace {

koipy::localization::LanguagePack pack_of(const Value& c) {
    if (auto it = c.find("pack"); it != c.end() && it->is_string())
        return koipy::localization::LanguagePack::from_yaml_str(it->get<std::string>());
    return bot::builtin_language();
}

bot::ResultKeys keys_of(const Value& c) { return bot::ResultKeys::from_pack(pack_of(c)); }

Value keys_view(const bot::ResultKeys& k) {
    return Value::array({k.node_name,
                         k.type,
                         k.thread,
                         k.http_s_delay,
                         k.http_delay,
                         k.https_delay,
                         k.tls_rtt,
                         k.delay_rtt,
                         k.udp_type,
                         k.avg_speed,
                         k.up_avg_speed,
                         k.max_speed,
                         k.up_max_speed,
                         k.speed_per_second,
                         k.up_speed_per_second,
                         k.max_rtt,
                         k.max_http,
                         k.rtt_std_dev,
                         k.http_std_dev,
                         k.total_rtt,
                         k.total_http,
                         k.http_status_code,
                         k.packet_loss,
                         k.hijack,
                         k.hijack_true,
                         k.hijack_false,
                         k.invalid,
                         k.traffic_used,
                         k.region,
                         k.as_number,
                         k.org,
                         k.stack,
                         k.cluster,
                         k.inbound_ip_range,
                         k.inbound_address,
                         k.detail_region,
                         k.outbound_ip,
                         k.outbound_node_name,
                         k.outbound_count,
                         k.entrance,
                         k.backend,
                         k.mutil_backend,
                         k.protocol_not_supported});
}

bot::SlaveRuntimeOption runtime_of(const Value* v) {
    return bot::SlaveRuntimeOption::from_obj(v && v->is_object() ? *v : Value::object());
}

std::vector<Value> arr(const Value& c, const char* key) {
    auto it = c.find(key);
    if (it == c.end() || !it->is_array()) return {};
    return std::vector<Value>(it->begin(), it->end());
}

std::vector<std::string> strs(const Value& c, const char* key) {
    std::vector<std::string> out;
    for (const auto& v : arr(c, key))
        if (v.is_string()) out.push_back(v.get<std::string>());
    return out;
}

std::vector<bot::TaskResult> results_of(const Value& c) {
    std::vector<bot::TaskResult> out;
    for (const auto& r : arr(c, "results")) {
        bot::TaskResult t;
        if (auto d = r.find("data"); d != r.end() && d->is_object()) t.data = *d;
        if (auto e = r.find("error"); e != r.end() && e->is_string()) t.error = e->get<std::string>();
        if (auto s = r.find("start"); s != r.end() && s->is_number()) t.startTime = s->get<double>();
        if (auto e = r.find("end"); e != r.end() && e->is_number()) t.endTime = e->get<double>();
        out.push_back(std::move(t));
    }
    return out;
}

bool timed(const std::vector<bot::TaskResult>& results) {
    bool s = false, e = false;
    for (const auto& r : results) {
        s = s || r.startTime != 0.0;
        e = e || r.endTime != 0.0;
    }
    return s && e;
}

Value task_result_view(const bot::TaskResult& r, bool with_time) {
    if (with_time) return Value{{"data", r.data}, {"start", r.startTime}, {"end", r.endTime}, {"used", r.timeUsed}};
    return Value{{"data", r.data}};
}

template <typename T>
Value opt(const std::optional<T>& v) {
    return v ? Value(*v) : Value(nullptr);
}

}  // namespace

std::optional<Value> run_pipeline_case(const std::string& op, const Value& c) {
    if (op == "res_keys") return keys_view(keys_of(c));
    if (op == "res_color") {
        Value colors = Value::array(), styles = Value::array();
        for (const auto& t : strs(c, "inputs"))
            colors.push_back(Value::array({opt(bot::normalize_color(t)), bot::extract_script_style(Value{{"Background", t}})}));
        for (const auto& p : arr(c, "payloads")) styles.push_back(bot::extract_script_style(p.is_object() ? p : Value::object()));
        return Value{{"colors", colors}, {"styles", styles}};
    }
    if (op == "res_decode") {
        Value out = Value::array();
        for (const auto& p : arr(c, "payloads")) {
            try {
                out.push_back(Value{{"ok", bot::decode_matrix_payload(p.is_string() ? std::optional<std::string>(p.get<std::string>()) : std::nullopt)}});
            } catch (const std::exception&) {
                out.push_back(Value{{"error", true}});
            }
        }
        return out;
    }
    if (op == "res_acc") {
        auto rq = c.find("request");
        const auto request = ms::SlaveRequest::from_obj(rq != c.end() ? *rq : Value(nullptr));
        bot::ResultAccumulator acc(request, arr(c, "nodes"));
        if (c.contains("pack")) acc.with_keys(keys_of(c));
        Value log = Value::array();
        for (const auto& step : arr(c, "steps")) {
            const std::string sop = step[0].is_string() ? step[0].get<std::string>() : std::string();
            const Value& a = step[1];
            Value out(nullptr);
            if (sop == "progress") out = acc.convert_progress(ms::SlaveResponse::from_obj(a));
            else if (sop == "result") out = acc.convert_result(ms::SlaveResponse::from_obj(a));
            else if (sop == "geo") acc.convert_geo_result(a);
            else if (sop == "set_geo") {
                acc.set_geo(runtime_of(&a));
                out = acc.wants_geo();
            } else if (sop == "snapshot") out = acc.snapshot();
            else if (sop == "take") out = acc.take_final_result();
            else if (sop == "apply") {
                std::vector<ms::MatrixResponse> matrices;
                if (a.is_array())
                    for (const auto& m : a) matrices.push_back(ms::MatrixResponse::from_obj(m));
                Value info = Value::object();
                acc.apply_matrices(info, matrices);
                out = info;
            }
            log.push_back(std::move(out));
        }
        return log;
    }
    if (op == "geo_mask") {
        Value masks = Value::array(), stacks = Value::array();
        for (const auto& ip : strs(c, "ips"))
            masks.push_back(Value::array({bot::geo::ip_mask(ip, 0), bot::geo::ip_mask(ip, 1), bot::geo::ip_mask(ip, 2),
                                          bot::geo::ip_mask(ip, 4), bot::geo::ip_mask(ip, 9)}));
        for (const auto& p : arr(c, "payloads")) stacks.push_back(bot::geo::get_stack(p.is_object() ? p : Value::object()));
        return Value{{"masks", masks}, {"stacks", stacks}};
    }
    if (op == "geo_clean") {
        auto rt = c.find("runtime");
        return bot::geo::cleaning_geo(arr(c, "res"), runtime_of(rt != c.end() ? &*rt : nullptr), keys_of(c));
    }
    if (op == "geo_multi") {
        std::vector<std::optional<Value>> geo;
        for (const auto& g : arr(c, "geo")) geo.push_back(g.is_object() ? std::optional<Value>(g) : std::nullopt);
        return bot::geo::cleaning_geo_multi(geo, strs(c, "names"), keys_of(c));
    }
    if (op == "merge") {
        const auto results = results_of(c);
        bot::BackendResultMerger merger{keys_of(c)};
        std::optional<std::vector<Value>> reference;
        if (auto it = c.find("reference"); it != c.end() && it->is_array()) reference.emplace(it->begin(), it->end());
        auto merged = merger.merge(results, strs(c, "names"), reference ? &*reference : nullptr);
        return task_result_view(merged, timed(results));
    }
    if (op == "merge_geo") {
        const auto results = results_of(c);
        auto merged = bot::merge_geo_results(results, strs(c, "names"), c.value("threads", std::int64_t{0}), keys_of(c));
        return task_result_view(merged, timed(results));
    }
    return run_view_case(op, c);
}
