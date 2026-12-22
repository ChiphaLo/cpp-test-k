#include "koipy/miaospeed/types.hpp"

#include <algorithm>
#include <random>
#include <unordered_set>

#include "koipy/error.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/miaospeed/signature.hpp"
#include "koipy/strutil.hpp"

namespace koipy::miaospeed {
namespace {

const Value* field(const Value& obj, const char* key) {
    auto it = obj.find(key);
    return it == obj.end() ? nullptr : &*it;
}

std::optional<std::string> wire_str(const Value& obj, const char* key) {
    const Value* v = field(obj, key);
    if (v != nullptr && v->is_string()) return v->get<std::string>();
    return std::nullopt;
}

// serde_json Number::is_i64: integers that fit i64 (not floats, not u64 > i64::MAX).
std::optional<std::int64_t> wire_i64(const Value& obj, const char* key) {
    const Value* v = field(obj, key);
    if (v == nullptr) return std::nullopt;
    if (v->is_number_unsigned()) {
        const auto u = v->get<std::uint64_t>();
        if (u > static_cast<std::uint64_t>(INT64_MAX)) return std::nullopt;
        return static_cast<std::int64_t>(u);
    }
    if (v->is_number_integer()) return v->get<std::int64_t>();
    return std::nullopt;
}

std::optional<bool> wire_bool(const Value& obj, const char* key) {
    const Value* v = field(obj, key);
    if (v != nullptr && v->is_boolean()) return v->get<bool>();
    return std::nullopt;
}

template <class T>
void set_str(const Value& obj, const char* key, T& out) {
    if (auto v = wire_str(obj, key)) out = std::move(*v);
}
void set_i64(const Value& obj, const char* key, std::int64_t& out) {
    if (auto v = wire_i64(obj, key)) out = *v;
}
void set_bool(const Value& obj, const char* key, bool& out) {
    if (auto v = wire_bool(obj, key)) out = *v;
}

const Value* array_field(const Value& obj, const char* key) {
    const Value* v = field(obj, key);
    return v != nullptr && v->is_array() ? v : nullptr;
}

const Value* object_field(const Value& obj, const char* key) {
    const Value* v = field(obj, key);
    return v != nullptr && v->is_object() ? v : nullptr;
}

Value opt_str(const std::optional<std::string>& v) { return v ? Value(*v) : Value(nullptr); }

template <class T>
Value wire_list(const std::vector<T>& items) {
    Value out = Value::array();
    for (const auto& item : items) out.push_back(item.to_wire_value());
    return out;
}

Value value_list(const std::vector<Value>& items) {
    Value out = Value::array();
    for (const auto& item : items) out.push_back(item);
    return out;
}

bool extra_is_empty(const Value& extra) {
    switch (extra.type()) {
        case Value::value_t::null: return true;
        case Value::value_t::boolean: return !extra.get<bool>();
        case Value::value_t::number_integer:
        case Value::value_t::number_unsigned:
        case Value::value_t::number_float: return extra.get<double>() == 0.0;
        case Value::value_t::string: return extra.get_ref<const std::string&>().empty();
        case Value::value_t::array:
        case Value::value_t::object: return extra.empty();
        default: return false;
    }
}

bool is_non_empty_mapping(const std::optional<Value>& value) {
    return value && value->is_object() && !value->empty();
}

std::size_t random_index(std::size_t n) {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng);
}

}  // namespace

// --- enums ---

std::string_view script_type_str(ScriptType t) { return t == ScriptType::Ip ? "ip" : "media"; }
ScriptType script_type_from_wire(std::string_view raw) { return raw == "ip" ? ScriptType::Ip : ScriptType::Media; }

SslType ssl_type_from_i64(std::int64_t raw) {
    if (raw == 1) return SslType::Secure;
    if (raw == 2) return SslType::SelfSigned;
    return SslType::None;
}

const std::vector<MatrixType>& all_matrix_types() {
    // Never destroyed: task threads may still parse results while the process exits.
    static const std::vector<MatrixType>* const ALL = [] {
        auto* v = new std::vector<MatrixType>;
        for (int i = 0; i <= static_cast<int>(MatrixType::Invalid); ++i) v->push_back(static_cast<MatrixType>(i));
        return v;
    }();
    return *ALL;
}

