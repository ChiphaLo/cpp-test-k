//! Golden ops for the configuration pages and the guest selection screens.

use std::collections::BTreeSet;

use koipy_bot::miaospeed::task_types::TaskRequest;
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
        other => return Err(format!("unknown op {other}")),
    })
}
