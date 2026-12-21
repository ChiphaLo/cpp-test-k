//! Golden ops for the result and topology reports (koi_draw.rs, pro.rs).
//! A case gives the table, the draw settings and the variant; the expected
//! output records the layout numbers, the footers and a pixel summary of the
//! rendered canvas and of the decoded PNG that render_png produces.

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};

use koipy_core::config::model::{ImageCfg, MiaoSpeedSlave};
use koipy_core::export::metrics_draw::{NetworkMetricsDraw, failure_label, metric_columns, metric_table};
use koipy_core::export::{
    KoiAnimeDraw, build_ffmpeg_args,
    CellValue, DrawConfig, ExportLang, InfoTable, KoiDraw, KoiVariant, ProDraw, ProVariant, TopoDraw, TopoDrawPro,
};
use serde_json::{Value as J, json};

use crate::export_ops::{fnv1a, font, summary};

/// Emoji the fake Twemoji set provides, each backed by a bundled PNG.
pub const FAKE_EMOJI: [(&str, &str); 7] = [
    ("1f9ec", "v2ray.png"),
    ("1f55b", "6.png"),
    ("2705", "4.png"),
    ("274c", "no.png"),
    ("1f1fa-1f1f8", "Wireguard.png"),
    ("1f916", "4.png"),
    ("26a0", "6.png"),
];