std::string_view matrix_type_str(MatrixType t) {
    static constexpr std::string_view NAMES[] = {
        "SPEED_AVERAGE",       "SPEED_MAX",          "SPEED_PER_SECOND",     "USPEED_AVERAGE",
        "USPEED_MAX",          "USPEED_PER_SECOND",  "UDP_TYPE",             "GEOIP_INBOUND",
        "GEOIP_OUTBOUND",      "TEST_SCRIPT",        "TEST_PING_CONN",       "TEST_PING_RTT",
        "TEST_PING_MAX_CONN",  "TEST_PING_MAX_RTT",  "TEST_PING_SD_CONN",    "TEST_PING_SD_RTT",
        "TEST_HTTP_CODE",      "TEST_PING_TOTAL_RTT", "TEST_PING_TOTAL_CONN", "TEST_PING_PACKET_LOSS",
        "TEST_HIJACK_DETECTION", "DEBUG_SLEEP",      "INVALID"};
    return NAMES[static_cast<int>(t)];
}

MatrixType matrix_type_from_wire(std::string_view raw) {
    for (auto t : all_matrix_types()) {
        if (matrix_type_str(t) == raw) return t;
    }
    return MatrixType::Invalid;
}

std::string_view vendor_type_str(VendorType t) {
    switch (t) {
        case VendorType::Local: return "Local";
        case VendorType::Clash: return "Clash";
        case VendorType::Invalid: return "Invalid";
        case VendorType::Empty: return "";
    }
    return "";
}

VendorType vendor_type_from_wire(std::string_view raw) {
    if (raw == "Local") return VendorType::Local;
    if (raw == "Clash") return VendorType::Clash;
    return VendorType::Invalid;
}

// --- Script ---

Script Script::from_obj(const Value& value) {
    Script s;
    if (!value.is_object()) return s;
    if (auto t = wire_str(value, "Type")) s.Type = std::string(script_type_str(script_type_from_wire(*t)));
    set_str(value, "ID", s.ID);
    set_str(value, "Content", s.Content);
    set_i64(value, "TimeoutMillis", s.TimeoutMillis);
    return s;
}

Value Script::to_wire_value() const {
    return {{"ID", ID}, {"Type", Type}, {"Content", Content}, {"TimeoutMillis", TimeoutMillis}};
}

// --- SlaveRequestConfigs ---

SlaveRequestConfigs SlaveRequestConfigs::from_obj(const Value& value) {
    SlaveRequestConfigs c;
    if (!value.is_object()) return c;
    if (const Value* list = array_field(value, "Scripts")) {
        c.Scripts.clear();
        for (const auto& item : *list) c.Scripts.push_back(Script::from_obj(item));
    }
    set_str(value, "STUNURL", c.STUNURL);
    set_str(value, "DownloadURL", c.DownloadURL);
    set_i64(value, "DownloadDuration", c.DownloadDuration);
    set_i64(value, "DownloadThreading", c.DownloadThreading);
    set_i64(value, "PingAverageOver", c.PingAverageOver);
    set_str(value, "PingAddress", c.PingAddress);
    set_i64(value, "TaskRetry", c.TaskRetry);
    if (const Value* list = array_field(value, "DNSServers")) c.DNSServers.assign(list->begin(), list->end());
    set_i64(value, "TaskTimeout", c.TaskTimeout);
    set_i64(value, "ApiVersion", c.ApiVersion);
    set_str(value, "UploadURL", c.UploadURL);
    set_i64(value, "UploadDuration", c.UploadDuration);
    set_i64(value, "UploadThreading", c.UploadThreading);
    return c;
}

