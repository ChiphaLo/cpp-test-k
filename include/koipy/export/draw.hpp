// Ports of utils/src/export/{config,koi_draw,pro,mod}.rs: report settings,
// localized labels, and the result and topology table renderers.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "koipy/config/model.hpp"
#include "koipy/export/canvas.hpp"
#include "koipy/export/emoji.hpp"
#include "koipy/export/font.hpp"
#include "koipy/export/logo.hpp"
#include "koipy/export/table.hpp"
#include "koipy/value.hpp"

namespace koipy::localization {
class LanguagePack;
}

namespace koipy::exporter {

// config.rs
struct DrawFilter {
    std::string include;
    std::string exclude;
};

struct SlaveReqView {
    std::optional<config::MiaoSpeedSlave> slave;
    std::vector<config::MiaoSpeedSlave> slaves;
    std::string task_name;
    std::string task_site;
    std::optional<std::int64_t> task_creator;
    double task_create_time = 0.0;
    bool contain_geo = false;
    bool contain_ping = false;
    bool slave_ready = false;
    std::string ping_url;

    bool ping_url_startswith_https() const { return ping_url.rfind("https", 0) == 0; }
};

struct DrawConfig {
    std::size_t basedata_num = 0;
    DrawFilter filter;
    std::int64_t frontsize = 38;
    std::int64_t logosize = 30;
    std::int64_t linespace = 65;
    std::string xline_c = "#E1E1E1";
    std::string yline_c = "#EAEAEA";
    std::string timeused = "undefined";
    double trafficused = 0.0;
    std::string sort = "undefined";
    std::string slave_version;
    std::string thread_num;
    std::int64_t last_index_compensation = 0;
    std::int64_t speed_block_width = 20;
    bool no_footer = false;
    bool no_unlocked_stats = false;
    config::ImageCfg image;
    SlaveReqView slavereq;
    std::filesystem::path resources_dir = "./resources";
    std::string app_version;  // defaults to koipy::VERSION
    std::optional<std::string> clock_emoji_override;
    std::optional<std::string> tz_override;

    DrawConfig();
    std::string clock_emoji() const;
    std::string tz_name() const;
    DrawConfig& set_image_cfg(config::ImageCfg cfg);
    bool is_unsafe_backend() const;
    bool contain_geo() const { return slavereq.contain_geo; }
    bool contain_ping() const { return slavereq.contain_ping; }
};

#define KOIPY_EXPORT_LANG_FIELDS(X) \
    X(Export_Mutil_Backend, "集群后端") \
    X(Export_Sort, "排序") \
    X(Export_TrafficUsed, "消耗流量") \
    X(Export_TimeUsed, "耗时") \
    X(Export_Thread, "线程") \
    X(Export_Version, "版本") \
    X(Export_Backend, "后端") \
    X(Export_Filter, "过滤器") \
    X(Export_App, "测试结果仅供参考，以实际情况为准") \
    X(Export_UntrustedBackendWarning, "🤖🔀👂🕵️🔀🖥️ 主端与后端的通信处于不可信环境，中间人攻击成为可能") \
    X(Export_Type, "类型") \
    X(Export_Cluster, "簇") \
    X(Export_Stack, "栈") \
    X(Export_SpeedPerSecond, "每秒速度") \
    X(Export_UpSpeedPerSecond, "每秒上行速度") \
    X(Export_NodeName, "节点名称") \
    X(Export_times, "次") \
    X(Export_Index, "序号") \
    X(Export_Delay_key, "延迟") \
    X(Export_HttpsDelay, "HTTPS延迟") \
    X(Export_HttpDelay, "HTTP延迟") \
    X(Export_Http_s_Delay, "HTTP(S)延迟") \
    X(Export_AvgSpeed, "平均速度") \
    X(Export_UpAvgSpeed, "平均上行速度") \
    X(Export_MaxSpeed, "最大速度") \
    X(Export_UpMaxSpeed, "最大上行速度") \
    X(Export_DelayRtt, "延迟RTT") \
    X(Export_TlsRtt, "TLS RTT") \
    X(Export_Speed_key, "速度") \
    X(Export_StdDevRtt, "标准差") \
    X(Export_UDPType, "UDP类型") \
    X(Export_MaxRtt, "MAX RTT") \
    X(Export_MaxHttp, "MAX HTTP") \
    X(Export_RttStdDev, "RTT标准差") \
    X(Export_HttpStdDev, "HTTP标准差") \
    X(Export_TotalRtt, "总RTT") \
    X(Export_TotalHttp, "总HTTP") \
    X(Export_HttpStatusCode, "HTTP状态码") \
    X(Export_PacketLoss, "丢包率") \
    X(Export_Hijack, "测速劫持") \
    X(Export_Hijack_True, "✅未劫持") \
    X(Export_Hijack_False, "❌被劫持") \
    X(Export_ProtocolNotSupported, "协议不支持") \
    X(Export_Region, "地区") \
    X(Export_Entrance, "入口") \
    X(Export_timestamp, "测试时间")

struct ExportLang {
#define KOIPY_X(name, def) std::string name = def;
    KOIPY_EXPORT_LANG_FIELDS(KOIPY_X)
#undef KOIPY_X

