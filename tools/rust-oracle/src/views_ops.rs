//! Golden ops for the configuration pages and the guest selection screens.

use std::collections::BTreeSet;

use koipy_bot::miaospeed::task_types::TaskRequest;
use koipy_bot::miaospeed::{
    MultiBackendProgressObserver, ProgressLang, format_single_progress, progress_bar, realtime_limit,
};
use koipy_bot::query::config_selector as cfgsel;
use koipy_bot::query::guest_view;
use koipy_bot::query::selector::{GuestStage, SelectionCache};
use koipy_bot::query::InlineButton;
use koipy_core::config::KoiConfig;
use koipy_core::localization::LanguagePack;
use serde_json::{Value as J, json};

fn kb(rows: &[Vec<InlineButton>]) -> J {
    J::Array(rows.iter().map(|row| J::Array(row.iter().map(|b| json!([b.text, b.callback_data, b.url])).collect())).collect())
}

fn pack_of(case: &J) -> Result<LanguagePack, String> {
    match case.get("pack").and_then(J::as_str) {
        Some(text) => LanguagePack::from_yaml_str(text).map_err(|e| e.to_string()),
        None => Ok(koipy_bot::builtin_language()),
    }
}

fn strs(v: Option<&J>) -> Vec<String> {
    v.and_then(J::as_array).cloned().unwrap_or_default().iter().filter_map(|x| x.as_str().map(str::to_string)).collect()
}

fn page_view(p: &cfgsel::ConfigPage) -> J {
    json!({"text": p.text, "board": kb(&p.board)})
}

fn stage_of(name: &str) -> GuestStage {
    match name {
        "slave" => GuestStage::Slave,
        "sort" => GuestStage::Sort,
        "script" => GuestStage::Script,
        _ => GuestStage::Ready,
    }
}

fn stage_name(s: GuestStage) -> &'static str {
    match s {
        GuestStage::Slave => "slave",
        GuestStage::Sort => "sort",
        GuestStage::Script => "script",
        GuestStage::Ready => "ready",
    }
}

pub fn run(op: &str, case: &J) -> Result<J, String> {
    Ok(match op {
        "cfgsel" => {
            let lang = pack_of(case)?;
            let raw: serde_yaml::Value =
                serde_yaml::from_str(case.get("raw").and_then(J::as_str).unwrap_or("{}")).map_err(|e| e.to_string())?;
            let mut out = Vec::new();
            for step in case.get("steps").and_then(J::as_array).cloned().unwrap_or_default() {
                let given = step.get("text").and_then(J::as_str).unwrap_or("");
                // "built": the text is a page message built from this path.
                let built = step.get("built").and_then(J::as_bool).unwrap_or(false);
                let owned = if built { cfgsel::build_path_text(&lang, given) } else { given.to_string() };
                let text = owned.as_str();
                let r = match step.get("op").and_then(J::as_str).unwrap_or("") {
                    "path" => json!(cfgsel::path_extract(&lang, text)),
                    "build" => json!(cfgsel::build_path_text(&lang, text)),
                    "items" => {
                        let v: serde_yaml::Value = serde_yaml::from_str(text).map_err(|e| e.to_string())?;
                        json!(cfgsel::render_items(&v))
                    }
                    "result" => kb(&cfgsel::result_board(&lang)),
                    "page" => match cfgsel::page(&lang, &raw, text, step.get("page").and_then(J::as_i64).unwrap_or(1)) {
                        Ok(p) => page_view(&p),
                        Err(e) => json!({"error": e}),
                    },
                    "accept" => match cfgsel::accept(&lang, &raw, text, step.get("idx").and_then(J::as_str).unwrap_or("")) {
                        Ok(p) => page_view(&p),
                        Err(e) => json!({"error": e}),
                    },
                    "back" => match cfgsel::come_back(&lang, &raw, text) {
                        Ok(Some(p)) => page_view(&p),
                        Ok(None) => J::Null,
                        Err(e) => json!({"error": e}),
                    },
                    "del" => json!(cfgsel::delete_target(&lang, text)),
                    other => return Err(format!("unknown cfgsel step {other}")),
                };
                out.push(r);
            }
            J::Array(out)
        }
        "guest_view" => {
            let lang = pack_of(case)?;
            let config = KoiConfig::from_yaml_str(case.get("config").and_then(J::as_str).unwrap_or("{}"))
                .map_err(|e| e.to_string())?;
            let mut request = TaskRequest::default();
            request.task.site = case.get("site").and_then(J::as_str).unwrap_or("").to_string();
            for (i, comment) in strs(case.get("req_slaves")).into_iter().enumerate() {
                request.slaves.push(koipy_core::config::model::MiaoSpeedSlave {
                    id: Some(format!("s{i}")),
                    comment,
                    ..Default::default()
                });
            }
            request.runtime.sort = case.get("sort").and_then(J::as_str).map(str::to_string);
            for name in strs(case.get("items")) {
                request.items.push(koipy_core::types::items::ItemType { name, script: None });
            }
            let mut selection = SelectionCache::default();
            selection.slaves = strs(case.get("sel_slaves"));
            selection.selected = strs(case.get("selected")).into_iter().collect::<BTreeSet<_>>();
            selection.slave_page = case.get("slave_page").and_then(J::as_i64).unwrap_or(0);
            selection.script_page = case.get("script_page").and_then(J::as_i64).unwrap_or(0);
            let (stage, view) = match case.get("stage").and_then(J::as_str) {
                Some(name) => {
                    let st = stage_of(name);
                    (st, guest_view::stage_view(st, &request, &mut selection, &config, &lang))
                }
                None => guest_view::initial_view(&request, &mut selection, &config, &lang),
            };
            json!({"stage": stage_name(stage), "text": view.text, "buttons": view.buttons.as_deref().map(kb),
                   "slave_options": selection.slave_options, "script_page": selection.script_page})
        }
        "progress" => progress_case(case),
        other => return crate::export_ops::run(other, case),
    })
}