SlaveRequestConfigs SlaveRequestConfigs::from_option(const config::SlaveOption& option) {
    SlaveRequestConfigs c;
    c.STUNURL = option.stunURL;
    c.DownloadURL = option.downloadURL;
    c.DownloadDuration = option.downloadDuration;
    c.DownloadThreading = option.downloadThreading;
    c.PingAverageOver = option.pingAverageOver;
    c.PingAddress = option.pingAddress;
    c.TaskRetry = option.taskRetry;
    c.DNSServers.clear();
    for (const auto& s : option.dnsServer) c.DNSServers.emplace_back(s);
    c.TaskTimeout = option.taskTimeout;
    c.ApiVersion = option.apiVersion;
    c.UploadURL = option.uploadURL;
    c.UploadDuration = option.uploadDuration;
    c.UploadThreading = option.uploadThreading;
    return c;
}

void SlaveRequestConfigs::apply_mihomo_dns_inject(const SlaveRuntimeOption* runtime_cfg, const Value* dns_cfg,
                                                  const Value* hosts_cfg) {
    const bool enabled = runtime_cfg != nullptr && runtime_cfg->enableDNSInject != std::optional<bool>(false);
    const MihomoDnsInjector injector(dns_cfg, hosts_cfg);
    std::vector<Value> servers;
    for (auto& s : injector.apply(DNSServers, enabled)) servers.emplace_back(std::move(s));
    DNSServers = std::move(servers);
}

void SlaveRequestConfigs::merge_runtime(const SlaveRuntimeOption* runtime_cfg, const Value* dns_cfg,
                                        const Value* hosts_cfg, const IndexPicker& pick) {
    if (runtime_cfg == nullptr) return;
    if (runtime_cfg->speedThreads && *runtime_cfg->speedThreads != 0) DownloadThreading = *runtime_cfg->speedThreads;
    if (runtime_cfg->pingURL && !runtime_cfg->pingURL->empty()) PingAddress = *runtime_cfg->pingURL;
    if (runtime_cfg->duration && *runtime_cfg->duration != 0) DownloadDuration = *runtime_cfg->duration;
    if (!runtime_cfg->speedFiles.empty() && DownloadURL == "DYNAMIC:ALL") {
        const auto n = runtime_cfg->speedFiles.size();
        DownloadURL = runtime_cfg->speedFiles[pick ? pick(n) % n : random_index(n)];
    }
    if (runtime_cfg->stunURL && !runtime_cfg->stunURL->empty()) STUNURL = *runtime_cfg->stunURL;
    apply_mihomo_dns_inject(runtime_cfg, dns_cfg, hosts_cfg);
}

void SlaveRequestConfigs::patch_version() {
    if (ApiVersion == 0 || ApiVersion == 1) {
        patch = VersionPatch::V1;
    } else if (ApiVersion == 2) {
        patch = VersionPatch::V2;
    } else {
        patch = VersionPatch::Unpatched;
    }
}

void SlaveRequestConfigs::check() {
    if (DownloadDuration < 1 || DownloadDuration > 120)
        throw Error::config("DownloadDuration should be between 1 and 120");
    if (DownloadThreading < 1 || DownloadThreading > 256)
        throw Error::config("DownloadThreading should be between 1 and 256");
    if (UploadDuration < 1 || UploadDuration > 120) throw Error::config("UploadDuration should be between 1 and 120");
    if (UploadThreading < 1 || UploadThreading > 64) throw Error::config("UploadThreading should be between 1 and 64");
    if (PingAverageOver < 1 || PingAverageOver > 999)
        throw Error::config("PingAverageOver should be between 1 and 999");
    if (TaskRetry < 0 || TaskRetry > 10) throw Error::config("TaskRetry should be between 0 and 10");
    if (TaskTimeout < 1000 || TaskTimeout > 300000)
        throw Error::config("TaskTimeout should be between 1000 and 300000");
    if (DownloadURL == "DYNAMIC:ALL" && ApiVersion == 2)
        throw Error::config("Dynamic download URL is not supported in Miaospeed API v2(AirportR/miaospeed)");
    patch_version();
}

