#pragma once

// Port of bot/src/miaospeed/task_types.rs: the task-level request, its runtime
// options and the result container.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/config/model.hpp"
#include "koipy/miaospeed/types.hpp"
#include "koipy/types/items.hpp"
#include "koipy/value.hpp"

namespace koipy::bot {

struct Task {
    std::string taskID;
    std::string url;
    std::string site;
    std::string name;
    std::optional<std::int64_t> creator;
    std::optional<std::int64_t> messageID;
    std::optional<std::int64_t> chatID;
    std::optional<std::int64_t> botMsgID;
    std::optional<std::int64_t> botMsgChatID;
    double createTime = 0.0;
    Value addons = Value::object();

    bool ready() const { return !taskID.empty() && !url.empty() && !site.empty() && creator.has_value(); }
    bool operator==(const Task&) const = default;
};

struct SlaveRuntimeOption {
    std::optional<std::string> pingURL;
    std::vector<std::string> speedFiles;
    std::optional<std::int64_t> speedThreads;
    std::optional<std::int64_t> speedNodes;
    std::optional<std::string> stunURL;
    std::optional<bool> ipstack;
    std::optional<std::int64_t> duration;
    std::optional<bool> entrance;
    std::string includeFilter;
    std::string excludeFilter;
    std::optional<std::string> sort;
    std::optional<std::string> output;
    bool realtime = false;
    bool disableSubCvt = false;
    std::optional<bool> protectContent;
    std::optional<bool> enableDNSInject;

    /// Overlays the non-empty, non-zero, true values of `runtime`.
    SlaveRuntimeOption& from_runtime(const config::RuntimeCfg& runtime);
    static SlaveRuntimeOption from_obj(const Value& obj);
    bool operator==(const SlaveRuntimeOption&) const = default;
};

inline constexpr std::string_view OUTPUT_CSV = "csv";
inline constexpr std::string_view OUTPUT_JSON = "json";
inline constexpr std::string_view OUTPUT_HTML = "html";
inline constexpr std::string_view OUTPUT_IMAGE = "image";
inline constexpr std::string_view OUTPUT_TEXT = "text";
inline constexpr std::string_view OUTPUT_VIDEO = "video";

class AppState;

struct TaskRequest {
    // The configuration the task was created with; reloads do not change it.
    std::shared_ptr<const config::KoiConfig> snapshot;
    std::optional<config::MiaoSpeedSlave> slave;
    std::vector<config::MiaoSpeedSlave> slaves;
    std::optional<std::string> command;
    std::vector<types::ItemType> items;
    Task task;
    SlaveRuntimeOption runtime;
    std::vector<Value> proxies;
    Value extra = Value::object();
    Value dns_conf;
    Value hosts_conf;
    bool ready = false;
    std::optional<std::string> error;
    std::optional<miaospeed::SlaveRequestConfigs> configs;

    // The pinned configuration, else the current one.
    std::shared_ptr<const config::KoiConfig> config(const AppState& state) const;
    bool contain_speed() const;
    bool contain_uspeed() const;
    bool contain_geo() const;
    bool contain_script() const;
    bool contain_ping() const;
    bool is_ready() const;
    void merge_items(const std::vector<std::string>& items_list, const config::KoiConfig& config);
    void set_slave(const std::vector<std::string>& slave_ids, const std::vector<config::MiaoSpeedSlave>& slaves_list,
                   const std::optional<std::string>& slave_comment);
    TaskRequest copy() const;
    TaskRequest clone_new_task() const;
};

/// 32 lowercase hex characters from 16 random bytes.
std::string new_task_id();
double now_secs();

struct TaskResult {
    Value data = Value::object();
    std::optional<std::string> error;
    double timeUsed = 0.0;
    double startTime = 0.0;
    double endTime = 0.0;

    bool has_data() const { return !data.empty(); }
    static TaskResult error_result(std::string message);
};

const config::MiaoSpeedSlave* miaospeed_slave(const config::ParsedSlave& slave);

}  // namespace koipy::bot
