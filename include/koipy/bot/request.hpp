#pragma once

// Port of bot/src/miaospeed/request.rs and domain.rs: turns a TaskRequest into
// the signed-ready Miaospeed request for one backend.

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/task_types.hpp"
#include "koipy/miaospeed/types.hpp"

namespace koipy::bot {

inline constexpr std::string_view DEFAULT_BUILD_TOKEN = "MIAOKO4|580JxAo049R|GEnERAl|1X571R930|T0kEN";

enum class BackendErrorKind { Configuration, Connection, Stalled, Protocol, Remote, Cancelled };

struct BackendError : std::runtime_error {
    BackendErrorKind kind;
    BackendError(BackendErrorKind k, const std::string& message)
        : std::runtime_error(k == BackendErrorKind::Cancelled ? "cancelled" : message), kind(k) {}
};

struct BackendRunMetadata {
    std::size_t index = 0;
    std::size_t total = 1;
    bool operator==(const BackendRunMetadata&) const = default;
};

struct BackendRunSpec {
    config::MiaoSpeedSlave slave;
    miaospeed::SlaveRequest request;
    std::vector<Value> nodes;
    BackendRunMetadata metadata;
};

struct BackendExecution {
    config::MiaoSpeedSlave slave;
    TaskResult result;
    Value request_config;
};

/// The task id, or "<chat>:<message>" when the task has none.
std::string backend_connection_key(std::string_view task_id, std::int64_t bot_msg_chat_id, std::int64_t bot_msg_id);

std::vector<miaospeed::SlaveRequestMatrixEntry> build_request_matrix(const std::vector<types::ItemType>* items);
SlaveRuntimeOption resolve_runtime_options(const SlaveRuntimeOption& runtime, const config::RuntimeCfg* defaults);
config::MiaoSpeedSlave normalize_slave(const config::MiaoSpeedSlave& slave);
std::string resolve_invoker(const config::MiaoSpeedSlave& slave, std::string_view default_invoker);
/// Python repr of a JSON value (used for node payloads).
std::string python_repr(const Value& value);
std::string node_to_payload(const Value& node);

struct BuiltRequest {
    BackendRunSpec spec;
    miaospeed::SlaveRequestConfigs config;
};

struct MiaoSpeedRequestFactory {
    /// Throws koipy::Error (configuration) when the merged configs fail check().
    BuiltRequest build(const TaskRequest& task_request, const config::MiaoSpeedSlave& slave, std::size_t backend_index,
                       std::size_t backend_total, std::string_view app_version,
                       std::string_view default_invoker) const;
};

}  // namespace koipy::bot
