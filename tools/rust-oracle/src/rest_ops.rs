//! Golden ops for the third phase: result cleaning, Clash cleaning, and later
//! the callback pages and the task pipeline.

use koipy_core::cleaner::clash::ClashCleaner;
use koipy_core::cleaner::result::{self, ResultCleaner};
use koipy_core::subconvet::producers;
use koipy_bot::miaospeed::request as rq;
use koipy_bot::miaospeed::task_builder as tb;
use koipy_bot::query::keyboard::InlineButton;
use koipy_bot::query::router::{self, CallbackRoute, GuestRoute};
use koipy_bot::query::selector as sel;
use koipy_core::localization::LanguagePack;
use koipy_core::types::ipcheck::NetworkMetricResult;
use std::collections::{BTreeMap, BTreeSet};
use koipy_bot::miaospeed::task_types::{SlaveRuntimeOption, TaskRequest};
use koipy_core::config::KoiConfig;
use koipy_core::config::model::{MiaoSpeedSlave, RuntimeCfg, Script};
use koipy_core::types::items::ItemType;
use serde_json::{Value as J, json};

fn b(case: &J, key: &str) -> bool {
    case.get(key).and_then(J::as_bool).unwrap_or(false)
}

fn s<'a>(case: &'a J, key: &str) -> &'a str {
    case.get(key).and_then(J::as_str).unwrap_or("")
}

fn clash_state(c: &ClashCleaner) -> J {
    json!({
        "yaml": producers::value_to_json(&c.yaml),
        "names": c.nodes_name(),
        "proxies": c.get_proxies().iter().map(producers::value_to_json).collect::<Vec<_>>(),
        "pass_info": c.pass_info,
        "extras": c.extras(),
        "dns": producers::value_to_json(&c.dns()),
        "hosts": producers::value_to_json(&c.hosts()),
    })
}

fn items_of(case: &J) -> Result<Vec<ItemType>, String> {
    let mut out = Vec::new();
    for v in case.get("items").and_then(J::as_array).cloned().unwrap_or_default() {
        let script = match v.get("script") {
            Some(sv) if !sv.is_null() => Some(serde_json::from_value::<Script>(sv.clone()).map_err(|e| e.to_string())?),
            _ => None,
        };
        out.push(ItemType { name: v["name"].as_str().unwrap_or("").to_string(), script });
    }
    Ok(out)
}

fn runtime_of(case: &J) -> SlaveRuntimeOption {
    SlaveRuntimeOption::from_obj(&case.get("runtime").and_then(J::as_object).cloned().unwrap_or_default())
}

fn runtime_view(r: &SlaveRuntimeOption) -> J {
    json!({"ipstack": r.ipstack, "entrance": r.entrance, "output": r.output, "speedFiles": r.speedFiles,
           "protectContent": r.protectContent, "enableDNSInject": r.enableDNSInject, "pingURL": r.pingURL,
           "speedThreads": r.speedThreads, "duration": r.duration, "stunURL": r.stunURL})
}

fn full_runtime_view(r: &SlaveRuntimeOption) -> J {
    json!({"pingURL": r.pingURL, "speedFiles": r.speedFiles, "speedThreads": r.speedThreads, "speedNodes": r.speedNodes,
           "stunURL": r.stunURL, "ipstack": r.ipstack, "duration": r.duration, "entrance": r.entrance,
           "includeFilter": r.includeFilter, "excludeFilter": r.excludeFilter, "sort": r.sort, "output": r.output,
           "realtime": r.realtime, "disableSubCvt": r.disableSubCvt, "protectContent": r.protectContent,
           "enableDNSInject": r.enableDNSInject})
}

fn slaves_of(case: &J) -> Result<Vec<MiaoSpeedSlave>, String> {
    serde_json::from_value(case.get("slaves").cloned().unwrap_or(json!([]))).map_err(|e| e.to_string())
}

