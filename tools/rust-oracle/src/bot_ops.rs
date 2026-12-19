//! Golden ops for upstream koipy-bot (filters, command parsing, callback URIs, keyboards).

use koipy_bot::command::{ChatKind, parse_invocation};
use koipy_bot::filters::{self, FloodLimiter};
use koipy_bot::query::{self, InlineButton, PageLang};
use koipy_bot::text_utils::{self, GuessTextInput, GuessTextReply};
use serde_json::{Value as J, json};

fn yaml(v: &J) -> serde_yaml::Value {
    serde_yaml::to_value(v).expect("json to yaml")
}

fn yaml_list(case: &J, key: &str) -> Vec<serde_yaml::Value> {
    case.get(key).and_then(J::as_array).map(|a| a.iter().map(yaml).collect()).unwrap_or_default()
}

fn opt_i64(case: &J, key: &str) -> Option<i64> {
    case.get(key).and_then(J::as_i64)
}

fn opt_s<'a>(case: &'a J, key: &str) -> Option<&'a str> {
    case.get(key).and_then(J::as_str)
}

fn strs(case: &J, key: &str) -> Vec<String> {
    case.get(key)
        .and_then(J::as_array)
        .map(|a| a.iter().filter_map(|v| v.as_str().map(str::to_string)).collect())
        .unwrap_or_default()
}

fn buttons(rows: &[Vec<InlineButton>]) -> J {
    J::Array(
        rows.iter()
            .map(|row| J::Array(row.iter().map(|b| json!([b.text, b.callback_data, b.url])).collect()))
            .collect(),
    )
}

fn sorted_ids(set: std::collections::HashSet<i64>) -> J {
    let mut v: Vec<i64> = set.into_iter().collect();
    v.sort();
    json!(v)
}

fn sorted_names(set: std::collections::HashSet<String>) -> J {
    let mut v: Vec<String> = set.into_iter().collect();
    v.sort();
    json!(v)
}

