// Port of bot/src/demo.rs.
#include "koipy/bot/demo.hpp"

#include <algorithm>
#include <cstdlib>

#include "koipy/bot/publishing.hpp"
#include "koipy/export/draw.hpp"
#include "koipy/export/metrics_draw.hpp"
#include "koipy/export/table.hpp"
#include "koipy/version.hpp"

namespace koipy::bot {

const std::vector<std::string>& demo_protocols() {
    static const std::vector<std::string> list = {
        "SOCKS5", "HTTPS", "HTTP",      "Shadowsocks", "Vmess",        "Trojan", "Snell", "VLESS",  "TUIC",
        "Hysteria", "Hysteria2", "Wireguard", "ShadowsocksR", "Mieru", "SSH",    "AnyTLS", "Sudoku",
    };
    return list;
}

std::int64_t DemoLcg::range(std::int64_t lo, std::int64_t hi) {
    state_ = state_ * 6'364'136'223'846'793'005ULL + 1'442'695'040'888'963'407ULL;
    const std::uint64_t span = static_cast<std::uint64_t>(std::max<std::int64_t>(hi - lo + 1, 1));
    return lo + static_cast<std::int64_t>((state_ >> 33) % span);
}

namespace {

std::vector<config::Color> from_stops(const std::vector<exporter::ColorStop>& stops) {
    std::vector<config::Color> out;
    for (const auto& stop : stops) {
        config::Color c;
        c.label = stop.label;
        c.value = stop.value;
        c.end_color = stop.value;
        out.push_back(std::move(c));
    }
    return out;
}

void sort_by_label(std::vector<config::Color>& colors) {
    std::stable_sort(colors.begin(), colors.end(),
                     [](const config::Color& a, const config::Color& b) { return a.label < b.label; });
}

std::string at_or_empty(const std::vector<std::string>& v, std::size_t i) { return i < v.size() ? v[i] : std::string(); }

}  // namespace

std::vector<std::uint8_t> render_demo_png(const config::KoiConfig& config, const std::filesystem::path& resources_dir) {
    auto timer = RenderTimer::start(RenderSource::Demo, config.image.memoryMonitor);
    config::ImageCfg image = config.image;
    image.title = "配色绘图示例";
    config::ColorCfg colors = image.color.value_or(config::ColorCfg{});
    if (colors.speed.empty()) colors.speed = from_stops(exporter::DEFAULT_SPEED_COLOR);
    if (colors.delay.empty()) colors.delay = from_stops(exporter::DEFAULT_DELAY_COLOR);
    sort_by_label(colors.speed);
    sort_by_label(colors.delay);

    const auto& protocols = demo_protocols();
    const std::size_t nodenum = std::max({colors.delay.size(), colors.speed.size(), protocols.size(), std::size_t{1}});
    while (colors.delay.size() < nodenum) colors.delay.push_back(colors.delay.empty() ? config::Color{} : colors.delay.back());
    while (colors.speed.size() < nodenum) colors.speed.push_back(colors.speed.empty() ? config::Color{} : colors.speed.back());

    std::vector<std::string> tips = {"解锁(US)", "失败", "待解锁(HK)", "超时", "N/A"};
    const std::int64_t extra_tips = std::llabs(static_cast<std::int64_t>(nodenum) - 5);
    for (std::int64_t i = 0; i < extra_tips; ++i) tips.emplace_back("解锁");

    // Speed per second: 0 to 10 bars per node, and a full row of 15 for the last one.
    DemoLcg rng(0x5EED'1234ULL);
    std::vector<exporter::CellValue> per_sec;
    for (std::size_t i = 0; i < nodenum; ++i) {
        const std::int64_t count = rng.range(0, 10);
        std::vector<std::string> bars;
        for (std::int64_t j = 0; j < count; ++j) bars.push_back(exporter::rust_f64_display(static_cast<double>(j) * 50.0));
        per_sec.push_back(exporter::CellValue::make_nested(std::move(bars)));
    }
    if (!per_sec.empty()) {
        const double label = colors.speed.empty() ? 0.0 : colors.speed.back().label;
        per_sec.back() = exporter::CellValue::make_nested(std::vector<std::string>(15, exporter::rust_f64_display(label)));
    }

    using exporter::CellValue;
    exporter::InfoTable table;
    std::vector<CellValue> names, types, delays, netflix, youtube, avg, max;
    for (std::size_t i = 0; i < nodenum; ++i) {
        names.push_back(CellValue::make_scalar("🚩节点" + std::to_string(i) + " --> " + at_or_empty(tips, i)));
        types.push_back(CellValue::make_scalar(protocols[i % protocols.size()]));
        netflix.push_back(CellValue::make_scalar(at_or_empty(tips, i)));
        youtube.push_back(CellValue::make_scalar(i + 1 == nodenum ? std::string("待解锁") : at_or_empty(tips, i)));
    }
    for (const auto& c : colors.delay)
        delays.push_back(CellValue::make_scalar(std::to_string(static_cast<std::int64_t>(c.label)) + "ms"));
    for (const auto& c : colors.speed) avg.push_back(CellValue::make_scalar(exporter::rust_f64_display(c.label) + "MB"));
    for (const auto& c : colors.speed) {
        // Two draws in order, as upstream's left-to-right product.
        const std::int64_t a = rng.range(0, 100);
        const std::int64_t b = rng.range(1, 10);
        max.push_back(CellValue::make_scalar(exporter::rust_f64_display(c.label + static_cast<double>(a * b)) + "MB"));
    }
    table.insert("节点名称", std::move(names));
    table.insert("类型", std::move(types));
    table.insert("HTTPS延迟", std::move(delays));
    table.insert("Netflix", std::move(netflix));
    table.insert("Youtube", std::move(youtube));
    table.insert("平均速度", std::move(avg));
    table.insert("最大速度", std::move(max));
    table.insert("每秒速度", std::move(per_sec));

    image.color = std::move(colors);
    exporter::DrawConfig cfg;
    cfg.image = std::move(image);
    cfg.resources_dir = resources_dir;
    cfg.app_version = VERSION;
    cfg.sort = "订阅原序";
    config::MiaoSpeedSlave slave;
    slave.comment = "测试后端";
    cfg.slavereq.slave = std::move(slave);
    cfg.slavereq.task_site = "测试订阅";
    cfg.slavereq.task_name = "测试图片生成任务";
    cfg.timeused = "1";

    auto font = load_font(resources_dir, config, cfg.frontsize);
    exporter::KoiDraw draw(exporter::KoiVariant::Koi, "节点名称", std::move(table), std::move(cfg), exporter::ExportLang{},
                           std::move(font));
    auto canvas = draw.render();
    const std::pair<std::uint32_t, std::uint32_t> size{canvas.width(), canvas.height()};
    auto png = canvas.report_png(config.image.cornerRadius);
    timer.finish(size, nodenum, png.size());
    return png;
}

}  // namespace koipy::bot
