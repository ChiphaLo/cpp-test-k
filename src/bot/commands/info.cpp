// Port of bot/src/command/impls/info.rs.
//
// /about is rewritten for this C++ port: upstream's text describes the Rust
// build (grammers, Rust crates, "closed source") and embeds a Rust licence
// list, none of which is true here.
#include <filesystem>
#include <fstream>
#include <sstream>

#include "koipy/bot/command.hpp"
#include "koipy/bot/ops.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/localization/parser.hpp"
#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"
#include "koipy/version.hpp"

namespace koipy::bot {

namespace {

namespace fs = std::filesystem;

constexpr const char* UPSTREAM_REPO = "https://github.com/koipy-org/koipy";
constexpr const char* DOCS = "https://doc.koipy.dev";
constexpr const char* ABOUT_INTRO =
    "⚖️ 本页列出 koipy C++ 移植版用到的第三方库及其许可证 ⚖️";
constexpr const char* CPP_LICENSE_SUMMARY_MD =
    "- `TDLib` · BSL-1.0 — Telegram 官方客户端库（运行时加载）\n"
    "- `Boost.Beast` / `Boost.Asio` · BSL-1.0 — WebSocket 与网络\n"
    "- `OpenSSL` · Apache-2.0 — TLS 与加密\n"
    "- `nlohmann/json` · MIT — JSON\n"
    "- `libyaml` · MIT — YAML\n"
    "- `PCRE2` · BSD-3-Clause — 正则表达式\n"
    "- `libcurl` · curl — HTTP";
constexpr const char* CREDITS_MD =
    "- 上游 [koipy](https://github.com/koipy-org/koipy) 与 [fulltclash](https://github.com/airportr/fulltclash)\n"
    "- miaospeed 测速后端，订阅转换工具 [Sub-Store](https://github.com/sub-store-org/Sub-Store) / "
    "[subconverter](https://github.com/tindy2013/subconverter)\n"
    "- [阿里巴巴普惠体](https://www.alibabafonts.com/)（字体）、[Twemoji](https://github.com/twitter/twemoji)"
    "（emoji）、节点协议图标";

// std::env::consts::OS mapped like upstream's system_name().
const char* system_name() {
#if defined(_WIN32)
    return "Windows";
#elif defined(__APPLE__)
    return "Darwin";
#elif defined(__linux__)
    return "Linux";
#elif defined(__FreeBSD__)
    return "freebsd";
#else
    return "unknown";
#endif
}

// std::env::consts::ARCH.
const char* arch_name() {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64";
#elif defined(__i386__) || defined(_M_IX86)
    return "x86";
#elif defined(__arm__)
    return "arm";
#elif defined(__riscv) && __riscv_xlen == 64
    return "riscv64";
#else
    return "unknown";
#endif
}

std::pair<std::optional<std::uint64_t>, std::optional<std::uint64_t>> memory_info_mb() {
#if defined(__linux__)
    std::ifstream in("/proc/meminfo");
    if (!in) return {std::nullopt, std::nullopt};
    std::optional<std::uint64_t> total, available;
    std::string line;
    while (std::getline(in, line)) {
        auto first_number = [](std::string_view rest) -> std::optional<std::uint64_t> {
            auto words = split_whitespace(rest);
            if (words.empty()) return std::nullopt;
            return parse_u64(words.front());
        };
        if (line.rfind("MemTotal:", 0) == 0) total = first_number(std::string_view(line).substr(9));
        else if (line.rfind("MemAvailable:", 0) == 0) available = first_number(std::string_view(line).substr(13));
    }
    if (total) *total /= 1024;
    std::optional<std::uint64_t> used = total;
    if (total && available) {
        std::uint64_t avail_mb = *available / 1024;
        used = *total > avail_mb ? *total - avail_mb : 0;
    }
    return {used, total};
#else
    return {std::nullopt, std::nullopt};
#endif
}

std::string sysinfo(const AppState& state) {
    auto [used, total] = memory_info_mb();
    std::string mem = "N/A";
    if (used && total && *total > 0)
        mem = std::to_string(*used) + "MB/" + std::to_string(*total) + "MB (" + std::to_string(*used * 100 / *total) +
              "%)";
    return lang_text(state, "sysn") + ": `" + system_name() + "` \n" + lang_text(state, "sysv") + ": `" +
           arch_name() + "` \n" + lang_text(state, "syst") + ": `" +
           format_local_time(std::chrono::system_clock::now()) + "` \n" + lang_text(state, "release_version") + ": `koipy-cpp " +
           koipy::VERSION + "` \n" + lang_text(state, "mem") + ": `" + mem + "`\n";
}

std::string format_memory(std::optional<std::uint64_t> bytes) {
    if (!bytes) return "—";
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.1f MiB", static_cast<double>(*bytes) / 1048576.0);
    return buf;
}

std::string info_text(const AppState& state) {
    ProcessUsage usage = ProcessUsage::sample();
    std::string cpu = "—";
    if (usage.cpu_time) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.2f s", usage.cpu_time->count());
        cpu = buf;
    }
    std::string memory_key = lang_text_or(state, "panel_process_memory", "Process memory");
#if defined(__linux__)
    const char* peak_key = "panel_process_peak";
#else
    const char* peak_key = "panel_process_sampled_peak";
#endif
    std::string peak_label = lang_text_or(state, peak_key, "Peak process memory");
    std::string cpu_key = lang_text_or(state, "panel_process_cpu", "Process CPU time");
    std::string tests_key = lang_text_or(state, "panel_active_tests", "Active tests");
    std::string chat_key = lang_text_or(state, "panel_active_chat", "Chat");
    std::string guest_key = lang_text_or(state, "panel_active_guest", "Guest");
    std::string backend_key = lang_text_or(state, "panel_active_backends", "Active backend runs");
    return sysinfo(state) + "\n" + memory_key + ": `" + format_memory(usage.rss) + "`\n" + peak_label + ": `" +
           format_memory(usage.peak_rss) + "`\n" + cpu_key + ": `" + cpu + "`\n" + tests_key + ": `" +
           std::to_string(usage.chat + usage.guest) + "` (" + chat_key + ": `" + std::to_string(usage.chat) + "`, " +
           guest_key + ": `" + std::to_string(usage.guest) + "`)\n" + backend_key + ": `" +
           std::to_string(usage.backend) + "`\n\n" + botinfo(state);
}

std::string about_info_rows(const AppState& state) {
    return "| " + lang_text_or(state, "bot_version", "Bot版本") + " | `" + koipy::VERSION + "` |\n| " +
           lang_text_or(state, "commit", "提交哈希") + " | `" + build_commit() + "` |\n| " +
           lang_text_or(state, "build_time", "编译时间") + " | `" + build_time() + "` |\n| 运行平台 | `" +
           system_name() + " / " + arch_name() + "` |\n| Telegram 客户端 | `TDLib`（MTProto） |";
}

std::string about_markdown(const AppState& state) {
    return std::string("# ℹ️ koipy-cpp\n\nTelegram 节点测速机器人 [koipy](") + UPSTREAM_REPO +
           ") 的 C++ 移植。\n\n## 运行信息\n\n| 项目 | 值 |\n| :-- | :-- |\n" + about_info_rows(state) +
           "\n\n---\n\n## 许可说明\n\n" + ABOUT_INTRO + "\n\n主要依赖：\n\n" + CPP_LICENSE_SUMMARY_MD +
           "\n\n## 致谢\n\n" + CREDITS_MD +
           "\n\n<details><summary>English</summary>\n\nThis bot is a C++ port of koipy. The list above names the "
           "third-party C++ libraries it uses and their licences.\n\n</details>\n";
}

std::string about_fallback() {
    return std::string("ℹ️ 关于 koipy-cpp\n\nkoipy 的 C++ 移植。\n\n") + ABOUT_INTRO + "\n\n版本: " + koipy::VERSION +
           "\n提交: " + build_commit() + "\n构建时间: " + build_time() + "\n运行平台: " + system_name() + " / " +
           arch_name() + "\n\n项目文档: " + DOCS + "\n";
}

std::optional<fs::path> latest_log(const fs::path& dir) {
    std::error_code ec;
    std::optional<std::pair<fs::file_time_type, fs::path>> best;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        std::error_code e2;
        if (!entry.is_regular_file(e2)) continue;
        auto modified = entry.last_write_time(e2);
        if (e2) continue;
        // sort_by_key(Reverse(mtime)) is stable: the first entry wins a tie.
        if (!best || modified > best->first) best = std::make_pair(modified, entry.path());
    }
    if (!best) return std::nullopt;
    return best->second;
}