Value SlaveRequestConfigs::to_wire_value() const {
    Value obj = Value::object();
    obj["STUNURL"] = STUNURL;
    obj["DownloadURL"] = DownloadURL;
    obj["DownloadDuration"] = DownloadDuration;
    obj["DownloadThreading"] = DownloadThreading;
    obj["PingAverageOver"] = PingAverageOver;
    obj["PingAddress"] = PingAddress;
    obj["TaskRetry"] = TaskRetry;
    obj["DNSServers"] = value_list(DNSServers);
    obj["TaskTimeout"] = TaskTimeout;
    obj["Scripts"] = wire_list(Scripts);
    if (patch != VersionPatch::V1) obj["ApiVersion"] = ApiVersion;
    if (patch == VersionPatch::Unpatched) {
        obj["UploadURL"] = UploadURL;
        obj["UploadDuration"] = UploadDuration;
        obj["UploadThreading"] = UploadThreading;
    }
    return obj;
}

// --- SlaveRequestBasics / entries / options / nodes ---

SlaveRequestBasics SlaveRequestBasics::example_default() {
    return {"114514", "114514miaospeed", "slave1", "114514", "1.0"};
}

SlaveRequestBasics SlaveRequestBasics::from_obj(const Value& value) {
    SlaveRequestBasics b;
    if (value.is_object()) {
        set_str(value, "ID", b.ID);
        set_str(value, "Slave", b.Slave);
        set_str(value, "SlaveName", b.SlaveName);
        set_str(value, "Invoker", b.Invoker);
        set_str(value, "Version", b.Version);
    }
    return b;
}

Value SlaveRequestBasics::to_wire_value() const {
    return {{"ID", ID}, {"Slave", Slave}, {"SlaveName", SlaveName}, {"Invoker", Invoker}, {"Version", Version}};
}

SlaveRequestMatrixEntry SlaveRequestMatrixEntry::from_obj(const Value& value) {
    SlaveRequestMatrixEntry e;
    if (!value.is_object()) return e;
    if (auto t = wire_str(value, "Type")) e.Type = matrix_type_from_wire(*t);
    set_str(value, "Params", e.Params);
    return e;
}

Value SlaveRequestMatrixEntry::to_wire_value() const {
    return {{"Type", std::string(matrix_type_str(Type))}, {"Params", Params}};
}

SlaveRequestOptions SlaveRequestOptions::from_obj(const Value& value) {
    SlaveRequestOptions o;
    if (!value.is_object()) return o;
    if (const Value* list = array_field(value, "Matrices")) {
        for (const auto& item : *list) o.Matrices.push_back(SlaveRequestMatrixEntry::from_obj(item));
    }
    set_str(value, "Filter", o.Filter);
    return o;
}

Value SlaveRequestOptions::to_wire_value() const { return {{"Filter", Filter}, {"Matrices", wire_list(Matrices)}}; }

SlaveRequestNode SlaveRequestNode::from_obj(const Value& value) {
    SlaveRequestNode n;
    if (value.is_object()) {
        set_str(value, "Name", n.Name);
        set_str(value, "Payload", n.Payload);
    }
    return n;
}

Value SlaveRequestNode::to_wire_value() const { return {{"Name", Name}, {"Payload", Payload}}; }

// --- SlaveRequest ---

Value canonical_extra(const Value& extra) {
    if (extra.is_object()) {
        std::vector<std::string> keys;
        for (auto it = extra.begin(); it != extra.end(); ++it) keys.push_back(it.key());
        std::sort(keys.begin(), keys.end());  // String Ord: bytewise
        Value sorted = Value::object();
        for (const auto& key : keys) sorted[key] = canonical_extra(extra.at(key));
        return sorted;
    }
    if (extra.is_array()) {
        Value out = Value::array();
        for (const auto& item : extra) out.push_back(canonical_extra(item));
        return out;
    }
    return extra;
}

void SlaveRequest::apply_extra(const Value* extra) {
    if (extra == nullptr || extra_is_empty(*extra)) {
        Extra = Value::object();
        return;
    }
    const auto version = Configs.ApiVersion;
    if (version < 3) {
        // 旧后端只认旧签名布局，不能带 Extra。
        Extra = Value::object();
        return;
    }
    Extra = canonical_extra(*extra);
    Configs.ApiVersion = std::max(version, EXTRA_MIN_API_VERSION);
}