fn build_view(r: &tb::TaskRequestBuildResult) -> J {
    let t = &r.request.task;
    json!({
        "command": r.request.command,
        "task": {"taskID": t.taskID, "url": t.url, "site": t.site, "name": t.name, "creator": t.creator,
                 "addons": t.addons},
        "runtime": full_runtime_view(&r.request.runtime),
        "items": r.request.items.iter().map(|i| json!([i.name, i.script.as_ref().map(|x| x.name.clone())])).collect::<Vec<_>>(),
        "slaves": r.request.slaves.iter().map(|x| json!([x.id, x.comment])).collect::<Vec<_>>(),
        "slave": r.request.slave.as_ref().map(|x| x.id.clone()),
        "command_cfg": r.resolution.command_cfg.as_ref().map(|c| c.name.clone()),
        "command_rule": r.resolution.command_rule.as_ref().map(|c| c.name.clone()),
        "positional_rule": r.resolution.positional_rule.as_ref().map(|c| c.name.clone()),
        "selected_items": r.selected_items,
        "slave_ids": r.slave_ids,
    })
}

fn kind_of(dbg: String) -> String {
    dbg.split(|c: char| c == ' ' || c == '(').next().unwrap_or("").to_string()
}

fn guest_view(g: &GuestRoute) -> J {
    let mut out = json!({"kind": kind_of(format!("{g:?}"))});
    match g {
        GuestRoute::SlaveToggle { index } | GuestRoute::ScriptToggle { index } => out["index"] = json!(index),
        GuestRoute::SlavePage { page } | GuestRoute::ScriptPage { page } => out["page"] = json!(page),
        GuestRoute::Sort { key: t } | GuestRoute::Quick { name: t } => out["text"] = json!(t),
        _ => {}
    }
    out
}

fn route_view(r: &CallbackRoute) -> J {
    let mut out = json!({"kind": kind_of(format!("{r:?}"))});
    match r {
        CallbackRoute::ScriptToggle { name: t }
        | CallbackRoute::Sort { key: t }
        | CallbackRoute::SlaveSelect { slave_id: t }
        | CallbackRoute::SlaveMultiToggle { slave_id: t }
        | CallbackRoute::LangSelect { code: t }
        | CallbackRoute::Unknown { data: t } => out["text"] = json!(t),
        CallbackRoute::ScriptPage { page }
        | CallbackRoute::SlavePage { page }
        | CallbackRoute::SlaveMultiPage { page }
        | CallbackRoute::RuleSettingPage { page }
        | CallbackRoute::CfgPage { page } => out["page"] = json!(page),
        CallbackRoute::CfgContent { index } => out["index"] = json!(index),
        CallbackRoute::RuleSetting { action, name } => {
            out["action"] = json!(action);
            out["name"] = json!(name);
        }
        CallbackRoute::Guest(g) => out["guest"] = guest_view(g),
        _ => {}
    }
    out
}

fn kb(rows: &[Vec<InlineButton>]) -> J {
    J::Array(rows.iter().map(|row| J::Array(row.iter().map(|b| json!([b.text, b.callback_data, b.url])).collect())).collect())
}

fn strs(case: &J, key: &str) -> Vec<String> {
    case.get(key).and_then(J::as_array).cloned().unwrap_or_default()
        .iter().filter_map(|v| v.as_str().map(str::to_string)).collect()
}

fn pack_of(case: &J) -> Result<LanguagePack, String> {
    match case.get("pack").and_then(J::as_str) {
        Some(text) => LanguagePack::from_yaml_str(text).map_err(|e| e.to_string()),
        None => Ok(koipy_bot::builtin_language()),
    }
}

fn invite_view(o: &[sel::InviteOption]) -> J {
    J::Array(o.iter().map(|x| json!([x.name, x.text, x.rule])).collect())
}

fn matrix_view(m: &[koipy_core::miaospeed::SlaveRequestMatrixEntry]) -> J {
    J::Array(m.iter().map(|e| e.to_wire_value()).collect())
}