// str::lines(): splits on \n and strips one trailing \r.
std::vector<std::string> rust_lines(const std::string& content) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < content.size()) {
        std::size_t end = content.find('\n', start);
        std::string line = content.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return lines;
}

std::string last_lines(const fs::path& path, std::size_t n) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::stringstream ss;
    ss << in.rdbuf();
    std::string content = ss.str();
    if (!is_valid_utf8(content)) return {};  // read_to_string fails on invalid UTF-8
    std::vector<std::string> lines = rust_lines(content);
    std::size_t start = lines.size() > n ? lines.size() - n : 0;
    return join(std::vector<std::string>(lines.begin() + static_cast<std::ptrdiff_t>(start), lines.end()), "\n");
}

}  // namespace

std::string botinfo(const AppState& state) {
    return lang_text_or(state, "bot_version", "Bot版本") + ": `" + koipy::VERSION + "`\n" +
           lang_text(state, "commit") + ": `" + std::string(build_commit()).substr(0, 7) + "`\n" +
           lang_text(state, "build_time") + ": `" + build_time() + "`\n";
}

bool is_license_code(std::string_view text) {
    text = trim(text);
    if (text.empty()) return false;
    static const Regex pattern(R"(^[A-Za-z0-9+/=_-]+\.[A-Za-z0-9+/=_-]+$)");
    return pattern.full_match(text);
}

