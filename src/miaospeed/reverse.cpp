#include "koipy/miaospeed/reverse.hpp"

#include <chrono>

#include "koipy/json_writer.hpp"
#include "koipy/miaospeed/signature.hpp"
#include "koipy/strutil.hpp"

namespace koipy::miaospeed {

namespace {

// serde_json's Number Display.
std::string number_text(const Value& n) {
    if (n.is_number_unsigned()) return std::to_string(n.get<std::uint64_t>());
    if (n.is_number_integer()) return std::to_string(n.get<std::int64_t>());
    return zmij_format(n.get<double>());
}

std::string container_repr(const Value& value) {
    std::string out;
    if (value.is_array()) {
        out = "[";
        bool first = true;
        for (const auto& item : value) {
            if (!first) out += ", ";
            first = false;
            out += py_repr(item);
        }
        return out + "]";
    }
    out = "{";
    bool first = true;
    for (const auto& [k, v] : value.items()) {
        if (!first) out += ", ";
        first = false;
        out += "'" + k + "': " + py_repr(v);
    }
    return out + "}";
}

std::string as_text(const Value& value) {
    if (value.is_null()) return "";
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    if (value.is_number()) return number_text(value);
    return container_repr(value);
}

const Value& field(const Value& obj, const char* key) {
    static const Value null_value = nullptr;
    auto it = obj.find(key);
    return it == obj.end() ? null_value : *it;
}

// serde_json Value::as_i64.
std::optional<std::int64_t> as_i64(const Value& v) {
    if (v.is_number_unsigned()) {
        const auto u = v.get<std::uint64_t>();
        if (u > static_cast<std::uint64_t>(INT64_MAX)) return std::nullopt;
        return static_cast<std::int64_t>(u);
    }
    if (v.is_number_integer()) return v.get<std::int64_t>();
    return std::nullopt;
}

void take_str(const Value& obj, const char* key, std::string& out) {
    const auto& v = field(obj, key);
    if (v.is_string()) out = v.get<std::string>();
}

void take_i64(const Value& obj, const char* key, std::int64_t& out) {
    if (auto v = as_i64(field(obj, key))) out = *v;
}

std::string compact(const Value& v) { return to_json_string(v, false); }

}  // namespace

std::string py_repr(const Value& value) {
    if (value.is_null()) return "None";
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    if (value.is_number()) return number_text(value);
    if (value.is_string())
        return "'" + replace_all(replace_all(value.get<std::string>(), "\\", "\\\\"), "'", "\\'") + "'";
    return container_repr(value);
}

ReverseHello ReverseHello::from_obj(const Value& raw) {
    ReverseHello h;
    if (!raw.is_object()) return h;
    h.Type = as_text(field(raw, "Type"));
    h.Protocol = as_text(field(raw, "Protocol"));
    h.Version = as_text(field(raw, "Version"));
    h.Nonce = as_text(field(raw, "Nonce"));
    h.Sign = as_text(field(raw, "Sign"));
    h.Role = as_text(field(raw, "Role"));
    h.Timestamp = field(raw, "Timestamp");
    return h;
}

std::optional<double> ReverseHello::timestamp_drift(double now_secs) const {
    double value = 0;
    if (Timestamp.is_number_unsigned()) {
        value = static_cast<double>(Timestamp.get<std::uint64_t>());
    } else if (Timestamp.is_number_integer()) {
        value = static_cast<double>(Timestamp.get<std::int64_t>());
    } else if (Timestamp.is_number_float()) {
        value = Timestamp.get<double>();
    } else if (Timestamp.is_string()) {
        const std::string_view trimmed = trim(Timestamp.get_ref<const std::string&>());
        std::string_view digits = trimmed;
        if (digits.starts_with('-')) digits.remove_prefix(1);
        if (digits.empty()) return std::nullopt;
        for (char c : digits)
            if (c < '0' || c > '9') return std::nullopt;
        auto parsed = rust_parse_f64(trimmed);
        if (!parsed) return std::nullopt;
        value = *parsed;
    } else {
        return std::nullopt;
    }
    return now_secs - value;
}

std::optional<double> ReverseHello::timestamp_drift() const {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    return timestamp_drift(static_cast<double>(ms) / 1000.0);
}

Value ReverseHello::to_wire_value() const {
    Value v = Value::object();
    v["Type"] = Type;
    v["Protocol"] = Protocol;
    v["Version"] = Version;
    v["Nonce"] = Nonce;
    v["Timestamp"] = Timestamp;
    v["Sign"] = Sign;
    v["Role"] = Role;
    return v;
}
std::string ReverseHello::to_json() const { return compact(to_wire_value()); }

ReverseAck ReverseAck::from_obj(const Value& raw) {
    ReverseAck a;
    if (!raw.is_object()) return a;
    take_str(raw, "Type", a.Type);
    take_str(raw, "Protocol", a.Protocol);
    take_str(raw, "Sign", a.Sign);
    take_str(raw, "Version", a.Version);
    take_str(raw, "Name", a.Name);
    take_i64(raw, "Timestamp", a.Timestamp);
    take_str(raw, "SessionID", a.SessionID);
    take_i64(raw, "Heartbeat", a.Heartbeat);
    take_i64(raw, "MaxTasks", a.MaxTasks);
    take_i64(raw, "Pool", a.Pool);
    if (const auto& c = field(raw, "Control"); c.is_boolean()) a.Control = c.get<bool>();
    return a;
}

Value ReverseAck::to_wire_value() const {
    Value v = Value::object();
    v["Type"] = Type;
    v["Protocol"] = Protocol;
    v["Sign"] = Sign;
    v["Version"] = Version;
    v["Name"] = Name;
    v["Timestamp"] = Timestamp;
    v["SessionID"] = SessionID;
    v["Heartbeat"] = Heartbeat;
    v["MaxTasks"] = MaxTasks;
    v["Pool"] = Pool;
    v["Control"] = Control;
    return v;
}
std::string ReverseAck::to_json() const { return compact(to_wire_value()); }

ReverseError ReverseError::from_obj(const Value& raw) {
    ReverseError e;
    if (!raw.is_object()) return e;
    take_str(raw, "Type", e.Type);
    take_str(raw, "Error", e.Error);
    return e;
}
Value ReverseError::to_wire_value() const {
    Value v = Value::object();
    v["Type"] = Type;
    v["Error"] = Error;
    return v;
}
std::string ReverseError::to_json() const { return compact(to_wire_value()); }

ReverseScale ReverseScale::from_obj(const Value& raw) {
    ReverseScale s;
    if (!raw.is_object()) return s;
    take_str(raw, "Type", s.Type);
    take_i64(raw, "Pool", s.Pool);
    take_i64(raw, "Seq", s.Seq);
    return s;
}
Value ReverseScale::to_wire_value() const {
    Value v = Value::object();
    v["Type"] = Type;
    v["Pool"] = Pool;
    v["Seq"] = Seq;
    return v;
}
std::string ReverseScale::to_json() const { return compact(to_wire_value()); }

ReverseScaleAck ReverseScaleAck::from_obj(const Value& raw) {
    ReverseScaleAck s;
    if (!raw.is_object()) return s;
    take_str(raw, "Type", s.Type);
    take_i64(raw, "Seq", s.Seq);
    take_i64(raw, "Pool", s.Pool);
    take_str(raw, "Error", s.Error);
    return s;
}
Value ReverseScaleAck::to_wire_value() const {
    Value v = Value::object();
    v["Type"] = Type;
    v["Seq"] = Seq;
    v["Pool"] = Pool;
    v["Error"] = Error;
    return v;
}
std::string ReverseScaleAck::to_json() const { return compact(to_wire_value()); }

std::variant<ReverseFrame, ReverseDecodeError> decode_reverse_frame(const Value& raw) {
    if (!raw.is_object() || raw.empty()) return ReverseDecodeError{true, "no reverse handshake frame"};
    const Value& type = field(raw, "Type");
    if (type.is_string()) {
        const auto& t = type.get_ref<const std::string&>();
        if (t == reverse_values::TYPE_HELLO) return ReverseFrame(ReverseHello::from_obj(raw));
        if (t == reverse_values::TYPE_ACK) return ReverseFrame(ReverseAck::from_obj(raw));
        if (t == reverse_values::TYPE_ERROR) return ReverseFrame(ReverseError::from_obj(raw));
        if (t == reverse_values::TYPE_SCALE) return ReverseFrame(ReverseScale::from_obj(raw));
    }
    return ReverseDecodeError{false, "invalid reverse handshake, unexpected Type " + py_repr(type)};
}

std::variant<ReverseScaleAck, ReverseDecodeError> decode_reverse_reply(const Value& raw) {
    if (!raw.is_object() || raw.empty()) return ReverseDecodeError{true, "no reverse control reply"};
    const Value& type = field(raw, "Type");
    if (type.is_string() && type.get_ref<const std::string&>() == reverse_values::TYPE_SCALE)
        return ReverseScaleAck::from_obj(raw);
    return ReverseDecodeError{false, "unexpected reverse control reply Type " + py_repr(type)};
}

Value reverse_frame_wire_value(const ReverseFrame& frame) {
    return std::visit([](const auto& f) { return f.to_wire_value(); }, frame);
}

std::string ReverseSigner::hello(std::string_view nonce, std::string_view timestamp) const {
    return hash_ms(buildtoken, token, "reverse-hello|" + std::string(nonce) + "|" + std::string(timestamp));
}

std::string ReverseSigner::ack(std::string_view hello_sign) const { return hash_ms(buildtoken, token, hello_sign); }

}  // namespace koipy::miaospeed
