#include "koipy/bot/geo.hpp"

#include <arpa/inet.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <tuple>

#include "koipy/cleaner/result.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot::geo {

namespace {

constexpr std::size_t IPV6_MASKED_GROUPS = 4;

struct ParsedIp {
    bool v4 = true;
    std::array<unsigned char, 16> bytes{};
};

// Rust IpAddr::from_str.
std::optional<ParsedIp> parse_ip(std::string_view text) {
    const std::string s(text);
    ParsedIp ip;
    if (inet_pton(AF_INET, s.c_str(), ip.bytes.data()) == 1) return ip;
    if (s.find(':') != std::string::npos && inet_pton(AF_INET6, s.c_str(), ip.bytes.data()) == 1) {
        ip.v4 = false;
        return ip;
    }
    return std::nullopt;
}

// serde_json Value text: strings bare, anything else as JSON ("null" for null).
std::string geo_text(const Value& v) { return v.is_string() ? v.get<std::string>() : to_json_string(v, false); }

bool truthy(const Value* value) {
    if (!value) return false;
    if (value->is_boolean()) return value->get<bool>();
    if (value->is_array()) return !value->empty();
    if (value->is_number()) return value->get<double>() != 0.0;
    if (value->is_string()) return !value->get_ref<const std::string&>().empty();
    return false;
}

std::string main_stack_field(const Value& payload, std::string_view field) {
    const Value* stack = get(payload, "MainStack");
    if (!stack || !stack->is_object()) return {};
    const Value* v = get(*stack, field);
    return v ? geo_text(*v) : std::string();
}

std::string org_of(const Value& payload) {
    const Value* stack = get(payload, "MainStack");
    auto field = [&](std::string_view name) -> std::optional<std::string> {
        if (!stack || !stack->is_object()) return std::nullopt;
        const Value* v = get(*stack, name);
        if (!v || !v->is_string() || v->get_ref<const std::string&>().empty()) return std::nullopt;
        return v->get<std::string>();
    };
    if (auto o = field("organization")) return *o;
    if (auto o = field("asn_organization")) return *o;
    if (auto o = field("isp")) return *o;
    return {};
}

std::size_t payload_stack_len(const Value& payload, std::string_view field) {
    const Value* v = get(payload, field);
    return v && v->is_array() ? v->size() : 0;
}

Value arr_or_empty(const Value& map, const std::string& key) {
    const Value* v = get(map, key);
    return v && v->is_array() ? *v : Value::array();
}

std::vector<std::vector<Value>> zip_columns(const std::vector<Value>& columns) {
    std::vector<std::vector<Value>> rows;
    const std::size_t row_len = columns.empty() ? 0 : columns.front().size();
    for (std::size_t i = 0; i < row_len; ++i) {
        std::vector<Value> row;
        for (const auto& col : columns) row.push_back(col.at(i));
        rows.push_back(std::move(row));
    }
    return rows;
}

// Descending order; numbers by value, everything else by text.
bool desc_less(const Value& a, const Value& b) {
    if (a.is_number() && b.is_number()) {
        const double x = a.get<double>(), y = b.get<double>();
        return y < x;  // NaN compares Equal in Rust's partial_cmp fallback.
    }
    return geo_text(b) < geo_text(a);
}

std::size_t first_list_len(const Value& data) {
    for (auto it = data.begin(); it != data.end(); ++it) {
        if (it.key().starts_with('_')) continue;
        if (it->is_array()) return it->size();
    }
    return 0;
}

Value list_value(const Value& data, const std::string& key, std::size_t idx) {
    const Value* v = get(data, key);
    if (v && v->is_array() && v->size() > idx) return (*v)[idx];
    return Value("");
}

bool has_value_str(std::string_view value) {
    std::string_view text = trim(value);
    return !text.empty() && text != "-" && text != "N/A";
}

bool has_value(const Value* value) {
    if (!value || value->is_null()) return false;
    return has_value_str(geo_text(*value));
}

std::string json_string(const Value& value) {
    if (value.is_string()) return json_quote(value.get<std::string>());
    if (value.is_null()) return "null";
    return to_json_string(value, false);
}

std::string stable_source_id(const std::string& backend, std::string_view category, const Value& row) {
    std::vector<std::string> keys;
    for (auto it = row.begin(); it != row.end(); ++it)
        if (!it.key().starts_with('_')) keys.push_back(it.key());
    std::sort(keys.begin(), keys.end());
    std::string encoded = "{";
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (i > 0) encoded += ',';
        encoded += "\"" + keys[i] + "\": " + json_string(row.at(keys[i]));
    }
    encoded += '}';
    unsigned char digest[SHA_DIGEST_LENGTH];
    SHA1(reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size(), digest);
    return backend + ":" + std::string(category) + ":" +
           hex_encode(std::string_view(reinterpret_cast<const char*>(digest), sizeof digest));
}

