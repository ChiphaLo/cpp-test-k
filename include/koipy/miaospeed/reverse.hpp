// Port of utils/src/miaospeed/reverse.rs: reverse-connection handshake frames.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "koipy/value.hpp"

namespace koipy::miaospeed {

inline constexpr std::int64_t DEFAULT_REVERSE_HEARTBEAT_SECS = 30;

namespace reverse_values {
inline constexpr std::string_view TYPE_HELLO = "hello";
inline constexpr std::string_view TYPE_ACK = "ack";
inline constexpr std::string_view TYPE_ERROR = "error";
inline constexpr std::string_view TYPE_SCALE = "scale";
inline constexpr std::string_view ROLE_SESSION = "session";
inline constexpr std::string_view ROLE_CONTROL = "control";
inline constexpr std::string_view PROTOCOL_V1 = "msr-v1";
}  // namespace reverse_values

/// ReverseDecodeError: `silent` failures close without a reply, rejected ones answer with an error frame.
struct ReverseDecodeError {
    bool silent = false;
    std::string message;
    bool operator==(const ReverseDecodeError&) const = default;
};

/// Python-style repr of a JSON value, as upstream writes it in error texts.
std::string py_repr(const Value& value);

struct ReverseHello {
    std::string Type{reverse_values::TYPE_HELLO};
    std::string Protocol{reverse_values::PROTOCOL_V1};
    std::string Version;
    std::string Nonce;
    Value Timestamp = nullptr;
    std::string Sign;
    std::string Role;

    static ReverseHello from_obj(const Value& raw);
    bool is_control() const { return Role == reverse_values::ROLE_CONTROL; }
    /// Seconds between now and Timestamp (number, or an all-digit string).
    std::optional<double> timestamp_drift(double now_secs) const;
    std::optional<double> timestamp_drift() const;
    Value to_wire_value() const;
    std::string to_json() const;
    bool operator==(const ReverseHello&) const = default;
};

struct ReverseAck {
    std::string Type{reverse_values::TYPE_ACK};
    std::string Protocol{reverse_values::PROTOCOL_V1};
    std::string Sign;
    std::string Version;
    std::string Name;
    std::int64_t Timestamp = 0;
    std::string SessionID;
    std::int64_t Heartbeat = DEFAULT_REVERSE_HEARTBEAT_SECS;
    std::int64_t MaxTasks = 0;
    std::int64_t Pool = 0;
    bool Control = true;

    static ReverseAck from_obj(const Value& raw);
    Value to_wire_value() const;
    std::string to_json() const;
    bool operator==(const ReverseAck&) const = default;
};

struct ReverseError {
    std::string Type{reverse_values::TYPE_ERROR};
    std::string Error;

    static ReverseError from_obj(const Value& raw);
    Value to_wire_value() const;
    std::string to_json() const;
    bool operator==(const ReverseError&) const = default;
};

struct ReverseScale {
    std::string Type{reverse_values::TYPE_SCALE};
    std::int64_t Pool = 1;
    std::int64_t Seq = 0;

    static ReverseScale from_obj(const Value& raw);
    Value to_wire_value() const;
    std::string to_json() const;
    bool operator==(const ReverseScale&) const = default;
};

struct ReverseScaleAck {
    std::string Type{reverse_values::TYPE_SCALE};
    std::int64_t Seq = 0;
    std::int64_t Pool = 1;
    std::string Error;

    static ReverseScaleAck from_obj(const Value& raw);
    Value to_wire_value() const;
    std::string to_json() const;
    bool operator==(const ReverseScaleAck&) const = default;
};

using ReverseFrame = std::variant<ReverseHello, ReverseAck, ReverseError, ReverseScale>;

/// Either the frame or the decode error.
std::variant<ReverseFrame, ReverseDecodeError> decode_reverse_frame(const Value& raw);
std::variant<ReverseScaleAck, ReverseDecodeError> decode_reverse_reply(const Value& raw);
Value reverse_frame_wire_value(const ReverseFrame& frame);

struct ReverseSigner {
    std::string token;
    std::string buildtoken;

    std::string hello(std::string_view nonce, std::string_view timestamp) const;
    std::string ack(std::string_view hello_sign) const;
};

}  // namespace koipy::miaospeed
