//! Golden ops for the third phase: result cleaning, Clash cleaning, and later
//! the callback pages and the task pipeline.

use koipy_core::cleaner::clash::ClashCleaner;
use koipy_core::cleaner::result::{self, ResultCleaner};
use koipy_core::subconvet::producers;
use koipy_bot::miaospeed::request as rq;
use koipy_bot::miaospeed::task_types::{SlaveRuntimeOption, TaskRequest};
use koipy_core::config::KoiConfig;
use koipy_core::config::model::{MiaoSpeedSlave, RuntimeCfg, Script};
use koipy_core::types::items::ItemType;
use serde_json::{Value as J, json};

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
        other => return Err(format!("unknown op {other}")),
    })
}