__extension__ typedef __int128 i128;
__extension__ typedef unsigned __int128 u128;
using SortKey = std::tuple<int, i128, std::string>;

SortKey canonical_sort_key(std::string_view value) {
    std::string_view text = trim(value);
    if (auto ip = parse_ip(text)) {
        u128 n = 0;
        if (ip->v4) {
            for (int i = 0; i < 4; ++i) n = (n << 8) | ip->bytes[i];
        } else {
            for (int i = 0; i < 16; ++i) n = (n << 8) | ip->bytes[i];
        }
        return {0, static_cast<i128>(n), std::string()};
    }
    return {1, 0, unicode_lowercase(text)};
}

std::string row_text(const Value& row, const std::string& key) {
    const Value* v = get(row, key);
    return v ? geo_text(*v) : std::string("null");
}

std::int64_t row_i64(const Value& row, const std::string& key) {
    const Value* v = get(row, key);
    return v && v->is_number_integer() && (!v->is_number_unsigned() || v->get<std::uint64_t>() <= INT64_MAX)
               ? v->get<std::int64_t>()
               : 0;
}

Value build_columns(const std::vector<Value>& rows, const std::vector<std::string>& ordered_keys,
                    const std::vector<std::string>& hidden_keys) {
    Value table = Value::object();
    auto add = [&](const std::string& key) {
        if (std::none_of(rows.begin(), rows.end(), [&](const Value& r) { return r.contains(key); })) return;
        Value col = Value::array();
        for (const auto& r : rows) {
            const Value* v = get(r, key);
            col.push_back(v ? *v : Value(nullptr));
        }
        table[key] = std::move(col);
    };
    for (const auto& k : ordered_keys) add(k);
    for (const auto& k : hidden_keys) add(k);
    table["_topo_multi_flat"] = true;
    return table;
}

}  // namespace

std::string normalize_proxy_type(const Value& value) { return cleaner::normalize_proxy_type(value); }

std::string ip_mask(std::string_view ip_str, std::size_t mask_level) {
    std::string_view raw = trim(ip_str.substr(0, ip_str.find('%')));
    if (raw.empty()) return {};
    auto ip = parse_ip(raw);
    if (!ip) return {};
    if (!ip->v4) {
        const auto& o = ip->bytes;
        if (std::all_of(o.begin(), o.begin() + 10, [](unsigned char b) { return b == 0; }) && o[10] == 0xff &&
            o[11] == 0xff) {
            const std::string mapped = std::to_string(o[12]) + "." + std::to_string(o[13]) + "." +
                                       std::to_string(o[14]) + "." + std::to_string(o[15]);
            return ip_mask(mapped, mask_level);
        }
        std::vector<std::string> groups;
        for (int i = 0; i < 16; i += 2) {
            char buf[5];
            std::snprintf(buf, sizeof buf, "%02x%02x", o[i], o[i + 1]);
            groups.emplace_back(buf);
        }
        const std::size_t keep = groups.size() > IPV6_MASKED_GROUPS ? groups.size() - IPV6_MASKED_GROUPS : 0;
        for (std::size_t i = keep; i < groups.size(); ++i) groups[i] = "****";
        return join(groups, ":");
    }
    std::vector<std::string> parts;
    for (int i = 0; i < 4; ++i) parts.push_back(std::to_string(ip->bytes[i]));
    const std::size_t keep = parts.size() > mask_level ? parts.size() - mask_level : 0;
    for (std::size_t i = keep; i < parts.size(); ++i) parts[i] = "*";
    return join(parts, ".");
}