    // Reads "Export-<Field>" keys, keeping the default for missing ones.
    static ExportLang from_pack(const localization::LanguagePack& pack);
};

// koi_draw.rs
struct ColorStop {
    double label;
    const char* value;
};
extern const std::vector<ColorStop> DEFAULT_SPEED_COLOR;
extern const std::vector<ColorStop> DEFAULT_DELAY_COLOR;

enum class KoiVariant { Koi, TopoInbound, TopoOutbound };

std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::int64_t>>>> unlock_stats(
    const InfoTable& info);
std::size_t bisect_right(const std::vector<double>& sorted, double x);
std::string clock_emoji_now();
std::string local_tz_name();
// "%Y-%m-%dT%H:%M:%S" in local time (TZ).
std::string chrono_local_format(double timestamp);
Value style_map_of(const InfoTable& allinfo);
std::optional<double> safe_atof(std::string_view s);
std::vector<double> pro_speed_samples(std::string_view s);

class KoiDraw {
public:
    // Throws Error::draw when allinfo lacks the primary key column.
    KoiDraw(KoiVariant variant, std::string_view primarykey, InfoTable allinfo, DrawConfig cfg, ExportLang lang,
            KoiFont font, std::optional<std::size_t> pro_slave_count = std::nullopt);

    DrawConfig cfg;
    ExportLang lang;
    KoiVariant variant;
    std::string primarykey;
    std::vector<CellValue> basedata;
    InfoTable allinfo;
    InfoTable info;
    bool emoji_enable = false;
    EmojiSource emoji_source;
    bool end_color_flag = false;
    config::ColorCfg color;
    KoiFont font;
    std::int64_t width = 0;
    std::vector<std::int64_t> width_list;
    std::int64_t height = 0;
    bool is_pro = false;
    std::size_t pro_slave_count = 1;
    std::vector<std::string> slave_names;

    std::int64_t text_width(std::string_view text) const { return font.text_width(text); }
    std::vector<std::string> get_key_list() const { return info.keys(); }
    std::int64_t calc_block(const std::string& key);
    std::vector<std::int64_t> key_width_list();
    std::int64_t get_height() const;
    std::int64_t get_basedata_width() const;
    std::pair<std::int64_t, std::vector<std::int64_t>> get_width(std::int64_t compensation);
    std::int64_t get_mid(std::int64_t start_x, std::int64_t end_x, std::string_view text) const;
    std::string footer1() const;
    std::string footer2_base(std::string_view clock_emoji, std::string_view tz) const;
    std::string footer2(std::string_view clock_emoji, std::string_view tz) const;
    config::Color hit_color(std::string_view key, std::string_view content) const;

    Canvas draw_background_canvas() const;
    std::string title() const;
    std::vector<std::string> header_labels() const;
    TextOpts text_options(std::int64_t frame_index) const;
    // Grows linespace to fit the tallest cell and both grid borders, then sets height.
    void fit_rows();
    void draw_info(Canvas& img) const;
    void draw_label(Canvas& img) const;
    // Draws one cell's content centered vertically on `center`.
    void draw_content(Canvas& img, std::int64_t x, std::int64_t center, std::string_view content,
                      std::int64_t frame_index) const;
    void draw_speed_block(Canvas& img, std::int64_t start_x, std::int64_t start_y,
                          const std::vector<double>& speed_v_list) const;
    RgbaImage load_stack_image(std::string_view name) const;
    std::shared_ptr<const RgbaImage> logo_for(logo::LogoKind kind, const std::string& background, bool is_ssr,
                                              std::int64_t logosize) const;
    void draw_watermark(Canvas& img) const;
    std::tuple<double, bool, bool> merge_info(const std::vector<CellValue>& value_list, std::size_t idx) const;
    // As above, from the column's display() texts.
    std::tuple<double, bool, bool> merge_info(const std::vector<std::string>& displays, std::size_t idx) const;

