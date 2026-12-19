//! Golden-file oracle: reads a JSON array of cases on stdin, runs each through
//! upstream koipy-core, and prints the cases with an `expected` field added
//! (`{"ok": ...}` or `{"err": "..."}`).

mod bot_cmd_ops;
mod bot_ops;
mod pipeline_ops;
mod views_ops;
mod draw_ops;
mod export_ops;
mod rest_ops;

use koipy_core::cleaner::{self, ArgCleaner};
use koipy_core::config::{KoiConfig, ParsedSlave, SubConverterCfg};
use koipy_core::localization::{self, EntityKind, LanguagePack};
use koipy_core::miaospeed::signature::hash_ms;
use koipy_core::parser::command::{YamlCommandExecutor, detect_type, infer_and_parse_value, parse_command};
use koipy_core::parser::yaml_path::YamlPathHandler;
use koipy_core::safe;
use koipy_core::config::{Script, SlaveOption};
use koipy_core::miaospeed as ms;
use koipy_core::types::ipcheck::{NetworkMetricResult, NetworkMetrics};
use koipy_core::types::items::{self, ItemType};
use koipy_core::types::subinfo::{self, SubInfo};
use koipy_core::subconvet::{self, parsers, producers, util, yaml_dump};
use serde_json::{Value as J, json};
use std::io::Read;

fn to_json(v: &serde_yaml::Value) -> J {
    producers::value_to_json(v)
}

fn s<'a>(case: &'a J, key: &str) -> &'a str {
    case.get(key).and_then(J::as_str).unwrap_or("")
}

fn b(case: &J, key: &str, default: bool) -> bool {
    case.get(key).and_then(J::as_bool).unwrap_or(default)
}

fn cfg(case: &J) -> SubConverterCfg {
    match case.get("cfg") {
        Some(v) => serde_json::from_value(v.clone()).expect("cfg"),
        None => SubConverterCfg::default(),
    }
}

fn opt_str(v: Option<String>) -> J {
    v.map(J::String).unwrap_or(J::Null)
}