std::string get_stack(const Value& payload) {
    const bool s1 = truthy(get(payload, "IPv4Stack"));
    const bool s2 = truthy(get(payload, "IPv6Stack"));
    if (s1 && s2) return "46";
    if (s1) return "4";
    if (s2) return "6";
    return {};
}

Value cleaning_geo(const std::vector<Value>& res, const SlaveRuntimeOption& runtime, const ResultKeys& k) {
    const std::vector<std::string> inbound_cols = {k.region,  k.as_number,        k.org,             k.stack,
                                                   k.cluster, k.inbound_ip_range, k.inbound_address, k.detail_region};
    const std::vector<std::string> outbound_cols = {k.region,  k.as_number,   k.org,             k.stack,
                                                    k.cluster, k.outbound_ip, k.inbound_address, k.outbound_node_name};
    Value inbound = Value::object(), outbound = Value::object();
    for (const auto& c : inbound_cols) inbound[c] = Value::array();
    for (const auto& c : outbound_cols) outbound[c] = Value::array();

    for (const auto& noderesult : res) {
        const Value* matrices = noderesult.is_object() ? get(noderesult, "Matrices") : nullptr;
        if (!matrices || !matrices->is_array()) continue;
        for (const auto& m : *matrices) {
            const Value* rp = m.is_object() ? get(m, "Payload") : nullptr;
            const std::string raw_payload = rp && rp->is_string() ? rp->get<std::string>() : std::string();
            Value payload;
            try {
                payload = Value::parse(raw_payload);
            } catch (const std::exception&) {
                continue;
            }
            if (!payload.is_object()) continue;
            const Value* mt = get(m, "Type");
            const std::string mtype = mt && mt->is_string() ? mt->get<std::string>() : std::string();
            if (mtype == "GEOIP_INBOUND") {
                std::string region(trim(main_stack_field(payload, "country_code")));
                if (char_count(region) > 2) {
                    const auto chars = utf8_decode(region);
                    const std::string region2 = utf8_encode(chars.substr(2));
                    region = unicode_uppercase(utf8_encode(chars.substr(0, 2)));
                    append_column(inbound, k.detail_region, region2);
                } else {
                    append_column(inbound, k.detail_region, "-");
                }
                append_column(inbound, k.region, region);
                append_column(inbound, k.as_number, "AS" + main_stack_field(payload, "asn"));
                append_column(inbound, k.org, org_of(payload));
                append_column(inbound, k.stack, get_stack(payload));
                const auto cluster = payload_stack_len(payload, "IPv6Stack") + payload_stack_len(payload, "IPv4Stack");
                append_column(inbound, k.cluster, static_cast<std::int64_t>(cluster));
                const std::string ip = main_stack_field(payload, "ip");
                append_column(inbound, k.inbound_ip_range, ip_mask(ip, 2));
                append_column(inbound, k.inbound_address, ip);
            } else if (mtype == "GEOIP_OUTBOUND") {
                std::string out_region(trim(main_stack_field(payload, "country_code")));
                if (char_count(out_region) > 2) out_region = out_region.substr(0, 2);
                append_column(outbound, k.region, out_region);
                append_column(outbound, k.as_number, "AS" + main_stack_field(payload, "asn"));
                append_column(outbound, k.org, org_of(payload));
                append_column(outbound, k.stack, get_stack(payload));
                const std::string ip = main_stack_field(payload, "ip");
                append_column(outbound, k.cluster, ip);
                append_column(outbound, k.outbound_ip, ip);
                std::string name;
                if (const Value* pi = get(noderesult, "ProxyInfo"); pi && pi->is_object())
                    if (const Value* n = get(*pi, "Name"); n && n->is_string()) name = n->get<std::string>();
                append_column(outbound, k.outbound_node_name, name);
            }
        }
    }
    {
        const Value* ia = get(inbound, k.inbound_address);
        outbound[k.inbound_address] = ia ? *ia : Value::array();
    }

    // Exit rows, ordered by entry address.
    std::vector<std::string> out_keys;
    std::vector<Value> columns;
    for (auto it = outbound.begin(); it != outbound.end(); ++it) {
        out_keys.push_back(it.key());
        columns.push_back(it->is_array() ? *it : Value::array());
    }
    auto sorted_rows = zip_columns(columns);
    std::stable_sort(sorted_rows.begin(), sorted_rows.end(),
                     [](const auto& a, const auto& b) { return desc_less(a[a.size() - 2], b[b.size() - 2]); });

    Value sorted_data = Value::object();
    for (const auto& key : out_keys) sorted_data[key] = Value::array();
    for (const auto& row : sorted_rows)
        for (std::size_t i = 0; i < out_keys.size(); ++i) append_column(sorted_data, out_keys[i], row[i]);

    std::vector<std::string> address_list;
    for (const auto& v : arr_or_empty(sorted_data, k.inbound_address)) address_list.push_back(geo_text(v));
    std::vector<std::pair<std::string, std::size_t>> ct;
    for (const auto& addr : address_list) {
        auto it = std::find_if(ct.begin(), ct.end(), [&](const auto& e) { return e.first == addr; });
        if (it != ct.end()) ++it->second;
        else ct.emplace_back(addr, 1);
    }
    auto ct_pos = [&](const std::string& addr) -> std::size_t {
        for (std::size_t i = 0; i < ct.size(); ++i)
            if (ct[i].first == addr) return i;
        return SIZE_MAX;
    };
    std::vector<std::int64_t> a;
    for (std::size_t i = 0; i < ct.size(); ++i)
        for (const auto& addr : address_list)
            if (ct_pos(addr) == i) a.push_back(static_cast<std::int64_t>(i) + 1);

    std::vector<std::vector<Value>> sorted_rows2;
    std::size_t slice_start = 0;
    for (const auto& [_, count] : ct) {
        std::vector<std::vector<Value>> new_s(sorted_rows.begin() + slice_start,
                                              sorted_rows.begin() + slice_start + count);
        std::stable_sort(new_s.begin(), new_s.end(),
                         [](const auto& x, const auto& y) { return desc_less(x[x.size() - 3], y[y.size() - 3]); });
        sorted_rows2.insert(sorted_rows2.end(), new_s.begin(), new_s.end());
        slice_start += count;
    }

    Value sorted3 = Value::object();
    sorted3[k.entrance] = a;
    for (const auto& key : out_keys) sorted3[key] = Value::array();
    for (const auto& row : sorted_rows2)
        for (std::size_t i = 0; i < out_keys.size(); ++i) append_column(sorted3, out_keys[i], row[i]);

    // Entry table, one row per distinct entry address.
    std::vector<std::string> inb2;
    for (const auto& v : arr_or_empty(inbound, k.inbound_address)) inb2.push_back(geo_text(v));
    Value new_inbound = Value::object();
    for (const auto& c : inbound_cols) new_inbound[c] = Value::array();
    for (const auto& [addr, _] : ct) {
        auto pos_it = std::find(inb2.begin(), inb2.end(), addr);
        if (pos_it == inb2.end()) continue;
        const std::size_t pos = static_cast<std::size_t>(pos_it - inb2.begin());
        std::vector<std::string> cols;
        for (auto it = new_inbound.begin(); it != new_inbound.end(); ++it) cols.push_back(it.key());
        for (const auto& col : cols) {
            const Value* list = get(inbound, col);
            Value value = list && list->is_array() && pos < list->size() ? (*list)[pos] : Value(nullptr);
            append_column(new_inbound, col, std::move(value));
        }
    }
    {
        Value counts = Value::array(), addrs = Value::array();
        for (const auto& [addr, c] : ct) {
            counts.push_back(static_cast<std::uint64_t>(c));
            addrs.push_back(addr);
        }
        new_inbound[k.outbound_count] = std::move(counts);
        new_inbound["_inbound_address"] = std::move(addrs);
    }
    if (!runtime.entrance.value_or(false)) swap_remove_key(new_inbound, k.inbound_ip_range);
    if (!runtime.ipstack.value_or(false)) swap_remove_key(new_inbound, k.stack);
    {
        const Value* ia = get(sorted3, k.inbound_address);
        Value v = ia ? *ia : Value::array();
        sorted3["_inbound_address"] = std::move(v);
        const Value* oi = get(sorted3, k.outbound_ip);
        Value w = oi ? *oi : Value::array();
        sorted3["_cluster_ip"] = std::move(w);
    }
    swap_remove_key(new_inbound, k.inbound_address);
    swap_remove_key(sorted3, k.inbound_address);
    swap_remove_key(sorted3, k.outbound_ip);

    Value info = Value::object();
    info["inbound"] = std::move(new_inbound);
    info["outbound"] = std::move(sorted3);
    return info;
}