SlaveRequest SlaveRequest::from_obj(const Value& value) {
    SlaveRequest r;
    if (!value.is_object()) return r;
    // 字符串走枚举（未知 → Invalid）；非字符串类型不兼容，保持默认。
    if (auto v = wire_str(value, "Vendor")) r.Vendor = vendor_type_from_wire(*v);
    if (const Value* list = array_field(value, "Nodes")) {
        for (const auto& item : *list) r.Nodes.push_back(SlaveRequestNode::from_obj(item));
    }
    if (const Value* raw = object_field(value, "Basics")) r.Basics = SlaveRequestBasics::from_obj(*raw);
    if (const Value* raw = object_field(value, "Options")) r.Options = SlaveRequestOptions::from_obj(*raw);
    if (const Value* raw = object_field(value, "Configs")) r.Configs = SlaveRequestConfigs::from_obj(*raw);
    if (const Value* raw = field(value, "Extra")) r.Extra = *raw;
    set_str(value, "RandomSequence", r.RandomSequence);
    set_str(value, "Challenge", r.Challenge);
    return r;
}

Value SlaveRequest::wire_value(bool include_extra) const {
    Value obj = Value::object();
    obj["Basics"] = Basics.to_wire_value();
    obj["Options"] = Options.to_wire_value();
    obj["Configs"] = Configs.to_wire_value();
    obj["Vendor"] = std::string(vendor_type_str(Vendor));
    obj["Nodes"] = wire_list(Nodes);
    if (include_extra) obj["Extra"] = Extra;
    obj["RandomSequence"] = RandomSequence;
    obj["Challenge"] = Challenge;
    return obj;
}

Value SlaveRequest::to_wire_value() const { return wire_value(true); }

Value SlaveRequest::payload_wire_value() const { return wire_value(Configs.ApiVersion >= EXTRA_MIN_API_VERSION); }

std::string SlaveRequest::to_json() const {
    std::string s = to_json_string(payload_wire_value(), false);
    s = replace_all(s, "<", "\\u003c");
    s = replace_all(s, ">", "\\u003e");
    return replace_all(s, "&", "\\u0026");
}

SlaveRequest SlaveRequest::signed_with(std::string_view token, std::string_view build_token) const {
    SlaveRequest signed_req = *this;
    signed_req.RandomSequence = "random";
    SlaveRequest challenge_source = signed_req;
    challenge_source.Challenge.clear();
    challenge_source.Vendor = VendorType::Empty;
    signed_req.Challenge = hash_ms(build_token, token, challenge_source.to_json());
    return signed_req;
}

// --- responses ---

ProxyInfo ProxyInfo::from_obj(const Value& value) {
    ProxyInfo p;
    if (value.is_object()) {
        p.Name = wire_str(value, "Name");
        p.Address = wire_str(value, "Address");
        p.Type = wire_str(value, "Type");
    }
    return p;
}

Value ProxyInfo::to_wire_value() const {
    return {{"Name", opt_str(Name)}, {"Address", opt_str(Address)}, {"Type", opt_str(Type)}};
}

MatrixResponse MatrixResponse::from_obj(const Value& value) {
    MatrixResponse m;
    if (!value.is_object()) return m;
    if (auto t = wire_str(value, "Type")) m.Type = matrix_type_from_wire(*t);
    m.Payload = wire_str(value, "Payload");
    return m;
}

Value MatrixResponse::to_wire_value() const {
    return {{"Type", Type ? Value(std::string(matrix_type_str(*Type))) : Value(nullptr)}, {"Payload", opt_str(Payload)}};
}

SlaveEntrySlot SlaveEntrySlot::from_obj(const Value& value) {
    SlaveEntrySlot s;
    if (!value.is_object()) return s;
    if (const Value* list = array_field(value, "Matrices")) {
        for (const auto& item : *list) s.Matrices.push_back(MatrixResponse::from_obj(item));
    }
    set_str(value, "Grouping", s.Grouping);
    if (const Value* raw = object_field(value, "ProxyInfo")) s.ProxyInfo = ProxyInfo::from_obj(*raw);
    set_i64(value, "InvokeDuration", s.InvokeDuration);
    return s;
}

