// Port of utils/src/export/koi_draw.rs: lays out and renders task results and
// the plain (non-Pro) topology tables.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <limits>
#include <map>
#include <mutex>

#include "koipy/error.hpp"
#include "koipy/export/draw.hpp"

#include "column_texts.hpp"
#include "koipy/localization/color.hpp"
#include "koipy/strutil.hpp"

namespace koipy::exporter {

namespace {

constexpr const char* CLOCK_EMOJI_LIST[12] = {"🕛", "🕐", "🕑", "🕒", "🕓", "🕔",
                                              "🕕", "🕖", "🕗", "🕘", "🕙", "🕚"};

// Rust `f64 as i64`: truncates, saturates, NaN is 0.
std::int64_t as_i64(double v) {
    if (std::isnan(v)) return 0;
    if (v >= 9223372036854775807.0) return std::numeric_limits<std::int64_t>::max();
    if (v <= -9223372036854775808.0) return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(v);
}

std::uint8_t alpha_u8(std::int64_t a) { return static_cast<std::uint8_t>(std::clamp<std::int64_t>(a, 0, 255)); }

std::int64_t py_floor_div(std::int64_t a, std::int64_t b) {
    std::int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

bool has(std::string_view text, std::string_view needle) { return text.find(needle) != std::string_view::npos; }

bool is_ascii(std::string_view s) {
    for (unsigned char c : s)
        if (c >= 0x80) return false;
    return true;
}

void counter_bump(std::vector<std::pair<std::string, std::int64_t>>& pairs, const std::string& key) {
    for (auto& p : pairs)
        if (p.first == key) {
            ++p.second;
            return;
        }
    pairs.emplace_back(key, 1);
}

std::vector<double> labels(const std::vector<config::Color>& cs) {
    std::vector<double> out;
    out.reserve(cs.size());
    for (const auto& c : cs) out.push_back(c.label);
    return out;
}

std::size_t sat_sub1(std::size_t v) { return v == 0 ? 0 : v - 1; }

std::vector<config::Color> default_colors(const std::vector<ColorStop>& stops) {
    std::vector<config::Color> out;
    for (const auto& s : stops) {
        config::Color c;
        c.label = s.label;
        c.value = s.value;
        c.end_color = s.value;
        out.push_back(std::move(c));
    }
    return out;
}

void sort_by_label(std::vector<config::Color>& v) {
    std::stable_sort(v.begin(), v.end(), [](const config::Color& a, const config::Color& b) { return a.label < b.label; });
}

std::vector<std::string> string_list(const CellValue& cell) {
    if (cell.nested) return cell.items;
    return {cell.scalar};
}

std::pair<std::size_t, std::size_t> count_continuous(const std::vector<std::string>& display, std::size_t idx) {
    return count_continuous_elements(display, idx);
}

std::vector<std::string> displays(const std::vector<CellValue>& col) {
    std::vector<std::string> out;
    out.reserve(col.size());
    for (const auto& c : col) out.push_back(c.display());
    return out;
}

bool local_tm(std::int64_t secs, std::tm& out) {
    std::time_t t = static_cast<std::time_t>(secs);
    return localtime_r(&t, &out) != nullptr;
}

}  // namespace

const std::vector<ColorStop> DEFAULT_SPEED_COLOR = {
    {0.0, "#fae0e4"}, {1.0, "#f7cad0"}, {10.0, "#f9bec7"}, {20.0, "#ff85a1"},
    {50.0, "#ff7096"}, {80.0, "#ff5c8a"}, {100.0, "#ff477e"},
};

const std::vector<ColorStop> DEFAULT_DELAY_COLOR = {
    {0.0, "#8d8b8e"},   {1.0, "#e4f8f9"},   {50.0, "#e4f8f9"},    {100.0, "#bdedf1"},  {200.0, "#96e2e8"},
    {300.0, "#78d5de"}, {500.0, "#67c2cf"}, {1000.0, "#61b2bd"}, {2000.0, "#466463"},
};

std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::int64_t>>>> unlock_stats(
    const InfoTable& info) {
    std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::int64_t>>>> out;
    for (const auto& [k, col] : info.entries()) {
        if (col.empty() || col.front().nested) continue;
        std::vector<std::pair<std::string, std::int64_t>> pairs;
        for (const auto& cell : col) {
            if (cell.nested) continue;
            const std::string& v = cell.scalar;
            std::string key;
            if (has(v, "待解"))
                key = "待解";
            else if (has(v, "解锁") || has(v, "允许") || has(v, "Low"))
                key = "解锁";
            else
                key = v;
            counter_bump(pairs, key);
        }
        out.emplace_back(k, std::move(pairs));
    }
    return out;
}

std::size_t bisect_right(const std::vector<double>& sorted, double x) {
    return static_cast<std::size_t>(
        std::partition_point(sorted.begin(), sorted.end(), [x](double v) { return v <= x; }) - sorted.begin());
}

std::string clock_emoji_now() {
    std::tm tm{};
    local_tm(std::time(nullptr), tm);
    return CLOCK_EMOJI_LIST[tm.tm_hour % 12];
}

std::string local_tz_name() {
    std::tm tm{};
    local_tm(std::time(nullptr), tm);
    long offset = tm.tm_gmtoff;
    char sign = offset < 0 ? '-' : '+';
    long secs = offset < 0 ? -offset : offset;
    char buf[32];
    std::snprintf(buf, sizeof buf, "UTC%c%02ld:%02ld", sign, secs / 3600, (secs % 3600) / 60);
    return buf;
}

std::string chrono_local_format(double timestamp) {
    std::int64_t secs = as_i64(std::trunc(timestamp));
    std::tm tm{};
    if (std::isnan(timestamp) || !local_tm(secs, tm)) return "1970-01-01T00:00:00";
    char buf[64];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", &tm);
    return buf;
}

Value style_map_of(const InfoTable& allinfo) {
    const auto* col = allinfo.get(STYLE_KEY);
    if (!col || col->empty()) return Value();
    Value v = Value::parse(col->front().display(), nullptr, false);
    if (v.is_discarded()) return Value();
    return v;
}

std::optional<double> safe_atof(std::string_view s) {
    double v = atof(s);
    if (v == 0.0) {
        bool digit = false;
        for (char c : s)
            if (c >= '0' && c <= '9') digit = true;
        if (!digit) return std::nullopt;
    }
    return v;
}

std::vector<double> pro_speed_samples(std::string_view s) {
    s = trim(s);
    std::string_view samples = s;
    if (s.size() >= 2 && s.front() == '[' && s.back() == ']') samples = s.substr(1, s.size() - 2);
    std::vector<double> out;
    std::size_t start = 0;
    while (true) {
        std::size_t comma = samples.find(',', start);
        std::string_view part = samples.substr(start, comma == std::string_view::npos ? samples.npos : comma - start);
        part = trim(part);
        while (!part.empty() && (part.front() == '\'' || part.front() == '"')) part.remove_prefix(1);
        while (!part.empty() && (part.back() == '\'' || part.back() == '"')) part.remove_suffix(1);
        if (auto v = safe_atof(part)) out.push_back(*v);
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return out;
}

void finalize_tail(Canvas& canvas, bool invert, bool compress) {
    if (invert) canvas.invert_rgb();
    if (compress) canvas.quantize_256();
}

// ---------------- KoiDraw ----------------

KoiDraw::KoiDraw(KoiVariant variant_, std::string_view primarykey_, InfoTable allinfo_, DrawConfig cfg_,
                 ExportLang lang_, KoiFont font_, std::optional<std::size_t> pro_slave_count_)
    : cfg(std::move(cfg_)),
      lang(std::move(lang_)),
      variant(variant_),
      primarykey(primarykey_),
      allinfo(std::move(allinfo_)),
      emoji_source(EmojiSource::from_config_name(cfg.image.emoji.source, cfg.resources_dir)),
      font(std::move(font_)) {
    auto removed = allinfo.remove(primarykey);
    if (!removed) throw Error::draw("allinfo 缺少主键列 " + primarykey);
    basedata = std::move(*removed);
    const std::size_t basedata_num = basedata.size();

    // get_printinfo
    InfoTable printinfo;
    {
        std::vector<CellValue> idx;
        for (std::size_t i = 0; i < basedata_num; ++i) idx.push_back(CellValue::make_scalar(std::to_string(i + 1)));
        printinfo.insert("序号", std::move(idx));
    }
    printinfo.insert(primarykey, basedata);
    for (const auto& [k, col] : allinfo.entries()) {
        if (!k.empty() && k[0] == '_') continue;
        if (col.size() == basedata_num) printinfo.insert(k, col);
    }

    // Old key names to localized ones.
    const std::pair<const char*, const std::string*> key_map[24] = {
        {"序号", &lang.Export_Index},
        {"节点名称", &lang.Export_NodeName},
        {"类型", &lang.Export_Type},
        {"簇", &lang.Export_Cluster},
        {"栈", &lang.Export_Stack},
        {"平均速度", &lang.Export_AvgSpeed},
        {"最大速度", &lang.Export_MaxSpeed},
        {"延迟RTT", &lang.Export_DelayRtt},
        {"HTTPS延迟", &lang.Export_HttpsDelay},
        {"HTTP延迟", &lang.Export_HttpDelay},
        {"每秒速度", &lang.Export_SpeedPerSecond},
        {"每秒上行速度", &lang.Export_UpSpeedPerSecond},
        {"UDP类型", &lang.Export_UDPType},
        {"平均上行速度", &lang.Export_UpAvgSpeed},
        {"最大上行速度", &lang.Export_UpMaxSpeed},
        {"MAX RTT", &lang.Export_MaxRtt},
        {"RTT标准差", &lang.Export_RttStdDev},
        {"HTTP标准差", &lang.Export_HttpStdDev},
        {"总RTT", &lang.Export_TotalRtt},
        {"总HTTP", &lang.Export_TotalHttp},
        {"HTTP状态码", &lang.Export_HttpStatusCode},
        {"丢包率", &lang.Export_PacketLoss},
        {"测速劫持", &lang.Export_Hijack},
        {"TLS RTT", &lang.Export_TlsRtt},
    };
    for (const auto& [k, v] : printinfo.entries()) {
        std::string new_key = k;
        for (const auto& [old, nk] : key_map)
            if (k == old) {
                new_key = *nk;
                break;
            }
        const bool is_primary = k == primarykey && k == "节点名称";
        info.insert(new_key, v);
        if (is_primary) primarykey = lang.Export_NodeName;
    }

    cfg.basedata_num = basedata_num;

    color = cfg.image.color ? *cfg.image.color : config::ColorCfg{};
    if (color.delay.empty()) color.delay = default_colors(DEFAULT_DELAY_COLOR);
    if (color.speed.empty()) color.speed = default_colors(DEFAULT_SPEED_COLOR);
    sort_by_label(color.delay);
    sort_by_label(color.speed);
    sort_by_label(color.outColor);

    emoji_enable = cfg.image.emoji.enable;
    end_color_flag = cfg.image.endColorsSwitch;

    if (pro_slave_count_) {
        is_pro = true;
        pro_slave_count = *pro_slave_count_;
    }
    // Use white grid lines for topology reports with the default line color.
    if (variant != KoiVariant::Koi && cfg.yline_c == "#EAEAEA") cfg.yline_c = "#FFFFFF";
    auto [w, wl] = get_width(0);
    width = w;
    width_list = std::move(wl);
    if (!is_pro) fit_rows();
}

std::size_t KoiDraw::speed_block_count(const CellValue& cell) const {
    if (cell.nested) {
        if (is_pro) {
            std::size_t m = 0;
            for (const auto& s : cell.items) m = std::max(m, pro_speed_samples(s).size());
            return m;
        }
        return cell.items.size();
    }
    if (is_pro) return pro_speed_samples(cell.scalar).size();
    return 0;
}

std::int64_t KoiDraw::calc_block(const std::string& key) {
    std::int64_t key_width = text_width(key) + 40;
    if (key != lang.Export_SpeedPerSecond && key != lang.Export_UpSpeedPerSecond) return key_width;
    std::int64_t max_width = key_width;
    std::size_t speedblock_num = 0;
    if (const auto* col = info.get(key))
        for (const auto& cell : *col) speedblock_num = std::max(speedblock_num, speed_block_count(cell));
    if (speedblock_num > 0) {
        std::int64_t total = static_cast<std::int64_t>(speedblock_num) * cfg.speed_block_width;
        if (total >= key_width) {
            max_width = total;
        } else {
            cfg.speed_block_width = as_i64(std::ceil(double(key_width) / double(speedblock_num)));
            max_width = static_cast<std::int64_t>(speedblock_num) * cfg.speed_block_width;
        }
    }
    return max_width;
}

std::vector<std::int64_t> KoiDraw::key_width_list() {
    constexpr std::int64_t WIDTH_SPACE = 65;
    std::vector<std::string> key_list = get_key_list();
    std::vector<std::int64_t> out;
    out.reserve(key_list.size());
    for (const auto& key : key_list) {
        std::int64_t key_width = text_width(key);
        std::int64_t max_width;
        if (key == lang.Export_SpeedPerSecond || key == lang.Export_UpSpeedPerSecond) {
            max_width = calc_block(key);
        } else if (key == lang.Export_Cluster) {
            max_width = 108;
        } else {
            const auto* colp = info.get(key);
            std::int64_t value_width = colp ? matrix_width_cells(*colp) : 0;
            if (key == lang.Export_Type) value_width += cfg.logosize / 2;
            max_width = std::max(key_width, value_width) + WIDTH_SPACE;
        }
        out.push_back(max_width);
    }
    return out;
}

std::int64_t KoiDraw::get_height() const {
    std::int64_t extra = variant == KoiVariant::Koi ? 5 : 4;
    std::int64_t rows = static_cast<std::int64_t>(cfg.basedata_num);
    if (is_pro) rows *= static_cast<std::int64_t>(pro_slave_count);
    return (rows + extra) * cfg.linespace;
}

std::int64_t KoiDraw::matrix_width_cells(const std::vector<CellValue>& col) const {
    std::int64_t max_w = 0;
    for (const auto& cell : col) {
        if (cell.nested && is_pro) {
            for (const auto& item : cell.items) max_w = std::max(max_w, text_width(item));
        } else {
            max_w = std::max(max_w, text_width(cell.display()));
        }
    }
    return max_w;
}

std::int64_t KoiDraw::get_basedata_width() const {
    std::int64_t w = 0;
    for (const auto& c : basedata) w = std::max(w, text_width(c.display()));
    return std::max<std::int64_t>(w, 500) + 150;
}

std::vector<bool> KoiDraw::fixed_width_columns() const {
    auto keys = info.keys();
    std::vector<bool> fixed(keys.size(), false);
    if (!fixed.empty()) fixed[0] = true;
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == lang.Export_SpeedPerSecond || keys[i] == lang.Export_UpSpeedPerSecond ||
            keys[i] == lang.Export_Stack)
            fixed[i] = true;
    return fixed;
}

std::pair<std::int64_t, std::vector<std::int64_t>> KoiDraw::get_width(std::int64_t compensation) {
    std::vector<std::int64_t> width_list_ = key_width_list();
    if (!cfg.contain_geo() && width_list_.size() > 1) width_list_[1] = std::max<std::int64_t>(width_list_[1], 500) + 100;

    std::int64_t img_width = 0;
    for (auto w : width_list_) img_width += w;
    std::int64_t maxwidth = img_width;
    if (!cfg.no_footer) {
        std::string f1 = footer1();
        std::string f2 = footer2(cfg.clock_emoji(), cfg.tz_name());
        maxwidth = std::max({img_width, text_width(f1), text_width(f2)});
    }
    auto keys = info.keys();
    bool last_is_speed =
        !keys.empty() && (keys.back() == lang.Export_SpeedPerSecond || keys.back() == lang.Export_UpSpeedPerSecond);
    if (!last_is_speed) maxwidth += 28;
    if (width_list_.empty()) return {maxwidth, width_list_};
    if (compensation == 0) compensation = cfg.last_index_compensation;
    if (compensation != 0) maxwidth += compensation;
    std::int64_t extra = maxwidth - img_width;
    if (extra != 0) {
        // Distribute extra width proportionally across flexible columns.
        std::vector<bool> fixed = fixed_width_columns();
        std::vector<std::size_t> targets;
        for (std::size_t i = 0; i < width_list_.size(); ++i)
            if (i >= fixed.size() || !fixed[i]) targets.push_back(i);
        std::int64_t total = 0;
        for (auto i : targets) total += width_list_[i];
        if (targets.empty() || total <= 0) {
            width_list_.back() += extra;
        } else {
            std::int64_t allocated = 0;
            for (std::size_t n = 0; n + 1 < targets.size(); ++n) {
                std::int64_t share = py_floor_div(extra * width_list_[targets[n]], total);
                width_list_[targets[n]] += share;
                allocated += share;
            }
            width_list_[targets.back()] += extra - allocated;
        }
    }
    return {maxwidth, width_list_};
}

std::int64_t KoiDraw::get_mid(std::int64_t start_x, std::int64_t end_x, std::string_view text) const {
    double mid = double(end_x + start_x) / 2.0;
    // A standalone emoji bitmap occupies one font size, including variation sequences.
    double w;
    if (Canvas::is_health_status(text) ||
        (!is_ascii(text) && is_emoji(text) && emoji_source.get_file_path(text).has_value()))
        w = double(font.size());
    else
        w = double(text_width(text));
    return as_i64(mid - w / 2.0);
}

double KoiDraw::get_base_number() const {
    auto f = config::speed_format_from_str(cfg.image.speedFormat);
    if (f == config::SPEED_FORMAT_BYTE_DECIMAL || f == config::SPEED_FORMAT_BIT_DECIMAL) return 1000.0;
    return 1024.0;
}

std::string KoiDraw::footer1() const {
    std::string slave_version = cfg.slave_version.empty() ? std::string() : "(" + cfg.slave_version + ")";
    std::string slavename;
    if (cfg.slavereq.slaves.size() > 1) {
        slavename = lang.Export_Mutil_Backend.empty() ? std::string("集群后端") : lang.Export_Mutil_Backend;
    } else {
        std::string comment = cfg.slavereq.slave ? cfg.slavereq.slave->comment : std::string();
        slavename = comment + slave_version;
    }

    double traffic = cfg.trafficused;
    static const char* SIZE_UNITS[6] = {"B", "KB", "MB", "GB", "TB", "PB"};
    double base = get_base_number();
    std::size_t size_idx = 0;
    while (traffic >= base && size_idx < 5) {
        traffic /= base;
        ++size_idx;
    }
    std::string traffic_str;
    if (traffic != 0.0) {
        char buf[512];
        std::snprintf(buf, sizeof buf, "%.1f", traffic);
        std::string num = buf;
        if (std::isnan(traffic)) num = "NaN";
        else if (std::isinf(traffic)) num = traffic > 0 ? "inf" : "-inf";
        traffic_str = lang.Export_TrafficUsed + "=" + num + SIZE_UNITS[size_idx];
    }

    std::string thread_str = cfg.thread_num.empty() ? std::string() : lang.Export_Thread + "=" + cfg.thread_num;

    std::string ping_str;
    if (cfg.contain_ping() && cfg.slavereq.slave)
        ping_str = std::to_string(cfg.slavereq.slave->option.pingAverageOver) + lang.Export_times;
    if (!ping_str.empty()) ping_str = "Ping=" + ping_str;

    return "🧬" + lang.Export_Version + "=" + cfg.app_version + "  " + lang.Export_Backend + "=" + slavename + " " +
           traffic_str + "  " + thread_str + "  " + lang.Export_Sort + "=" + cfg.sort + "  " + lang.Export_TimeUsed +
           "=" + cfg.timeused + "s  " + ping_str + "  " + lang.Export_Filter + "=" + cfg.filter.include + " <-> " +
           cfg.filter.exclude;
}

std::string KoiDraw::footer2_base(std::string_view clock_emoji, std::string_view tz) const {
    std::string export_time = chrono_local_format(cfg.slavereq.task_create_time);
    return std::string(clock_emoji) + lang.Export_timestamp + "=" + export_time + " (" + std::string(tz) + ")";
}

std::string KoiDraw::footer2(std::string_view clock_emoji, std::string_view tz) const {
    std::string base = footer2_base(clock_emoji, tz);
    if (cfg.is_unsafe_backend() && cfg.image.showUnsafeTips) return base + "  " + lang.Export_UntrustedBackendWarning;
    return base + "  " + lang.Export_App;
}

config::Color KoiDraw::hit_color(std::string_view key, std::string_view content) const {
    const bool has_delay_key = has(key, lang.Export_Delay_key) || has(key, "RTT") || has(key, "rtt");
    const bool not_stddev = !has(key, lang.Export_StdDevRtt);
    if (has_delay_key && not_stddev) {
        double rtt = atof(content);
        std::size_t j = sat_sub1(bisect_right(labels(color.delay), rtt));
        return color.delay.at(j);
    }
    if (has(key, lang.Export_Speed_key)) {
        std::string lower = unicode_lowercase(content);
        double speed_v = atof(lower);
        double base = get_base_number();
        if (has(lower, "kb") && speed_v > 0.0) {
            speed_v = 0.0;
        } else if (has(lower, "mb")) {
        } else if (has(lower, "gb")) {
            speed_v *= base;
        } else if (has(lower, "tb")) {
            speed_v *= base * base;
        } else if (has(lower, "pb")) {
            speed_v *= base * base * base;
        } else {
            speed_v = 0.0;
        }
        std::size_t j = sat_sub1(bisect_right(labels(color.speed), speed_v));
        return color.speed.at(j);
    }
    if (has(content, "国创") || has(content, "海外")) return color.ipriskMedium;
    if ((has(content, "解锁") || has(content, "允许") || has(content, "货币")) && !has(content, "待")) return color.yes;
    if (has(content, "失败") || has(content, "禁止") || has(content, "不") || has(content, "无")) return color.no;
    if (has(content, "待解") || has(content, "送中")) return color.wait;
    if (has(content, "N/A")) return color.na;
    if (has(content, "Low")) return color.ipriskLow;
    if (has(content, "Medium")) return color.ipriskMedium;
    if (has(content, "High") && !has(content, "Very")) return color.ipriskHigh;
    if (has(content, "Very")) return color.ipriskVeryHigh;
    if (has(content, "超时") || has(content, "连接错误")) return color.warn;
    config::Color bc;
    if (!color_eq(color.background.script, bc)) return color.background.script;
    if (!color_eq(color.background.speed, bc)) return color.background.speed;
    if (!color_eq(color.background.inbound, bc)) return color.background.inbound;
    if (!color_eq(color.background.outbound, bc)) return color.background.outbound;
    return bc;
}

Canvas KoiDraw::draw_background_canvas() const {
    const auto& b = color.background.script;
    std::uint8_t alphas = alpha_u8(b.alpha);
    Rgb bg = getrgb(b.value);
    const auto w = static_cast<std::uint32_t>(std::max<std::int64_t>(width, 1));
    Canvas img(w, static_cast<std::uint32_t>(std::max<std::int64_t>(height, 1)), {bg[0], bg[1], bg[2], alphas});
    Rgb title = getrgb(color.background.scriptTitle.value);
    const auto band_h = static_cast<std::uint32_t>(std::max<std::int64_t>(cfg.linespace * 2, 1));
    RgbaImage band(w, band_h, Rgba{title[0], title[1], title[2], alphas});
    img.paste(band, 0, 0);
    img.paste(band, 0, height - cfg.linespace * 2);
    return img;
}

Rgb KoiDraw::font_color() const { return getrgb(color.font.value); }

std::string KoiDraw::title() const {
    if (variant == KoiVariant::TopoOutbound) return "出口分析";
    std::string t = cfg.image.title + " - " + cfg.slavereq.task_name;
    if (!cfg.slavereq.task_site.empty()) t += " | " + cfg.slavereq.task_site;
    return t;
}

TextOpts KoiDraw::text_options(std::int64_t frame_index) const {
    TextOpts opts;
    opts.emoji_source = &emoji_source;
    opts.font_offset_y = cfg.image.fontOffsetY;
    opts.emoji_offset_x = 0;
    opts.emoji_offset_y = cfg.image.emojiOffsetY;
    opts.invert_emoji = cfg.image.invert;
    opts.frame_index = frame_index;
    return opts;
}

void KoiDraw::fit_rows() {
    std::int64_t tallest = 0;
    {
        const TextOpts opts = text_options(-1);
        auto measure = [&](std::string_view text) {
            const std::int64_t h = Canvas::is_health_status(text)
                                       ? std::clamp<std::int64_t>(font.size(), 12, 96) * 2 / 3
                                       : metrics_.height(text, font, opts);
            tallest = std::max(tallest, h);
        };
        measure(title());
        measure("100%");
        if (!cfg.no_footer) {
            measure(footer1());
            measure(footer2(cfg.clock_emoji(), cfg.tz_name()));
        }
        for (const auto& key : header_labels()) measure(key);
        for (const auto& [key, cells] : info.entries()) {
            if (key == lang.Export_SpeedPerSecond || key == lang.Export_UpSpeedPerSecond) continue;
            if (is_pro && key == lang.Export_Backend) {
                for (const auto& name : slave_names) measure(name);
                continue;
            }
            for (const auto& cell : cells) {
                if (cell.nested && is_pro) {
                    for (const auto& value : cell.items) measure(value);
                } else {
                    measure(cell.display());
                }
            }
        }
    }
    if (cfg.image.logo && info.get(lang.Export_Type)) tallest = std::max(tallest, cfg.logosize * 3 / 2);
    if (emoji_enable && info.get(lang.Export_Stack)) tallest = std::max<std::int64_t>(tallest, 25);
    cfg.linespace = std::max(cfg.linespace, tallest + 4);
    height = get_height();
}

void KoiDraw::draw_info(Canvas& img) const {
    const std::string t = title();
    const std::int64_t x = get_mid(0, width, t);
    const std::int64_t ls = cfg.linespace;
    draw_content(img, x, ls / 2, t, -1);
    if (!cfg.no_footer) {
        const std::string f2 = footer2(cfg.clock_emoji(), cfg.tz_name());
        draw_content(img, 10, height - 2 * ls + ls / 2, footer1(), -1);
        draw_content(img, 10, height - ls + ls / 2, f2, -1);
    }
}

std::vector<std::string> KoiDraw::header_labels() const {
    std::vector<std::string> key_list = get_key_list();
    for (auto& k : key_list) {
        if (k == lang.Export_Http_s_Delay) {
            if (cfg.slavereq.ping_url.empty())
                k = "HTTP?延迟";
            else if (cfg.slavereq.ping_url_startswith_https())
                k = lang.Export_HttpsDelay;
            else
                k = lang.Export_HttpDelay;
            break;
        }
    }
    return key_list;
}

void KoiDraw::draw_label(Canvas& img) const {
    std::int64_t start = 0;
    const std::int64_t ls = cfg.linespace;
    const std::vector<std::string> keys = header_labels();
    for (std::size_t i = 0; i < keys.size() && i < width_list.size(); ++i) {
        const std::int64_t x = get_mid(start, start + width_list[i], keys[i]);
        draw_content(img, x, ls + ls / 2, keys[i], -1);
        start += width_list[i];
    }
}

void KoiDraw::draw_content(Canvas& img, std::int64_t x, std::int64_t center, std::string_view content,
                           std::int64_t frame_index) const {
    const TextOpts opts = text_options(frame_index);
    const std::int64_t size = std::clamp<std::int64_t>(font.size(), 12, 96);
    if (img.draw_health_status(x, center - size / 2 + opts.emoji_offset_y, content, size)) return;
    img.draw_centered(x, center, content, font_color(), font, opts, metrics_);
}

void KoiDraw::draw_line_koi(Canvas& img) const {
    const std::int64_t ls = cfg.linespace;
    Rgb xline = getrgb(cfg.xline_c);
    for (std::int64_t t = 0; t < static_cast<std::int64_t>(cfg.basedata_num) + 3; ++t)
        img.line(0, ls * (t + 1), width, ls * (t + 1), 3, xline);
    img.line(0, height - ls, width, height - ls, 3, xline);
    if (width_list.size() < 2) return;
    std::int64_t start_x = width_list[0] + width_list[1];
    std::int64_t n = cfg.contain_geo() ? 2 : 3;
    for (std::size_t i = 2; i < width_list.size(); ++i) {
        img.line(start_x, ls, start_x, height - ls * n, 2, getrgb(cfg.yline_c));
        start_x += width_list[i];
    }
}

void KoiDraw::draw_speed_block(Canvas& img, std::int64_t start_x, std::int64_t start_y,
                               const std::vector<double>& speed_v_list) const {
    double resize = 1.0;
    auto f = config::speed_format_from_str(cfg.image.speedFormat);
    if (f == config::SPEED_FORMAT_BIT_DECIMAL || f == config::SPEED_FORMAT_BIT_BINARY) resize = 8.0;
    double max_speed = 0.0;
    for (double v : speed_v_list) max_speed = std::fmax(max_speed, v);
    double plain_speed = 50.0 * resize;
    std::vector<double> speed_interval = labels(color.speed);
    std::int64_t x = start_x;
    for (double speed_v : speed_v_list) {
        std::int64_t ratio_height = max_speed < plain_speed ? as_i64(double(cfg.linespace) * speed_v / plain_speed)
                                                            : as_i64(double(cfg.linespace) * speed_v / max_speed);
        if (ratio_height > cfg.linespace) ratio_height = cfg.linespace;
        std::int64_t y = start_y + (cfg.linespace - ratio_height);
        std::size_t j = sat_sub1(bisect_right(speed_interval, speed_v));
        const auto& c = color.speed.at(j);
        img.draw_block(x, y, cfg.speed_block_width, ratio_height, getrgb(c.value), getrgb(c.end_color),
                       alpha_u8(c.alpha), end_color_flag);
        x += cfg.speed_block_width;
    }
}

void KoiDraw::draw_block(Canvas& img, std::int64_t t, const std::vector<std::string>& key_list,
                         const std::vector<std::int64_t>& wl, const Value& style_map) const {
    const std::int64_t ls = cfg.linespace;
    if (key_list.size() < 3) return;
    std::int64_t x = wl[0] + wl[1];
    for (std::size_t i = 2; i < key_list.size(); ++i) {
        const std::string& key = key_list[i];
        CellValue content = CellValue::make_scalar("");
        if (const auto* col = info.get(key))
            if (static_cast<std::size_t>(t) < col->size()) content = (*col)[static_cast<std::size_t>(t)];
        std::string content_str = content.display();
        if (key == lang.Export_SpeedPerSecond || key == lang.Export_UpSpeedPerSecond) {
            if (const auto* list = content.as_nested()) {
                std::vector<double> speeds;
                for (const auto& s : *list)
                    if (auto v = safe_atof(s)) speeds.push_back(*v);
                draw_speed_block(img, x, ls * (t + 2), speeds);
            }
        } else {
            config::Color c = hit_color(key, content_str);
            c = color_resolver::resolve_background_color(style_map, key, static_cast<std::size_t>(t), c, std::nullopt);
            img.draw_block(x, ls * (t + 2), wl.at(i), ls, getrgb(c.value), getrgb(c.end_color), alpha_u8(c.alpha),
                           end_color_flag);
        }
        x += wl.at(i);
    }
}

void KoiDraw::draw_percent(Canvas& img) const {
    const auto& wis = width_list;
    std::vector<std::string> ignore;
    const auto* pi = allinfo.get("percent_ignore");
    if (pi && !pi->empty()) {
        ignore = string_list(pi->front());
    } else {
        ignore = {primarykey,
                  lang.Export_Index,
                  lang.Export_Type,
                  lang.Export_AvgSpeed,
                  lang.Export_SpeedPerSecond,
                  lang.Export_MaxSpeed,
                  lang.Export_Http_s_Delay,
                  lang.Export_TlsRtt,
                  lang.Export_DelayRtt,
                  lang.Export_HttpDelay};
    }
    std::vector<std::string> key_list = get_key_list();
    auto stats = unlock_stats(info);
    std::int64_t h = get_height();
    const std::int64_t ls = cfg.linespace;
    std::int64_t y = h - ls * 3;
    std::int64_t start = 0;
    for (std::size_t i = 0; i < key_list.size(); ++i) {
        const std::string& key = key_list[i];
        if (std::find(ignore.begin(), ignore.end(), key) != ignore.end()) {
            start += wis.at(i);
            continue;
        }
        std::int64_t unlocked = 0;
        for (const auto& [k, pairs] : stats)
            if (k == key) {
                for (const auto& [k0, n] : pairs)
                    if (k0 == "解锁") {
                        unlocked = n;
                        break;
                    }
                break;
            }
        double raw_percent = cfg.basedata_num > 0 ? double(unlocked) / double(cfg.basedata_num) : 0.0;
        std::int64_t percent = as_i64(raw_percent * 100.0);
        if (percent == 0) {
            start += wis.at(i);
            continue;
        }
        std::string percent_str = std::to_string(percent) + "%";
        std::int64_t x = get_mid(start, start + wis.at(i), percent_str);
        img.draw_block(start, y, wis.at(i), as_i64(raw_percent * double(ls)), getrgb(color.yes.value),
                       getrgb(color.yes.end_color), alpha_u8(color.yes.alpha), end_color_flag);
        draw_content(img, x, y + ls / 2, percent_str, -1);
        start += wis.at(i);
    }
}

void KoiDraw::draw_stack(Canvas& img, std::int64_t w, std::int64_t t, const std::string& key) const {
    const std::int64_t ls = cfg.linespace;
    std::string content = cell_str(key, t);
    RgbaImage stack4 = load_stack_image("4.png");
    RgbaImage stack6 = load_stack_image("6.png");
    RgbaImage stack_no = load_stack_image("no.png");
    const RgbaImage* paste = &stack_no;
    if (content == "4") {
        paste = &stack4;
    } else if (content == "6") {
        paste = &stack6;
    } else if (content == "46") {
        img.paste(stack4, w + (40 - 25) / 2 + 20, ls * (t + 2) + (ls - 25) / 2);
        img.paste(stack6, w + (40 - 25) / 2 + 60, ls * (t + 2) + (ls - 25) / 2);
        return;
    }
    img.paste(*paste, w + (40 - 25) / 2 + 30, ls * (t + 2) + (ls - 25) / 2);
}

RgbaImage KoiDraw::load_stack_image(std::string_view name) const {
    std::filesystem::path path = cfg.resources_dir / "image" / std::string(name);
    auto asset = image_asset(path);
    if (!asset)
        throw Error(Error::Kind::Io, "文件读写失败 " + path.string() + ": 栈图标解码失败", "栈图标解码失败");
    return *resized_asset(asset, 25, 25);
}

std::shared_ptr<const RgbaImage> KoiDraw::logo_for(logo::LogoKind kind, const std::string& background, bool is_ssr,
                                                   std::int64_t logosize) const {
    using Key = std::tuple<int, std::string, bool, std::int64_t>;
    static std::mutex mu;
    static std::map<Key, std::shared_ptr<const RgbaImage>> cache;
    Key key{static_cast<int>(kind), background, is_ssr, logosize};
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    const auto size = static_cast<std::uint32_t>(std::max<std::int64_t>(logosize, 1));
    std::shared_ptr<const RgbaImage> resized;
    if (kind == logo::LogoKind::Sudoku) {
        // The plane is rendered at the cell size; it needs no cache file.
        resized = std::make_shared<const RgbaImage>(logo::render_sudoku(size));
    } else {
        RgbaImage full;
        try {
            full = logo::draw(kind, cfg.resources_dir, std::string_view(background), is_ssr);
        } catch (const std::exception&) {
            return nullptr;
        }
        resized = std::make_shared<const RgbaImage>(logo::raster::resize_lanczos(full, size, size));
    }
    std::lock_guard<std::mutex> lock(mu);
    cache[key] = resized;
    return resized;
}

void draw_type_cell(const KoiDraw& d, Canvas& img, std::int64_t width, std::int64_t col_width, double y_idx,
                    const std::string& content, std::int64_t frame_index) {
    const std::int64_t ls = d.cfg.linespace;
    std::int64_t logosize = d.cfg.logosize;
    const std::string& display_text = content;
    std::string content_lower = unicode_lowercase(content);
    std::string bg_color =
        d.color.background.script.value.empty() ? d.color.background.speed.value : d.color.background.script.value;
    std::shared_ptr<const RgbaImage> logo_img;
    if (d.cfg.image.logo) {
        if (auto resolved = logo::resolve(content_lower)) {
            if (resolved->second != 1.0) logosize = as_i64(double(logosize) * resolved->second);
            logo_img = d.logo_for(resolved->first, bg_color, content_lower == "shadowsocksr", logosize);
        }
    }
    std::int64_t x;
    if (logo_img) {
        std::int64_t paste_y = as_i64(y_idx * double(ls) + double(ls - logosize) / 2.0);
        std::int64_t logo_x = d.get_mid(width, width + col_width, display_text);
        img.alpha_composite(*logo_img, logo_x - logosize / 2, paste_y);
        x = d.get_mid(width + logosize + 10, width + col_width, display_text);
    } else {
        x = d.get_mid(width, width + col_width, display_text);
    }
    d.draw_content(img, x, as_i64(double(ls) * y_idx) + ls / 2, display_text, frame_index);
}

void KoiDraw::draw_type(Canvas& img, std::int64_t w, std::size_t i2, double y_idx, const std::string& content,
                        std::int64_t frame_index) const {
    std::int64_t col_width = i2 < width_list.size() ? width_list[i2] : 0;
    draw_type_cell(*this, img, w, col_width, y_idx, content, frame_index);
}

std::string KoiDraw::cell_str(const std::string& key, std::int64_t t) const {
    const auto* col = info.get(key);
    if (!col || t < 0 || static_cast<std::size_t>(t) >= col->size()) return {};
    return (*col)[static_cast<std::size_t>(t)].display();
}

Canvas KoiDraw::render_frame(std::int64_t frame_index) const {
    if (variant == KoiVariant::TopoOutbound) return render_topo_outbound();
    return render_koi(frame_index);
}

Canvas KoiDraw::render_koi(std::int64_t frame_index) const {
    const std::int64_t ls = cfg.linespace;
    const std::int64_t half = ls / 2;
    const auto& wl = width_list;
    std::vector<std::string> key_list = get_key_list();

    Canvas img = draw_background_canvas();
    draw_info(img);
    draw_label(img);

    // Parsed once per image, not once per row (upstream f968e88 does the same).
    const Value style_map = cfg.contain_geo() ? Value() : style_map_of(allinfo);
    for (std::int64_t t = 0; t < static_cast<std::int64_t>(cfg.basedata_num); ++t) {
        if (!cfg.contain_geo()) draw_block(img, t, key_list, wl, style_map);
        std::string idx_str = std::to_string(t + 1);
        std::int64_t x = get_mid(0, wl.at(0), idx_str);
        draw_content(img, x, ls * (t + 2) + half, idx_str, -1);
        const std::string text = basedata.at(static_cast<std::size_t>(t)).display();
        if (cfg.contain_geo())
            draw_content(img, wl[0] + 40, ls * (t + 2) + half, text, -1);
        else
            draw_content(img, wl[0] + 10, ls * (t + 2) + half, text, frame_index);

        if (key_list.size() < 3 || wl.size() < 2) continue;
        std::int64_t w = wl[0] + wl[1];
        for (std::size_t i2 = 2; i2 < key_list.size(); ++i2) {
            const std::string& t2 = key_list[i2];
            if (t2 == lang.Export_SpeedPerSecond || t2 == lang.Export_UpSpeedPerSecond) {
                w += wl.at(i2);
                continue;
            }
            if (t2 == lang.Export_Type) {
                draw_type(img, w, i2, double(t + 2), cell_str(t2, t), frame_index);
            } else if (t2 == lang.Export_Stack && emoji_enable) {
                draw_stack(img, w, t, t2);
            } else {
                std::string content = cell_str(t2, t);
                std::int64_t cx = get_mid(w, w + wl.at(i2), content);
                draw_content(img, cx, ls * (t + 2) + half, content, frame_index);
            }
            w += wl.at(i2);
        }
    }

    if (!cfg.contain_geo()) draw_percent(img);
    draw_line_koi(img);
    draw_watermark(img);
    return img;
}

std::tuple<double, bool, bool> KoiDraw::merge_info(const std::vector<CellValue>& value_list, std::size_t idx) const {
    return merge_info(displays(value_list), idx);
}

std::tuple<double, bool, bool> KoiDraw::merge_info(const std::vector<std::string>& shown, std::size_t idx) const {
    auto [left, right] = count_continuous(shown, idx);
    if (left == 0 && right == 0) {
        bool ok = idx < shown.size() && !shown[idx].empty();
        return {0.0, ok, true};
    }
    if (left == right) return {0.0, true, false};
    if (left + 1 == right) return {double(cfg.linespace) / 2.0, true, false};
    if (right == 0) return {0.0, false, true};
    return {0.0, false, false};
}

Canvas KoiDraw::render_topo_outbound() const {
    const std::int64_t ls = cfg.linespace;
    const std::int64_t half = ls / 2;
    const auto& wl = width_list;
    std::vector<std::string> key_list = get_key_list();
    std::vector<std::string> no_merge_cols;
    if (const auto* col = allinfo.get("_no_merge_cols"); col && !col->empty()) no_merge_cols = string_list(col->front());
    auto no_merge = [&](const std::string& k) {
        return std::find(no_merge_cols.begin(), no_merge_cols.end(), k) != no_merge_cols.end();
    };

    RgbaImage stack4 = load_stack_image("4.png");
    RgbaImage stack6 = load_stack_image("6.png");
    RgbaImage stack_no = load_stack_image("no.png");

    ColumnTexts texts;
    Canvas img = draw_background_canvas();
    draw_info(img);
    draw_label(img);

    Rgb xline = getrgb(cfg.xline_c);
    img.line(0, ls, width, ls, 3, xline);
    img.line(0, ls * 2, width, ls * 2, 3, xline);
    img.line(0, height - ls, width, height - ls, 3, xline);

    for (std::int64_t t = 0; t < static_cast<std::int64_t>(cfg.basedata_num); ++t) {
        const auto tu = static_cast<std::size_t>(t);
        std::string idx_str = std::to_string(t + 1);
        std::int64_t x = get_mid(0, wl.at(0), idx_str);
        draw_content(img, x, ls * (t + 2) + half, idx_str, -1);
        img.line(0, ls * (t + 3), 140, ls * (t + 3), 3, xline);
        if (cfg.contain_geo()) {
            auto [ofs_y, ok, is_draw_line] = merge_info(texts.displays(basedata), tu);
            std::int64_t geo_x = get_mid(wl[0] + 100, wl.at(1), basedata.at(tu).display()) + 20;
            if (ok) draw_content(img, geo_x, ls * (t + 2) + half + as_i64(ofs_y), basedata[tu].display(), -1);
            if (is_draw_line) img.line(140, ls * (t + 3), wl[0] + 140, ls * (t + 3), 3, xline);
        } else {
            draw_content(img, wl[0] + 10, ls * (t + 2) + half, basedata.at(tu).display(), -1);
        }

        std::int64_t w = wl.at(0) + wl.at(1);
        if (key_list.size() < 3) continue;
        for (std::size_t i2 = 2; i2 < key_list.size(); ++i2) {
            const std::string& t2 = key_list[i2];
            if (t2 == lang.Export_SpeedPerSecond) {
                w += wl.at(i2);
                continue;
            }
            if (t2 == lang.Export_Stack && emoji_enable) {
                std::string content = cell_str(t2, t);
                std::int64_t py = (t + 2) * ls + (ls - 25) / 2;
                if (content == "4") {
                    img.paste(stack4, w + (40 - 25) / 2 + 35, py);
                } else if (content == "6") {
                    img.paste(stack6, w + (40 - 25) / 2 + 35, py);
                } else if (content == "46") {
                    img.paste(stack4, w + (40 - 25) / 2 + 15, py);
                    img.paste(stack6, w + (40 - 25) / 2 + 55, py);
                } else {
                    img.paste(stack_no, w + (40 - 25) / 2 + 35, py);
                }
                img.line(w, ls * (t + 3), w + wl.at(i2), ls * (t + 3), 3, xline);
            } else {
                std::string ct = cell_str(t2, t);
                if (no_merge(t2)) {
                    std::int64_t cx = t2 != lang.Export_NodeName ? get_mid(w, w + wl.at(i2), ct) : w + 20;
                    draw_content(img, cx, ls * (t + 2) + half, ct, -1);
                    img.line(w, ls * (t + 3), w + wl.at(i2), ls * (t + 3), 3, xline);
                    w += wl.at(i2);
                    continue;
                }
                static const std::vector<CellValue> empty;
                const auto* colp = info.get(t2);
                const auto& shown = texts.displays(colp ? *colp : empty);
                auto [ofs_y, ok, is_draw_line] = merge_info(shown, tu);
                if (t2 == lang.Export_Cluster) {
                    auto [left, right] = count_continuous(shown, tu);
                    ct = std::to_string(left + right + 1);
                }
                if (ok) {
                    std::int64_t cx = t2 != lang.Export_NodeName ? get_mid(w, w + wl.at(i2), ct) : w + 20;
                    draw_content(img, cx, ls * (t + 2) + half + as_i64(ofs_y), ct, -1);
                }
                if (is_draw_line) img.line(w, ls * (t + 3), w + wl.at(i2), ls * (t + 3), 3, xline);
            }
            w += wl.at(i2);
        }
    }

    draw_line_topo_outbound(img);
    draw_watermark(img);
    return img;
}

void KoiDraw::draw_line_topo_outbound(Canvas& img) const {
    const std::int64_t ls = cfg.linespace;
    Rgb yline = getrgb(cfg.yline_c);
    if (width_list.size() < 2) return;
    std::int64_t start_x = width_list[0] + width_list[1];
    for (std::size_t i = 2; i < width_list.size(); ++i) {
        img.line(start_x, ls, start_x, height - ls * 2, 3, yline);
        start_x += width_list[i];
    }
}

void KoiDraw::draw_watermark(Canvas& img) const {
    const auto& wm = cfg.image.watermark;
    if (!wm.enable) return;
    std::string text = wm.text;
    if (wm.trace) text += " UID:" + (cfg.slavereq.task_creator ? std::to_string(*cfg.slavereq.task_creator) : "None");
    if (wm.shadow) return;
    KoiFont wm_font = font.with_size(wm.size);
    auto [bw, bh] = wm_font.text_bbox_bottom_right(text);
    const auto wm_width = static_cast<std::uint32_t>(std::max<std::int64_t>(bw, 1));
    const auto wm_height = static_cast<std::uint32_t>(std::max<std::int64_t>(bh, 1));
    Rgb rgb{0, 0, 0};
    if (auto hex = localization::color::parse(wm.color.value)) {
        std::string_view b = *hex;
        while (!b.empty() && b.front() == '#') b.remove_prefix(1);
        std::uint32_t v = 0;
        bool okv = !b.empty() && b.size() <= 8;
        for (char c : b) {
            int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d < 0) {
                okv = false;
                break;
            }
            v = v * 16 + static_cast<std::uint32_t>(d);
        }
        if (okv) rgb = {static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)};
    }
    Canvas tc(RgbaImage(wm_width, wm_height));
    tc.draw_str_rgba(0, 0, text, rgb, alpha_u8(wm.alpha), wm_font, wm_font.ascent());
    RgbaImage rotated = rotate_bilinear(tc.image(), static_cast<float>(wm.angle), Rgba{0, 0, 0, 0});

    Canvas marks(static_cast<std::uint32_t>(std::max<std::int64_t>(width, 1)),
                 static_cast<std::uint32_t>(std::max<std::int64_t>(height, 1)), Rgba{255, 255, 255, 0});
    std::int64_t x = width / 2 - static_cast<std::int64_t>(rotated.width) / 2;
    std::int64_t row_spacing = std::max<std::int64_t>(wm.row_spacing, 0);
    std::int64_t y = wm.start_y;
    while (true) {
        marks.paste(rotated, x, y);
        y += static_cast<std::int64_t>(rotated.height) + row_spacing;
        if (y >= height) break;
    }
    // Composite the watermark over the finished report.
    overlay(img.image(), marks.image(), 0, 0);
}

KoiDraw::Rendered KoiDraw::render_png() const {
    Canvas canvas = render();
    finalize_tail(canvas, cfg.image.invert, cfg.image.compress);
    std::pair<std::uint32_t, std::uint32_t> size{canvas.width(), canvas.height()};
    return {canvas.report_png(cfg.image.cornerRadius), size};
}

}  // namespace koipy::exporter