Value cleaning_geo_multi(const std::vector<std::optional<Value>>& geo_results_in,
                         const std::vector<std::string>& slave_names_in, const ResultKeys& k) {
    auto empty = [](const std::vector<std::string>& names) {
        Value out = Value::object();
        out["inbound"] = Value::object();
        out["outbound"] = Value::object();
        out["_slave_names"] = names;
        out["_topo_multi_flat"] = true;
        return out;
    };
    if (geo_results_in.empty() || slave_names_in.empty()) return empty(slave_names_in);
    const std::size_t num = std::min(geo_results_in.size(), slave_names_in.size());
    const std::vector<std::optional<Value>> geo_results(geo_results_in.begin(), geo_results_in.begin() + num);
    const std::vector<std::string> slave_names(slave_names_in.begin(), slave_names_in.begin() + num);

    const std::string& region_key = k.region;
    const std::string& as_key = k.as_number;
    const std::string& org_key = k.org;
    const std::string& stack_key = k.stack;
    const std::string& cluster_key = k.cluster;
    const std::string& ip_range_key = k.inbound_ip_range;
    const std::string& detail_key = k.detail_region;
    const std::string& count_key = k.outbound_count;
    const std::string& entrance_key = k.entrance;
    const std::string& backend_key = k.backend;
    const std::string& node_name_key = k.outbound_node_name;

    std::vector<Value> inbound_rows, outbound_rows;
    for (std::size_t g = 0; g < num; ++g) {
        const auto& geo_res = geo_results[g];
        const std::string& slave_name = slave_names[g];
        if (!geo_res || !geo_res->is_object()) continue;
        const Value* inbound = get(*geo_res, "inbound");
        if (!inbound || !inbound->is_object()) continue;
        const Value* outbound = get(*geo_res, "outbound");
        if (!outbound || !outbound->is_object()) continue;

        std::vector<std::string> inbound_addresses;
        for (const auto& v : arr_or_empty(*inbound, "_inbound_address")) inbound_addresses.push_back(geo_text(v));
        const std::size_t inbound_count = first_list_len(*inbound);
        for (std::size_t idx = 0; idx < inbound_count; ++idx) {
            std::string entrance_raw = idx < inbound_addresses.size() ? inbound_addresses[idx] : std::string();
            if (!has_value_str(entrance_raw)) entrance_raw = geo_text(list_value(*inbound, ip_range_key, idx));
            if (!has_value_str(entrance_raw)) entrance_raw = slave_name + "#" + std::to_string(idx + 1);
            Value row = Value::object();
            row[entrance_key] = 0;
            row[backend_key] = slave_name;
            row[region_key] = list_value(*inbound, region_key, idx);
            row[as_key] = list_value(*inbound, as_key, idx);
            row[org_key] = list_value(*inbound, org_key, idx);
            row[cluster_key] = list_value(*inbound, cluster_key, idx);
            row[count_key] = list_value(*inbound, count_key, idx);
            row["_entrance_raw"] = entrance_raw;
            if (inbound->contains(stack_key)) row[stack_key] = list_value(*inbound, stack_key, idx);
            if (inbound->contains(ip_range_key)) row[ip_range_key] = list_value(*inbound, ip_range_key, idx);
            if (inbound->contains(detail_key)) row[detail_key] = list_value(*inbound, detail_key, idx);
            row["_source_id"] = stable_source_id(slave_name, "inbound", row);
            inbound_rows.push_back(std::move(row));
        }

        const std::size_t outbound_count = first_list_len(*outbound);
        std::vector<std::string> out_in_addrs, out_cluster_ips;
        for (const auto& v : arr_or_empty(*outbound, "_inbound_address")) out_in_addrs.push_back(geo_text(v));
        for (const auto& v : arr_or_empty(*outbound, "_cluster_ip")) out_cluster_ips.push_back(geo_text(v));
        for (std::size_t idx = 0; idx < outbound_count; ++idx) {
            std::string entrance_raw = idx < out_in_addrs.size() ? out_in_addrs[idx] : std::string();
            const Value local_entrance = list_value(*outbound, entrance_key, idx);
            const auto local_parsed = parse_u64(trim(geo_text(local_entrance)));
            const std::size_t local_idx = local_parsed.value_or(0);
            if (!has_value_str(entrance_raw) && local_parsed && local_idx >= 1 &&
                local_idx - 1 < inbound_addresses.size())
                entrance_raw = inbound_addresses[local_idx - 1];
            if (!has_value_str(entrance_raw)) {
                const std::string suffix =
                    has_value(&local_entrance) ? geo_text(local_entrance) : std::to_string(idx + 1);
                entrance_raw = slave_name + "#" + suffix;
            }
            std::string cluster_ip = idx < out_cluster_ips.size() ? out_cluster_ips[idx] : std::string();
            if (!has_value_str(cluster_ip)) cluster_ip = geo_text(list_value(*outbound, cluster_key, idx));

            Value row = Value::object();
            row[entrance_key] = 0;
            row[backend_key] = slave_name;
            row[region_key] = list_value(*outbound, region_key, idx);
            row[as_key] = list_value(*outbound, as_key, idx);
            row[org_key] = list_value(*outbound, org_key, idx);
            row[cluster_key] = 1;
            row[node_name_key] = list_value(*outbound, node_name_key, idx);
            row["_entrance_raw"] = entrance_raw;
            row["_cluster_ip"] = cluster_ip;
            if (outbound->contains(stack_key)) row[stack_key] = list_value(*outbound, stack_key, idx);
            row["_source_id"] = stable_source_id(slave_name, "outbound", row);
            outbound_rows.push_back(std::move(row));
        }
    }

    if (inbound_rows.empty() && outbound_rows.empty()) return empty(slave_names);

    std::vector<std::string> entrance_order;
    for (const auto* rows : {&inbound_rows, &outbound_rows})
        for (const auto& row : *rows) entrance_order.push_back(row_text(row, "_entrance_raw"));
    std::sort(entrance_order.begin(), entrance_order.end());
    entrance_order.erase(std::unique(entrance_order.begin(), entrance_order.end()), entrance_order.end());
    std::stable_sort(entrance_order.begin(), entrance_order.end(), [](const std::string& x, const std::string& y) {
        return canonical_sort_key(x) < canonical_sort_key(y);
    });
    std::map<std::string, std::int64_t> entrance_map;
    for (std::size_t i = 0; i < entrance_order.size(); ++i)
        entrance_map.emplace(entrance_order[i], static_cast<std::int64_t>(i) + 1);
    auto mapped = [&](const std::string& raw) {
        auto it = entrance_map.find(raw);
        return it == entrance_map.end() ? std::int64_t{0} : it->second;
    };

    for (auto& row : inbound_rows) row[entrance_key] = mapped(row_text(row, "_entrance_raw"));
    std::stable_sort(inbound_rows.begin(), inbound_rows.end(), [&](const Value& x, const Value& y) {
        const auto ex = row_i64(x, entrance_key), ey = row_i64(y, entrance_key);
        if (ex != ey) return ex < ey;
        const auto bx = unicode_lowercase(row_text(x, backend_key));
        const auto by = unicode_lowercase(row_text(y, backend_key));
        if (bx != by) return bx < by;
        const auto cx = canonical_sort_key(row_text(x, "_entrance_raw"));
        const auto cy = canonical_sort_key(row_text(y, "_entrance_raw"));
        if (cx != cy) return cx < cy;
        return row_text(x, "_source_id") < row_text(y, "_source_id");
    });

    std::map<std::tuple<std::string, std::string, std::string>, std::set<std::string>> cluster_members;
    for (auto& row : outbound_rows) {
        const std::string raw = row_text(row, "_entrance_raw");
        row[entrance_key] = mapped(raw);
        const std::string cluster_ip = row_text(row, "_cluster_ip");
        if (!has_value_str(cluster_ip)) continue;
        cluster_members[{raw, row_text(row, backend_key), cluster_ip}].insert(row_text(row, node_name_key));
    }
    for (auto& row : outbound_rows) {
        const std::string cluster_ip = row_text(row, "_cluster_ip");
        const std::string raw = row_text(row, "_entrance_raw");
        const std::int64_t entrance = row_i64(row, entrance_key);
        const std::string backend = row_text(row, backend_key);
        if (has_value_str(cluster_ip)) {
            auto it = cluster_members.find({raw, backend, cluster_ip});
            const std::size_t count = it == cluster_members.end() ? 0 : it->second.size();
            row[cluster_key] = static_cast<std::uint64_t>(std::max<std::size_t>(count, 1));
            row["_cluster_merge_key"] = std::to_string(entrance) + "|" + backend + "|" + cluster_ip;
        } else {
            row[cluster_key] = 1;
            row["_cluster_merge_key"] =
                std::to_string(entrance) + "|" + backend + "|__row__" + row_text(row, "_source_id");
        }
    }
    std::stable_sort(outbound_rows.begin(), outbound_rows.end(), [&](const Value& x, const Value& y) {
        auto key = [&](const Value& r) {
            return std::make_tuple(row_i64(r, entrance_key), unicode_lowercase(row_text(r, node_name_key)),
                                   unicode_lowercase(row_text(r, backend_key)),
                                   canonical_sort_key(row_text(r, "_cluster_ip")), row_text(r, "_source_id"));
        };
        return key(x) < key(y);
    });

    Value inbound_columns = build_columns(inbound_rows,
                                          {entrance_key, backend_key, region_key, as_key, org_key, stack_key,
                                           cluster_key, ip_range_key, detail_key, count_key},
                                          {"_entrance_raw"});
    Value outbound_columns = build_columns(
        outbound_rows, {entrance_key, backend_key, region_key, as_key, org_key, stack_key, cluster_key, node_name_key},
        {"_entrance_raw", "_cluster_ip", "_cluster_merge_key"});
    outbound_columns["_no_merge_cols"] = Value::array({cluster_key});

    Value out = Value::object();
    out["inbound"] = std::move(inbound_columns);
    out["outbound"] = std::move(outbound_columns);
    out["_slave_names"] = slave_names;
    out["_topo_multi_flat"] = true;
    return out;
}

}  // namespace koipy::bot::geo
