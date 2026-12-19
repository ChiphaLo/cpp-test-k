// Port of bot/src/error.rs.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>

namespace koipy::bot {

enum class TelegramWaitKind { Flood, SlowMode };

// koipy-bot's error type; what() is the Rust Display text. Core errors stay koipy::Error.
class BotError : public std::runtime_error {
public:
    enum class Kind { SignIn, Invoke, TelegramWait, UpdateStream, Init };

    BotError(Kind kind, std::string display, std::string detail)
        : std::runtime_error(std::move(display)), kind_(kind), detail_(std::move(detail)) {}

    Kind kind() const { return kind_; }
    const std::string& detail() const { return detail_; }
    TelegramWaitKind wait_kind() const { return wait_kind_; }
    std::uint32_t wait_seconds() const { return wait_seconds_; }

    static BotError sign_in(const std::string& m) { return {Kind::SignIn, "Telegram 登录失败: " + m, m}; }
    static BotError invoke(const std::string& m) { return {Kind::Invoke, "Telegram API 调用失败: " + m, m}; }
    static BotError update_stream(const std::string& m) { return {Kind::UpdateStream, "更新流异常: " + m, m}; }
    static BotError init(const std::string& m) { return {Kind::Init, "初始化失败: " + m, m}; }
    static BotError telegram_wait(TelegramWaitKind kind, std::uint32_t seconds) {
        BotError e(Kind::TelegramWait,
                   std::string("Telegram requested a ") + (kind == TelegramWaitKind::Flood ? "Flood" : "SlowMode") +
                       " wait of " + std::to_string(seconds) + " seconds",
                   "");
        e.wait_kind_ = kind;
        e.wait_seconds_ = seconds;
        return e;
    }

private:
    Kind kind_;
    std::string detail_;
    TelegramWaitKind wait_kind_ = TelegramWaitKind::Flood;
    std::uint32_t wait_seconds_ = 0;
};

}  // namespace koipy::bot
