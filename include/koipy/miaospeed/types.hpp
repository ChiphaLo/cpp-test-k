// Port of utils/src/miaospeed/types.rs: Miaospeed request/response wire types.
// Field names keep the wire (Go) spelling, as upstream does.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/config/model.hpp"
#include "koipy/value.hpp"

namespace koipy::miaospeed {

// Script format sent to the backend.
enum class ScriptType { Media, Ip };
std::string_view script_type_str(ScriptType t);
ScriptType script_type_from_wire(std::string_view raw);

// TLS mode for a backend request.
enum class SslType { None = 0, Secure = 1, SelfSigned = 2 };
SslType ssl_type_from_i64(std::int64_t raw);

// Measurement type requested in a matrix entry.
enum class MatrixType {
    SpeedAverage,
    SpeedMax,
    SpeedPerSecond,
    UspeedAverage,
    UspeedMax,
    UspeedPerSecond,
    UdpType,
    GeoipInbound,
    GeoipOutbound,
    TestScript,
    TestPingConn,
    TestPingRtt,
    TestPingMaxConn,
    TestPingMaxRtt,
    TestPingSdConn,
    TestPingSdRtt,
    TestHttpCode,
    TestPingTotalRtt,
    TestPingTotalConn,
    TestPingPacketLoss,
    TestHijackDetection,
    DebugSleep,
    Invalid,
};
std::string_view matrix_type_str(MatrixType t);
MatrixType matrix_type_from_wire(std::string_view raw);
const std::vector<MatrixType>& all_matrix_types();

// Backend implementation identified by the protocol.
enum class VendorType { Local, Clash, Invalid, Empty };
std::string_view vendor_type_str(VendorType t);
VendorType vendor_type_from_wire(std::string_view raw);

// Script definition for a backend test.
struct Script {
    std::string ID;
    std::string Type = "media";
    std::string Content;
    std::int64_t TimeoutMillis = 0;

    bool operator==(const Script&) const = default;
    static Script from_obj(const Value& value);
    Value to_wire_value() const;
};

// Fields left out for older backend API versions.
enum class VersionPatch { Unpatched, V1, V2 };

// Per-task overrides for backend request settings.
struct SlaveRuntimeOption {
    std::optional<std::string> pingURL;
    std::vector<std::string> speedFiles;
    std::optional<std::int64_t> speedThreads;
    std::optional<std::string> stunURL;
    std::optional<std::int64_t> duration;
    std::optional<bool> enableDNSInject;

    bool operator==(const SlaveRuntimeOption&) const = default;
};

// Picks an index in [0, n) for "DYNAMIC:ALL" speed files; defaults to random.
using IndexPicker = std::function<std::size_t(std::size_t)>;

// Configuration sent with a measurement request.
struct SlaveRequestConfigs {
    std::string STUNURL = "udp://stunserver2025.stunprotocol.org:3478";
    std::string DownloadURL = std::string(config::DEFAULT_SPEEDFILE);
    std::int64_t DownloadDuration = 8;
    std::int64_t DownloadThreading = 4;
    std::int64_t PingAverageOver = 5;
    std::string PingAddress = std::string(config::DEFAULT_PING_ADDRESS);
    std::int64_t TaskRetry = 3;
    std::vector<Value> DNSServers;
    std::int64_t TaskTimeout = 2500;
    std::vector<Script> Scripts;
    std::int64_t ApiVersion = 1;
    std::string UploadURL = std::string(config::DEFAULT_UPLOAD_SPEEDFILE);
    std::int64_t UploadDuration = 8;
    std::int64_t UploadThreading = 4;
    VersionPatch patch = VersionPatch::Unpatched;

    bool operator==(const SlaveRequestConfigs&) const = default;

    static SlaveRequestConfigs from_obj(const Value& value);
    static SlaveRequestConfigs from_option(const config::SlaveOption& option);
    void apply_mihomo_dns_inject(const SlaveRuntimeOption* runtime_cfg, const Value* dns_cfg, const Value* hosts_cfg);
    void merge_runtime(const SlaveRuntimeOption* runtime_cfg, const Value* dns_cfg, const Value* hosts_cfg,
                       const IndexPicker& pick = {});
    void patch_version();
    // Validates ranges (throws Error::config) and applies the version patch.
    void check();
    Value to_wire_value() const;
};

// Basic metadata for a backend request.
struct SlaveRequestBasics {
    std::string ID;
    std::string Slave;
    std::string SlaveName;
    std::string Invoker;
    std::string Version;

    bool operator==(const SlaveRequestBasics&) const = default;
    static SlaveRequestBasics example_default();
    static SlaveRequestBasics from_obj(const Value& value);
    Value to_wire_value() const;
};

// One test in the backend measurement matrix.
struct SlaveRequestMatrixEntry {
    MatrixType Type = MatrixType::Invalid;
    std::string Params;  // matches Script.ID

    bool operator==(const SlaveRequestMatrixEntry&) const = default;
    static SlaveRequestMatrixEntry from_obj(const Value& value);
    static SlaveRequestMatrixEntry ping() { return {MatrixType::TestPingRtt, ""}; }
    Value to_wire_value() const;
};

struct SlaveRequestOptions {
    std::string Filter;
    std::vector<SlaveRequestMatrixEntry> Matrices;