Value SlaveEntrySlot::to_wire_value() const {
    return {{"Grouping", Grouping},
            {"ProxyInfo", ProxyInfo.to_wire_value()},
            {"InvokeDuration", InvokeDuration},
            {"Matrices", wire_list(Matrices)}};
}

SlaveTask SlaveTask::from_obj(const Value& value) {
    SlaveTask t;
    if (!value.is_object()) return t;
    if (const Value* list = array_field(value, "Results")) {
        for (const auto& item : *list) t.Results.push_back(SlaveEntrySlot::from_obj(item));
    }
    if (const Value* raw = object_field(value, "Request")) t.Request = SlaveRequest::from_obj(*raw);
    return t;
}

Value SlaveTask::to_wire_value() const {
    return {{"Request", Request.to_wire_value()}, {"Results", wire_list(Results)}};
}

SlaveProgress SlaveProgress::from_obj(const Value& value) {
    SlaveProgress p;
    if (!value.is_object()) return p;
    set_i64(value, "Index", p.Index);
    if (const Value* raw = object_field(value, "Record")) p.Record = SlaveEntrySlot::from_obj(*raw);
    set_i64(value, "Queuing", p.Queuing);
    return p;
}

Value SlaveProgress::to_wire_value() const {
    return {{"Index", Index}, {"Record", Record.to_wire_value()}, {"Queuing", Queuing}};
}

SlaveResponse SlaveResponse::from_obj(const Value& value) {
    SlaveResponse r;
    if (!value.is_object()) return r;
    set_str(value, "ID", r.ID);
    set_str(value, "MiaoSpeedVersion", r.MiaoSpeedVersion);
    set_str(value, "Error", r.Error);
    if (const Value* raw = object_field(value, "Result")) r.Result = SlaveTask::from_obj(*raw);
    if (const Value* raw = object_field(value, "Progress")) r.Progress = SlaveProgress::from_obj(*raw);
    return r;
}

Value SlaveResponse::to_wire_value() const {
    return {{"ID", ID},
            {"MiaoSpeedVersion", MiaoSpeedVersion},
            {"Error", Error},
            {"Result", Result.to_wire_value()},
            {"Progress", Progress.to_wire_value()}};
}

MiaoSpeedSchemeData MiaoSpeedSchemeData::from_obj(const Value& value) {
    MiaoSpeedSchemeData d;
    if (!value.is_object()) return d;
    set_str(value, "Token", d.Token);
    set_str(value, "Binder", d.Binder);
    if (const Value* list = array_field(value, "WhiteList")) d.WhiteList.assign(list->begin(), list->end());
    if (const Value* list = array_field(value, "AllowIPs")) d.AllowIPs.assign(list->begin(), list->end());
    set_i64(value, "SpeedLimit", d.SpeedLimit);
    set_i64(value, "TaskLimit", d.TaskLimit);
    set_i64(value, "PauseSecond", d.PauseSecond);
    set_i64(value, "ConnTaskTreading", d.ConnTaskTreading);
    set_bool(value, "MiaoKoSignedTLS", d.MiaoKoSignedTLS);
    set_bool(value, "NoSpeedFlag", d.NoSpeedFlag);
    set_bool(value, "EnableUploadSpeedFlag", d.EnableUploadSpeedFlag);
    set_bool(value, "EnableIPv6", d.EnableIPv6);
    set_str(value, "MaxmindDB", d.MaxmindDB);
    set_str(value, "Path", d.Path);
    return d;
}

Value MiaoSpeedSchemeData::to_wire_value() const {
    return {{"Token", Token},
            {"Binder", Binder},
            {"WhiteList", value_list(WhiteList)},
            {"AllowIPs", value_list(AllowIPs)},
            {"SpeedLimit", SpeedLimit},
            {"TaskLimit", TaskLimit},
            {"PauseSecond", PauseSecond},
            {"ConnTaskTreading", ConnTaskTreading},
            {"MiaoKoSignedTLS", MiaoKoSignedTLS},
            {"NoSpeedFlag", NoSpeedFlag},
            {"EnableUploadSpeedFlag", EnableUploadSpeedFlag},
            {"EnableIPv6", EnableIPv6},
            {"MaxmindDB", MaxmindDB},
            {"Path", Path}};
}