pub fn run(op: &str, case: &J) -> Result<J, String> {
    let input = case.get("input").and_then(J::as_str).unwrap_or("");
    Ok(match op {
        "bot_parse_invocation" => match parse_invocation(input) {
            None => J::Null,
            Some(inv) => json!({"name": inv.name, "target": inv.target, "args": inv.args, "raw_args": inv.raw_args}),
        },
        "bot_split_actor" => {
            let (ids, names) = filters::split_actor_config(&yaml_list(case, "values"));
            json!({"ids": sorted_ids(ids), "names": sorted_names(names)})
        }
        "bot_actor" => {
            let values = yaml_list(case, "values");
            let user = yaml_list(case, "user");
            let id = opt_i64(case, "actor");
            let name = opt_s(case, "username");
            json!({
                "in": filters::is_actor_in(&values, id, name),
                "admin": id.map(|id| filters::is_admin_actor(&values, id, name)),
                "member": id.map(|id| filters::is_member_actor(&values, &user, id, name)),
            })
        }
        "bot_callback_master" => J::Bool(filters::callback_master_allows(
            &yaml_list(case, "user"),
            case["strict"].as_bool().unwrap_or(false),
            &yaml_list(case, "admin"),
            opt_i64(case, "owner"),
            opt_i64(case, "actor"),
            opt_s(case, "username"),
        )),
        "bot_group_filter" => {
            let wl = strs(case, "whitelist");
            let wl: Vec<&str> = wl.iter().map(String::as_str).collect();
            J::Bool(filters::group_filter_allows(
                &yaml_list(case, "group"),
                &wl,
                opt_i64(case, "chat").unwrap_or(0),
                opt_s(case, "command"),
                opt_i64(case, "my").unwrap_or(0) as i32,
                opt_i64(case, "cy").unwrap_or(0) as i32,
            ))
        }
        "bot_anti_group" => J::Bool(filters::anti_group_should_leave(
            case["anti"].as_bool().unwrap_or(false),
            opt_i64(case, "added_by").unwrap_or(0),
            &yaml_list(case, "admin"),
        )),
        "bot_length_filter" => {
            let f = filters::LengthFilter::new(
                opt_i64(case, "length").unwrap_or(-1),
                opt_i64(case, "min").unwrap_or(-1),
                opt_i64(case, "max").unwrap_or(-1),
            )
            .map_err(|e| e.to_string())?;
            let lens = case["lens"].as_array().cloned().unwrap_or_default();
            J::Array(lens.iter().map(|n| J::Bool(f.matches(n.as_u64().unwrap_or(0) as usize))).collect())
        }
        "bot_flood" => {
            // [chat_id, limit, millis since start]
            let mut limiter = FloodLimiter::new();
            let base = std::time::Instant::now();
            let steps = case["steps"].as_array().cloned().unwrap_or_default();
            let out: Vec<J> = steps
                .iter()
                .map(|s| {
                    let now = base + std::time::Duration::from_millis(s[2].as_u64().unwrap_or(0));
                    J::Bool(limiter.check_at(s[0].as_i64().unwrap_or(0), s[1].as_f64().unwrap_or(0.0), now))
                })
                .collect();
            json!({"flooded": out, "tracked": limiter.tracked_chats()})
        }
        "bot_flood_applies" => {
            let kind = match input {
                "private" => ChatKind::Private,
                "group" => ChatKind::Group,
                _ => ChatKind::Channel,
            };
            J::Bool(filters::flood::flood_applies(
                kind,
                case["include_guest"].as_bool().unwrap_or(false),
                case["guest"].as_bool().unwrap_or(false),
            ))
        }
        "bot_parse_proxy" => match text_utils::parse_proxy(opt_s(case, "url")) {
            Err(e) => return Err(e.to_string()),
            Ok(None) => J::Null,
            Ok(Some(p)) => json!({"scheme": p.scheme, "hostname": p.hostname, "port": p.port,
                                  "username": p.username, "password": p.password}),
        },
        "bot_guess_text" => {
            let reply = case.get("reply").filter(|r| !r.is_null()).map(|r| GuessTextReply {
                text: r.get("text").and_then(J::as_str).map(str::to_string),
                same_id: r["same_id"].as_bool().unwrap_or(false),
                empty: r["empty"].as_bool().unwrap_or(false),
            });
            J::String(text_utils::guess_text(&GuessTextInput {
                text: opt_s(case, "text").map(str::to_string),
                quote_text: opt_s(case, "quote").map(str::to_string),
                reply,
            }))
        }
        "bot_page_of_keyboard" => match case.get("rows").and_then(J::as_array) {
            None => json!(text_utils::get_current_page_with_keyboard(None)),
            Some(rows) => {
                let kb: Vec<Vec<InlineButton>> = rows
                    .iter()
                    .map(|r| {
                        r.as_array()
                            .map(|a| {
                                a.iter()
                                    .map(|t| InlineButton {
                                        text: t.as_str().unwrap_or("").to_string(),
                                        callback_data: String::new(),
                                        url: None,
                                    })
                                    .collect()
                            })
                            .unwrap_or_default()
                    })
                    .collect();
                json!(text_utils::get_current_page_with_keyboard(Some(&kb)))
            }
        },
        "bot_quote_plus" => J::String(query::callback_uri::quote_plus(input)),
        "bot_unquote_plus" => J::String(query::callback_uri::unquote_plus(input)),
        "bot_build" => {
            let params: Vec<(String, Option<String>)> = case["params"]
                .as_array()
                .cloned()
                .unwrap_or_default()
                .iter()
                .map(|p| (p[0].as_str().unwrap_or("").to_string(), p[1].as_str().map(str::to_string)))
                .collect();
            let refs: Vec<(&str, Option<&str>)> = params.iter().map(|(k, v)| (k.as_str(), v.as_deref())).collect();
            J::String(query::build(input, &refs))
        }
        "bot_build_from_api" => {
            let params: Vec<(String, String)> = case["params"]
                .as_array()
                .cloned()
                .unwrap_or_default()
                .iter()
                .map(|p| (p[0].as_str().unwrap_or("").to_string(), p[1].as_str().unwrap_or("").to_string()))
                .collect();
            let refs: Vec<(&str, &str)> = params.iter().map(|(k, v)| (k.as_str(), v.as_str())).collect();
            J::String(query::build_from_api(input, &refs))
        }
        "bot_parse_callback" => {
            let p = query::parse_callback(input);
            json!({"path": p.path, "params": p.params})
        }
        "bot_strip_scheme" => J::String(query::strip_scheme(input).to_string()),
        "bot_callback_data" => J::String(query::build_callback_data(input, case["split"].as_str().unwrap_or(""), case["ct"].as_str().unwrap_or(""))),
        "bot_content_keyboard" => {
            let call = case.get("call").and_then(J::as_array).map(|_| strs(case, "call"));
            buttons(&query::keyboard::build_content_keyboard(
                &strs(case, "content"),
                input,
                case["split"].as_str().unwrap_or(""),
                case["start"].as_u64().unwrap_or(0) as usize,
                case["end"].as_u64().unwrap_or(0) as usize,
                case["column"].as_u64().unwrap_or(1) as usize,
                call.as_deref(),
            ))
        }
        "bot_page_frame" => {
            let l = &case["lang"];
            let g = |k: &str| l.get(k).and_then(J::as_str).unwrap_or("").to_string();
            let lang = PageLang {
                page: g("page"),
                page1: g("page1"),
                page2: g("page2"),
                page3: g("page3"),
                page4: g("page4"),
                page5: g("page5"),
                page6: g("page6"),
            };
            let call = case.get("call").and_then(J::as_array).map(|_| strs(case, "call"));
            buttons(&query::page_frame(
                &lang,
                input,
                case["contentprefix"].as_str().unwrap_or(""),
                &strs(case, "content"),
                case["split"].as_str().unwrap_or(""),
                case["page"].as_i64().unwrap_or(1),
                case["row"].as_u64().unwrap_or(1) as usize,
                case["column"].as_u64().unwrap_or(1) as usize,
                call.as_deref(),
            ))
        }
        "bot_config_label" => J::String(query::ConfigButtonLabel::render(
            case["index"].as_u64().unwrap_or(0) as usize,
            &yaml(&case["item"]),
        )),
        "bot_api_check" => match query::api::check() {
            Ok(()) => J::Null,
            Err(e) => return Err(e),
        },
        other => return crate::bot_cmd_ops::run(other, case),
    })
}