struct MapLang(std::collections::HashMap<String, String>);

impl ProgressLang for MapLang {
    fn get(&self, key: &str) -> String {
        self.0.get(key).cloned().unwrap_or_default()
    }
}

/// Progress text: bars, single-backend text, the combined text and realtime limits.
fn progress_case(case: &J) -> J {
    let lang: std::sync::Arc<dyn ProgressLang> = match case.get("lang").and_then(J::as_object) {
        Some(map) => std::sync::Arc::new(MapLang(
            map.iter().map(|(k, v)| (k.clone(), v.as_str().unwrap_or_default().to_string())).collect(),
        )),
        None => std::sync::Arc::new(koipy_bot::builtin_language()),
    };
    let u = |v: &J| v.as_u64().unwrap_or(0) as usize;
    let arr = |key: &str| case.get(key).and_then(J::as_array).cloned().unwrap_or_default();
    let bars: Vec<J> = arr("bars")
        .iter()
        .map(|b| {
            let (bar, pct) = progress_bar(u(&b[0]), u(&b[1]), lang.as_ref());
            json!([bar, pct])
        })
        .collect();
    let singles: Vec<J> = arr("single")
        .iter()
        .map(|s| {
            json!(format_single_progress(
                s[0].as_i64().unwrap_or(0) as i32,
                u(&s[1]),
                u(&s[2]),
                s[3].as_i64().unwrap_or(0),
                s[4].as_str().unwrap_or(""),
                lang.as_ref()
            ))
        })
        .collect();
    let multis: Vec<J> = arr("multi")
        .iter()
        .map(|m| {
            let states = m.as_array().cloned().unwrap_or_default();
            let comments: Vec<(String, String)> = states
                .iter()
                .map(|s| (s["id"].as_str().unwrap_or("").to_string(), s["comment"].as_str().unwrap_or("").to_string()))
                .collect();
            let mut obs = MultiBackendProgressObserver::new(0, 0, 0, &comments, None, lang.clone(), None);
            for (state, s) in obs.states.iter_mut().zip(states.iter()) {
                state.total = u(&s["total"]);
                state.current = u(&s["current"]);
                state.queuing = s["queuing"].as_i64().unwrap_or(0);
                state.error = s["error"].as_str().unwrap_or("").to_string();
            }
            json!(obs.build_text())
        })
        .collect();
    let limits: Vec<J> = arr("rl").iter().map(|r| json!(realtime_limit(u(&r[0]), u(&r[1])))).collect();
    json!({"bars": bars, "single": singles, "multi": multis, "rl": limits})
}
