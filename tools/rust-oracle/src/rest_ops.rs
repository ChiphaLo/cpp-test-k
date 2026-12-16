//! Golden ops for the third phase: result cleaning, Clash cleaning, and later
//! the callback pages and the task pipeline.

use koipy_core::cleaner::clash::ClashCleaner;
use koipy_core::cleaner::result::{self, ResultCleaner};
use koipy_core::subconvet::producers;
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
        other => return Err(format!("unknown op {other}")),
    })
}
