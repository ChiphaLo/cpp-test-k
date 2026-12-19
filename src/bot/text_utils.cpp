// Port of bot/src/text_utils.rs.
#include "koipy/bot/text_utils.hpp"

#include <algorithm>
#include <random>

#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {
namespace {

bool is_ascii_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_ascii_digit(char c) { return c >= '0' && c <= '9'; }

std::optional<std::pair<std::string, std::string_view>> split_scheme(std::string_view url) {
    std::size_t colon = url.find(':');
    if (colon == std::string_view::npos || colon == 0) return std::nullopt;
    std::string_view head = url.substr(0, colon);
    if (!is_ascii_alpha(head.front())) return std::nullopt;
    for (char c : head) {
        if (!(is_ascii_alpha(c) || is_ascii_digit(c) || c == '+' || c == '-' || c == '.')) return std::nullopt;
    }
    return std::make_pair(ascii_lower(head), url.substr(colon + 1));
}

std::pair<std::string_view, std::string_view> split_pair(std::string_view value) {
    std::size_t first = value.find(':');
    if (first == std::string_view::npos) throw ParseProxyError();
    if (value.find(':', first + 1) != std::string_view::npos) throw ParseProxyError();
    return {value.substr(0, first), value.substr(first + 1)};
}

std::vector<std::string> getarg(const std::optional<std::string>& string) {
    std::vector<std::string> out;
    if (!string) return out;
    for (std::string& part : split(trim(*string), " ")) {
        if (!part.empty()) out.push_back(std::move(part));
    }
    return out;
}

std::optional<std::uint32_t> match_page(std::string_view text) {
    std::size_t slash = text.find('/');
    if (slash == std::string_view::npos) return std::nullopt;
    std::string_view head = text.substr(0, slash), tail = text.substr(slash + 1);
    if (head.empty() || tail.empty()) return std::nullopt;
    auto digits = [](std::string_view s) { return std::all_of(s.begin(), s.end(), is_ascii_digit); };
    if (!digits(head) || !digits(tail)) return std::nullopt;
    auto value = parse_u64(head);
    if (!value || *value > UINT32_MAX) return std::nullopt;
    return static_cast<std::uint32_t>(*value);
}

}  // namespace

std::optional<ProxyConfig> parse_proxy(std::optional<std::string_view> url) {
    if (!url) return std::nullopt;
    auto split = split_scheme(*url);
    if (!split) {
        log::warn("缺少协议头，预期形如 socks5://user:pass@host:1080 url=" + std::string(*url));
        return std::nullopt;
    }
    auto& [scheme, rest] = *split;
    if (scheme != "socks5" && scheme != "http" && scheme != "socks4") {
        log::warn("不支持的代理类型 url=" + std::string(*url));
        return std::nullopt;
    }
    std::string_view netloc;
    if (rest.substr(0, 2) == "//") {
        std::string_view after = rest.substr(2);
        netloc = after.substr(0, std::min(after.size(), after.find_first_of("/?#")));
    }
    std::string_view username, password, hostport = netloc;
    if (std::size_t at = netloc.find('@'); at != std::string_view::npos) {
        auto [user, pass] = split_pair(netloc.substr(0, at));
        username = user;
        password = pass;
        hostport = netloc.substr(at + 1);
    }
    auto [host, port_str] = split_pair(hostport);
    auto port = parse_i64(trim(port_str));
    if (!port) throw ParseProxyError();

    ProxyConfig config{scheme, std::string(host), *port, std::nullopt, std::nullopt};
    if (!username.empty()) config.username = std::string(username);
    if (!password.empty()) config.password = std::string(password);
    return config;
}

std::string guess_text(const GuessTextInput& input) {
    std::vector<std::string> tgargs = getarg(input.text);
    if (tgargs.size() > 1) return tgargs[1];
    if (input.quote_text && !input.quote_text->empty()) return *input.quote_text;
    if (input.reply) {
        const GuessTextReply& reply = *input.reply;
        if (reply.empty) return {};
        bool has_text = reply.text && !reply.text->empty();
        if (has_text && !reply.same_id) return *reply.text;
        return {};
    }
    return {};
}

std::int64_t get_telegram_id_from_message(std::optional<std::int64_t> from_user_id,
                                          std::optional<std::int64_t> sender_chat_id) {
    if (from_user_id) return *from_user_id;
    if (sender_chat_id) return *sender_chat_id;
    return -1;
}

std::uint32_t get_current_page_with_keyboard(const std::vector<std::vector<InlineButton>>* keyboard) {
    if (!keyboard) return 1;
    for (const auto& row : *keyboard) {
        for (const InlineButton& button : row) {
            if (button.text.empty() || button.text.find('/') == std::string::npos) continue;
            if (auto page = match_page(button.text)) return *page;
        }
    }
    return 1;
}

std::string generate_random_string(std::size_t length) {
    static constexpr std::string_view CHARS = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    thread_local std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<std::size_t> dist(0, CHARS.size() - 1);
    std::string out;
    out.reserve(length);
    for (std::size_t i = 0; i < length; ++i) out.push_back(CHARS[dist(rng)]);
    return out;
}

}  // namespace koipy::bot