fn run(case: &J) -> Result<J, String> {
    let op = s(case, "op");
    let input = s(case, "input");
    Ok(match op {
        "urlsplit" => {
            let u = util::urlsplit(input);
            json!({"scheme": u.scheme, "username": u.username, "password": u.password, "hostname": u.hostname,
                   "port": u.port, "path": u.path, "query": u.query, "fragment": u.fragment})
        }
        "parse_line" => to_json(&serde_yaml::Value::Mapping(
            parsers::parse_line(input).map_err(|e| e.to_string())?,
        )),
        "parse_subscription" => {
            let proxies = subconvet::parse_subscription(input, b(case, "strict", false)).map_err(|e| e.to_string())?;
            J::Array(proxies.into_iter().map(|p| to_json(&serde_yaml::Value::Mapping(p))).collect())
        }
        "convert" => J::String(
            subconvet::convert(input, s(case, "target"), b(case, "strict", false)).map_err(|e| e.to_string())?,
        ),
        "yaml_dump" => {
            let value: serde_yaml::Value = serde_yaml::from_str(input).map_err(|e| e.to_string())?;
            let options = yaml_dump::YamlDumpOptions {
                allow_unicode: b(case, "allow_unicode", true),
                sort_keys: b(case, "sort_keys", false),
            };
            J::String(yaml_dump::dump(&value, options))
        }
        "infer_value" => {
            let v = infer_and_parse_value(input);
            json!({"value": to_json(&v), "type": detect_type(&v).as_display()})
        }
        "parse_command" => {
            let p = parse_command(input)?;
            json!({"operation": p.operation, "path": p.path, "value": to_json(&p.value)})
        }
        "yaml_path" => {
            let mut handler = YamlPathHandler::from_yaml(s(case, "yaml")).map_err(|e| e.to_string())?;
            let mut results = Vec::new();
            {
                let mut exec = YamlCommandExecutor::new(&mut handler);
                for cmd in case.get("commands").and_then(J::as_array).into_iter().flatten() {
                    let (ok, msg, value) = exec.execute(cmd.as_str().unwrap_or(""));
                    results.push(json!({"ok": ok, "message": msg, "value": value.as_ref().map(to_json)}));
                }
            }
            json!({"results": results, "data": to_json(handler.data()), "paths": handler.get_all_paths("")})
        }
        "b64decode_text" => J::String(util::b64decode_text(input)),
        "parse_query" => to_json(&serde_yaml::Value::Mapping(util::parse_query(input))),
        "split_csv" => json!(parsers::split_csv(input)),
        "parse_command_option" => cleaner::parse_command_option(input),
        "parse_site" => J::String(cleaner::parse_site(input)),
        "parse_url" => {
            let c = case.get("cfg").map(|_| cfg(case));
            opt_str(cleaner::parse_url(input, c.as_ref()))
        }
        "sub_convert" => J::String(cleaner::sub_convert(input, &cfg(case))),
        "protocol_join" => J::String(cleaner::protocol_join(input, &cfg(case))),
        "hide_sensitive_address" => J::String(cleaner::hide_sensitive_address(input)),
        "is_valid_path" => J::Bool(cleaner::is_valid_path(input)),
        "remove_mentions" => {
            let names: Vec<String> = case
                .get("usernames")
                .and_then(J::as_array)
                .into_iter()
                .flatten()
                .filter_map(|v| v.as_str().map(str::to_string))
                .collect();
            match ArgCleaner::remove_standalone_mentions(Some(input), &names) {
                Some(v) => json!(v),
                None => J::Null,
            }
        }
        "getarg" => json!(ArgCleaner::getarg(Some(input), s(case, "sep"))),
        "age_decrypt" => {
            let out = safe::decrypt_age_if_needed(input.as_bytes(), s(case, "key")).map_err(|e| e.to_string())?;
            J::String(String::from_utf8_lossy(&out).into_owned())
        }
        "age_decrypt_sha256" => {
            let out = safe::decrypt_age_if_needed(input.as_bytes(), s(case, "key")).map_err(|e| e.to_string())?;
            json!({"len": out.len(), "sha256": String::from_utf8_lossy(&safe::sha256_32bytes(&String::from_utf8_lossy(&out))).into_owned()})
        }
        "fernet_decrypt" => {
            let out = safe::fernet_decrypt(input, s(case, "key")).map_err(|e| e.to_string())?;
            J::String(String::from_utf8_lossy(&out).into_owned())
        }
        "xor_text" => json!(safe::xor_text(input.as_bytes(), s(case, "key"))),
        "gen_xor_key" => J::String(safe::gen_xor_key()),
        "sha256_32bytes" => J::String(String::from_utf8_lossy(&safe::sha256_32bytes(input)).into_owned()),
        "hash_ms" => J::String(hash_ms(s(case, "build_token"), s(case, "token"), input)),
        "yaml_roundtrip" => {
            let value: serde_yaml::Value = serde_yaml::from_str(input).map_err(|e| e.to_string())?;
            J::String(serde_yaml::to_string(&value).map_err(|e| e.to_string())?)
        }
        "config_load" => {
            let cfg = KoiConfig::from_yaml_str(input).map_err(|e| e.to_string())?;
            config_summary(&cfg)?
        }
        "config_patch" => {
            let mut cfg = KoiConfig::from_yaml_str(input).map_err(|e| e.to_string())?;
            let patch: serde_yaml::Value = serde_yaml::from_str(s(case, "patch")).map_err(|e| e.to_string())?;
            cfg.apply_patch(&patch).map_err(|e| e.to_string())?;
            J::String(cfg.to_yaml_string_with(false, true).map_err(|e| e.to_string())?)
        }
        "redact_token" => J::String(koipy_core::config::redact_token(input)),
        "pixel_threshold" => {
            let p = koipy_core::config::Pixel::from_threshold(input);
            json!([p.width, p.height])
        }
        "sort_alias" => opt_str(koipy_core::config::sort_alias(input).map(str::to_string)),
        "speed_format" => J::String(koipy_core::config::speed_format_from_str(input).to_string()),
        "log_level_no" => match koipy_core::config::log_level_no(input) {
            Some(v) if v.is_infinite() => J::String("inf".into()),
            Some(v) => json!(v),
            None => J::Null,
        },
        "credentials" => {
            let cfg = KoiConfig::from_yaml_str(input).map_err(|e| e.to_string())?;
            let c = koipy_core::config::BotCredentials::from_config(&cfg.bot).map_err(|e| e.to_string())?;
            json!({"api_id": c.api_id, "api_hash": c.api_hash, "bot_token": c.bot_token, "redacted": c.redacted_token()})
        }
        "loc_parse" => {
            let meta = localization::parse_loc(input, &str_list(case, "args"));
            loc_meta(&meta)
        }
        "format_args" => J::String(localization::format_args(input, &str_list(case, "args"))),
        "color_parse" => opt_str(localization::color::parse(input)),
        "markdown" => {
            let (text, entities) = localization::parse_markdown(input, b(case, "strict", true));
            let entities: Vec<J> = entities
                .iter()
                .map(|e| {
                    let mut kind = match &e.kind {
                        EntityKind::Bold => json!({"type": "Bold"}),
                        EntityKind::Italic => json!({"type": "Italic"}),
                        EntityKind::Underline => json!({"type": "Underline"}),
                        EntityKind::Strike => json!({"type": "Strike"}),
                        EntityKind::Spoiler => json!({"type": "Spoiler"}),
                        EntityKind::Code => json!({"type": "Code"}),
                        EntityKind::Pre { language } => json!({"type": "Pre", "language": language}),
                        EntityKind::Blockquote { collapsed } => json!({"type": "Blockquote", "collapsed": collapsed}),
                        EntityKind::TextUrl { url } => json!({"type": "TextUrl", "url": url}),
                        EntityKind::MentionName { user_id } => json!({"type": "MentionName", "user_id": user_id}),
                    };
                    kind["offset"] = json!(e.offset);
                    kind["length"] = json!(e.length);
                    kind
                })
                .collect();
            json!({"text": text, "entities": entities})
        }
        "pack_load" => {
            let pack = LanguagePack::from_yaml_str(input).map_err(|e| e.to_string())?;
            let entries: Vec<J> = pack.keys().map(|k| json!([k, pack.get(k)])).collect();
            let key = s(case, "key");
            json!({"entries": entries, "yaml": pack.to_yaml().map_err(|e| e.to_string())?,
                   "render": loc_meta(&pack.render(key, &str_list(case, "args")))})
        }
        "format_ms" => J::String(NetworkMetrics::format_ms(case.get("ms").and_then(J::as_f64).unwrap_or(f64::NAN))),
        "metrics" => {
            let result: NetworkMetricResult =
                serde_json::from_str(input).map_err(|e| format!("invalid metrics: {e}"))?;
            let flags: Vec<J> = result
                .metrics
                .iter()
                .map(|m| json!([m.available(), m.counts_as_failure(), m.is_present()]))
                .collect();
            json!({"json": result.to_json(), "truthy": result.is_truthy(), "flags": flags})
        }
        "subinfo" => {
            let obj: J = serde_json::from_str(input).map_err(|e| e.to_string())?;
            let info = SubInfo::from_obj(&obj);
            let now = case.get("now").and_then(J::as_f64).unwrap_or(0.0);
            let (d, h, m) = info.diff_at(now);
            let mut out = json!({
                "info": serde_json::to_value(&info).map_err(|e| e.to_string())?,
                "expired_at": info.expired_at(now),
                "diff": [d, h, m],
                "fmt": [info.format_upload(), info.format_download(), info.format_total(),
                        info.format_used(), info.format_remain()],
                "units": [SubInfo::get_uint(info.upload).0, SubInfo::get_uint(info.used).0],
            });
            // pretty_str reads the clock only for a positive expire.
            if info.expire <= 0.0 {
                let pack = match s(case, "lang") {
                    "" => LanguagePack::default(),
                    file => LanguagePack::from_yaml_file(format!("resources/localization/{file}"))
                        .map_err(|e| e.to_string())?,
                };
                out["pretty"] = J::String(info.pretty_str(&pack));
                out["expstr"] = J::String(info.expstr());
            }
            out
        }
        "py_round" => {
            let v = case.get("value").and_then(J::as_f64).unwrap_or(0.0);
            json!([subinfo::py_round(v), subinfo::py_round1(v)])
        }
        "builtin_item" => {
            let item = ItemType::from_name(input);
            json!({"item": item_json(&item), "uspeed": items::is_uspeed_item(input), "speed": items::is_speed_item(input),
                   "geo": items::is_geo_item(input), "ping": items::is_ping_item(input),
                   "builtin": items::is_builtin_item(input),
                   "merged": items::merge_item_by_name(input).map(|i| item_json(&i)),
                   "preset": items::BuiltinItemPresetCatalog::items(input),
                   "command": items::BuiltinItemPresetCatalog::command_names(input)})
        }
        "item_from_script" => {
            let scripts: Vec<Script> = serde_json::from_str(input).map_err(|e| e.to_string())?;
            let mut resolved: Vec<ItemType> = scripts.iter().map(ItemType::from_script).collect();
            let found = items::script_item_from_scripts(s(case, "name"), &scripts).map(|i| item_json(&i));
            items::sort_items_by_rank(&mut resolved);
            json!({"sorted": resolved.iter().map(item_json).collect::<Vec<_>>(), "found": found})
        }
        "ms_request" => {
            let parsed: J = serde_json::from_str(input).map_err(|e| e.to_string())?;
            let mut req = ms::SlaveRequest::from_obj(&parsed);
            if let Some(extra) = case.get("extra") {
                req.apply_extra(Some(extra));
            }
            if let Some(raw) = case.get("extra_raw").and_then(J::as_str) {
                let extra: J = serde_json::from_str(raw).map_err(|e| e.to_string())?;
                req.apply_extra(Some(&extra));
            }
            let signed = req.signed(s(case, "token"), s(case, "build_token"));
            json!({"json": req.to_json(), "wire": serde_json::to_string(&req.to_wire_value()).unwrap(),
                   "signed": signed.to_json(), "challenge": signed.Challenge})
        }
        "ms_response" => {
            let parsed: J = serde_json::from_str(input).map_err(|e| e.to_string())?;
            J::String(serde_json::to_string(&ms::SlaveResponse::from_obj(&parsed).to_wire_value()).unwrap())
        }
        "ms_scheme" => {
            let parsed: J = serde_json::from_str(input).map_err(|e| e.to_string())?;
            J::String(serde_json::to_string(&ms::MiaoSpeedSchemeData::from_obj(&parsed).to_wire_value()).unwrap())
        }
        "ms_configs" => {
            let parsed: J = serde_json::from_str(input).map_err(|e| e.to_string())?;
            let mut cfg = match case.get("option") {
                Some(o) => ms::SlaveRequestConfigs::from_option(
                    &serde_json::from_value::<SlaveOption>(o.clone()).map_err(|e| e.to_string())?),
                None => ms::SlaveRequestConfigs::from_obj(&parsed),
            };
            if let Some(rt) = case.get("runtime") {
                let runtime = ms::types::SlaveRuntimeOption {
                    pingURL: rt.get("pingURL").and_then(J::as_str).map(str::to_string),
                    speedFiles: str_list(rt, "speedFiles"),
                    speedThreads: rt.get("speedThreads").and_then(J::as_i64),
                    stunURL: rt.get("stunURL").and_then(J::as_str).map(str::to_string),
                    duration: rt.get("duration").and_then(J::as_i64),
                    enableDNSInject: rt.get("enableDNSInject").and_then(J::as_bool),
                };
                cfg.merge_runtime(Some(&runtime), case.get("dns"), case.get("hosts"));
            }
            let check = if b(case, "check", true) { cfg.check().err().map(|e| e.to_string()) } else { None };
            json!({"check": check, "wire": serde_json::to_string(&cfg.to_wire_value()).unwrap()})
        }
        "ms_dns" => {
            let injector = ms::MihomoDnsInjector::new(case.get("dns"), case.get("hosts"));
            let servers = case.get("servers").and_then(J::as_array).cloned().unwrap_or_default();
            let flags: Vec<bool> = servers.iter().map(ms::MihomoDnsInjector::is_token).collect();
            json!({"token": injector.encode_token().map_err(|e| e.to_string()),
                   "applied": injector.apply(&servers, b(case, "enabled", true)), "is_token": flags})
        }
        "ms_matrix" => json!({"type": ms::SlaveRequestMatrixType::from_wire(input).as_str(),
                              "vendor": ms::VendorType::from_wire(input).as_str(),
                              "script": ms::ScriptType::from_wire(input).as_str()}),
        "ms_endpoint" => {
            use koipy_core::miaospeed::transport::MiaoSpeedEndpoint;
            let address = case.get("address").and_then(J::as_str);
            let path = case.get("path").and_then(J::as_str);
            match MiaoSpeedEndpoint::from_address(address, path) {
                Ok(ep) => json!({"host": ep.host, "port": ep.port, "path": ep.path, "url_host": ep.url_host(),
                                 "ws": ep.ws_url("ws"), "wss": ep.ws_url("wss")}),
                Err(e) => json!({"error": e.to_string()}),
            }
        }
        "ms_reverse" => {
            use koipy_core::miaospeed::reverse::{ReverseDecodeError, ReverseFrame, ReverseSigner};
            let parsed: J = serde_json::from_str(input).map_err(|e| e.to_string())?;
            let err = |e: ReverseDecodeError| match e {
                ReverseDecodeError::Silent(m) => json!({"silent": true, "message": m}),
                ReverseDecodeError::Rejected(m) => json!({"silent": false, "message": m}),
            };
            let frame = match ReverseFrame::decode(&parsed) {
                Ok(f) => json!({"wire": serde_json::to_string(&f.to_wire_value()).unwrap()}),
                Err(e) => json!({"error": err(e)}),
            };
            let reply = match ReverseFrame::decode_reply(&parsed) {
                Ok(f) => json!({"wire": f.to_json()}),
                Err(e) => json!({"error": err(e)}),
            };
            let signer = ReverseSigner::new(s(case, "token"), s(case, "build_token"));
            json!({"frame": frame, "reply": reply,
                   "hello_sign": signer.hello(s(case, "nonce"), s(case, "ts")),
                   "ack_sign": signer.ack(s(case, "nonce"))})
        }
        "ms_is_local" => json!(koipy_core::miaospeed::transport::is_local_address(input)),
        "ms_ssl_param" => {
            use koipy_core::miaospeed::transport::{MiaoSpeedSslContextFactory, MiaoSpeedTlsConfig, SslParam};
            let cfg = MiaoSpeedTlsConfig {
                tls: case["tls"].as_bool().unwrap_or(false),
                mtls: case["mtls"].as_bool().unwrap_or(false),
                skip_cert_verify: case["skip"].as_bool().unwrap_or(false),
                client_cert_file: s(case, "cert").to_string(),
                client_key_file: s(case, "key").to_string(),
                ca_cert_file: s(case, "ca").to_string(),
            };
            let factory = MiaoSpeedSslContextFactory { tls_config: &cfg, host: input };
            match factory.create_ssl_param() {
                Ok(SslParam::Off) => json!({"scheme": factory.scheme(), "param": null}),
                Ok(SslParam::Context(spec)) => json!({"scheme": factory.scheme(), "param": {
                    "check_hostname": spec.check_hostname, "verify_disabled": spec.verify_disabled,
                    "use_system_roots": spec.use_system_roots, "ca_files": spec.ca_files.len(),
                    "client_cert": spec.client_cert_file.is_some(), "client_key": spec.client_key_file.is_some()}}),
                // Absolute paths depend on the checkout location.
                Err(e) => {
                    let root = format!("{}/", std::env::current_dir().map(|p| p.display().to_string()).unwrap_or_default());
                    json!({"scheme": factory.scheme(), "error": e.to_string().replace(&root, "{ROOT}/")})
                }
            }
        }
        other => return bot_ops::run(other, case),
    })
}

