// Port of bot/src/command/impls/schemes.rs.
#include "koipy/bot/schemes.hpp"

#include <cstdio>
#include <random>

#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/log.hpp"
#include "koipy/miaospeed/types.hpp"
#include "koipy/serde.hpp"
#include "koipy/subconvert/util.hpp"

namespace koipy::bot {

namespace {

constexpr std::string_view REGISTERED_SCHEME_NAMES[] = {MIAOSPEED_SCHEME_NAME};

std::string py_bool(bool value) { return value ? "True" : "False"; }

std::string uuid4_hex() {
    static thread_local std::mt19937_64 rng(std::random_device{}());
    unsigned char bytes[16];
    for (int i = 0; i < 16; i += 8) {
        const auto r = rng();
        for (int j = 0; j < 8; ++j) bytes[i + j] = static_cast<unsigned char>(r >> (8 * j));
    }
    bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3f) | 0x80);
    std::string out;
    char buf[3];
    for (unsigned char b : bytes) {
        std::snprintf(buf, sizeof buf, "%02x", b);
        out += buf;
    }
    return out;
}

std::string replace_all(std::string text, std::string_view from, std::string_view to) {
    for (std::size_t pos = 0; (pos = text.find(from, pos)) != std::string::npos; pos += to.size())
        text.replace(pos, from.size(), to);
    return text;
}

// Adds a temporary backend until the user saves the configuration.
void append_temp_slave(AppState& state, const config::MiaoSpeedSlave& slave) {
    config::KoiConfig next = *state.config();
    Value entry = serde::ser(slave);
    if (next.slaveConfig.slaves) {
        next.slaveConfig.slaves->push_back(std::move(entry));
    } else {
        next.slaveConfig.slaves = std::vector<Value>{std::move(entry)};
    }
    state.replace_config(std::move(next));
}

}  // namespace

bool is_scheme_message(std::string_view text) {
    for (auto name : REGISTERED_SCHEME_NAMES)
        if (text.starts_with(name)) return true;
    return false;
}

std::string scheme_of(std::string_view text) {
    const auto pos = text.find("://");
    return std::string(text.substr(0, pos)) + "://";
}

std::optional<Value> decode_scheme_payload(std::string_view text) {
    if (text.starts_with(MIAOSPEED_SCHEME_NAME)) text.remove_prefix(MIAOSPEED_SCHEME_NAME.size());
    if (text.starts_with(MIAOSPEED_SCHEME_NAME)) text.remove_prefix(MIAOSPEED_SCHEME_NAME.size());
    const auto bytes = subconvert::b64decode_bytes(text);
    if (!bytes) return std::nullopt;
    try {
        return Value::parse(*bytes);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::string tmp_slave_comment(const localization::LanguagePack& lang, std::size_t slave_num) {
    return lang.text("tmp_slave", {std::to_string(slave_num + 1)});
}

config::MiaoSpeedSlave gen_ms_server(const Value& data, std::string comment) {
    const auto scheme = miaospeed::MiaoSpeedSchemeData::from_obj(data);
    config::MiaoSpeedSlave slave;
    slave.id = uuid4_hex();
    slave.comment = std::move(comment);
    slave.token = scheme.Token;
    slave.address = scheme.Binder;
    if (scheme.MiaoKoSignedTLS) {
        slave.tls = true;
        slave.skipCertVerify = true;
    }
    if (!scheme.Path.empty()) slave.path = scheme.Path;
    return slave;
}

std::string scheme_repr(const Value& value) {
    if (value.is_null()) return "None";
    if (value.is_boolean()) return py_bool(value.get<bool>());
    if (value.is_number()) return value.dump();
    if (value.is_string())
        return "'" + replace_all(replace_all(value.get<std::string>(), "\\", "\\\\"), "'", "\\'") + "'";
    std::string out;
    if (value.is_array()) {
        for (const auto& item : value) out += (out.empty() ? "" : ", ") + scheme_repr(item);
        return "[" + out + "]";
    }
    for (auto it = value.begin(); it != value.end(); ++it)
        out += (out.empty() ? "" : ", ") + ("'" + it.key() + "': ") + scheme_repr(it.value());
    return "{" + out + "}";
}

std::vector<Action> parse_scheme(const MessageContext& ctx, AppState& state) {
    const std::string scheme = scheme_of(ctx.text);
    bool known = false;
    for (auto name : REGISTERED_SCHEME_NAMES) known = known || scheme == name;
    if (!known) return {plain(lang_text(state, "scheme_not_found"))};
    if (scheme != MIAOSPEED_SCHEME_NAME) return {};

    const auto data = decode_scheme_payload(ctx.text);
    if (!data) {
        log::warn("miaospeed:// 负载解析失败");
        return {plain(lang_text(state, "error"))};
    }
    const std::string debug = "Received data: \n\n `" + scheme_repr(*data) + "`";
    const auto config = state.config();
    const std::size_t slave_num = config->slaveConfig.slaves ? config->slaveConfig.slaves->size() : 0;
    const auto lang = state.language();
    const auto slave = gen_ms_server(*data, tmp_slave_comment(*lang, slave_num));
    append_temp_slave(state, slave);

    const std::string detail = lang->text(
        "tmp_slave2", {slave.id.value_or(""), slave.comment, slave.address.value_or(""), slave.token.value_or(""),
                       py_bool(slave.tls), slave.path.value_or("None"), py_bool(slave.skipCertVerify)});
    Keyboard buttons{{InlineButton::localized(lang_text(state, "tmp_slave3"), std::string(api::CFG_RELOAD_PAGE))}};
    return {plain(debug), keyboard(detail, std::move(buttons))};
}

}  // namespace koipy::bot