// --- MihomoDnsInjector ---

MihomoDnsInjector::MihomoDnsInjector(const Value* dns_config, const Value* hosts_config) {
    if (dns_config != nullptr) dns_config_ = *dns_config;
    if (hosts_config != nullptr) hosts_config_ = *hosts_config;
}

namespace {

std::vector<std::string> prepend_once(std::vector<std::string> servers, std::string_view preferred) {
    preferred = trim(preferred);
    std::vector<std::string> result;
    std::unordered_set<std::string> seen;
    if (!preferred.empty()) {
        result.emplace_back(preferred);
        seen.emplace(preferred);
    }
    for (auto& server : servers) {
        if (seen.contains(server)) continue;
        seen.insert(server);
        result.push_back(std::move(server));
    }
    return result;
}

}  // namespace

std::vector<std::string> MihomoDnsInjector::apply(const std::vector<Value>& servers, bool enabled) const {
    std::vector<std::string> normalized;
    for (const auto& s : servers) {
        if (!s.is_string()) continue;
        auto t = trim(s.get_ref<const std::string&>());
        if (!t.empty()) normalized.emplace_back(t);
    }
    if (!enabled || !is_non_empty_mapping(dns_config_)) return prepend_once(std::move(normalized), "");
    // Encode first: in prepend_once(std::move(normalized), encode_token()) the
    // compiler may move `normalized` away before encode_token() throws.
    std::string token;
    try {
        token = encode_token();
    } catch (const Error&) {
        // Keep the deduplicated DNS servers when token encoding fails.
        return prepend_once(std::move(normalized), "");
    }
    return prepend_once(std::move(normalized), token);
}

std::string MihomoDnsInjector::encode_token() const {
    if (!is_non_empty_mapping(dns_config_)) {
        throw Error::config("mihomo dns config must be a non-empty dict when runtime.enableDNSInject=true");
    }
    Value payload = Value::object();
    payload["dns"] = *dns_config_;
    if (is_non_empty_mapping(hosts_config_)) payload["hosts"] = *hosts_config_;
    std::string yaml_text;
    try {
        yaml_text = to_yaml_string(payload);
    } catch (const std::exception& e) {
        throw Error::config(std::string("mihomo dns yaml dump failed: ") + e.what());
    }
    std::string token = std::string(SERVER_PREFIX) + base64_encode(yaml_text);
    if (token.size() > TOKEN_MAX_LENGTH) {
        throw Error::config("mihomo dns token is too large (" + std::to_string(token.size()) +
                            " bytes), max=" + std::to_string(TOKEN_MAX_LENGTH) + " bytes");
    }
    return token;
}

bool MihomoDnsInjector::is_token(const Value& server) {
    if (!server.is_string()) return false;
    // Only ASCII letters lowercase to the letters of "mihomo://", so ASCII
    // lowercasing decides the prefix exactly as str::to_lowercase does.
    const auto lowered = ascii_lower(trim(server.get_ref<const std::string&>()));
    return lowered.rfind(SERVER_PREFIX, 0) == 0;
}

SlaveRequestConfigs build_request_configs(const config::MiaoSpeedSlave& slave, const SlaveRuntimeOption* runtime,
                                          const Value* dns_cfg, const Value* hosts_cfg, const IndexPicker& pick) {
    auto configs = SlaveRequestConfigs::from_option(slave.option);
    configs.merge_runtime(runtime, dns_cfg, hosts_cfg, pick);
    configs.check();
    return configs;
}

}  // namespace koipy::miaospeed

namespace koipy::miaospeed {

SlaveRequest sign_request(const SlaveRequest& request, std::string_view token, std::string_view build_token) {
    return request.signed_with(token, build_token);
}

}  // namespace koipy::miaospeed
