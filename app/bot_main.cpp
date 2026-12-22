// `koipy run`: port of app/src/main.rs (config discovery, --check-config,
// --probe and the Telegram update loop on TDLib).

#include "bot_main.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

#include "koipy/bot/client.hpp"
#include "koipy/bot/command.hpp"
#include "koipy/bot/connections.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/queue.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/bot/webapi_server.hpp"
#include "koipy/config/loader.hpp"
#include "koipy/export/emoji.hpp"
#include "koipy/log.hpp"
#include "koipy/miaospeed/reverse_pool.hpp"
#include "koipy/telegram/runner.hpp"
#include "koipy/telegram/tdlib.hpp"
#include "koipy/version.hpp"

namespace fs = std::filesystem;

namespace {

std::atomic<bool> g_stop{false};

extern "C" void on_signal(int) { g_stop = true; }

struct RunOptions {
    std::optional<std::string> config, data_dir, resources_dir, tdjson;
    bool check_config = false;
    bool probe = false;
};

std::optional<std::string> env(const char* name) {
    if (const char* v = std::getenv(name); v && *v) return std::string(v);
    return std::nullopt;
}

void apply_log_level(const std::string& level) {
    const auto no = koipy::config::log_level_no(level);
    if (!no) return;
    if (*no > 1000) {
        koipy::log::set_level(koipy::log::Level::Disabled);
    } else {
        koipy::log::set_level(static_cast<koipy::log::Level>(static_cast<int>(*no)));
    }
}

void ensure_runtime_dirs(const fs::path& data_dir) {
    for (const char* name : {"logs", "results"}) {
        const fs::path dir = data_dir / name;
        if (!fs::exists(dir)) {
            fs::create_directories(dir);
            koipy::log::info("已创建运行目录 " + dir.string());
        }
    }
}

void print_summary(const koipy::config::LoadedConfig& loaded, const fs::path& resources_dir,
                   const koipy::bot::Registry& registry) {
    const auto& config = loaded.config;
    std::cout << "配置来源   : " << loaded.source.display() << '\n';
    std::cout << "资源目录   : " << resources_dir.string() << '\n';
    std::cout << "日志等级   : " << config.log_level << '\n';
    std::cout << "语言包     : " << config.translation.lang << '\n';
    std::cout << "后端数量   : " << (config.slaveConfig.slaves ? config.slaveConfig.slaves->size() : 0) << '\n';
    std::cout << "Web API    : " << (config.webapi.enable ? "启用 @ " + config.webapi.address : std::string("未启用"))
              << '\n';
    try {
        const auto creds = koipy::config::BotCredentials::from_config(config.bot);
        std::cout << "api_id     : " << creds.api_id << '\n';
        std::cout << "bot_token  : " << creds.redacted_token() << '\n';
        std::cout << "Telegram   : 凭据完整，可以启动\n";
    } catch (const std::exception& e) {
        std::cout << "Telegram   : 不可启动 —— " << e.what() << '\n';
    }
    std::string names;
    for (const auto& n : registry.names()) names += (names.empty() ? "" : ", ") + n;
    std::cout << "已注册指令 : " << names << '\n';
}

}  // namespace