fn item_json(item: &ItemType) -> J {
    json!({"name": item.name, "script": item.script.as_ref().map(|sc| json!({
        "type": sc.r#type, "name": sc.name, "rank": sc.rank, "content": sc.content}))})
}

fn str_list(case: &J, key: &str) -> Vec<String> {
    case.get(key)
        .and_then(J::as_array)
        .map(|a| a.iter().filter_map(|v| v.as_str().map(str::to_string)).collect())
        .unwrap_or_default()
}

fn loc_meta(meta: &localization::LocMetadata) -> J {
    let spans: Vec<J> = meta
        .spans
        .iter()
        .map(|sp| {
            let color = sp.color.as_ref().map(|c| json!({"value": c.value, "rgb": c.is_rgb()}));
            json!({"text": sp.text, "color": color, "emoji_id": sp.emoji_id})
        })
        .collect();
    json!({"text": meta.text, "spans": spans, "semantic": meta.semantic_color()})
}

fn config_summary(cfg: &KoiConfig) -> Result<J, String> {
    let e = |e: koipy_core::Error| e.to_string();
    let slaves: Vec<J> = cfg
        .slaveConfig
        .parsed_slaves()
        .iter()
        .map(|s| match s {
            ParsedSlave::MiaoSpeed(m) => json!({"kind": "miaospeed", "unsafe": m.is_unsafe(), "ready": m.ready(),
                                                 "reverse": m.is_reverse(), "key": m.transport_key()}),
            ParsedSlave::AiohttpWs(a) => json!({"kind": "websocket", "id": a.id, "path": a.path}),
        })
        .collect();
    Ok(json!({
        "yaml": cfg.to_yaml_string().map_err(e)?,
        "yaml_plain": cfg.to_yaml_string_with(false, false).map_err(e)?,
        "json": cfg.to_json_string().map_err(e)?,
        "safe": cfg.safe_copy().to_yaml_string_with(false, true).map_err(e)?,
        "display": cfg.runtime.to_display(&["pingURL"]),
        "slaves": slaves,
        "admins": koipy_core::config::admin_ids(&cfg.admin),
        "scripts": cfg.scripts().iter().map(|s| s.name.clone()).collect::<Vec<_>>(),
        "islocal": cfg.subconverter.islocal(),
        "age_key": cfg.subscription.age.effective_secret_key(),
    }))
}

fn main() {
    let mut raw = String::new();
    std::io::stdin().read_to_string(&mut raw).expect("stdin");
    let mut cases: Vec<J> = serde_json::from_str(&raw).expect("cases json");
    for case in &mut cases {
        let expected = match run(case) {
            Ok(v) => json!({"ok": v}),
            Err(e) => json!({"err": e}),
        };
        case.as_object_mut().expect("case object").insert("expected".into(), expected);
    }
    println!("{}", serde_json::to_string_pretty(&cases).expect("serialize"));
}