    Canvas render() const { return render_frame(-1); }
    // frame_index >= 0 colors the body text per character (animation frames).
    Canvas render_frame(std::int64_t frame_index) const;

    struct Rendered {
        std::vector<std::uint8_t> png;
        std::pair<std::uint32_t, std::uint32_t> size;
    };
    // Renders, applies invert/compress and the rounded corners, encodes PNG.
    Rendered render_png() const;

private:
    double get_base_number() const;
    Rgb font_color() const;
    std::size_t speed_block_count(const CellValue& cell) const;
    std::int64_t matrix_width_cells(const std::vector<CellValue>& col) const;
    std::vector<bool> fixed_width_columns() const;
    void draw_line_koi(Canvas& img) const;
    void draw_block(Canvas& img, std::int64_t t, const std::vector<std::string>& key_list,
                    const std::vector<std::int64_t>& width_list, const Value& style_map) const;
    void draw_percent(Canvas& img) const;
    void draw_stack(Canvas& img, std::int64_t width, std::int64_t t, const std::string& key) const;
    void draw_type(Canvas& img, std::int64_t width, std::size_t i2, double y_idx, const std::string& content,
                   std::int64_t frame_index) const;
    Canvas render_koi(std::int64_t frame_index) const;
    Canvas render_topo_outbound() const;
    void draw_line_topo_outbound(Canvas& img) const;
    std::string cell_str(const std::string& key, std::int64_t t) const;

    mutable TextMetrics metrics_;
};

// Draws a protocol name with its logo (shared by KoiDraw and ProDraw).
void draw_type_cell(const KoiDraw& d, Canvas& img, std::int64_t width, std::int64_t col_width, double y_idx,
                    const std::string& content, std::int64_t frame_index);

// pro.rs
enum class ProVariant { KoiPro, TopoInboundPro, TopoOutboundPro };

class ProDraw {
public:
    ProDraw(ProVariant variant, std::string_view primarykey, InfoTable allinfo, DrawConfig cfg, ExportLang lang,
            KoiFont font, std::vector<std::string> slave_names);

    KoiDraw inner;
    std::vector<std::string> slave_names;
    std::size_t slave_count;
    ProVariant variant;

    std::string backend_key() const { return inner.lang.Export_Backend; }
    std::tuple<double, bool, bool> merge_pos(const std::vector<CellValue>& value_list, std::size_t idx) const;
    std::tuple<double, bool, bool> merge_pos_pro(const std::vector<CellValue>& value_list, std::size_t idx) const;
    // As above, from the column's display() / pick_compare() texts.
    std::tuple<double, bool, bool> merge_pos(const std::vector<std::string>& displays, std::size_t idx) const;
    std::tuple<double, bool, bool> merge_pos_pro(const std::vector<std::string>& compares, std::size_t idx) const;
    Canvas render() const;
    Canvas render_koi_pro() const;
    Canvas render_topo_pro(bool outbound) const;
    // Inverts when configured, never palette-reduces, then rounds corners.
    KoiDraw::Rendered render_png() const;

private:
    CellValue cell(const std::string& key, std::size_t t) const;
    std::vector<std::string> as_list(const CellValue& content) const;
    void draw_content(Canvas& img, std::int64_t x, std::int64_t center, std::string_view content) const;
    void draw_line_pro(Canvas& img) const;
    void draw_line_koi_pro(Canvas& img) const;
    void draw_line_topo_pro(Canvas& img, bool outbound) const;
    void draw_block_koi_pro(Canvas& img, std::size_t t, const std::vector<std::string>& key_list,
                            const std::vector<std::int64_t>& width_list, const Value& style_map) const;
};

struct Composed {
    Canvas canvas;
    std::pair<std::uint32_t, std::uint32_t> size;
};

struct TopoDraw {
    static Composed render(const DrawConfig& config, const ExportLang& lang, const KoiFont& font,
                           const InfoTable& inbound, const InfoTable& outbound);
};

struct TopoDrawPro {
    // Throws Error::draw("No inbound data provided.") for an empty inbound table.
    static Composed render(const DrawConfig& config, const ExportLang& lang, const KoiFont& font,
                           const InfoTable& inbound, const InfoTable& outbound,
                           const std::vector<std::string>& slave_names);
};

bool topo_multi_flat(const InfoTable& t);

// mod.rs finalize_tail.
void finalize_tail(Canvas& canvas, bool invert, bool compress);

}  // namespace koipy::exporter
