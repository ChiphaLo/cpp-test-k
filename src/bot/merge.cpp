#include "koipy/bot/merge.hpp"

#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>

#include "koipy/bot/geo.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

namespace {

std::string text_of(const Value& v) {
    if (v.is_string()) return v.get<std::string>();
    if (v.is_null()) return {};
    return to_json_string(v, false);
}

Value metric_cell(const TaskResult& result, const std::string& column, std::size_t row) {
    const Value* values = get(result.data, column);
    if (values && values->is_array() && row < values->size()) return (*values)[row];
    return Value("");
}

Value style_cell(const TaskResult& result, const std::string& column, std::size_t row) {
    const Value* styles = get(result.data, STYLE_KEY);
    if (!styles || !styles->is_object()) return Value::object();
    const Value* col = get(*styles, column);
    if (!col || !col->is_array() || row >= col->size() || !(*col)[row].is_object()) return Value::object();
    const Value* bg = get((*col)[row], "bg");
    if (!bg || !bg->is_string()) return Value::object();
    if (auto hex = normalize_color(bg->get_ref<const std::string&>())) return Value{{"bg", *hex}};
    return Value::object();
}

std::vector<std::optional<std::size_t>> aligned_rows(const TaskResult& result,
                                                     const std::vector<std::string>& reference,
                                                     const std::string& node_key) {
    const Value* names = get(result.data, node_key);
    if (!names || !names->is_array()) return std::vector<std::optional<std::size_t>>(reference.size());
    std::map<std::string, std::vector<std::size_t>> positions;
    for (std::size_t i = 0; i < names->size(); ++i) positions[text_of((*names)[i])].push_back(i);
    std::map<std::string, std::size_t> occurrences;
    std::vector<std::optional<std::size_t>> out;
    for (const auto& name : reference) {
        const std::size_t occ = occurrences[name]++;
        auto it = positions.find(name);
        if (it != positions.end() && occ < it->second.size()) out.emplace_back(it->second[occ]);
        else out.emplace_back(std::nullopt);
    }
    return out;
}

std::tuple<double, double, double> task_timing(const std::vector<TaskResult>& results) {
    std::vector<double> starts, ends;
    for (const auto& r : results) {
        if (r.startTime != 0.0) starts.push_back(r.startTime);
        if (r.endTime != 0.0) ends.push_back(r.endTime);
    }
    if (starts.empty() || ends.empty()) {
        const double now = now_secs();
        return {now, now, 0.0};
    }
    double start = std::numeric_limits<double>::infinity();
    double end = -std::numeric_limits<double>::infinity();
    for (double t : starts) start = std::fmin(start, t);
    for (double t : ends) end = std::fmax(end, t);
    return {start, end, std::fmax(end - start, 0.0)};
}

std::size_t list_len(const TaskResult& r, const std::string& key) {
    const Value* v = get(r.data, key);
    return v && v->is_array() ? v->size() : 0;
}

TaskResult finish(Value data, const std::vector<TaskResult>& results) {
    TaskResult out;
    out.data = std::move(data);
    std::tie(out.startTime, out.endTime, out.timeUsed) = task_timing(results);
    return out;
}

}  // namespace