namespace handlers {

std::vector<Action> system(const MessageContext&, AppState& state) { return {plain(lang_text(state, "deprecated1"))}; }

std::vector<Action> about(const MessageContext&, AppState& state) {
    Keyboard buttons{{InlineButton{"文档", "", std::string(DOCS)},
                      InlineButton{"问题反馈", "", std::string(UPSTREAM_REPO) + "/issues"}}};
    return {rich(about_markdown(state), about_fallback(), std::move(buttons))};
}

std::vector<Action> panel(const MessageContext&, AppState& state) {
    std::string text = lang_text(state, "panel") + "\n\n" + info_text(state);
    InlineButton license_btn =
        InlineButton::localized(lang_text(state, "license_about"), build_from_api(api::LICENSE_ABOUT, {}));
    InlineButton cfg_btn =
        InlineButton::localized(lang_text(state, "panel_section1"), std::string(api::CFG_PAGE) + "1");
    return {keyboard(std::move(text), {{license_btn}, {cfg_btn}})};
}

std::vector<Action> license(const MessageContext& ctx, AppState& state) {
    std::vector<std::string> args = getargs(ctx.text, ' ');
    if (args.size() > 1) {
        std::string_view rest = trim_start(ctx.text);
        std::string_view code;
        if (rest.substr(0, args[0].size()) == args[0]) code = rest.substr(args[0].size());
        if (is_license_code(trim(code)))
            return {plain(lang_text(state, "license_parse_invalid") +
                          "\n\nError: license parsing is not integrated yet (SEC-02)")};
    }
    return {plain("⚠️ license 解析尚未接入（SEC-02），暂时无法展示许可证信息")};
}

std::vector<Action> log(const MessageContext& ctx, AppState& state) {
    auto data_dir = state.data_dir();
    if (!data_dir) return {};
    auto latest = latest_log(fs::path(*data_dir) / "logs");
    if (!latest) return {};
    std::vector<std::string> args = getargs(ctx.text, ' ');
    std::optional<std::uint64_t> n;
    if (args.size() > 1) n = parse_u64(args[1]);
    if (n && *n > 0) {
        action::SendDocument doc;
        doc.source.data = last_lines(*latest, static_cast<std::size_t>(*n));
        doc.source.name = "logs-" + std::to_string(*n) + ".txt";
        doc.caption = lang_text(state, "log_1") + std::to_string(*n) + lang_text(state, "log_2");
        doc.delete_after_secs = 10;
        return {doc};
    }
    action::SendDocument doc;
    doc.source.path = latest->string();
    return {doc};
}

std::vector<Action> demo(const MessageContext&, AppState& state) {
    InlineButton image_btn = InlineButton::localized(lang_text(state, "demo2"), std::string(api::DEMO_IMAGE));
    InlineButton color_btn{localization::loc_button(lang_text(state, "demo4"), {}).first, "",
                           std::string("https://color.on-fleek.app")};
    return {action::ReplyKeyboard{lang_text(state, "demo1"), Format::Plain, {{image_btn}, {color_btn}}}};
}

}  // namespace handlers
}  // namespace koipy::bot
