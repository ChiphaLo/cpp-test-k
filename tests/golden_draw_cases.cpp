// Golden op "report" (tests/golden/export_report.json): result and topology
// tables rendered by KoiDraw, ProDraw, TopoDraw and TopoDrawPro, compared with
// the Rust renderer by layout numbers, footers and pixel hashes.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <unistd.h>

#include "koipy/bot/demo.hpp"
#include "koipy/bot/publishing.hpp"
#include "koipy/config/model.hpp"
#include "koipy/export/anime.hpp"
#include "koipy/export/draw.hpp"
#include "koipy/export/metrics_draw.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/types/ipcheck.hpp"
#include "koipy/serde.hpp"
#include "koipy/value.hpp"

using koipy::Value;
namespace ex = koipy::exporter;
namespace fs = std::filesystem;

std::optional<Value> run_draw_case(const std::string& op, const Value& c);

namespace {

const fs::path kResources = KOIPY_RESOURCES_DIR;

std::string fnv1a(const std::vector<std::uint8_t>& bytes) {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    for (auto b : bytes) {
        h ^= b;
        h *= 0x100000001b3ULL;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

Value summary(const ex::RgbaImage& img) { return Value{{"w", img.width}, {"h", img.height}, {"fnv", fnv1a(img.data)}}; }

constexpr std::pair<const char*, const char*> kFakeEmoji[] = {
    {"1f9ec", "v2ray.png"}, {"1f55b", "6.png"},         {"2705", "4.png"},
    {"274c", "no.png"},     {"1f1fa-1f1f8", "Wireguard.png"}, {"1f916", "4.png"},
    {"26a0", "6.png"},
};

fs::path report_resources(bool emoji) {
    static std::atomic<int> n{0};
    auto dir = fs::temp_directory_path() / ("koipy-golden-report-" + std::to_string(::getpid()) + "-" + std::to_string(n++));
    fs::remove_all(dir);
    fs::create_directories(dir / "image");
    fs::copy_file(kResources / "alibaba-Regular.otf", dir / "alibaba-Regular.otf");
    for (const char* f : {"4.png", "6.png", "no.png", "v2ray.png", "Wireguard.png"})
        fs::copy_file(kResources / "image" / f, dir / "image" / f);
    if (emoji) {
        auto assets = dir / "emoji/twemoji/assets/72x72";
        fs::create_directories(assets);
        for (const auto& [name, from] : kFakeEmoji)
            fs::copy_file(kResources / "image" / from, assets / (std::string(name) + ".png"));
    }
    return dir;
}

ex::InfoTable table(const Value& c, const char* key) {
    ex::InfoTable t;
    auto it = c.find(key);
    if (it == c.end() || !it->is_array()) return t;
    for (const auto& entry : *it) {
        std::vector<ex::CellValue> cells;
        for (const auto& cell : entry[1]) {
            if (cell.is_array()) {
                std::vector<std::string> items;
                for (const auto& s : cell) items.push_back(s.is_string() ? s.get<std::string>() : "");
                cells.push_back(ex::CellValue::make_nested(std::move(items)));
            } else {
                cells.push_back(ex::CellValue::make_scalar(cell.is_string() ? cell.get<std::string>() : ""));
            }
        }
        t.insert(entry[0].get<std::string>(), std::move(cells));
    }
    return t;
}

std::optional<std::string> st(const Value& c, const char* k) {
    auto it = c.find(k);
    if (it == c.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}
std::optional<std::int64_t> it64(const Value& c, const char* k) {
    auto it = c.find(k);
    if (it == c.end() || !it->is_number_integer()) return std::nullopt;
    return it->get<std::int64_t>();
}
std::optional<double> f64(const Value& c, const char* k) {
    auto it = c.find(k);
    if (it == c.end() || !it->is_number()) return std::nullopt;
    return it->get<double>();
}
std::optional<bool> bl(const Value& c, const char* k) {
    auto it = c.find(k);
    if (it == c.end() || !it->is_boolean()) return std::nullopt;
    return it->get<bool>();
}

ex::DrawConfig draw_config(const Value& cs, const fs::path& res) {
    ex::DrawConfig cfg;
    cfg.resources_dir = res;
    cfg.app_version = "3.0.0";
    cfg.clock_emoji_override = "🕛";
    cfg.tz_override = "UTC+08:00";
    Value c = cs.contains("cfg") ? cs.at("cfg") : Value::object();
    if (c.contains("image")) {
        koipy::config::ImageCfg image;
        koipy::serde::de(c.at("image"), image);
        if (bl(c, "set_image_cfg").value_or(false))
            cfg.set_image_cfg(image);
        else
            cfg.image = image;
    }
    if (auto v = st(c, "include")) cfg.filter.include = *v;
    if (auto v = st(c, "exclude")) cfg.filter.exclude = *v;
    if (auto v = st(c, "timeused")) cfg.timeused = *v;
    if (auto v = f64(c, "trafficused")) cfg.trafficused = *v;
    if (auto v = st(c, "sort")) cfg.sort = *v;
    if (auto v = st(c, "slave_version")) cfg.slave_version = *v;
    if (auto v = st(c, "thread_num")) cfg.thread_num = *v;
    if (auto v = st(c, "xline_c")) cfg.xline_c = *v;
    if (auto v = st(c, "yline_c")) cfg.yline_c = *v;
    if (auto v = it64(c, "linespace")) cfg.linespace = *v;
    if (auto v = it64(c, "logosize")) cfg.logosize = *v;
    if (auto v = it64(c, "speed_block_width")) cfg.speed_block_width = *v;
    if (auto v = it64(c, "last_index_compensation")) cfg.last_index_compensation = *v;
    if (auto v = f64(c, "ctofs")) cfg.ctofs = *v;
    if (auto v = bl(c, "no_footer")) cfg.no_footer = *v;
    if (auto v = st(c, "clock_emoji")) cfg.clock_emoji_override = *v;
    auto& r = cfg.slavereq;
    if (c.contains("slave")) {
        koipy::config::MiaoSpeedSlave s;
        koipy::serde::de(c.at("slave"), s);
        r.slave = s;
    }
    if (c.contains("slaves"))
        for (const auto& sv : c.at("slaves")) {
            koipy::config::MiaoSpeedSlave s;
            koipy::serde::de(sv, s);
            r.slaves.push_back(s);
        }
    if (auto v = st(c, "task_name")) r.task_name = *v;
    if (auto v = st(c, "task_site")) r.task_site = *v;
    r.task_creator = it64(c, "task_creator");
    if (auto v = f64(c, "task_create_time")) r.task_create_time = *v;
    r.contain_geo = bl(c, "contain_geo").value_or(false);
    r.contain_ping = bl(c, "contain_ping").value_or(false);
    r.slave_ready = bl(c, "slave_ready").value_or(false);
    if (auto v = st(c, "ping_url")) r.ping_url = *v;
    return cfg;
}

ex::ExportLang lang_of(const Value& c) {
    ex::ExportLang l;
    if (auto it = c.find("lang"); it != c.end())
        for (const auto& [k, v] : it->items()) {
            std::string s = v.is_string() ? v.get<std::string>() : "";
            if (k == "Export_NodeName") l.Export_NodeName = s;
            else if (k == "Export_Delay_key") l.Export_Delay_key = s;
            else if (k == "Export_Speed_key") l.Export_Speed_key = s;
            else if (k == "Export_Mutil_Backend") l.Export_Mutil_Backend = s;
            else if (k == "Export_Backend") l.Export_Backend = s;
        }
    return l;
}

// Decoded pixels plus the encoded file itself, so the encoder's output is
// compared byte for byte too.
Value png_summary(const std::vector<std::uint8_t>& png) {
    auto img = ex::decode_png(png);
    if (!img) return "undecodable";
    Value out = summary(*img);
    out["file_len"] = png.size();
    out["file_fnv"] = fnv1a(png);
    return out;
}

Value layout(const ex::KoiDraw& d) {
    return Value{{"width", d.width},
                 {"height", d.height},
                 {"width_list", d.width_list},
                 {"keys", d.get_key_list()},
                 {"primarykey", d.primarykey},
                 {"speed_block_width", d.cfg.speed_block_width},
                 {"footer1", d.footer1()},
                 {"footer2", d.footer2(d.cfg.clock_emoji(), d.cfg.tz_name())}};
}

Value report(const Value& c, const fs::path& res) {
    ex::DrawConfig cfg = draw_config(c, res);
    ex::ExportLang lang = lang_of(c);
    auto font = ex::KoiFont::load(kResources / "alibaba-Regular.otf", cfg.frontsize);
    std::string primary = c.value("primarykey", "节点名称");
    std::vector<std::string> slave_names;
    if (c.contains("slave_names"))
        for (const auto& s : c.at("slave_names")) slave_names.push_back(s.get<std::string>());
    std::string variant = c.value("variant", "koi");
    if (variant == "koi" || variant == "topo_inbound" || variant == "topo_outbound") {
        auto v = variant == "koi"            ? ex::KoiVariant::Koi
                 : variant == "topo_inbound" ? ex::KoiVariant::TopoInbound
                                             : ex::KoiVariant::TopoOutbound;
        ex::KoiDraw d(v, primary, table(c, "allinfo"), cfg, lang, font);
        Value o = layout(d);
        std::int64_t frame = c.value("frame", std::int64_t(-1));
        o["image"] = summary(d.render_frame(frame).image());
        if (frame < 0) {
            auto r = d.render_png();
            o["png"] = png_summary(r.png);
            o["size"] = Value::array({r.size.first, r.size.second});
        }
        if (auto it = c.find("hit"); it != c.end()) {
            Value hits = Value::array();
            for (const auto& p : *it) {
                auto col = d.hit_color(p[0].get<std::string>(), p[1].get<std::string>());
                hits.push_back(Value::array({col.value, col.end_color, col.alpha}));
            }
            o["hit"] = hits;
        }
        return o;
    }
    if (variant == "koi_pro" || variant == "topo_inbound_pro" || variant == "topo_outbound_pro") {
        auto v = variant == "koi_pro"            ? ex::ProVariant::KoiPro
                 : variant == "topo_inbound_pro" ? ex::ProVariant::TopoInboundPro
                                                 : ex::ProVariant::TopoOutboundPro;
        ex::ProDraw d(v, primary, table(c, "allinfo"), cfg, lang, font, slave_names);
        Value o = layout(d.inner);
        o["image"] = summary(d.render().image());
        o["png"] = png_summary(d.render_png().png);
        return o;
    }
    if (variant == "topo" || variant == "topo_pro") {
        auto inbound = table(c, "inbound");
        auto outbound = table(c, "outbound");
        ex::Composed out = variant == "topo" ? ex::TopoDraw::render(cfg, lang, font, inbound, outbound)
                                             : ex::TopoDrawPro::render(cfg, lang, font, inbound, outbound, slave_names);
        return Value{{"image", summary(out.canvas.image())}, {"size", Value::array({out.size.first, out.size.second})}};
    }
    throw std::runtime_error("unknown variant " + variant);
}

double f64_arg(const Value& v) {
    if (v.is_string()) return std::strtod(v.get<std::string>().c_str(), nullptr);
    if (v.is_number()) return v.get<double>();
    return std::nan("");
}

Value metrics(const Value& c) {
    auto pack = koipy::localization::LanguagePack::from_yaml_file(
        (kResources / "localization" / c.value("pack_file", "zh-CN.yml")).string());
    koipy::types::NetworkMetricResult result;
    koipy::serde::de(c.contains("result") ? c.at("result") : Value(), result);
    Value columns = Value::array();
    for (const auto& [f, l] : ex::metric_columns(pack)) columns.push_back(Value::array({f, l}));
    auto [primary, table] = ex::metric_table(result, pack);
    Value rows = Value::array();
    for (const auto& [k, col] : table.entries()) {
        Value cells = Value::array();
        for (const auto& cell : col) cells.push_back(cell.display());
        rows.push_back(Value::array({k, cells}));
    }
    Value out{{"primary_key", primary}, {"columns", columns}, {"table", rows}};
    if (auto it = c.find("reasons"); it != c.end() && it->is_array()) {
        Value labels = Value::array();
        for (const auto& r : *it) labels.push_back(ex::failure_label(pack, r.is_string() ? r.get<std::string>() : ""));
        out["labels"] = labels;
    }
    if (c.value("render", false)) {
        fs::path res = report_resources(c.value("emoji", false));
        try {
            ex::DrawConfig cfg = draw_config(c, res);
            auto font = ex::KoiFont::load(kResources / "alibaba-Regular.otf", cfg.frontsize);
            ex::NetworkMetricsDraw d(result, cfg, pack, font);
            auto [png, size] = d.draw_with_size();
            fs::remove_all(res);
            out["png"] = png_summary(png);
            out["size"] = Value::array({size.first, size.second});
        } catch (...) {
            fs::remove_all(res);
            throw;
        }
    }
    return out;
}

Value anime_frames(const Value& c) {
    fs::path res = report_resources(c.value("emoji", false));
    try {
        ex::DrawConfig cfg = draw_config(c, res);
        auto font = ex::KoiFont::load(kResources / "alibaba-Regular.otf", cfg.frontsize);
        ex::KoiAnimeDraw anime(
            ex::KoiDraw(ex::KoiVariant::Koi, c.value("primarykey", "节点名称"), table(c, "allinfo"), cfg, lang_of(c), font));
        Value list = Value::array();
        if (auto it = c.find("frames"); it != c.end())
            for (const auto& fr : *it) {
                auto [w, h, rgb] = anime.render_frame_bytes(fr.is_number_integer() ? fr.get<std::int64_t>() : 0);
                list.push_back(Value::array({w, h, fnv1a(rgb)}));
            }
        fs::remove_all(res);
        return Value{{"frames", list}, {"is_anime", anime.is_anime()}};
    } catch (...) {
        fs::remove_all(res);
        throw;
    }
}

// Golden op "result_image" (tests/golden/export_result.json): the bot's own
// drawing entry, render_result_image, from a task request and result.
Value result_image_case(const Value& c) {
    namespace bot = koipy::bot;
    const auto config = koipy::config::KoiConfig::from_yaml_str(c.value("config", "{}"));
    const auto lang = koipy::localization::LanguagePack::from_yaml_file(
        (kResources / "localization" / c.value("pack_file", "zh-CN.yml")).string());
    const Value r = c.contains("request") ? c.at("request") : Value::object();
    bot::TaskRequest request;
    if (r.contains("items"))
        for (const auto& name : r.at("items")) {
            koipy::types::ItemType item;
            item.name = name.get<std::string>();
            request.items.push_back(item);
        }
    if (r.contains("sort")) request.runtime.sort = r.at("sort").get<std::string>();
    request.runtime.includeFilter = r.value("include", "");
    request.runtime.excludeFilter = r.value("exclude", "");
    if (r.contains("pingURL")) request.runtime.pingURL = r.at("pingURL").get<std::string>();
    if (r.contains("task")) {
        const auto& t = r.at("task");
        request.task.name = t.value("name", "");
        request.task.site = t.value("site", "");
        if (t.contains("creator")) request.task.creator = t.at("creator").get<std::int64_t>();
        request.task.createTime = t.value("createTime", 0.0);
    }
    if (r.contains("configs")) {
        koipy::miaospeed::SlaveRequestConfigs configs;
        const auto& cf = r.at("configs");
        if (cf.contains("DownloadThreading")) configs.DownloadThreading = cf.at("DownloadThreading").get<std::int64_t>();
        if (cf.contains("UploadThreading")) configs.UploadThreading = cf.at("UploadThreading").get<std::int64_t>();
        request.configs = configs;
    }
    if (r.contains("slave")) {
        koipy::config::MiaoSpeedSlave s;
        koipy::serde::de(r.at("slave"), s);
        request.slave = s;
    }
    if (r.contains("slaves"))
        for (const auto& sv : r.at("slaves")) {
            koipy::config::MiaoSpeedSlave s;
            koipy::serde::de(sv, s);
            request.slaves.push_back(s);
        }
    bot::TaskResult result;
    if (c.contains("data")) result.data = c.at("data");
    result.timeUsed = c.value("timeUsed", 0.0);

    const fs::path res = report_resources(false);
    const fs::path dir = c.value("missing_resources", false) ? fs::path("/nonexistent-koipy-resources") : res;
    Value out;
    try {
        const auto image = bot::render_result_image(request, result, config, lang, dir, "3.0.0");
        out = Value{{"png", png_summary(image.bytes)},
                    {"size", Value::array({image.size.first, image.size.second})},
                    {"force_document", image.force_document}};
    } catch (const std::exception& e) {
        out = Value{{"error", e.what()}};
    }
    fs::remove_all(res);
    return out;
}

// Golden op "demo_image": the sample report behind the "示例图" button.
Value demo_image_case(const Value& c) {
    const auto config = koipy::config::KoiConfig::from_yaml_str(c.value("config", "{}"));
    const fs::path res = report_resources(false);
    Value out;
    try {
        out = Value{{"png", png_summary(koipy::bot::render_demo_png(config, res))}};
    } catch (const std::exception& e) {
        out = Value{{"error", e.what()}};
    }
    fs::remove_all(res);
    return out;
}

}  // namespace

std::optional<Value> run_draw_case(const std::string& op, const Value& c) {
    if (op == "ffmpeg_args") {
        auto n = [&](const char* k) { return static_cast<std::uint32_t>(c.value(k, std::uint64_t(0))); };
        return Value(ex::build_ffmpeg_args(n("width"), n("height"), n("fps"), c.value("path", "")));
    }
    if (op == "anime_frames") {
        ::setenv("TZ", "UTC", 1);
        ::tzset();
        try {
            return anime_frames(c);
        } catch (const std::exception& e) {
            return Value{{"error", e.what()}};
        }
    }
    if (op == "demo_image") {
        ::setenv("TZ", "UTC", 1);
        ::tzset();
        return demo_image_case(c);
    }
    if (op == "f64_display") {
        Value out = Value::array();
        if (auto it = c.find("values"); it != c.end())
            for (const auto& v : *it) out.push_back(ex::rust_f64_display(f64_arg(v)));
        return out;
    }
    if (op == "metrics_report") {
        ::setenv("TZ", "UTC", 1);
        ::tzset();
        try {
            return metrics(c);
        } catch (const std::exception& e) {
            return Value{{"error", e.what()}};
        }
    }
    if (op == "result_image") {
        // Matches the oracle, which renders every case in UTC.
        ::setenv("TZ", "UTC", 1);
        ::tzset();
        return result_image_case(c);
    }
    if (op != "report") return std::nullopt;
    // Matches the oracle, which renders every case in UTC.
    ::setenv("TZ", "UTC", 1);
    ::tzset();
    fs::path res = report_resources(c.value("emoji", false));
    Value out;
    try {
        out = report(c, res);
    } catch (const std::exception& e) {
        out = Value{{"error", e.what()}};
    }
    fs::remove_all(res);
    return out;
}
