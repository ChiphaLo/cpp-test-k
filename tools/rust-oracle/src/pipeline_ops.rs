//! Golden ops for the speed-test pipeline: result accumulation, topology
//! tables, multi-backend merging and progress text.

use koipy_bot::backend::geo;
use koipy_bot::backend::merge::{BackendResultMerger, merge_geo_results};
use koipy_bot::miaospeed::results::{self as res, ResultAccumulator, ResultKeys};
use koipy_bot::miaospeed::task_types::{SlaveRuntimeOption, TaskResult};
use koipy_core::localization::LanguagePack;
use koipy_core::miaospeed::{MatrixResponse, SlaveRequest, SlaveResponse};
use serde_json::{Map, Value as J, json};

fn pack_of(case: &J) -> Result<LanguagePack, String> {
    match case.get("pack").and_then(J::as_str) {
        Some(text) => LanguagePack::from_yaml_str(text).map_err(|e| e.to_string()),
        None => Ok(koipy_bot::builtin_language()),
    }
}

fn keys_of(case: &J) -> Result<ResultKeys, String> {
    Ok(ResultKeys::from_pack(&pack_of(case)?))
}

fn keys_view(k: &ResultKeys) -> J {
    json!([k.node_name, k.r#type, k.thread, k.http_s_delay, k.http_delay, k.https_delay, k.tls_rtt, k.delay_rtt,
        k.udp_type, k.avg_speed, k.up_avg_speed, k.max_speed, k.up_max_speed, k.speed_per_second,
        k.up_speed_per_second, k.max_rtt, k.max_http, k.rtt_std_dev, k.http_std_dev, k.total_rtt, k.total_http,
        k.http_status_code, k.packet_loss, k.hijack, k.hijack_true, k.hijack_false, k.invalid, k.traffic_used,
        k.region, k.as_number, k.org, k.stack, k.cluster, k.inbound_ip_range, k.inbound_address, k.detail_region,
        k.outbound_ip, k.outbound_node_name, k.outbound_count, k.entrance, k.backend, k.mutil_backend,
        k.protocol_not_supported])
}

fn runtime_of(v: Option<&J>) -> SlaveRuntimeOption {
    SlaveRuntimeOption::from_obj(&v.and_then(J::as_object).cloned().unwrap_or_default())
}

fn arr(case: &J, key: &str) -> Vec<J> {
    case.get(key).and_then(J::as_array).cloned().unwrap_or_default()
}

fn strs(case: &J, key: &str) -> Vec<String> {
    arr(case, key).iter().filter_map(|v| v.as_str().map(str::to_string)).collect()
}

fn results_of(case: &J) -> Vec<TaskResult> {
    arr(case, "results")
        .iter()
        .map(|r| TaskResult {
            data: r.get("data").and_then(J::as_object).cloned().unwrap_or_default(),
            error: r.get("error").and_then(J::as_str).map(str::to_string),
            timeUsed: 0.0,
            startTime: r.get("start").and_then(J::as_f64).unwrap_or(0.0),
            endTime: r.get("end").and_then(J::as_f64).unwrap_or(0.0),
        })
        .collect()
}

fn task_result_view(r: &TaskResult, timed: bool) -> J {
    if timed {
        json!({"data": r.data, "start": r.startTime, "end": r.endTime, "used": r.timeUsed})
    } else {
        json!({"data": r.data})
    }
}

fn timed(results: &[TaskResult]) -> bool {
    results.iter().any(|r| r.startTime != 0.0) && results.iter().any(|r| r.endTime != 0.0)
}

