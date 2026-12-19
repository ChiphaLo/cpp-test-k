// Port of bot/src/command/impls/schemes.rs: miaospeed:// links sent by an
// admin add a temporary backend.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/command.hpp"
#include "koipy/config/model.hpp"

namespace koipy::bot {

inline constexpr std::string_view MIAOSPEED_SCHEME_NAME = "miaospeed://";

bool is_scheme_message(std::string_view text);
// Python text.split("://")[0] + "://".
std::string scheme_of(std::string_view text);
// The base64 JSON after one or two scheme prefixes; nullopt when it does not decode.
std::optional<Value> decode_scheme_payload(std::string_view text);
std::string tmp_slave_comment(const localization::LanguagePack& lang, std::size_t slave_num);
config::MiaoSpeedSlave gen_ms_server(const Value& data, std::string comment);
// Python repr() of a JSON value, as the registration preview shows it.
std::string scheme_repr(const Value& value);
// Routes a scheme link; a miaospeed:// link appends the backend to the live config.
std::vector<Action> parse_scheme(const MessageContext& ctx, AppState& state);

}  // namespace koipy::bot