TaskResult BackendResultMerger::merge(const std::vector<TaskResult>& results,
                                      const std::vector<std::string>& slave_names,
                                      const std::vector<Value>* reference_nodes_in) const {
    const std::string& node_key = keys.node_name;
    const std::string& type_key = keys.type;
    const std::vector<Value> reference_nodes = reference_nodes_in ? *reference_nodes_in : std::vector<Value>{};

    // Template: the result with the most nodes; on a tie the last one (Iterator::max_by_key).
    const TaskResult* tmpl = nullptr;
    for (const auto& r : results)
        if (!tmpl || list_len(r, node_key) >= list_len(*tmpl, node_key)) tmpl = &r;
    const std::size_t template_count = tmpl ? list_len(*tmpl, node_key) : 0;

    std::vector<std::string> node_names, fallback_types;
    if (!reference_nodes.empty()) {
        for (const auto& n : reference_nodes) {
            const Value* name = n.is_object() ? get(n, "name") : nullptr;
            node_names.push_back(name ? text_of(*name) : "N/A");
            const Value* type = n.is_object() ? get(n, "type") : nullptr;
            fallback_types.push_back(geo::normalize_proxy_type(type ? *type : Value("N/A")));
        }
    } else if (template_count > 0) {
        for (const auto& v : tmpl->data.at(node_key)) node_names.push_back(text_of(v));
        const Value* types = get(tmpl->data, type_key);
        if (types && types->is_array()) {
            for (const auto& v : *types) fallback_types.push_back(text_of(v));
        } else {
            fallback_types.assign(template_count, "N/A");
        }
    } else {
        return empty_or_error_result(results, slave_names);
    }

    const std::size_t node_count = node_names.size();
    std::vector<std::vector<std::optional<std::size_t>>> aligned;
    for (const auto& r : results) aligned.push_back(aligned_rows(r, node_names, node_key));

    std::vector<std::string> node_types;
    for (std::size_t row = 0; row < node_count; ++row) {
        std::optional<std::string> node_type;
        for (std::size_t ri = 0; ri < results.size(); ++ri) {
            const auto result_row = aligned[ri][row];
            const Value* types = get(results[ri].data, type_key);
            if (result_row && types && types->is_array() && *result_row < types->size()) {
                const std::string raw = text_of((*types)[*result_row]);
                if (!raw.empty()) {
                    node_type = geo::normalize_proxy_type(Value(raw));
                    break;
                }
            }
        }
        node_types.push_back(node_type ? *node_type : row < fallback_types.size() ? fallback_types[row] : "N/A");
    }

    Value merged = Value::object();
    merged[node_key] = node_names;
    merged[type_key] = node_types;
    if (tmpl) {
        for (auto it = tmpl->data.begin(); it != tmpl->data.end(); ++it)
            if (it.key() != node_key && it.key() != type_key && it.key() != STYLE_KEY && !it->is_array())
                merged[it.key()] = *it;
    }

    std::vector<std::string> metric_columns, style_columns;
    std::set<std::string> seen_metric, seen_style;
    for (const auto& r : results) {
        for (auto it = r.data.begin(); it != r.data.end(); ++it) {
            if (it.key() != node_key && it.key() != type_key && it.key() != STYLE_KEY && it->is_array() &&
                seen_metric.insert(it.key()).second)
                metric_columns.push_back(it.key());
        }
        if (const Value* styles = get(r.data, STYLE_KEY); styles && styles->is_object())
            for (auto it = styles->begin(); it != styles->end(); ++it)
                if (seen_style.insert(it.key()).second) style_columns.push_back(it.key());
    }

    for (const auto& column : metric_columns) {
        Value merged_column = Value::array();
        for (std::size_t row = 0; row < node_count; ++row) {
            Value cells = Value::array();
            for (std::size_t ri = 0; ri < results.size(); ++ri) {
                const auto rr = aligned[ri][row];
                cells.push_back(rr ? metric_cell(results[ri], column, *rr) : Value(""));
            }
            merged_column.push_back(std::move(cells));
        }
        merged[column] = std::move(merged_column);
    }
    if (!style_columns.empty()) {
        Value merged_styles = Value::object();
        for (const auto& column : style_columns) {
            Value merged_column = Value::array();
            for (std::size_t row = 0; row < node_count; ++row) {
                Value cells = Value::array();
                for (std::size_t ri = 0; ri < results.size(); ++ri) {
                    const auto rr = aligned[ri][row];
                    cells.push_back(rr ? style_cell(results[ri], column, *rr) : Value::object());
                }
                merged_column.push_back(std::move(cells));
            }
            merged_styles[column] = std::move(merged_column);
        }
        merged[std::string(STYLE_KEY)] = std::move(merged_styles);
    }
    merge_scalar_metadata(merged, results, slave_names);
    return finish(std::move(merged), results);
}

TaskResult BackendResultMerger::empty_or_error_result(const std::vector<TaskResult>& results,
                                                      const std::vector<std::string>& slave_names) const {
    Value data = Value::object();
    data["version"] = "Multi-Client";
    data["_slave_names"] = slave_names;
    std::vector<std::string> errors;
    for (const auto& r : results)
        if (const Value* e = get(r.data, "error"); e && e->is_string() && !e->get_ref<const std::string&>().empty())
            errors.push_back(e->get<std::string>());
    if (!errors.empty()) data["error"] = join(errors, "\n");
    return finish(std::move(data), results);
}

void BackendResultMerger::merge_scalar_metadata(Value& merged, const std::vector<TaskResult>& results,
                                                const std::vector<std::string>& slave_names) const {
    const std::string& traffic_key = keys.traffic_used;
    double total = 0.0;
    bool has_traffic = false;
    std::vector<std::string> versions;
    for (const auto& r : results) {
        if (const Value* t = get(r.data, traffic_key)) {
            if (t->is_number()) {
                total += t->get<double>();
                has_traffic = true;
            } else if (t->is_string()) {
                if (auto v = rust_parse_f64(trim(t->get_ref<const std::string&>()))) {
                    total += *v;
                    has_traffic = true;
                }
            }
        }
        if (const Value* v = get(r.data, "version"); v && !v->is_null()) versions.push_back(text_of(*v));
    }
    if (has_traffic) {
        double intpart = 0.0;
        if (!std::isfinite(total)) {
            merged[traffic_key] = nullptr;  // serde_json turns a non-finite f64 into null
        } else if (std::modf(total, &intpart) == 0.0) {
            // Rust `as i64` saturates.
            std::int64_t v = total >= 9.2233720368547758e18    ? INT64_MAX
                             : total <= -9.2233720368547758e18 ? INT64_MIN
                                                               : static_cast<std::int64_t>(total);
            merged[traffic_key] = v;
        } else {
            merged[traffic_key] = total;
        }
    }
    merged["version"] = "Multi-Client";
    merged["_backend_versions"] = versions;
    merged["_slave_names"] = slave_names;
}

TaskResult merge_geo_results(const std::vector<TaskResult>& results, const std::vector<std::string>& slave_names,
                             std::int64_t download_threads, const ResultKeys& k) {
    std::vector<std::optional<Value>> geo_data;
    for (const auto& r : results) {
        const Value* e = get(r.data, "error");
        if (e && !e->is_null()) geo_data.emplace_back(std::nullopt);
        else geo_data.emplace_back(r.data);
    }
    Value merged = geo::cleaning_geo_multi(geo_data, slave_names, k);
    merged[k.thread] = download_threads;
    merged["version"] = k.mutil_backend.empty() ? std::string("集群后端") : k.mutil_backend;
    return finish(std::move(merged), results);
}

}  // namespace koipy::bot