pub fn run(op: &str, case: &J) -> Result<J, String> {
    let lang = std::sync::Arc::new(koipy_bot::builtin_language());
    Ok(match op {
        "result_start" => {
            let c = ResultCleaner::new(lang, s(case, "speed_format"));
            let data = case["data"].as_object().cloned().unwrap_or_default();
            J::Object(c.start(data, s(case, "sort")))
        }
        "result_sort" => {
            let c = ResultCleaner::new(lang, s(case, "speed_format"));
            let mut data = case["data"].as_object().cloned().unwrap_or_default();
            c.sort(&mut data, s(case, "sort"));
            J::Object(data)
        }
        "result_padding" => {
            let c = ResultCleaner::new(lang, s(case, "speed_format"));
            let mut data = case["data"].as_object().cloned().unwrap_or_default();
            c.padding(&mut data);
            J::Object(data)
        }
        "result_format_size" => {
            let c = ResultCleaner::new(lang, s(case, "speed_format"));
            J::String(c.format_size(case["size"].as_f64().unwrap_or(0.0)))
        }
        "result_normalize_type" => J::String(result::normalize_proxy_type(&case["value"])),
        "result_py_str" => J::String(result::py_str(&case["value"])),
        "clash_new" => {
            let config = case.get("config").and_then(J::as_str);
            let c = ClashCleaner::new(config, case["strict"].as_bool().unwrap_or(false));
            clash_state(&c)
        }
        "clash_filter" => {
            let mut c = ClashCleaner::new(case.get("config").and_then(J::as_str), false);
            let out = c.node_filter(s(case, "include"), s(case, "exclude"), false);
            json!({"out": out, "state": clash_state(&c)})
        }
        "clash_pass_info" => json!(ClashCleaner::extract_pass_info(s(case, "input"))),
        "clash_raw_bytes" => {
            let bytes: Vec<u8> = case["bytes"].as_array().map(|a| a.iter().filter_map(J::as_u64).map(|b| b as u8).collect()).unwrap_or_default();
            J::String(ClashCleaner::read_raw_bytes(&bytes))
        }
        "sel_invite" => {
            let config = KoiConfig::from_yaml_str(case.get("config").and_then(J::as_str).unwrap_or("{}"))
                .map_err(|e| e.to_string())?;
            let pack = pack_of(case)?;
            let texts = sel::invite_builtin_texts(&pack);
            let options = sel::build_invite_options(&config.bot.commands, &texts);
            let names = strs(case, "names");
            let find: Vec<J> = names.iter().map(|n| json!(sel::find_invite_command(&config.bot.commands, n)
                .map(|c| (c.name.clone(), c.title.clone())))).collect();
            let normalized: Vec<J> = names.iter().map(|n| json!(sel::normalize_invite_task_name(Some(n)))).collect();
            let scripts = sel::script_names(&config);
            let items: Vec<J> = names.iter().map(|n| json!(sel::invite_item_selection(n, &scripts, &config.rules))).collect();
            let extra = strs(case, "additional");
            let keyboard = match sel::invite_keyboard(s(case, "username"), s(case, "key"), &options,
                    if case.get("additional").is_some() { Some(&extra) } else { None }) {
                Ok(k) => kb(&k),
                Err(e) => json!({"error": e}),
            };
            json!({"texts": texts, "options": invite_view(&options),
                   "types": sel::get_invite_task_types(&config.bot.commands, &texts),
                   "find": find, "normalized": normalized, "scripts": scripts, "items": items, "keyboard": keyboard})
        }
        "sel_sort" => {
            let key = s(case, "key");
            let guest = if sel::SORT_OPTIONS.iter().any(|o| o.guest_key == key) {
                json!(sel::sort_option_from_guest_key(key))
            } else {
                J::Null
            };
            let pack = pack_of(case)?;
            json!({"guest": guest, "normal": sel::sort_option_value(key), "keyboard": kb(&sel::sort_selector_buttons(&pack)),
                   "stage": sel::GuestStage::next(b(case, "a"), b(case, "b"), b(case, "c")).as_str()})
        }
        "sel_cache" => {
            let mut c = sel::SelectionCache::default();
            c.slave_options = strs(case, "slave_options");
            let options = strs(case, "options");
            let mut rule_item: BTreeMap<&str, Vec<String>> = BTreeMap::new();
            let ri = case.get("rule_item").and_then(J::as_object).cloned().unwrap_or_default();
            let ri_vals: Vec<(String, Vec<String>)> = ri.iter().map(|(k, v)| (k.clone(),
                v.as_array().cloned().unwrap_or_default().iter().filter_map(|x| x.as_str().map(str::to_string)).collect())).collect();
            for (k, v) in &ri_vals { rule_item.insert(k.as_str(), v.clone()); }
            let mut log = Vec::new();
            for step in case.get("steps").and_then(J::as_array).cloned().unwrap_or_default() {
                let op = step[0].as_str().unwrap_or("");
                let arg = &step[1];
                let r = match op {
                    "script" => { c.toggle_script(arg.as_str().unwrap_or("")); J::Null }
                    "slave" => { c.toggle_slave(arg.as_str().unwrap_or("")); J::Null }
                    "lock" => { c.lock_page(arg.as_i64().unwrap_or(0)); J::Null }
                    "at" => json!(c.guest_toggle_slave_at(arg.as_u64().unwrap_or(0) as usize).is_some()),
                    "quick" => json!(c.guest_quick_action(arg.as_str().unwrap_or(""), &options, &rule_item)),
                    "set_slave" => { c.slave = arg.as_str().map(str::to_string); J::Null }
                    "set_sort" => { c.sort = arg.as_str().map(str::to_string); J::Null }
                    _ => J::Null,
                };
                log.push(json!([r, format!("{:?}", c.flow_stage())]));
            }
            json!({"log": log, "selected": c.selected, "locked": c.locked, "slaves": c.slaves})
        }
        "sel_validate" => {
            let mut warning = None;
            match sel::slave_selection_validate(&strs(case, "selected"), b(case, "standard"), s(case, "alert"), &mut warning) {
                Ok(v) => json!({"ok": v, "warning": warning}),
                Err(e) => json!({"error": e}),
            }
        }
        "sel_guest_script" => {
            let selected: BTreeSet<String> = strs(case, "selected").into_iter().collect();
            let v = sel::guest_script_view(&strs(case, "options"), &selected, case.get("page").and_then(J::as_i64).unwrap_or(1));
            json!({"page": v.page, "max": v.max_page, "visible": v.visible, "checked": v.checked,
                   "buttons": kb(&sel::guest_script_buttons(&v))})
        }
        "sel_slaves" => {
            let config = KoiConfig::from_yaml_str(case.get("config").and_then(J::as_str).unwrap_or("{}"))
                .map_err(|e| e.to_string())?;
            let metric: Option<NetworkMetricResult> = match case.get("metric") {
                Some(m) => Some(serde_json::from_value(m.clone()).map_err(|e| e.to_string())?),
                None => None,
            };
            let pack = pack_of(case)?;
            let visible = sel::visible_slaves_with(&config, metric.as_ref());
            let selected: BTreeSet<String> = strs(case, "selected").into_iter().collect();
            let page = case.get("page").and_then(J::as_i64).unwrap_or(1);
            json!({"visible": visible.iter().map(|v| json!([v.id, v.comment])).collect::<Vec<_>>(),
                   "single": kb(&sel::slave_selector_buttons(&pack, &visible, page)),
                   "multi": kb(&sel::slave_multi_selector_buttons(&pack, &visible, &selected, page))})
        }
        "sel_scripts" => {
            let pack = pack_of(case)?;
            let selected: BTreeSet<String> = strs(case, "selected").into_iter().collect();
            let locked: BTreeSet<i64> = case.get("locked").and_then(J::as_array).cloned().unwrap_or_default()
                .iter().filter_map(J::as_i64).collect();
            let raw = strs(case, "raw");
            let page = case.get("page").and_then(J::as_i64).unwrap_or(1);
            let mut tr = TaskRequest::default();
            tr.task.site = s(case, "site").to_string();
            tr.items = items_of(case)?;
            json!({"initial": kb(&sel::script_selector_buttons_initial(&pack, &raw, &selected, page)),
                   "callback": kb(&sel::script_selector_buttons_callback(&pack, &raw, &selected, page, &locked)),
                   "submit_text": sel::submission_text(&pack, &tr),
                   "submit_kb": kb(&sel::submission_keyboard(&pack, &tr))})
        }
        "route" => {
            let bytes: Vec<u8> = match case.get("bytes").and_then(J::as_array) {
                Some(list) => list.iter().map(|b| b.as_u64().unwrap_or(0) as u8).collect(),
                None => s(case, "data").as_bytes().to_vec(),
            };
            route_view(&router::route(&bytes))
        }
        "task_profile" => {
            let p = tb::get_builtin_task_profile(s(case, "command"));
            json!({"items": p.items, "sort": p.sort})
        }
        "task_build" => {
            let config = KoiConfig::from_yaml_str(case.get("config").and_then(J::as_str).unwrap_or("{}"))
                .map_err(|e| e.to_string())?;
            let lang = koipy_bot::builtin_language();
            let document = case.get("document").filter(|d| !d.is_null()).map(|d| tb::TaskDocument {
                file_id: d.get("file_id").and_then(J::as_str).map(str::to_string),
                file_unique_id: d.get("file_unique_id").and_then(J::as_str).map(str::to_string),
            });
            let inv = tb::TaskInvocation {
                actor_id: case.get("actor").and_then(J::as_i64),
                command: s(case, "command").to_string(),
                arguments: case.get("arguments").and_then(J::as_array).cloned().unwrap_or_default()
                    .iter().filter_map(|v| v.as_str().map(str::to_string)).collect(),
                options: case.get("options").cloned().unwrap_or(J::Null),
                text: String::new(),
                reply_text: case.get("reply_text").and_then(J::as_str).map(str::to_string),
                document,
            };
            let enforce = case.get("enforce").and_then(J::as_bool).unwrap_or(true);
            let materialize = case.get("materialize").and_then(J::as_bool).unwrap_or(true);
            match tb::TaskRequestBuilder::new(&config, &lang).build_with(&inv, None, enforce, materialize) {
                Ok(r) => build_view(&r),
                Err(tb::TaskBuildError::Invalid(m)) => json!({"invalid": m}),
                Err(tb::TaskBuildError::Forbidden(m)) => json!({"forbidden": m}),
            }
        }
        "task_runtime" => {
            let mut r = runtime_of(case);
            if let Some(d) = case.get("defaults") {
                let cfg: RuntimeCfg = serde_json::from_value(d.clone()).map_err(|e| e.to_string())?;
                r.from_runtime(&cfg);
            }
            full_runtime_view(&r)
        }
        "task_flags" => {
            let mut tr = TaskRequest::default();
            tr.items = items_of(case)?;
            let slaves = slaves_of(case)?;
            tr.slave = slaves.first().cloned();
            tr.task.taskID = s(case, "task_id").to_string();
            tr.task.url = s(case, "url").to_string();
            tr.task.site = s(case, "site").to_string();
            tr.task.creator = case.get("creator").and_then(J::as_i64);
            json!({"speed": tr.contain_speed(), "uspeed": tr.contain_uspeed(), "geo": tr.contain_geo(),
                   "script": tr.contain_script(), "ping": tr.contain_ping(), "ready": tr.is_ready(),
                   "task_ready": tr.task.ready()})
        }
        "task_set_slave" => {
            let slaves = slaves_of(case)?;
            let ids: Vec<String> = case.get("ids").and_then(J::as_array).cloned().unwrap_or_default()
                .iter().filter_map(|v| v.as_str().map(str::to_string)).collect();
            let id_refs: Vec<&str> = ids.iter().map(String::as_str).collect();
            let mut tr = TaskRequest::default();
            tr.set_slave(&id_refs, &slaves, case.get("comment").and_then(J::as_str));
            json!({"slaves": tr.slaves.iter().map(|x| json!([x.id, x.comment])).collect::<Vec<_>>(),
                   "slave": tr.slave.as_ref().map(|x| json!([x.id, x.comment]))})
        }
        "task_merge_items" => {
            let config = KoiConfig::from_yaml_str(case.get("config").and_then(J::as_str).unwrap_or("{}"))
                .map_err(|e| e.to_string())?;
            let mut tr = TaskRequest::default();
            tr.items = items_of(case)?;
            let list: Vec<String> = case.get("list").and_then(J::as_array).cloned().unwrap_or_default()
                .iter().filter_map(|v| v.as_str().map(str::to_string)).collect();
            tr.merge_items(&list, &config);
            J::Array(tr.items.iter().map(|i| json!({"name": i.name,
                "script": i.script.as_ref().map(|x| json!([x.name, x.rank, x.content]))})).collect())
        }
        "request_matrix" => {
            if case.get("items").is_none() {
                matrix_view(&rq::build_request_matrix(None))
            } else {
                matrix_view(&rq::build_request_matrix(Some(&items_of(case)?)))
            }
        }
        "request_resolve_runtime" => {
            let defaults = match case.get("defaults") {
                Some(d) => Some(serde_json::from_value::<RuntimeCfg>(d.clone()).map_err(|e| e.to_string())?),
                None => None,
            };
            runtime_view(&rq::resolve_runtime_options(&runtime_of(case), defaults.as_ref()))
        }
        "request_python_repr" => J::String(rq::python_repr(&case["value"])),
        "request_normalize_slave" => {
            let slave: MiaoSpeedSlave = serde_json::from_value(case["slave"].clone()).map_err(|e| e.to_string())?;
            let n = rq::normalize_slave(&slave);
            json!({"path": n.path, "slave": serde_json::to_value(&n).map_err(|e| e.to_string())?})
        }
        "request_build" => {
            let slave: MiaoSpeedSlave = serde_json::from_value(case["slave"].clone()).map_err(|e| e.to_string())?;
            let mut tr = TaskRequest::default();
            tr.items = items_of(case)?;
            tr.task.site = s(case, "site").to_string();
            tr.runtime = runtime_of(case);
            tr.proxies = case.get("proxies").and_then(J::as_array).cloned().unwrap_or_default();
            tr.extra = case.get("extra").and_then(J::as_object).cloned().unwrap_or_default();
            tr.dns_conf = case.get("dns").cloned().unwrap_or(J::Null);
            tr.hosts_conf = case.get("hosts").cloned().unwrap_or(J::Null);
            let index = case.get("index").and_then(J::as_u64).unwrap_or(0) as usize;
            let total = case.get("total").and_then(J::as_u64).unwrap_or(1) as usize;
            match rq::MiaoSpeedRequestFactory.build(&tr, &slave, index, total, s(case, "version"), s(case, "invoker")) {
                Ok(b) => json!({
                    "request": b.spec.request.to_wire_value(),
                    "path": b.spec.slave.path,
                    "nodes": b.spec.nodes.len(),
                    "metadata": [b.spec.metadata.index, b.spec.metadata.total],
                    "config": b.config.to_wire_value(),
                }),
                Err(e) => json!({"error": e.to_string()}),
            }
        }
        other => return crate::pipeline_ops::run(other, case),
    })
}
