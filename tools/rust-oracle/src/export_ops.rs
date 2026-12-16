//! Golden ops for image rendering: logos, text drawing and canvas helpers.
//! Images are summarized by size and an FNV-1a 64 hash of their RGBA bytes,
//! so a case records an exact pixel match without storing the picture.

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};

use koipy_core::export::{Canvas, KoiFont, TextMeter, TextOpts};
use koipy_core::logo;
use serde_json::{Value as J, json};

pub fn fnv1a(bytes: &[u8]) -> String {
    let mut h: u64 = 0xcbf29ce484222325;
    for b in bytes {
        h ^= *b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    format!("{h:016x}")
}

pub fn summary(w: u32, h: u32, raw: &[u8]) -> J {
    json!({"w": w, "h": h, "fnv": fnv1a(raw)})
}

fn s<'a>(case: &'a J, key: &str) -> Option<&'a str> {
    case.get(key).and_then(J::as_str)
}

fn i(case: &J, key: &str, def: i64) -> i64 {
    case.get(key).and_then(J::as_i64).unwrap_or(def)
}

fn rgb(v: Option<&J>, def: [u8; 3]) -> [u8; 3] {
    match v.and_then(J::as_array) {
        Some(a) if a.len() >= 3 => [
            a[0].as_u64().unwrap_or(0) as u8,
            a[1].as_u64().unwrap_or(0) as u8,
            a[2].as_u64().unwrap_or(0) as u8,
        ],
        _ => def,
    }
}

/// A fresh resources directory holding only the files the renderers read, so
/// cached logos from earlier runs never leak into a case.
pub fn temp_resources() -> Result<PathBuf, String> {
    static N: AtomicUsize = AtomicUsize::new(0);
    let dir = std::env::temp_dir().join(format!(
        "koipy-oracle-{}-{}",
        std::process::id(),
        N.fetch_add(1, Ordering::SeqCst)
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("image")).map_err(|e| e.to_string())?;
    let src = Path::new("resources");
    std::fs::copy(src.join("alibaba-Regular.otf"), dir.join("alibaba-Regular.otf")).map_err(|e| e.to_string())?;
    for f in ["v2ray.png", "Wireguard.png"] {
        std::fs::copy(src.join("image").join(f), dir.join("image").join(f)).map_err(|e| e.to_string())?;
    }
    Ok(dir)
}

pub fn font(size: i64) -> Result<KoiFont, String> {
    let bytes = std::fs::read("resources/alibaba-Regular.otf").map_err(|e| e.to_string())?;
    KoiFont::from_bytes(bytes, size).map_err(|e| e.to_string())
}

pub fn run(op: &str, case: &J) -> Result<J, String> {
    Ok(match op {
        "logo" => {
            let res = temp_resources()?;
            let bg = s(case, "background");
            let color = s(case, "color");
            let reverse = case.get("reverse").and_then(J::as_bool).unwrap_or(false);
            let kind = s(case, "kind").unwrap_or("");
            let drawn = match kind {
                "shadowsocks" => logo::shadowsocks::draw(&res, reverse, color, bg),
                "vmess" => logo::vmess::draw(&res, bg),
                "wireguard" => logo::wireguard::draw(&res, bg),
                "xray" => logo::xray::draw(&res, bg, color),
                "hysteria" => logo::hysteria::draw(&res, bg),
                "miu" => logo::miu::draw(&res),
                "ssh" => logo::ssh::draw(&res, reverse, color),
                "sudoku" => logo::sudoku::draw(&res, reverse),
                "surge" => logo::surge::draw(&res, reverse, color, bg),
                other => return Err(format!("unknown logo {other}")),
            };
            // A second call must read the cache file back unchanged.
            let cached = match kind {
                "shadowsocks" => logo::shadowsocks::draw(&res, reverse, color, bg).ok(),
                "xray" => logo::xray::draw(&res, bg, color).ok(),
                "ssh" => logo::ssh::draw(&res, reverse, color).ok(),
                _ => None,
            };
            let mut files: Vec<String> = std::fs::read_dir(res.join("image"))
                .map_err(|e| e.to_string())?
                .filter_map(|e| e.ok().map(|e| e.file_name().to_string_lossy().into_owned()))
                .collect();
            files.sort();
            let _ = std::fs::remove_dir_all(&res);
            let img = drawn.map_err(|e| e.to_string())?;
            if let Some(c) = cached
                && c != img
            {
                return Err("cached logo differs".into());
            }
            json!({"image": summary(img.width(), img.height(), img.as_raw()), "files": files})
        }
        "logo_resolve" => {
            let out: Vec<J> = case["names"]
                .as_array()
                .cloned()
                .unwrap_or_default()
                .iter()
                .map(|n| match logo::LogoKind::resolve(n.as_str().unwrap_or("")) {
                    Some((k, scale)) => json!([format!("{k:?}"), scale]),
                    None => J::Null,
                })
                .collect();
            J::Array(out)
        }
        "svg_path" => json!(logo::ssh::parse_svg_path(s(case, "input").unwrap_or(""))),
        "draw_text" => {
            let f = font(i(case, "size", 38))?;
            let mut c = Canvas::new(i(case, "w", 400) as u32, i(case, "h", 120) as u32, [255, 255, 255, 255]);
            let opts = TextOpts {
                frame_index: i(case, "frame", -1),
                spacing: i(case, "spacing", 4),
                ..TextOpts::default()
            };
            c.draw_text(
                i(case, "x", 0),
                i(case, "y", 0),
                s(case, "text").unwrap_or(""),
                rgb(case.get("fill"), [0, 0, 0]),
                &f,
                &opts,
            );
            if let Some(a) = case.get("alpha").and_then(J::as_u64) {
                let ascent = ab_ascent(&f);
                c.draw_str_rgba(0, 0, s(case, "rgba_text").unwrap_or("koipy"), [10, 20, 30], a as u8, &f, ascent);
            }
            if case.get("quantize").and_then(J::as_bool).unwrap_or(false) {
                c.quantize_256();
            }
            if let Some(r) = case.get("round").and_then(J::as_u64) {
                c.round_corners(r as u32);
            }
            let img = c.into_image();
            json!({"image": summary(img.width(), img.height(), img.as_raw()),
                   "width": f.text_width(s(case, "text").unwrap_or("")),
                   "bbox": f.text_bbox_bottom_right(s(case, "text").unwrap_or(""))})
        }
        other => return crate::draw_ops::run(other, case),
    })
}

fn ab_ascent(f: &KoiFont) -> f32 {
    use ab_glyph::ScaleFont;
    f.scaled().ascent()
}
