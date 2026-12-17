// Port of bot/src/command/impls/sub.rs: /subinfo (/traffic, /流量查询) and
// /checkslave(s).
//
// Deviation: upstream fetched the subscription inside the handler, which held
// the update loop for up to 20 s. Here the fetch is a DeferredReplies action
// that the runner runs on a worker thread; the replies are the same.
#include "koipy/bot/sub.hpp"

#include <atomic>
#include <filesystem>
#include <optional>

#include "koipy/bot/filters.hpp"
#include "koipy/bot/health.hpp"
#include "koipy/bot/publishing.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/cleaner/cleaner.hpp"
#include "koipy/collector/netmetrics.hpp"
#include "koipy/collector/sub.hpp"
#include "koipy/export/metrics_draw.hpp"
#include "koipy/export/table.hpp"
#include "koipy/log.hpp"
#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"
#include "koipy/version.hpp"

namespace koipy::bot {

namespace {

using types::NetworkMetrics;

std::atomic<bool>& check_inflight() {
    static std::atomic<bool> inflight{false};
    return inflight;
}

const std::string& slave_comment(const config::ParsedSlave& slave) {
    return std::visit([](const auto& s) -> const std::string& { return s.comment; }, slave);
}

const std::optional<std::string>& slave_id(const config::ParsedSlave& slave) {
    return std::visit([](const auto& s) -> const std::optional<std::string>& { return s.id; }, slave);
}

Value slave_json(const config::ParsedSlave& slave) {
    Value v = Value::object();
    v["id"] = slave_id(slave).value_or("");
    v["comment"] = slave_comment(slave);
    return v;
}

std::string text(const localization::LanguagePack& lang, std::string_view key) { return lang.get_or(key, ""); }

// render_metrics_png: nullopt when the drawing assets or the font are missing.
std::optional<RenderedImage> render_metrics_png(const TaskJobEnv& env, const types::NetworkMetricResult& result,
                                                         const std::string& include, const std::string& exclude,
                                                         std::int64_t measure_secs);

}  // namespace

// --- CheckSlot / CheckSlaves ---

namespace action {

std::shared_ptr<CheckSlot> CheckSlot::try_acquire() {
    bool expected = false;
    if (!check_inflight().compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return nullptr;
    return std::shared_ptr<CheckSlot>(new CheckSlot());
}

CheckSlot::~CheckSlot() { check_inflight().store(false, std::memory_order_release); }

bool CheckSlaves::operator==(const CheckSlaves& other) const {
    if (output != other.output || include != other.include || exclude != other.exclude) return false;
    if (slaves.size() != other.slaves.size()) return false;
    for (std::size_t i = 0; i < slaves.size(); ++i) {
        // same_slave: same transport and id.
        if (slaves[i].index() != other.slaves[i].index() || slave_id(slaves[i]) != slave_id(other.slaves[i]))
            return false;
    }
    return true;
}

}  // namespace action

// --- shared pieces ---

std::string check_output_type(const Value& options) {
    std::string output = "image";
    if (options.is_object())
        if (auto it = options.find("output"); it != options.end() && it->is_string()) output = it->get<std::string>();
    return ascii_lower(std::string(trim(output)));
}

std::vector<config::ParsedSlave> resolve_ws_slaves(const config::SlaveConfig& config, std::string_view include,
                                                   std::string_view exclude, std::string_view slave_ids) {
    std::optional<Regex> allow, deny;
    if (!include.empty()) allow.emplace(include);
    if (!exclude.empty()) deny.emplace(exclude);
    std::vector<std::string> ids;
    for (const auto& part : split(slave_ids, ",")) {
        auto id = trim(part);
        if (!id.empty()) ids.emplace_back(id);
    }
    std::vector<config::ParsedSlave> out;
    for (auto& s : config.parsed_slaves()) {
        if (!std::holds_alternative<config::MiaoSpeedSlave>(s)) continue;
        const auto& id = slave_id(s);
        if (!ids.empty() && (!id || std::find(ids.begin(), ids.end(), *id) == ids.end())) continue;
        if (allow && !allow->is_match(slave_comment(s))) continue;
        if (deny && deny->is_match(slave_comment(s))) continue;
        out.push_back(std::move(s));
    }
    return out;
}

std::string health_summary(const localization::LanguagePack& lang, const std::vector<NetworkMetrics>& metrics) {
    std::size_t retried = 0, recovered = 0, available = 0, offline = 0;
    for (const auto& m : metrics) {
        const bool ok = m.available();
        if (m.retries > 0) ++retried;
        if (m.retries > 0 && ok) ++recovered;
        if (ok) ++available;
        if (!ok && m.status == types::NetworkStatus::DEAD) ++offline;
    }
    const std::size_t total = metrics.size();
    const std::size_t abnormal = total - available - offline;
    return "\n✅ " + std::to_string(available) + "/" + std::to_string(total) + "  ⚠️ " + std::to_string(abnormal) +
           "  ❌ " + std::to_string(offline) + "  🔁 " + text(lang, "health_retried") + " " + std::to_string(retried) +
           "  ✅ " + text(lang, "health_recovered") + " " + std::to_string(recovered);
}

std::string build_health_text_report(const localization::LanguagePack& lang, const std::vector<NetworkMetrics>& metrics) {
    std::string out;
    for (const auto& [alive, key] : {std::pair{true, "ws_info3"}, std::pair{false, "ws_info4"}}) {
        std::vector<const NetworkMetrics*> group;
        for (const auto& m : metrics)
            if (m.available() == alive) group.push_back(&m);
        if (!alive && group.empty()) continue;
        out += text(lang, key) + std::to_string(group.size()) + text(lang, "ws_info10") + "\n";
        for (const auto* m : group) {
            const std::string detail =
                alive ? NetworkMetrics::format_ms(m->url_test) : exporter::failure_label(lang, m->error);
            out += m->status + " " + m->name + " (" + m->version + ") `" + m->id + "` " + detail;
            if (m->retries > 0)
                out += " 🔁" + std::to_string(m->retries) + " (" + exporter::failure_label(lang, m->first_error) + ")";
            out += "\n";
        }
    }
    out += health_summary(lang, metrics);
    return out;
}

namespace {

std::optional<RenderedImage> render_metrics_png(const TaskJobEnv& env, const types::NetworkMetricResult& result,
                                                         const std::string& include, const std::string& exclude,
                                                         std::int64_t measure_secs) {
    auto timer = RenderTimer::start(RenderSource::Checkslaves, env.config->image.memoryMonitor);
    std::filesystem::path resources;
    if (env.resources_dir) {
        resources = *env.resources_dir;
    } else if (env.data_dir) {
        resources = std::filesystem::path(*env.data_dir) / "resources";
    } else {
        return std::nullopt;
    }
    try {
        exporter::DrawConfig cfg;
        cfg.image = env.config->image;
        cfg.resources_dir = resources;
        cfg.app_version = koipy::VERSION;
        cfg.slavereq.task_name = text(*env.lang, "checkslaves_report");
        cfg.filter.include = include;
        cfg.filter.exclude = exclude;
        cfg.timeused = std::to_string(measure_secs);
        auto font = load_font(cfg.resources_dir, *env.config, cfg.frontsize);
        exporter::NetworkMetricsDraw draw(result, std::move(cfg), *env.lang, std::move(font));
        auto [png, size] = draw.draw_with_size();
        timer.finish(size, result.metrics.size(), png.size());
        return RenderedImage{std::move(png), size, false};
    } catch (const std::exception& e) {
        log::debug(std::string("体检结果图生成失败，改用文本: ") + e.what());
        return std::nullopt;
    }
}

}  // namespace

std::vector<Action> run_check_with_progress(const TaskJobEnv& env, const action::CheckSlaves& job,
                                            const std::function<void(std::string)>& progress) {
    const auto started = std::chrono::steady_clock::now();
    const auto& lang = *env.lang;
    const auto& health = env.config->slaveConfig.healthCheck;
    auto metrics = health_check(job.slaves, health, env.invoker, text(lang, "NetworkMetrics_unsupported"),
                                job.output != "text", progress ? progress : [](std::string) {});
    health_cache().record(metrics, health.cacheTime);
    types::NetworkMetricResult result;
    result.metrics = std::move(metrics);
    for (const auto& s : job.slaves) result.slaves.push_back(slave_json(s));
    const auto measure_secs =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();

    std::vector<Action> actions;
    if (job.output == "text") {
        actions.push_back(plain(build_health_text_report(lang, result.metrics)));
    } else if (job.output == "json") {
        action::SendDocument doc;
        doc.source.data = result.to_json();
        doc.source.name = "checkslaves_results.json";
        doc.caption = text(lang, "checkslaves_report") + health_summary(lang, result.metrics);
        actions.push_back(std::move(doc));
    } else if (auto png = render_metrics_png(env, result, job.include, job.exclude, measure_secs)) {
        action::SendImage image;
        image.data.assign(png->bytes.begin(), png->bytes.end());
        image.name = "checkslaves.png";
        image.caption = text(lang, "checkslaves_report") + health_summary(lang, result.metrics);
        image.force_document = exporter::requires_document(png->size, false, env.config->image.pixelThreshold);
        actions.push_back(std::move(image));
    } else {
        // Missing font or resources: text instead.
        actions.push_back(plain(build_health_text_report(lang, result.metrics)));
    }
    return actions;
}

std::vector<std::string> fetch_subinfo_replies(const config::KoiConfig& config, const localization::LanguagePack& lang,
                                               const std::string& url, const std::string& header) {
    std::optional<types::SubInfo> info;
    try {
        collector::SubCollector collector(url, &config);
        info = collector.get_sub_traffic();
    } catch (const std::exception& e) {
        log::debug(std::string("获取订阅流量信息失败: ") + e.what());
    }
    if (!info) return {text(lang, "subinfo1")};
    std::string pretty = info->pretty_str(lang);
    pretty += text(lang, "subinfo12") + collector::local_timestamp();
    return {header + pretty};
}

// --- handlers ---

namespace handlers {

std::vector<Action> subinfo(const MessageContext& ctx, AppState& state) {
    const std::int64_t sender_id = ctx.sender_id.value_or(-1);
    const auto config = state.config();
    const auto lang = state.language();

    bool is_member = false;
    for (const auto& v : config->user) is_member = is_member || value_as_i64(v) == sender_id;
    const bool has_proxy = config->network.httpProxy && !config->network.httpProxy->empty();
    if (!is_member && !has_proxy) return {plain(text(*lang, "subinfo6"))};

    const auto args = getargs(ctx.text, ' ');
    if (args.size() == 1) return {plain(text(*lang, "subinfo2"))};

    std::vector<Action> actions{plain(text(*lang, "subinfo3"))};
    const std::string subname = args.size() > 1 ? args[1] : std::string();
    std::string url, header;
    if (auto parsed = cleaner::parse_url(ctx.text, nullptr)) {
        url = *parsed;
        header = text(*lang, "subinfo14") + url + "\n";
    } else {
        // Rule name: it must exist and belong to the sender (or an admin).
        const config::Rule* rule = nullptr;
        for (const auto& r : config->rules)
            if (r.name && *r.name == subname) {
                rule = &r;
                break;
            }
        if (!rule) {
            actions.push_back(plain(text(*lang, "parse_url_err")));
            return actions;
        }
        const bool is_owner = rule->owner == sender_id || is_admin_actor(config->admin, sender_id, std::nullopt);
        if (!is_owner) {
            actions.push_back(plain(text(*lang, "rule3")));
            return actions;
        }
        url = rule->url.value_or("");
        header = text(*lang, "subinfo13") + subname + "\n";
    }
    actions.push_back(action::DeferredReplies{[config, lang, url, header] {
        return fetch_subinfo_replies(*config, *lang, url, header);
    }});
    return actions;
}

std::vector<Action> checkslaves(const MessageContext& ctx, AppState& state) {
    const auto config = state.config();
    const auto lang = state.language();
    const auto args = getargs(ctx.text, ' ');
    const Value options = cleaner::parse_command_option(args.empty() ? std::string_view() : std::string_view(args[0]));
    auto str_option = [&](const char* key) -> std::optional<std::string> {
        if (!options.is_object()) return std::nullopt;
        auto it = options.find(key);
        if (it == options.end() || !it->is_string()) return std::nullopt;
        return it->get<std::string>();
    };
    const std::string include = str_option("include").value_or("");
    const std::string exclude = str_option("exclude").value_or("");
    std::optional<std::string> slave_ids;
    if (options.is_object())
        if (auto it = options.find("slaves"); it != options.end() && it->is_array()) {
            std::string joined;
            bool first = true;
            for (const auto& id : *it) {
                if (!id.is_string()) continue;
                if (!first) joined += ",";
                joined += id.get<std::string>();
                first = false;
            }
            slave_ids = joined;
        }
    if (!slave_ids) slave_ids = str_option("slave");
    const std::string output = check_output_type(options);

    std::vector<config::ParsedSlave> slaves;
    try {
        slaves = resolve_ws_slaves(config->slaveConfig, include, exclude, slave_ids.value_or(""));
    } catch (const std::exception&) {
        return {plain(text(*lang, "health_options"))};
    }
    if (slaves.empty()) return {plain(text(*lang, "health_no_match"))};

    if (output == "text") {
        const bool admin = is_admin_actor(config->admin, ctx.sender_id.value_or(-1),
                                          ctx.sender_username ? std::optional<std::string_view>(*ctx.sender_username)
                                                              : std::nullopt);
        const std::int64_t ttl = config->slaveConfig.healthCheck.cacheTime;
        const auto cached = health_cache().snapshot(admin ? std::min<std::int64_t>(ttl, 10) : ttl);
        std::vector<NetworkMetrics> hits;
        for (const auto& s : slaves) {
            const auto& id = slave_id(s);
            auto it = std::find_if(cached.metrics.begin(), cached.metrics.end(),
                                   [&](const NetworkMetrics& m) { return id && m.id == *id; });
            if (it == cached.metrics.end()) break;
            hits.push_back(*it);
        }
        if (hits.size() == slaves.size()) return {plain(build_health_text_report(*lang, hits))};
    }
    auto slot = action::CheckSlot::try_acquire();
    if (!slot) return {plain(text(*lang, "ws_info8"))};
    return {action::CheckSlaves{output, include, exclude, std::move(slaves), std::move(slot)}};
}

}  // namespace handlers

}  // namespace koipy::bot