pub fn report_resources(emoji: bool) -> Result<PathBuf, String> {
    static N: AtomicUsize = AtomicUsize::new(0);
    let dir = std::env::temp_dir().join(format!(
        "koipy-oracle-report-{}-{}",
        std::process::id(),
        N.fetch_add(1, Ordering::SeqCst)
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("image")).map_err(|e| e.to_string())?;
    let src = Path::new("resources");
    std::fs::copy(src.join("alibaba-Regular.otf"), dir.join("alibaba-Regular.otf")).map_err(|e| e.to_string())?;
    for f in ["4.png", "6.png", "no.png", "v2ray.png", "Wireguard.png"] {
        std::fs::copy(src.join("image").join(f), dir.join("image").join(f)).map_err(|e| e.to_string())?;
    }
    if emoji {
        let assets = dir.join("emoji/twemoji/assets/72x72");
        std::fs::create_dir_all(&assets).map_err(|e| e.to_string())?;
        for (name, from) in FAKE_EMOJI {
            std::fs::copy(src.join("image").join(from), assets.join(format!("{name}.png")))
                .map_err(|e| e.to_string())?;
        }
    }
    Ok(dir)
}

fn table(v: Option<&J>) -> InfoTable {
    let mut t = InfoTable::new();
    for entry in v.and_then(J::as_array).cloned().unwrap_or_default() {
        let key = entry[0].as_str().unwrap_or("").to_string();
        let cells = entry[1]
            .as_array()
            .cloned()
            .unwrap_or_default()
            .iter()
            .map(|c| match c {
                J::Array(items) => CellValue::nested(items.iter().map(|s| s.as_str().unwrap_or("").to_string())),
                other => CellValue::scalar(other.as_str().unwrap_or("").to_string()),
            })
            .collect();
        t.insert(key, cells);
    }
    t
}

fn draw_config(case: &J, res: &Path) -> Result<DrawConfig, String> {
    let mut cfg = DrawConfig::default();
    cfg.resources_dir = res.to_path_buf();
    cfg.app_version = "3.0.0".into();
    cfg.clock_emoji_override = Some("🕛".into());
    cfg.tz_override = Some("UTC+08:00".into());
    let c = case.get("cfg").cloned().unwrap_or(json!({}));
    if let Some(img) = c.get("image") {
        let image: ImageCfg = serde_json::from_value(img.clone()).map_err(|e| e.to_string())?;
        if c.get("set_image_cfg").and_then(J::as_bool).unwrap_or(false) {
            cfg.set_image_cfg(image);
        } else {
            cfg.image = image;
        }
    }
    let st = |k: &str| c.get(k).and_then(J::as_str).map(str::to_string);
    let it = |k: &str| c.get(k).and_then(J::as_i64);
    let bl = |k: &str| c.get(k).and_then(J::as_bool);
    if let Some(v) = st("include") {
        cfg.filter.include = v;
    }
    if let Some(v) = st("exclude") {
        cfg.filter.exclude = v;
    }
    if let Some(v) = st("timeused") {
        cfg.timeused = v;
    }
    if let Some(v) = c.get("trafficused").and_then(J::as_f64) {
        cfg.trafficused = v;
    }
    if let Some(v) = st("sort") {
        cfg.sort = v;
    }
    if let Some(v) = st("slave_version") {
        cfg.slave_version = v;
    }
    if let Some(v) = st("thread_num") {
        cfg.thread_num = v;
    }
    if let Some(v) = st("xline_c") {
        cfg.xline_c = v;
    }
    if let Some(v) = st("yline_c") {
        cfg.yline_c = v;
    }
    if let Some(v) = it("linespace") {
        cfg.linespace = v;
    }
    if let Some(v) = it("logosize") {
        cfg.logosize = v;
    }
    if let Some(v) = it("speed_block_width") {
        cfg.speed_block_width = v;
    }
    if let Some(v) = it("last_index_compensation") {
        cfg.last_index_compensation = v;
    }
    if let Some(v) = c.get("ctofs").and_then(J::as_f64) {
        cfg.ctofs = v;
    }
    if let Some(v) = bl("no_footer") {
        cfg.no_footer = v;
    }
    if let Some(v) = st("clock_emoji") {
        cfg.clock_emoji_override = Some(v);
    }
    let r = &mut cfg.slavereq;
    if let Some(s) = c.get("slave") {
        r.slave = Some(serde_json::from_value::<MiaoSpeedSlave>(s.clone()).map_err(|e| e.to_string())?);
    }
    if let Some(list) = c.get("slaves").and_then(J::as_array) {
        for s in list {
            r.slaves.push(serde_json::from_value::<MiaoSpeedSlave>(s.clone()).map_err(|e| e.to_string())?);
        }
    }
    if let Some(v) = st("task_name") {
        r.task_name = v;
    }
    if let Some(v) = st("task_site") {
        r.task_site = v;
    }
    r.task_creator = it("task_creator");
    if let Some(v) = c.get("task_create_time").and_then(J::as_f64) {
        r.task_create_time = v;
    }
    r.contain_geo = bl("contain_geo").unwrap_or(false);
    r.contain_ping = bl("contain_ping").unwrap_or(false);
    r.slave_ready = bl("slave_ready").unwrap_or(false);
    if let Some(v) = st("ping_url") {
        r.ping_url = v;
    }
    Ok(cfg)
}

fn lang(case: &J) -> ExportLang {
    let mut l = ExportLang::default();
    if let Some(over) = case.get("lang").and_then(J::as_object) {
        for (k, v) in over {
            let v = v.as_str().unwrap_or("").to_string();
            match k.as_str() {
                "Export_NodeName" => l.Export_NodeName = v,
                "Export_Delay_key" => l.Export_Delay_key = v,
                "Export_Speed_key" => l.Export_Speed_key = v,
                "Export_Mutil_Backend" => l.Export_Mutil_Backend = v,
                "Export_Backend" => l.Export_Backend = v,
                _ => {}
            }
        }
    }
    l
}

/// Decoded pixels plus the encoded file itself, so the encoder's output is
/// compared byte for byte too.
fn png_summary(png: &[u8]) -> Result<J, String> {
    let img = image::load_from_memory(png).map_err(|e| e.to_string())?.to_rgba8();
    let mut out = summary(img.width(), img.height(), img.as_raw());
    out["file_len"] = json!(png.len());
    out["file_fnv"] = json!(fnv1a(png));
    Ok(out)
}

fn layout(d: &KoiDraw) -> J {
    json!({
        "width": d.width,
        "height": d.height,
        "width_list": d.width_list,
        "keys": d.get_key_list(),
        "primarykey": d.primarykey,
        "speed_block_width": d.cfg.speed_block_width,
        "footer1": d.footer1(),
        "footer2": d.footer2(&d.cfg.clock_emoji(), &d.cfg.tz_name()),
    })
}

fn report(case: &J) -> Result<J, String> {
    let res = report_resources(case.get("emoji").and_then(J::as_bool).unwrap_or(false))?;
    let cfg = draw_config(case, &res)?;
    let lang = lang(case);
    let f = font(cfg.frontsize)?;
    let primary = case.get("primarykey").and_then(J::as_str).unwrap_or("节点名称");
    let slave_names: Vec<String> = case
        .get("slave_names")
        .and_then(J::as_array)
        .map(|a| a.iter().map(|s| s.as_str().unwrap_or("").to_string()).collect())
        .unwrap_or_default();
    let variant = case.get("variant").and_then(J::as_str).unwrap_or("koi");
    let out = match variant {
        "koi" | "topo_inbound" | "topo_outbound" => {
            let v = match variant {
                "koi" => KoiVariant::Koi,
                "topo_inbound" => KoiVariant::TopoInbound,
                _ => KoiVariant::TopoOutbound,
            };
            let d = KoiDraw::new(v, primary, table(case.get("allinfo")), cfg, lang, f).map_err(|e| e.to_string())?;
            let mut o = layout(&d);
            let frame = case.get("frame").and_then(J::as_i64).unwrap_or(-1);
            let img = d.render_frame(frame).map_err(|e| e.to_string())?.into_image();
            o["image"] = summary(img.width(), img.height(), img.as_raw());
            if frame < 0 {
                let r = d.render_png().map_err(|e| e.to_string())?;
                o["png"] = png_summary(&r.png)?;
                o["size"] = json!([r.size.0, r.size.1]);
            }
            if let Some(probe) = case.get("hit").and_then(J::as_array) {
                o["hit"] = J::Array(
                    probe
                        .iter()
                        .map(|p| {
                            let c = d.hit_color(p[0].as_str().unwrap_or(""), p[1].as_str().unwrap_or(""));
                            json!([c.value, c.end_color, c.alpha])
                        })
                        .collect(),
                );
            }
            o
        }
        "koi_pro" | "topo_inbound_pro" | "topo_outbound_pro" => {
            let v = match variant {
                "koi_pro" => ProVariant::KoiPro,
                "topo_inbound_pro" => ProVariant::TopoInboundPro,
                _ => ProVariant::TopoOutboundPro,
            };
            let d = ProDraw::new(v, primary, table(case.get("allinfo")), cfg, lang, f, slave_names)
                .map_err(|e| e.to_string())?;
            let mut o = layout(&d.inner);
            let img = d.render().map_err(|e| e.to_string())?.into_image();
            o["image"] = summary(img.width(), img.height(), img.as_raw());
            let r = d.render_png().map_err(|e| e.to_string())?;
            o["png"] = png_summary(&r.png)?;
            o
        }
        "topo" | "topo_pro" => {
            let inbound = table(case.get("inbound"));
            let outbound = table(case.get("outbound"));
            let (canvas, size) = if variant == "topo" {
                TopoDraw::render(&cfg, &lang, &f, &inbound, &outbound)
            } else {
                TopoDrawPro::render(&cfg, &lang, &f, &inbound, &outbound, slave_names)
            }
            .map_err(|e| e.to_string())?;
            let img = canvas.into_image();
            json!({"image": summary(img.width(), img.height(), img.as_raw()), "size": [size.0, size.1]})
        }
        other => return Err(format!("unknown variant {other}")),
    };
    let _ = std::fs::remove_dir_all(&res);
    Ok(out)
}

pub fn run(op: &str, case: &J) -> Result<J, String> {
    match op {
        "report" => {
            // chrono caches the local zone after its first use in a process,
            // so a per-case TZ would leak into later cases. Every case renders
            // in UTC; other zones are covered by the C++ unit tests.
            // SAFETY: the oracle runs cases one at a time on a single thread.
            unsafe { std::env::set_var("TZ", "UTC") };
            Ok(match report(case) {
                Ok(v) => v,
                Err(e) => json!({"error": e}),
            })
        }
        "metrics_report" => {
            // SAFETY: as above.
            unsafe { std::env::set_var("TZ", "UTC") };
            Ok(match metrics(case) {
                Ok(v) => v,
                Err(e) => json!({"error": e}),
            })
        }
        "anime_frames" => {
            // SAFETY: as above.
            unsafe { std::env::set_var("TZ", "UTC") };
            Ok(match anime_frames(case) {
                Ok(v) => v,
                Err(e) => json!({"error": e}),
            })
        }
        "ffmpeg_args" => {
            let n = |k: &str| case.get(k).and_then(J::as_u64).unwrap_or(0) as u32;
            let path = case.get("path").and_then(J::as_str).unwrap_or("");
            Ok(json!(build_ffmpeg_args(n("width"), n("height"), n("fps"), Path::new(path))))
        }
        "result_image" => {
            // SAFETY: as above.
            unsafe { std::env::set_var("TZ", "UTC") };
            Ok(match result_image(case) {
                Ok(v) => v,
                Err(e) => json!({"error": e}),
            })
        }
        "demo_image" => {
            // SAFETY: as above.
            unsafe { std::env::set_var("TZ", "UTC") };
            Ok(match demo_image(case) {
                Ok(v) => v,
                Err(e) => json!({"error": e}),
            })
        }
        "f64_display" => {
            let values = case.get("values").and_then(J::as_array).cloned().unwrap_or_default();
            Ok(J::Array(values.iter().map(|v| J::String(format!("{}", f64_arg(v)))).collect()))
        }
        other => Err(format!("unknown op {other}")),
    }
}

/// Frames of the animated report (anime.rs render_frame_bytes): size and a
/// hash of the RGB24 bytes that are piped into FFmpeg.
fn anime_frames(case: &J) -> Result<J, String> {
    let res = report_resources(case.get("emoji").and_then(J::as_bool).unwrap_or(false))?;
    let out = (|| -> Result<J, String> {
        let cfg = draw_config(case, &res)?;
        let f = font(cfg.frontsize)?;
        let primary = case.get("primarykey").and_then(J::as_str).unwrap_or("节点名称");
        let d = KoiDraw::new(KoiVariant::Koi, primary, table(case.get("allinfo")), cfg, lang(case), f)
            .map_err(|e| e.to_string())?;
        let anime = KoiAnimeDraw::new(d);
        let frames = case.get("frames").and_then(J::as_array).cloned().unwrap_or_default();
        let mut list = Vec::new();
        for fr in frames {
            let (w, h, rgb) = anime.render_frame_bytes(fr.as_i64().unwrap_or(0)).map_err(|e| e.to_string())?;
            list.push(json!([w, h, crate::export_ops::fnv1a(&rgb)]));
        }
        Ok(json!({"frames": list, "is_anime": anime.is_anime()}))
    })();
    let _ = std::fs::remove_dir_all(&res);
    out
}

/// A number, or a string such as "NaN", "-inf" or "-0" that JSON cannot hold.
pub fn f64_arg(v: &J) -> f64 {
    match v {
        J::String(s) => s.parse().unwrap_or(f64::NAN),
        other => other.as_f64().unwrap_or(f64::NAN),
    }
}

fn pack_file(case: &J) -> Result<koipy_core::localization::LanguagePack, String> {
    let name = case.get("pack_file").and_then(J::as_str).unwrap_or("zh-CN.yml");
    let text = std::fs::read_to_string(Path::new("resources/localization").join(name)).map_err(|e| e.to_string())?;
    koipy_core::localization::LanguagePack::from_yaml_str(&text).map_err(|e| e.to_string())
}

/// Backend health report (metrics_draw.rs): the column labels, the table
/// and, when "render" is set, the PNG that draw_with_size produces.
fn metrics(case: &J) -> Result<J, String> {
    let pack = pack_file(case)?;
    let result: koipy_core::types::ipcheck::NetworkMetricResult =
        serde_json::from_value(case.get("result").cloned().unwrap_or(J::Null)).map_err(|e| e.to_string())?;
    let columns: Vec<J> = metric_columns(&pack).into_iter().map(|(f, l)| json!([f, l])).collect();
    let (primary, table) = metric_table(&result, &pack);
    let rows: Vec<J> = table
        .iter()
        .map(|(k, col)| json!([k, col.iter().map(CellValue::display).collect::<Vec<_>>()]))
        .collect();
    let mut out = json!({"primary_key": primary, "columns": columns, "table": rows});
    if let Some(reasons) = case.get("reasons").and_then(J::as_array) {
        out["labels"] = J::Array(
            reasons.iter().map(|r| J::String(failure_label(&pack, r.as_str().unwrap_or("")))).collect(),
        );
    }
    if case.get("render").and_then(J::as_bool).unwrap_or(false) {
        let res = report_resources(case.get("emoji").and_then(J::as_bool).unwrap_or(false))?;
        let cfg = draw_config(case, &res)?;
        let f = font(cfg.frontsize)?;
        let drawn = NetworkMetricsDraw::new(&result, cfg, &pack, f).and_then(|mut d| d.draw_with_size());
        let _ = std::fs::remove_dir_all(&res);
        let (png, size) = drawn.map_err(|e| e.to_string())?;
        out["png"] = png_summary(&png)?;
        out["size"] = json!([size.0, size.1]);
    }
    Ok(out)
}

/// The bot's own drawing entry (bot/src/miaospeed/publishing.rs
/// render_result_image): a task request and result in, the delivered PNG out.
/// Cases turn Twemoji off, so the hour's clock emoji in the footer draws as
/// the same missing glyph at any time of day.
fn result_image(case: &J) -> Result<J, String> {
    use koipy_bot::miaospeed::publishing::render_result_image;
    use koipy_bot::miaospeed::task_types::{TaskRequest, TaskResult};
    use koipy_core::types::items::ItemType;

    let config = koipy_core::config::KoiConfig::from_yaml_str(case.get("config").and_then(J::as_str).unwrap_or("{}"))
        .map_err(|e| e.to_string())?;
    let lang = pack_file(case)?;
    let r = case.get("request").cloned().unwrap_or(json!({}));
    let st = |v: &J, k: &str| v.get(k).and_then(J::as_str).map(str::to_string);
    let mut request = TaskRequest::default();
    for name in r.get("items").and_then(J::as_array).cloned().unwrap_or_default() {
        request.items.push(ItemType {
            name: name.as_str().unwrap_or("").to_string(),
            ..Default::default()
        });
    }
    request.runtime.sort = st(&r, "sort");
    request.runtime.includeFilter = st(&r, "include").unwrap_or_default();
    request.runtime.excludeFilter = st(&r, "exclude").unwrap_or_default();
    request.runtime.pingURL = st(&r, "pingURL");
    if let Some(t) = r.get("task") {
        request.task.name = st(t, "name").unwrap_or_default();
        request.task.site = st(t, "site").unwrap_or_default();
        request.task.creator = t.get("creator").and_then(J::as_i64);
        request.task.createTime = t.get("createTime").and_then(J::as_f64).unwrap_or(0.0);
    }
    if let Some(c) = r.get("configs") {
        let mut configs = koipy_core::miaospeed::SlaveRequestConfigs::default();
        if let Some(v) = c.get("DownloadThreading").and_then(J::as_i64) {
            configs.DownloadThreading = v as _;
        }
        if let Some(v) = c.get("UploadThreading").and_then(J::as_i64) {
            configs.UploadThreading = v as _;
        }
        request.configs = Some(configs);
    }
    if let Some(s) = r.get("slave") {
        request.slave = Some(serde_json::from_value::<MiaoSpeedSlave>(s.clone()).map_err(|e| e.to_string())?);
    }
    for s in r.get("slaves").and_then(J::as_array).cloned().unwrap_or_default() {
        request.slaves.push(serde_json::from_value::<MiaoSpeedSlave>(s).map_err(|e| e.to_string())?);
    }
    let mut result = TaskResult::default();
    if let Some(data) = case.get("data").and_then(J::as_object) {
        result.data = data.clone();
    }
    result.timeUsed = case.get("timeUsed").and_then(J::as_f64).unwrap_or(0.0);

    let missing = case.get("missing_resources").and_then(J::as_bool).unwrap_or(false);
    let res = report_resources(false)?;
    let dir = if missing { PathBuf::from("/nonexistent-koipy-resources") } else { res.clone() };
    let out = render_result_image(&request, &result, &config, &lang, &dir, "3.0.0").and_then(|image| {
        Ok(json!({
            "png": png_summary(&image.bytes)?,
            "size": [image.size.0, image.size.1],
            "force_document": image.force_document,
        }))
    });
    let _ = std::fs::remove_dir_all(&res);
    out
}

/// The sample report behind the "示例图" button (bot/src/demo.rs).
fn demo_image(case: &J) -> Result<J, String> {
    let config = koipy_core::config::KoiConfig::from_yaml_str(case.get("config").and_then(J::as_str).unwrap_or("{}"))
        .map_err(|e| e.to_string())?;
    let res = report_resources(false)?;
    let out = koipy_bot::demo::render_demo_png(&config, &res).and_then(|png| png_summary(&png));
    let _ = std::fs::remove_dir_all(&res);
    out.map(|png| json!({"png": png}))
}
