// Port of bot/src/miaospeed/task_types.rs.

#include "koipy/bot/task_types.hpp"

#include "koipy/bot/state.hpp"

#include <chrono>
#include <cstdio>
#include <openssl/rand.h>

namespace koipy::bot {

SlaveRuntimeOption& SlaveRuntimeOption::from_runtime(const config::RuntimeCfg& r) {
    if (r.pingURL && !r.pingURL->empty()) pingURL = *r.pingURL;
    if (r.speedFiles && !r.speedFiles->empty()) speedFiles = *r.speedFiles;
    if (r.sort && !r.sort->empty()) sort = *r.sort;
    if (r.speedThreads && *r.speedThreads != 0) speedThreads = *r.speedThreads;
    if (r.speedNodes && *r.speedNodes != 0) speedNodes = *r.speedNodes;
    if (r.includeFilter && !r.includeFilter->empty()) includeFilter = *r.includeFilter;
    if (r.excludeFilter && !r.excludeFilter->empty()) excludeFilter = *r.excludeFilter;
    if (r.ipstack) ipstack = *r.ipstack;
    if (r.entrance) entrance = *r.entrance;
    if (r.realtime) realtime = *r.realtime;
    if (r.duration && *r.duration != 0) duration = *r.duration;
    if (r.output && !r.output->empty()) output = *r.output;
    if (r.disableSubCvt) disableSubCvt = *r.disableSubCvt;
    if (r.protectContent) protectContent = *r.protectContent;
    if (r.enableDNSInject) enableDNSInject = r.enableDNSInject;
    return *this;
}

namespace {
std::optional<std::string> as_str(const Value& v) {
    return v.is_string() ? std::optional<std::string>(v.get<std::string>()) : std::nullopt;
}
std::optional<std::int64_t> as_i64(const Value& v) {
    if (v.is_number_integer()) return v.get<std::int64_t>();
    if (v.is_number_unsigned()) {
        auto u = v.get<std::uint64_t>();
        if (u <= static_cast<std::uint64_t>(INT64_MAX)) return static_cast<std::int64_t>(u);
    }
    return std::nullopt;
}
std::optional<bool> as_bool(const Value& v) {
    return v.is_boolean() ? std::optional<bool>(v.get<bool>()) : std::nullopt;
}
}  // namespace

SlaveRuntimeOption SlaveRuntimeOption::from_obj(const Value& obj) {
    SlaveRuntimeOption o;
    if (!obj.is_object()) return o;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const std::string& key = it.key();
        const Value& v = it.value();
        if (key == "pingURL") o.pingURL = as_str(v);
        else if (key == "speedFiles") {
            if (v.is_array()) {
                o.speedFiles.clear();
                for (const auto& f : v)
                    if (f.is_string()) o.speedFiles.push_back(f.get<std::string>());
            }
        } else if (key == "speedThreads") o.speedThreads = as_i64(v);
        else if (key == "speedNodes") o.speedNodes = as_i64(v);
        else if (key == "stunURL") o.stunURL = as_str(v);
        else if (key == "ipstack") o.ipstack = as_bool(v);
        else if (key == "duration") o.duration = as_i64(v);
        else if (key == "entrance") o.entrance = as_bool(v);
        else if (key == "includeFilter") { if (auto s = as_str(v)) o.includeFilter = *s; }
        else if (key == "excludeFilter") { if (auto s = as_str(v)) o.excludeFilter = *s; }
        else if (key == "sort") o.sort = as_str(v);
        else if (key == "output") o.output = as_str(v);
        else if (key == "realtime") { if (auto b = as_bool(v)) o.realtime = *b; }
        else if (key == "disableSubCvt") { if (auto b = as_bool(v)) o.disableSubCvt = *b; }
        else if (key == "protectContent") o.protectContent = as_bool(v);
        else if (key == "enableDNSInject") o.enableDNSInject = as_bool(v);
    }
    return o;
}

bool TaskRequest::contain_speed() const {
    for (const auto& i : items)
        if (types::is_speed_item(i.name)) return true;
    return false;
}

bool TaskRequest::contain_uspeed() const {
    for (const auto& i : items)
        if (types::is_uspeed_item(i.name)) return true;
    return false;
}

bool TaskRequest::contain_geo() const {
    for (const auto& i : items)
        if (types::is_geo_item(i.name) || (i.script && types::is_geo_item(i.script->name))) return true;
    return false;
}

bool TaskRequest::contain_script() const {
    for (const auto& i : items)
        if (i.name == "TEST_SCRIPT") return true;
    return false;
}

bool TaskRequest::contain_ping() const {
    for (const auto& i : items)
        if (types::is_ping_item(i.name) || (i.script && types::is_ping_item(i.script->name))) return true;
    return false;
}

bool TaskRequest::is_ready() const { return slave && slave->ready() && !items.empty() && task.ready(); }

void TaskRequest::merge_items(const std::vector<std::string>& items_list, const config::KoiConfig& config) {
    for (const auto& item_str : items_list) {
        if (auto item = types::script_item_from_scripts(item_str, config.scripts())) items.push_back(*item);
        else if (auto merged = types::merge_item_by_name(item_str)) items.push_back(*merged);
    }
    types::sort_items_by_rank(items);
}

void TaskRequest::set_slave(const std::vector<std::string>& slave_ids,
                            const std::vector<config::MiaoSpeedSlave>& slaves_list,
                            const std::optional<std::string>& slave_comment) {
    slaves.clear();
    for (const auto& sid : slave_ids) {
        for (const auto& s : slaves_list) {
            if (s.id != sid) continue;
            if (slave_comment && *slave_comment != s.comment) continue;
            slaves.push_back(s);
            break;
        }
    }
    slave = slaves.empty() ? std::nullopt : std::optional<config::MiaoSpeedSlave>(slaves.front());
}

std::shared_ptr<const config::KoiConfig> TaskRequest::config(const AppState& state) const {
    return snapshot ? snapshot : state.config();
}

TaskRequest TaskRequest::copy() const {
    TaskRequest sr = *this;
    sr.task.createTime = now_secs();
    return sr;
}

TaskRequest TaskRequest::clone_new_task() const {
    TaskRequest sr = copy();
    sr.task.taskID = new_task_id();
    return sr;
}

std::string new_task_id() {
    unsigned char bytes[16] = {};
    RAND_bytes(bytes, sizeof bytes);
    std::string out;
    char buf[3];
    for (unsigned char b : bytes) {
        std::snprintf(buf, sizeof buf, "%02x", static_cast<unsigned>(b));
        out += buf;
    }
    return out;
}

double now_secs() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

TaskResult TaskResult::error_result(std::string message) {
    TaskResult r;
    r.data["error"] = std::move(message);
    return r;
}

const config::MiaoSpeedSlave* miaospeed_slave(const config::ParsedSlave& slave) {
    return std::get_if<config::MiaoSpeedSlave>(&slave);
}

}  // namespace koipy::bot