    bool operator==(const SlaveRequestOptions&) const = default;
    static SlaveRequestOptions from_obj(const Value& value);
    Value to_wire_value() const;
};

struct SlaveRequestNode {
    std::string Name;
    std::string Payload;

    bool operator==(const SlaveRequestNode&) const = default;
    static SlaveRequestNode from_obj(const Value& value);
    Value to_wire_value() const;
};

// Earliest API version supporting extra request fields.
inline constexpr std::int64_t EXTRA_MIN_API_VERSION = 4;

// Sorts nested object keys (byte order) for deterministic signing.
Value canonical_extra(const Value& extra);

// Complete measurement request for a backend.
struct SlaveRequest {
    SlaveRequestBasics Basics = SlaveRequestBasics::example_default();
    SlaveRequestOptions Options;
    SlaveRequestConfigs Configs;
    VendorType Vendor = VendorType::Clash;
    std::vector<SlaveRequestNode> Nodes;
    Value Extra = Value::object();
    std::string RandomSequence;
    std::string Challenge;

    bool operator==(const SlaveRequest&) const = default;

    void apply_extra(const Value* extra);
    static SlaveRequest from_obj(const Value& value);
    Value to_wire_value() const;
    // Leaves Extra out below EXTRA_MIN_API_VERSION.
    Value payload_wire_value() const;
    // Compact JSON of the payload with <, > and & escaped like Go.
    std::string to_json() const;
    SlaveRequest signed_with(std::string_view token, std::string_view build_token) const;

private:
    Value wire_value(bool include_extra) const;
};

struct ProxyInfo {
    std::optional<std::string> Name;
    std::optional<std::string> Address;
    std::optional<std::string> Type;

    bool operator==(const ProxyInfo&) const = default;
    static ProxyInfo from_obj(const Value& value);
    Value to_wire_value() const;
};

struct MatrixResponse {
    std::optional<MatrixType> Type;
    std::optional<std::string> Payload;

    bool operator==(const MatrixResponse&) const = default;
    static MatrixResponse from_obj(const Value& value);
    Value to_wire_value() const;
};

struct SlaveEntrySlot {
    std::string Grouping;
    miaospeed::ProxyInfo ProxyInfo;
    std::int64_t InvokeDuration = 0;
    std::vector<MatrixResponse> Matrices;

    bool operator==(const SlaveEntrySlot&) const = default;
    static SlaveEntrySlot from_obj(const Value& value);
    Value to_wire_value() const;
};

struct SlaveTask {
    SlaveRequest Request;
    std::vector<SlaveEntrySlot> Results;

    bool operator==(const SlaveTask&) const = default;
    static SlaveTask from_obj(const Value& value);
    Value to_wire_value() const;
};

struct SlaveProgress {
    std::int64_t Index = 0;
    SlaveEntrySlot Record;
    std::int64_t Queuing = 0;

    bool operator==(const SlaveProgress&) const = default;
    static SlaveProgress from_obj(const Value& value);
    Value to_wire_value() const;
};

struct SlaveResponse {
    std::string ID;
    std::string MiaoSpeedVersion;
    std::string Error;
    SlaveTask Result;
    SlaveProgress Progress;

    bool operator==(const SlaveResponse&) const = default;
    static SlaveResponse from_obj(const Value& value);
    Value to_wire_value() const;
};

// Backend configuration carried in a Miaospeed link.
struct MiaoSpeedSchemeData {
    std::string Token;
    std::string Binder;
    std::vector<Value> WhiteList;
    std::vector<Value> AllowIPs;
    std::int64_t SpeedLimit = 0;
    std::int64_t TaskLimit = 1000;
    std::int64_t PauseSecond = 0;
    std::int64_t ConnTaskTreading = 64;
    bool MiaoKoSignedTLS = true;
    bool NoSpeedFlag = false;
    bool EnableUploadSpeedFlag = false;
    bool EnableIPv6 = true;
    std::string MaxmindDB;
    std::string Path;

    bool operator==(const MiaoSpeedSchemeData&) const = default;
    static MiaoSpeedSchemeData from_obj(const Value& value);
    Value to_wire_value() const;
};

// Puts a mihomo:// DNS-config token in front of the DNS server list.
class MihomoDnsInjector {
public:
    static constexpr std::string_view SERVER_PREFIX = "mihomo://";
    static constexpr std::size_t TOKEN_MAX_LENGTH = 16 * 1024;

    MihomoDnsInjector(const Value* dns_config, const Value* hosts_config);
    std::vector<std::string> apply(const std::vector<Value>& servers, bool enabled) const;
    // Throws Error::config.
    std::string encode_token() const;
    static bool is_token(const Value& server);

private:
    std::optional<Value> dns_config_;
    std::optional<Value> hosts_config_;
};

// SlaveOption → runtime overrides → check(); throws Error::config.
SlaveRequestConfigs build_request_configs(const config::MiaoSpeedSlave& slave, const SlaveRuntimeOption* runtime,
                                          const Value* dns_cfg, const Value* hosts_cfg,
                                          const IndexPicker& pick = {});

}  // namespace koipy::miaospeed
