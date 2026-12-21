// Port of utils/src/export/pro.rs: multi-backend (Pro) result and topology
// tables, and the composed topology reports.
#include <algorithm>
#include <cmath>
#include <limits>

#include "koipy/error.hpp"
#include "koipy/export/draw.hpp"

#include "column_texts.hpp"

namespace koipy::exporter {

namespace {

std::int64_t as_i64(double v) {
    if (std::isnan(v)) return 0;
    if (v >= 9223372036854775807.0) return std::numeric_limits<std::int64_t>::max();
    if (v <= -9223372036854775808.0) return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(v);
}

std::uint8_t alpha_u8(std::int64_t a) { return static_cast<std::uint8_t>(std::clamp<std::int64_t>(a, 0, 255)); }

std::string pick_representative(const CellValue& v, const std::string& def) {
    auto r = v.pick_representative();
    return r ? *r : def;
}

KoiVariant pro_koi_variant(ProVariant v) {
    switch (v) {
        case ProVariant::KoiPro:
            return KoiVariant::Koi;
        case ProVariant::TopoInboundPro:
            return KoiVariant::TopoInbound;
        case ProVariant::TopoOutboundPro:
            return KoiVariant::TopoOutbound;
    }
    return KoiVariant::Koi;
}

const std::vector<CellValue>& column_or_empty(const InfoTable& t, const std::string& key) {
    static const std::vector<CellValue> empty;
    const auto* c = t.get(key);
    return c ? *c : empty;
}

}  // namespace

ProDraw::ProDraw(ProVariant variant_, std::string_view primarykey, InfoTable allinfo, DrawConfig cfg, ExportLang lang,
                 KoiFont font, std::vector<std::string> slave_names_)
    : inner(pro_koi_variant(variant_), primarykey, std::move(allinfo), std::move(cfg), std::move(lang),
            std::move(font), slave_names_.empty() ? std::size_t(1) : slave_names_.size()),
      slave_names(std::move(slave_names_)),
      slave_count(slave_names.empty() ? 1 : slave_names.size()),
      variant(variant_) {
    inner.slave_names = slave_names;

    // Inject the backend name column.
    const std::string backend = inner.lang.Export_Backend;
    std::vector<CellValue> backend_data(inner.cfg.basedata_num, CellValue::make_nested(slave_names));
    const std::string anchor = variant == ProVariant::KoiPro ? inner.lang.Export_NodeName : inner.primarykey;
    inner.info.insert_after(anchor, backend, std::move(backend_data));

    inner.height = inner.get_height();
    auto [w, wl] = inner.get_width(0);
    inner.width = w;
    inner.width_list = std::move(wl);
}

CellValue ProDraw::cell(const std::string& key, std::size_t t) const {
    const auto* col = inner.info.get(key);
    if (col && t < col->size()) return (*col)[t];
    return CellValue::make_scalar("");
}

std::vector<std::string> ProDraw::as_list(const CellValue& content) const {
    if (content.nested) return content.items;
    return std::vector<std::string>(slave_count, content.scalar);
}

void ProDraw::draw_content(Canvas& img, std::int64_t x, std::int64_t y, std::string_view content) const {
    Rgb fill = getrgb(inner.color.font.value);
    TextOpts opts;
    opts.emoji_source = &inner.emoji_source;
    opts.emoji_offset_x = 0;
    opts.emoji_offset_y = 6;
    opts.invert_emoji = inner.cfg.image.invert;
    img.draw_text(x, y, content, fill, inner.font, opts);
}

void ProDraw::draw_content_plain(Canvas& img, std::int64_t x, std::int64_t y, std::string_view content) const {
    img.draw_str(x, y, content, getrgb(inner.color.font.value), inner.font, inner.font.ascent());
}

std::tuple<double, bool, bool> ProDraw::merge_pos(const std::vector<CellValue>& value_list, std::size_t idx) const {
    std::vector<std::string> display;
    for (const auto& c : value_list) display.push_back(c.display());
    return merge_pos(display, idx);
}

std::tuple<double, bool, bool> ProDraw::merge_pos(const std::vector<std::string>& display, std::size_t idx) const {
    auto [left, right] = count_continuous_elements(display, idx);
    if (left == 0 && right == 0) return {0.0, true, true};
    bool is_draw_line = right == 0;
    double offset_y = 0.0;
    bool is_draw_text = false;
    if (left == right) {
        is_draw_text = true;
    } else if (left + 1 == right) {
        is_draw_text = true;
        offset_y = double(inner.cfg.linespace * static_cast<std::int64_t>(slave_count)) / 2.0;
    }
    return {offset_y, is_draw_text, is_draw_line};
}

std::tuple<double, bool, bool> ProDraw::merge_pos_pro(const std::vector<CellValue>& value_list,
                                                      std::size_t idx) const {
    std::vector<std::string> compare;
    for (const auto& c : value_list) compare.push_back(c.pick_compare());
    return merge_pos_pro(compare, idx);
}

std::tuple<double, bool, bool> ProDraw::merge_pos_pro(const std::vector<std::string>& compare, std::size_t idx) const {
    auto [left, right] = count_continuous_elements(compare, idx);
    std::size_t total_nodes = left + right + 1;
    bool is_draw_text = false;
    double offset_y = 0.0;
    if (left == (total_nodes - 1) / 2) {
        is_draw_text = true;
        double ls = double(inner.cfg.linespace);
        double sc = double(slave_count);
        double center_y_rel = (-double(left) * sc * ls) + (double(total_nodes) * sc * ls / 2.0);
        offset_y = center_y_rel - ls / 2.0;
    }
    return {offset_y, is_draw_text, right == 0};
}

void ProDraw::draw_line_pro(Canvas& img) const {
    switch (variant) {
        case ProVariant::KoiPro:
            draw_line_koi_pro(img);
            break;
        case ProVariant::TopoInboundPro:
            draw_line_topo_pro(img, false);
            break;
        case ProVariant::TopoOutboundPro:
            draw_line_topo_pro(img, true);
            break;
    }
}

void ProDraw::draw_line_koi_pro(Canvas& img) const {
    const std::int64_t ls = inner.cfg.linespace;
    const std::int64_t w = inner.width;
    const std::int64_t h = inner.height;
    Rgb xline = getrgb(inner.cfg.xline_c);
    Rgb yline = getrgb(inner.cfg.yline_c);
    img.line(0, ls, w, ls, 2, xline);
    img.line(0, ls * 2, w, ls * 2, 2, xline);
    img.line(0, h - ls * 3, w, h - ls * 3, 2, xline);
    img.line(0, h - ls * 2, w, h - ls * 2, 2, xline);
    img.line(0, h - ls, w, h - ls, 2, xline);
    const auto& wl = inner.width_list;
    if (wl.size() < 2) return;
    std::int64_t start_x = wl[0] + wl[1];
    for (std::size_t i = 2; i < wl.size(); ++i) {
        img.line(start_x, ls + as_i64(inner.cfg.ctofs) - 7, start_x, h - ls * 3, 2, yline);
        start_x += wl[i];
    }
}

void ProDraw::draw_line_topo_pro(Canvas& img, bool outbound) const {
    const std::int64_t ls = inner.cfg.linespace;
    const std::int64_t w = inner.width;
    const std::int64_t h = inner.height;
    Rgb xline = getrgb(inner.cfg.xline_c);
    Rgb yline = getrgb(inner.cfg.yline_c);
    img.line(0, ls, w, ls, 3, xline);
    img.line(0, ls * 2, w, ls * 2, 3, xline);
    img.line(0, h - ls, w, h - ls, 3, xline);
    std::int64_t bottom = outbound ? h - ls * 2 : h - ls;
    const auto& wl = inner.width_list;
    std::int64_t start_x = wl.empty() ? 0 : wl[0];
    for (std::size_t i = 1; i < wl.size(); ++i) {
        img.line(start_x, ls, start_x, bottom, 3, yline);
        start_x += wl[i];
    }
}

void ProDraw::draw_block_koi_pro(Canvas& img, std::size_t t, const std::vector<std::string>& key_list,
                                 const std::vector<std::int64_t>& wl, const Value& style_map) const {
    const std::int64_t ls = inner.cfg.linespace;
    if (key_list.size() < 3) return;
    std::int64_t x = wl[0] + wl[1];
    const auto& lang = inner.lang;
    const std::int64_t base_y = ls * (static_cast<std::int64_t>(t * slave_count) + 2);
    for (std::size_t i = 2; i < key_list.size(); ++i) {
        const std::string& key = key_list[i];
        std::vector<std::string> list = as_list(cell(key, t));
        for (std::size_t s_idx = 0; s_idx < list.size(); ++s_idx) {
            const std::string& content = list[s_idx];
            std::int64_t current_y = base_y + static_cast<std::int64_t>(s_idx) * ls;
            if (key == lang.Export_SpeedPerSecond || key == lang.Export_UpSpeedPerSecond) {
                inner.draw_speed_block(img, x, current_y, pro_speed_samples(content));
            } else {
                config::Color c = inner.hit_color(key, content);
                c = color_resolver::resolve_background_color(style_map, key, t, c, s_idx);
                img.draw_block(x, current_y, wl.at(i), ls, getrgb(c.value), getrgb(c.end_color), alpha_u8(c.alpha),
                               inner.end_color_flag);
            }
        }
        x += wl.at(i);
    }
}

Canvas ProDraw::render() const {
    switch (variant) {
        case ProVariant::KoiPro:
            return render_koi_pro();
        case ProVariant::TopoInboundPro:
            return render_topo_pro(false);
        case ProVariant::TopoOutboundPro:
            return render_topo_pro(true);
    }
    return render_koi_pro();
}

Canvas ProDraw::render_koi_pro() const {
    const std::int64_t ls = inner.cfg.linespace;
    const std::int64_t ctofs = as_i64(inner.cfg.ctofs) - 7;
    const auto& wl = inner.width_list;
    std::vector<std::string> key_list = inner.get_key_list();
    const std::string bkey = backend_key();
    const auto sc = static_cast<std::int64_t>(slave_count);

    Canvas img = inner.draw_background_canvas();
    inner.draw_info(img, std::nullopt);
    inner.draw_label(img);

    // Draw color blocks first so they don't cover the text.
    // Parsed once per image, not once per row (upstream f968e88 does the same).
    const Value style_map = style_map_of(inner.allinfo);
    for (std::size_t t = 0; t < inner.cfg.basedata_num; ++t) draw_block_koi_pro(img, t, key_list, wl, style_map);

    Rgb xline = getrgb(inner.cfg.xline_c);
    ColumnTexts texts;
    for (std::size_t t = 0; t < inner.cfg.basedata_num; ++t) {
        const auto ti = static_cast<std::int64_t>(t);
        const std::int64_t base_y_idx = ti * sc + 2;
        std::string idx_str = std::to_string(t + 1);
        std::int64_t x = inner.get_mid(0, wl.at(0), idx_str);
        draw_content_plain(img, x, ls * base_y_idx + ctofs + (sc - 1) * ls / 2, idx_str);

        const std::int64_t line_y = ls * ((ti + 1) * sc + 2);
        img.line(0, line_y, wl[0], line_y, 2, xline);

        std::string node_name = inner.basedata.at(t).display();
        if (inner.cfg.contain_geo()) {
            auto [ofs_y, is_draw_text, is_draw_line] = merge_pos(texts.displays(inner.basedata), t);
            std::int64_t geo_x = inner.get_mid(wl[0] + 100, wl.at(1), node_name) + 20;
            if (is_draw_text) draw_content(img, geo_x, ls * base_y_idx + ctofs + as_i64(ofs_y), node_name);
            if (is_draw_line) img.line(wl[0], line_y, wl[0] + wl[1], line_y, 2, xline);
        } else {
            draw_content(img, wl[0] + 10, ls * base_y_idx + ctofs + (sc - 1) * ls / 2, node_name);
            img.line(wl[0], line_y, wl[0] + wl.at(1), line_y, 2, xline);
        }

        std::int64_t w = wl[0] + wl.at(1);
        for (std::size_t i2 = 2; i2 < key_list.size(); ++i2) {
            const std::string& t2 = key_list[i2];
            if (t2 == inner.lang.Export_SpeedPerSecond || t2 == inner.lang.Export_UpSpeedPerSecond) {
                w += wl.at(i2);
                continue;
            }
            CellValue content = cell(t2, t);
            std::vector<std::string> list = as_list(content);
            if (t2 == bkey) {
                for (std::size_t s = 0; s < list.size(); ++s) {
                    const auto si = static_cast<std::int64_t>(s);
                    std::int64_t current_y = ls * (base_y_idx + si);
                    std::int64_t cx = inner.get_mid(w, w + wl.at(i2), list[s]);
                    draw_content(img, cx, current_y + ctofs, list[s]);
                    std::int64_t ly = ls * (base_y_idx + si + 1);
                    img.line(w, ly, w + wl.at(i2), ly, 2, xline);
                }
                w += wl.at(i2);
                continue;
            }
            for (std::size_t s = 0; s < list.size(); ++s) {
                const auto si = static_cast<std::int64_t>(s);
                std::int64_t current_y = ls * (base_y_idx + si);
                if (t2 == inner.lang.Export_Type) {
                    draw_type_cell(inner, img, w, wl.at(i2), double(base_y_idx + si), list[s], -1);
                } else {
                    std::int64_t cx = inner.get_mid(w, w + wl.at(i2), list[s]);
                    draw_content(img, cx, current_y + ctofs, list[s]);
                }
                std::int64_t ly = ls * (base_y_idx + si + 1);
                img.line(w, ly, w + wl.at(i2), ly, 2, xline);
            }
            w += wl.at(i2);
        }
    }

    draw_line_pro(img);
    inner.draw_watermark(img);
    return img;
}

Canvas ProDraw::render_topo_pro(bool outbound) const {
    const std::int64_t ls = inner.cfg.linespace;
    const std::int64_t ctofs = as_i64(inner.cfg.ctofs) - 7;
    const auto& wl = inner.width_list;
    std::vector<std::string> key_list = inner.get_key_list();
    const auto& lang = inner.lang;
    const std::string bkey = backend_key();
    const auto sc = static_cast<std::int64_t>(slave_count);

    RgbaImage stack4 = inner.load_stack_image("4.png");
    RgbaImage stack6 = inner.load_stack_image("6.png");
    RgbaImage stack_no = inner.load_stack_image("no.png");

    ColumnTexts texts;
    Canvas img = inner.draw_background_canvas();
    if (outbound)
        inner.draw_info(img, std::string_view("出口分析"));
    else
        inner.draw_info(img, std::nullopt);
    inner.draw_label(img);

    Rgb xline = getrgb(inner.cfg.xline_c);

    for (std::size_t t = 0; t < inner.cfg.basedata_num; ++t) {
        const auto ti = static_cast<std::int64_t>(t);
        const std::int64_t base_y_idx = ti * sc + 2;

        // Index column, centered over the merged rows.
        std::string idx_str = std::to_string(t + 1);
        std::int64_t center_y_abs = ls * base_y_idx + (sc * ls / 2);
        std::int64_t x = inner.get_mid(0, wl.at(0), idx_str);
        draw_content_plain(img, x, center_y_abs - ls / 2 + ctofs, idx_str);

        const std::int64_t node_bottom_y = ls * ((ti + 1) * sc + 2);
        img.line(0, node_bottom_y, wl[0], node_bottom_y, 3, xline);

        // Primary key column (merged).
        const CellValue& basedata_val = inner.basedata.at(t);
        auto [ofs_y, is_draw_text, is_draw_line] = merge_pos_pro(texts.compares(inner.basedata), t);
        std::string display_val = pick_representative(basedata_val, "-");
        std::int64_t anchor = outbound ? 140 : 135;
        std::int64_t geo_x = inner.get_mid(wl[0] + anchor, wl.at(1), display_val);
        if (is_draw_text) draw_content(img, geo_x, ls * base_y_idx + ctofs + as_i64(ofs_y), display_val);
        if (is_draw_line) img.line(wl[0], node_bottom_y, wl[0] + wl[1], node_bottom_y, 3, xline);

        std::int64_t w = wl[0] + wl.at(1);
        for (std::size_t i2 = 2; i2 < key_list.size(); ++i2) {
            const std::string& col_key = key_list[i2];
            const std::int64_t col_width = wl.at(i2);
            CellValue content = cell(col_key, t);

            if (col_key == lang.Export_Stack && inner.emoji_enable) {
                std::vector<std::string> list = as_list(content);
                bool consistent;
                if (content.nested && content.items.empty()) {
                    consistent = false;
                } else {
                    consistent = std::all_of(list.begin(), list.end(), [&](const std::string& v) { return v == list[0]; });
                }
                if (consistent) {
                    const std::string& val = list.at(0);
                    double block_center_y = double(ls * base_y_idx) + (double(sc) * double(ls) / 2.0);
                    std::int64_t py = as_i64(block_center_y - 25.0 / 2.0);
                    if (val == "46") {
                        img.paste(stack4, w + (col_width - 40) / 2 - 10, py);
                        img.paste(stack6, w + (col_width - 40) / 2 + 20, py);
                    } else {
                        const RgbaImage& s_img = val == "4" ? stack4 : val == "6" ? stack6 : stack_no;
                        img.paste(s_img, w + (col_width - 25) / 2, py);
                    }
                } else {
                    for (std::size_t s = 0; s < list.size(); ++s) {
                        std::int64_t cy = ls * (base_y_idx + static_cast<std::int64_t>(s));
                        const std::string& val = list[s];
                        if (val == "46") continue;
                        const RgbaImage& s_img = val == "4" ? stack4 : val == "6" ? stack6 : stack_no;
                        img.paste(s_img, w + (col_width - 25) / 2, cy + (ls - 25) / 2);
                    }
                }
                img.line(w, node_bottom_y, w + col_width, node_bottom_y, 3, xline);
                w += col_width;
                continue;
            }

            if (col_key == lang.Export_Cluster) {
                if (!outbound) {
                    std::vector<std::string> list = as_list(content);
                    for (std::size_t s = 0; s < list.size(); ++s) {
                        std::int64_t cy = ls * (base_y_idx + static_cast<std::int64_t>(s));
                        std::int64_t cx = inner.get_mid(w, w + col_width, list[s]);
                        draw_content(img, cx, cy + ctofs, list[s]);
                        img.line(w, cy + ls, w + col_width, cy + ls, 3, xline);
                    }
                } else {
                    const auto& col = column_or_empty(inner.info, col_key);
                    const auto& raw = texts.compares(col);
                    auto [c_ofs, c_text, c_line] = merge_pos_pro(raw, t);
                    if (c_text) {
                        auto [left, right] = count_continuous_elements(raw, t);
                        std::string count_val = std::to_string(left + right + 1);
                        std::int64_t cx = inner.get_mid(w, w + col_width, count_val);
                        draw_content(img, cx, ls * base_y_idx + ctofs + as_i64(c_ofs), count_val);
                    }
                    if (c_line) img.line(w, node_bottom_y, w + col_width, node_bottom_y, 3, xline);
                }
                w += col_width;
                continue;
            }

            const bool is_backend_col = col_key == bkey;
            bool is_metric = false;
            for (const char* m : {"Delay", "RTT", "Speed", "速度", "延迟", "HTTP"})
                if (col_key.find(m) != std::string::npos) is_metric = true;

            bool has_slaves_same;
            if (content.nested) {
                if (content.items.empty()) {
                    has_slaves_same = false;
                } else {
                    std::vector<std::string> normalized;
                    for (const auto& v : content.items) normalized.push_back(CellValue::make_scalar(v).pick_compare());
                    has_slaves_same = std::all_of(normalized.begin(), normalized.end(),
                                                  [&](const std::string& v) { return v == normalized[0]; });
                }
            } else {
                has_slaves_same = true;
            }

            const bool should_merge =
                !is_backend_col && !is_metric && (outbound || col_key != lang.Export_Cluster) && has_slaves_same;

            if (is_backend_col) {
                std::vector<std::string> list = as_list(content);
                for (std::size_t s = 0; s < list.size(); ++s) {
                    std::int64_t cy = ls * (base_y_idx + static_cast<std::int64_t>(s));
                    std::int64_t cx = inner.get_mid(w, w + col_width, list[s]);
                    draw_content(img, cx, cy + ctofs, list[s]);
                    img.line(w, cy + ls, w + col_width, cy + ls, 3, xline);
                }
            } else if (should_merge) {
                std::string merged_val = pick_representative(content, "-");
                auto [m_ofs, m_text, m_line] = merge_pos_pro(texts.compares(column_or_empty(inner.info, col_key)), t);
                if (m_text) {
                    if (col_key == lang.Export_Type) {
                        double y_idx = double(base_y_idx) + m_ofs / double(ls);
                        draw_type_cell(inner, img, w, col_width, y_idx, merged_val, -1);
                    } else {
                        std::int64_t cx = inner.get_mid(w, w + col_width, merged_val);
                        draw_content(img, cx, ls * base_y_idx + ctofs + as_i64(m_ofs), merged_val);
                    }
                }
                if (m_line) img.line(w, node_bottom_y, w + col_width, node_bottom_y, 3, xline);
            } else {
                std::vector<std::string> list = as_list(content);
                for (std::size_t s = 0; s < list.size(); ++s) {
                    const auto si = static_cast<std::int64_t>(s);
                    std::int64_t cy = ls * (base_y_idx + si);
                    if (col_key == lang.Export_Type) {
                        draw_type_cell(inner, img, w, col_width, double(base_y_idx + si), list[s], -1);
                    } else {
                        std::int64_t cx = inner.get_mid(w, w + col_width, list[s]);
                        draw_content(img, cx, cy + ctofs, list[s]);
                    }
                    img.line(w, cy + ls, w + col_width, cy + ls, 3, xline);
                }
            }
            w += col_width;
        }
    }

    draw_line_pro(img);
    inner.draw_watermark(img);
    return img;
}

KoiDraw::Rendered ProDraw::render_png() const {
    Canvas canvas = render();
    finalize_tail(canvas, inner.cfg.image.invert, false);
    std::pair<std::uint32_t, std::uint32_t> size{canvas.width(), canvas.height()};
    return {canvas.report_png(inner.cfg.image.cornerRadius), size};
}

// ---------------- TopoDraw / TopoDrawPro ----------------

namespace {

KoiDraw rebuild_koi(KoiVariant v, const std::string& key, const InfoTable& data, DrawConfig cfg, const ExportLang& lang,
                    const KoiFont& font, std::int64_t compensation) {
    cfg.last_index_compensation = compensation;
    return KoiDraw(v, key, data, std::move(cfg), lang, font);
}

ProDraw rebuild_pro(ProVariant v, const std::string& key, const InfoTable& data, DrawConfig cfg,
                    const ExportLang& lang, const KoiFont& font, std::vector<std::string> slave_names,
                    std::int64_t compensation) {
    cfg.last_index_compensation = compensation;
    return ProDraw(v, key, data, std::move(cfg), lang, font, std::move(slave_names));
}

Composed compose_images(Canvas img1, Canvas img2, std::int64_t linespace) {
    const std::uint32_t w1 = img1.width(), h1 = img1.height();
    const std::uint32_t w2 = img2.width(), h2 = img2.height();
    const std::uint32_t out_w = std::max(w1, w2);
    const std::uint32_t out_h = h1 + h2 - static_cast<std::uint32_t>(linespace) * 2;
    const std::uint32_t h = std::max<std::uint32_t>(out_h, 1);
    const std::int64_t y2 = static_cast<std::int64_t>(h1) - linespace * 2;
    if (y2 < 0 || h != out_h) {
        Canvas out(out_w, h, Rgba{255, 255, 255, 255});
        out.paste(img1.image(), 0, 0);
        out.paste(img2.image(), 0, y2);
        return {std::move(out), {out_w, h}};
    }
    // The white canvas with img1 pasted at the top and img2 over it from row
    // y2, built row by row so that no pixel is written twice: both images
    // start at x = 0, so a row is img2's (if in range), then the rest of
    // img1's (if in range), then white.
    RgbaImage out;
    out.width = out_w;
    out.height = h;
    reserve_pixels(out.data, std::size_t(out_w) * h * 4);
    const std::vector<std::uint8_t> white(std::size_t(out_w) * 4, 255);
    const RgbaImage& a = img1.image();
    const RgbaImage& b = img2.image();
    for (std::uint32_t y = 0; y < h; ++y) {
        std::size_t done = 0;  // pixels of this row written so far
        if (std::int64_t(y) >= y2 && std::int64_t(y) < y2 + std::int64_t(h2)) {
            std::size_t n = std::min<std::size_t>(w2, out_w);
            const auto* row = b.at(0, std::uint32_t(std::int64_t(y) - y2));
            out.data.insert(out.data.end(), row, row + n * 4);
            done = n;
        }
        if (y < h1 && done < w1) {
            std::size_t n = std::min<std::size_t>(w1, out_w);
            const auto* row = a.at(0, y);
            out.data.insert(out.data.end(), row + done * 4, row + n * 4);
            done = n;
        }
        out.data.insert(out.data.end(), white.begin(), white.begin() + std::ptrdiff_t((out_w - done) * 4));
    }
    return {Canvas(std::move(out)), {out_w, h}};
}

}  // namespace

Composed TopoDraw::render(const DrawConfig& config, const ExportLang& lang, const KoiFont& font,
                          const InfoTable& inbound, const InfoTable& outbound) {
    DrawConfig cfg1 = config, cfg2 = config;
    cfg1.no_footer = true;
    cfg2.no_footer = false;
    cfg1.basedata_num = 0;
    cfg2.basedata_num = 0;
    KoiDraw topo_in(KoiVariant::TopoInbound, lang.Export_Region, inbound, cfg1, lang, font);
    KoiDraw topo_out(KoiVariant::TopoOutbound, lang.Export_Entrance, outbound, cfg2, lang, font);
    if (topo_in.width < topo_out.width) {
        std::int64_t comp = topo_out.width - topo_in.width;
        topo_in = rebuild_koi(KoiVariant::TopoInbound, lang.Export_Region, inbound, cfg1, lang, font, comp);
    } else {
        std::int64_t comp = topo_in.width - topo_out.width;
        topo_out = rebuild_koi(KoiVariant::TopoOutbound, lang.Export_Entrance, outbound, cfg2, lang, font, comp);
    }
    return compose_images(topo_in.render(), topo_out.render(), config.linespace);
}

Composed TopoDrawPro::render(const DrawConfig& config, const ExportLang& lang, const KoiFont& font,
                             const InfoTable& inbound, const InfoTable& outbound,
                             const std::vector<std::string>& slave_names) {
    DrawConfig cfg1 = config, cfg2 = config;
    cfg1.no_footer = true;
    cfg2.no_footer = false;
    cfg1.basedata_num = 0;
    cfg2.basedata_num = 0;

    const bool is_flat = topo_multi_flat(inbound) || topo_multi_flat(outbound);
    std::string key_in = lang.Export_Region, key_out = lang.Export_Entrance;
    if (is_flat && inbound.get(lang.Export_Entrance)) key_in = lang.Export_Entrance;

    if (inbound.empty()) throw Error::draw("No inbound data provided.");

    if (is_flat) {
        KoiDraw topo_in(KoiVariant::TopoInbound, key_in, inbound, cfg1, lang, font);
        KoiDraw topo_out(KoiVariant::TopoOutbound, key_out, outbound, cfg2, lang, font);
        if (topo_in.width < topo_out.width) {
            std::int64_t comp = topo_out.width - topo_in.width;
            topo_in = rebuild_koi(KoiVariant::TopoInbound, key_in, inbound, cfg1, lang, font, comp);
        } else {
            std::int64_t comp = topo_in.width - topo_out.width;
            topo_out = rebuild_koi(KoiVariant::TopoOutbound, key_out, outbound, cfg2, lang, font, comp);
        }
        return compose_images(topo_in.render(), topo_out.render(), config.linespace);
    }
    ProDraw topo_in(ProVariant::TopoInboundPro, key_in, inbound, cfg1, lang, font, slave_names);
    ProDraw topo_out(ProVariant::TopoOutboundPro, key_out, outbound, cfg2, lang, font, slave_names);
    if (topo_in.inner.width < topo_out.inner.width) {
        std::int64_t comp = topo_out.inner.width - topo_in.inner.width;
        topo_in = rebuild_pro(ProVariant::TopoInboundPro, key_in, inbound, cfg1, lang, font, slave_names, comp);
    } else {
        std::int64_t comp = topo_in.inner.width - topo_out.inner.width;
        topo_out = rebuild_pro(ProVariant::TopoOutboundPro, key_out, outbound, cfg2, lang, font, slave_names, comp);
    }
    return compose_images(topo_in.render(), topo_out.render(), config.linespace);
}

bool topo_multi_flat(const InfoTable& t) {
    const auto* col = t.get("_topo_multi_flat");
    if (!col || col->empty()) return false;
    const CellValue& cell = col->front();
    if (cell.nested) return !cell.items.empty();
    const std::string& s = cell.scalar;
    return !s.empty() && s != "False" && s != "false" && s != "0";
}

}  // namespace koipy::exporter