pub fn run(op: &str, case: &J) -> Result<J, String> {
    Ok(match op {
        "res_keys" => keys_view(&keys_of(case)?),
        "res_color" => {
            let out: Vec<J> = strs(case, "inputs")
                .iter()
                .map(|t| {
                    let mut payload = Map::new();
                    payload.insert("Background".into(), J::String(t.clone()));
                    json!([res::normalize_color(t), res::extract_script_style(&payload)])
                })
                .collect();
            let extra: Vec<J> = arr(case, "payloads")
                .iter()
                .map(|p| J::Object(res::extract_script_style(&p.as_object().cloned().unwrap_or_default())))
                .collect();
            json!({"colors": out, "styles": extra})
        }
        "res_decode" => {
            let out: Vec<J> = arr(case, "payloads")
                .iter()
                .map(|p| match res::decode_matrix_payload(p.as_str()) {
                    Ok(m) => json!({"ok": m}),
                    Err(_) => json!({"error": true}),
                })
                .collect();
            json!(out)
        }
        "res_acc" => {
            let request = SlaveRequest::from_obj(case.get("request").unwrap_or(&J::Null));
            let nodes = arr(case, "nodes");
            let mut acc = ResultAccumulator::new(&request, &nodes);
            if case.get("pack").is_some() {
                acc = acc.with_keys(keys_of(case)?);
            }
            let mut log = Vec::new();
            for step in arr(case, "steps") {
                let op = step[0].as_str().unwrap_or("");
                let arg = &step[1];
                let out = match op {
                    "progress" => J::Object(acc.convert_progress(&SlaveResponse::from_obj(arg)).clone()),
                    "result" => J::Object(acc.convert_result(&SlaveResponse::from_obj(arg))),
                    "geo" => {
                        acc.convert_geo_result(arg);
                        J::Null
                    }
                    "set_geo" => {
                        acc.set_geo(runtime_of(Some(arg)));
                        json!(acc.wants_geo())
                    }
                    "snapshot" => J::Object(acc.snapshot()),
                    "take" => J::Object(acc.take_final_result()),
                    "apply" => {
                        let matrices: Vec<MatrixResponse> = arg
                            .as_array()
                            .cloned()
                            .unwrap_or_default()
                            .iter()
                            .map(MatrixResponse::from_obj)
                            .collect();
                        let mut info = Map::new();
                        acc.apply_matrices(&mut info, &matrices);
                        J::Object(info)
                    }
                    _ => J::Null,
                };
                log.push(out);
            }
            json!(log)
        }
        "geo_mask" => {
            let out: Vec<J> = strs(case, "ips")
                .iter()
                .map(|ip| json!([geo::ip_mask(ip, 0), geo::ip_mask(ip, 1), geo::ip_mask(ip, 2), geo::ip_mask(ip, 4), geo::ip_mask(ip, 9)]))
                .collect();
            let stacks: Vec<J> = arr(case, "payloads")
                .iter()
                .map(|p| json!(geo::get_stack(&p.as_object().cloned().unwrap_or_default())))
                .collect();
            json!({"masks": out, "stacks": stacks})
        }
        "geo_clean" => J::Object(geo::cleaning_geo(&arr(case, "res"), &runtime_of(case.get("runtime")), &keys_of(case)?)),
        "geo_multi" => {
            let geo_results: Vec<Option<Map<String, J>>> =
                arr(case, "geo").iter().map(|g| g.as_object().cloned()).collect();
            J::Object(geo::cleaning_geo_multi(&geo_results, &strs(case, "names"), &keys_of(case)?))
        }
        "merge" => {
            let results = results_of(case);
            let merger = BackendResultMerger { keys: keys_of(case)? };
            let reference = case.get("reference").and_then(J::as_array).cloned();
            let merged = merger.merge(&results, &strs(case, "names"), reference.as_deref());
            task_result_view(&merged, timed(&results))
        }
        "merge_geo" => {
            let results = results_of(case);
            let merged = merge_geo_results(
                &results,
                &strs(case, "names"),
                case.get("threads").and_then(J::as_i64).unwrap_or(0),
                &keys_of(case)?,
            );
            task_result_view(&merged, timed(&results))
        }
        other => return crate::views_ops::run(other, case),
    })
}