int cmd_run(const std::vector<std::string>& args) {
    RunOptions opt;
    opt.config = env("KOIPY_CONFIG");
    opt.data_dir = env("KOIPY_DATA_DIR");
    opt.resources_dir = env("KOIPY_RESOURCES_DIR");
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= args.size()) throw std::runtime_error(a + " 需要一个参数");
            return args[++i];
        };
        if (a == "-c" || a == "--config") opt.config = value();
        else if (a == "--data-dir") opt.data_dir = value();
        else if (a == "--resources-dir") opt.resources_dir = value();
        else if (a == "--tdjson") opt.tdjson = value();
        else if (a == "--check-config") opt.check_config = true;
        else if (a == "--probe") opt.probe = true;
        else throw std::runtime_error("未知参数 " + a);
    }

    const fs::path data_dir = opt.data_dir ? fs::path(*opt.data_dir) : fs::current_path();
    const fs::path resources_dir = opt.resources_dir ? fs::path(*opt.resources_dir) : data_dir / "resources";
    ensure_runtime_dirs(data_dir);

    std::vector<std::string> config_dirs{data_dir.string()};
    if (const char* fallback = std::getenv("KOIPY_CONFIG_FALLBACK_DIR"); fallback && *fallback)
        config_dirs.emplace_back(fallback);
    const auto loaded = opt.config ? koipy::config::load_file(*opt.config) : koipy::config::load_from_dirs(config_dirs);
    apply_log_level(loaded.config.log_level);
    koipy::log::info(std::string("koipy 启动中 version=") + koipy::VERSION + " dir=" + data_dir.string());
    koipy::log::info("配置已加载 source=" + loaded.source.display());

    koipy::bot::AppState state(loaded.config, koipy::bot::load_language(loaded.config, data_dir.string()));
    if (loaded.path) state.set_config_path(*loaded.path);
    state.set_data_dir(data_dir.string());
    state.set_resources_dir(resources_dir.string());
    auto registry = koipy::bot::Registry::with_all();

    if (opt.check_config) {
        print_summary(loaded, resources_dir, registry);
        return 0;
    }

    const auto creds = koipy::config::BotCredentials::from_config(loaded.config.bot);
    koipy::telegram::TdOptions td;
    td.credentials = creds;
    td.database_dir = (data_dir / ".tdlib").string();
    td.proxy = loaded.config.bot.proxy;
    td.ipv6 = loaded.config.bot.ipv6;
    td.application_version = koipy::VERSION;
    koipy::log::info("正在连接 Telegram api_id=" + std::to_string(creds.api_id) + " token=" + creds.redacted_token());
    koipy::telegram::TdClient client(koipy::telegram::TdJsonApi::load(opt.tdjson.value_or("")), td);
    client.authorize();

    if (opt.probe) {
        const auto me = client.me();
        std::cout << "登录成功\n";
        std::cout << "  bot_id     : " << me.id << '\n';
        std::cout << "  用户名     : " << me.username.value_or("（无）") << '\n';
        std::cout << "  显示名     : " << me.full_name << '\n';
        return 0;
    }

    // The Web config API runs on its own thread until shutdown; null when disabled or refused.
    auto webapi = koipy::bot::webapi::WebApiServer::start(state);

    // Reverse backends dial into listeners that follow the configuration.
    koipy::miaospeed::install_reverse_pool();
    koipy::bot::set_reverse_pool_probe(
        {[](const std::string& id) { return koipy::miaospeed::global_pool()->registered(id); },
         [](const std::string& id) { return koipy::miaospeed::global_pool()->connected_count(id); }});
    auto& supervisor = koipy::miaospeed::global_supervisor();
    for (const auto& error : supervisor.refresh_from_config(*state.config()))
        koipy::log::warn("反向端点启动失败 error=" + error);
    state.on_reload(std::make_shared<const std::function<void()>>([&state] {
        auto config = state.config();
        // Refresh outside the synchronous reload hook.
        std::thread([config] {
            for (const auto& error : koipy::miaospeed::global_supervisor().refresh_from_config(*config))
                koipy::log::error("反向端点刷新失败 error=" + error);
        }).detach();
    }));

    // Download missing assets only for the local Twemoji provider.
    if (loaded.config.image.emoji.enable && loaded.config.image.emoji.source == "TwemojiLocalSource")
        koipy::exporter::ensure_twemoji(resources_dir, loaded.config.network.httpProxy);

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    koipy::bot::PermissiveGate gate;
    koipy::bot::SystemClock clock;
    koipy::telegram::BotRunner runner(client, state, std::move(registry), gate, clock);
    runner.start();
    runner.start_background();
    const auto outcome = runner.run(g_stop);
    if (outcome.restart) koipy::log::info("收到重启指令，退出后由进程管理器重新拉起");
    if (webapi) webapi->stop();
    runner.background().cancel_all();
    // Task jobs run on detached threads: cancel them and wait, so none is still
    // running while static objects are destroyed at exit.
    if (const auto running = runner.active_jobs(); running > 0) {
        koipy::log::info("正在取消运行中的任务 count=" + std::to_string(running));
        koipy::bot::ConnectionRegistry::global().stop_all();
        if (!runner.wait_jobs(std::chrono::seconds(20))) {
            koipy::log::warn("仍有任务未结束，跳过清理直接退出 count=" + std::to_string(runner.active_jobs()));
            std::fflush(nullptr);
            std::_Exit(0);
        }
    }
    client.close();
    // Stop the reverse listeners last, then close the pooled backend connections.
    supervisor.shutdown();
    koipy::log::info("已停止");
    return 0;
}
