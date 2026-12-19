// Port of bot/src/miaospeed/results.rs: collects backend frames (progress
// records and the final result) into the column table the report renders.
#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "koipy/bot/task_types.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/miaospeed/types.hpp"
#include "koipy/value.hpp"

namespace koipy::bot {

// Key for per-cell styles in the result table.
inline constexpr std::string_view STYLE_KEY = "_cell_styles";

// Column names used to assemble task results.
struct ResultKeys {
    std::string node_name, type, thread, http_s_delay, http_delay, https_delay, tls_rtt, delay_rtt, udp_type,
        avg_speed, up_avg_speed, max_speed, up_max_speed, speed_per_second, up_speed_per_second, max_rtt, max_http,
        rtt_std_dev, http_std_dev, total_rtt, total_http, http_status_code, packet_loss, hijack, hijack_true,
        hijack_false, invalid, traffic_used;
    // geo table
    std::string region, as_number, org, stack, cluster, inbound_ip_range, inbound_address, detail_region,
        outbound_ip, outbound_node_name, outbound_count, entrance, backend, mutil_backend, protocol_not_supported;

    static ResultKeys from_pack(const localization::LanguagePack& pack);
    bool operator==(const ResultKeys&) const = default;
};

// Decodes a matrix payload; an absent or empty payload is an empty object and a
// non-object payload is an empty object too. Throws Error (protocol) on bad JSON.
Value decode_matrix_payload(const std::optional<std::string>& payload);

// Background colour of a script cell: {"bg": "#rrggbb"} or {}.
Value extract_script_style(const Value& payload);
// "r,g,b", "(r，g，b)" or a colour name/hex understood by localization::color.
std::optional<std::string> normalize_color(std::string_view raw);
// Pushes `style` onto info[STYLE_KEY][key].
void append_style_cell(Value& info, const std::string& key, Value style);

class ResultAccumulator {
public:
    ResultAccumulator(const miaospeed::SlaveRequest& request, const std::vector<Value>& nodes);

    ResultAccumulator& with_keys(ResultKeys keys) {
        keys_ = std::move(keys);
        return *this;
    }
    void set_geo(SlaveRuntimeOption runtime);
    const SlaveRuntimeOption& geo_runtime() const { return geo_runtime_; }
    bool wants_geo() const { return geo_; }

    // Current progress data, copied.
    Value snapshot() const { return progress_data; }
    // The final result, once; an empty object afterwards or when there is none.
    Value take_final_result();

    Value convert_result(const miaospeed::SlaveResponse& response);
    const Value& convert_progress(const miaospeed::SlaveResponse& response);
    void convert_geo_result(const Value& data);
    void apply_matrices(Value& info, const std::vector<miaospeed::MatrixResponse>& matrices);

    std::size_t completed_nodes() const { return completed_nodes_; }
    // Rebuilds the final table from progress rows when the backend never sent
    // its result but every node reported progress.
    bool try_recover_progress();

    // Accumulated progress frames.
    Value progress_data = Value::object();

private:
    std::optional<std::size_t> progress_position(const miaospeed::SlaveEntrySlot& record) const;
    void dispatch(Value& info, miaospeed::MatrixType type, const Value& payload);
    std::string http_delay_key() const;
    std::vector<miaospeed::SlaveEntrySlot> sort_slots(const std::vector<miaospeed::SlaveEntrySlot>& slots) const;
    void append_metadata(Value& info, const std::string& version, std::int64_t threading) const;
    Value empty_result() const;

    miaospeed::SlaveRequest request_;
    std::vector<Value> nodes_;
    ResultKeys keys_;
    std::map<std::string, std::vector<std::size_t>> positions_;
    std::vector<std::optional<std::size_t>> progress_rows_;
    std::size_t completed_nodes_ = 0;
    std::optional<Value> final_data_;
    std::size_t invalid_matrix_count_ = 0;
    bool geo_ = false;
    SlaveRuntimeOption geo_runtime_;
};

// Appends to info[key] when it is a list; creates [value] when the key is missing.
void append_column(Value& info, const std::string& key, Value value);
// serde_json Value text for joins: strings bare, everything else as JSON.
std::string value_text(const Value& v);

}  // namespace koipy::bot
