//! Golden ops for upstream koipy-bot's command layer: dispatch decisions and handlers.

use std::path::PathBuf;

use koipy_bot::command::impls::{crud, grant, info, langcmd, power, rule, task};
use koipy_bot::command::{
    self, Access, Action, ChatKind, Decision, DenyReason, DispatchEnv, DocumentSource, Format, IgnoreReason,
    MessageContext, Permission, Registry, builtin,
};
use koipy_bot::filters::{FloodLimiter, GateVerdict, LicenseGate};
use koipy_bot::query::InlineButton;
use koipy_bot::{AppState, builtin_language};
use koipy_core::config::KoiConfig;
use serde_json::{Value as J, json};

type Handler = fn(&MessageContext, &AppState) -> Vec<Action>;

struct FixedGate(Option<String>);

impl LicenseGate for FixedGate {
    fn check(&self, _ctx: &MessageContext, _config: &KoiConfig) -> GateVerdict {
        match &self.0 {
            None => GateVerdict::Allow,
            Some(text) => GateVerdict::Deny(text.clone()),
        }
    }
}

fn buttons(rows: &[Vec<InlineButton>]) -> J {
    J::Array(
        rows.iter()
            .map(|row| J::Array(row.iter().map(|b| json!([b.text, b.callback_data, b.url])).collect()))
            .collect(),
    )
}

fn format_name(format: Format) -> &'static str {
    match format {
        Format::Plain => "plain",
        Format::Html => "html",
        Format::Markdown => "markdown",
    }
}

fn action_json(action: &Action) -> J {
    match action {
        Action::Reply { text, format } => json!({"type": "reply", "text": text, "format": format_name(*format)}),
        Action::ReplyRich { markdown, fallback, buttons: b } => {
            json!({"type": "rich", "markdown": markdown, "fallback": fallback, "buttons": buttons(b)})
        }
        Action::ReplyKeyboard { text, format, buttons: b } => {
            json!({"type": "keyboard", "text": text, "format": format_name(*format), "buttons": buttons(b)})
        }
        Action::ReplyEphemeral { text, format, delete_after_secs } => json!({
            "type": "ephemeral", "text": text, "format": format_name(*format), "delete_after_secs": delete_after_secs
        }),
        Action::SendDocument { source, caption, delete_after_secs } => {
            let source = match source {
                DocumentSource::Path(p) => json!({"path": p}),
                DocumentSource::Bytes { data, name } => {
                    json!({"data": String::from_utf8_lossy(data), "name": name})
                }
            };
            json!({"type": "document", "source": source, "caption": caption, "delete_after_secs": delete_after_secs})
        }
        Action::SubmitTask { command, args, options } => {
            json!({"type": "submit", "command": command, "args": args, "options": options})
        }
        Action::InvitePass { params } => json!({"type": "invite_pass", "params": params}),
        Action::Shutdown { text, restart } => json!({
            "type": "shutdown",
            "text": text.as_ref().map(|(t, f)| json!([t, format_name(*f)])),
            "restart": restart
        }),
        Action::LeaveChat { chat_id } => json!({"type": "leave", "chat_id": chat_id}),
        other => json!({"type": "other", "debug": format!("{other:?}")}),
    }
}

/// Replaces elapsed times ("<1ms", "0.42ms") with "{T}" so outputs are stable.
fn normalize_ms(text: &str) -> String {
    let chars: Vec<char> = text.chars().collect();
    let mut out = String::new();
    let mut i = 0;
    while i < chars.len() {
        if chars[i] == 'm' && i + 1 < chars.len() && chars[i + 1] == 's' {
            let mut j = out.chars().count();
            let out_chars: Vec<char> = out.chars().collect();
            while j > 0 && (out_chars[j - 1].is_ascii_digit() || out_chars[j - 1] == '.' || out_chars[j - 1] == '<') {
                j -= 1;
            }
            if out_chars[j..].iter().any(|c| c.is_ascii_digit()) {
                out = out_chars[..j].iter().collect();
                out.push_str("{T}");
                i += 2;
                continue;
            }
        }
        out.push(chars[i]);
        i += 1;
    }
    out
}

fn normalize_json(value: J) -> J {
    match value {
        J::String(s) => J::String(normalize_ms(&s)),
        J::Array(a) => J::Array(a.into_iter().map(normalize_json).collect()),
        J::Object(o) => J::Object(o.into_iter().map(|(k, v)| (k, normalize_json(v))).collect()),
        other => other,
    }
}

fn chat_kind(text: &str) -> ChatKind {
    match text {
        "group" => ChatKind::Group,
        "channel" => ChatKind::Channel,
        _ => ChatKind::Private,
    }
}

fn ctx_from(case: &J) -> MessageContext {
    let c = &case["ctx"];
    MessageContext {
        chat_id: c["chat_id"].as_i64().unwrap_or(1),
        sender_id: c.get("sender_id").and_then(J::as_i64),
        sender_username: c.get("username").and_then(J::as_str).map(str::to_string),
        message_id: c["message_id"].as_i64().unwrap_or(1) as i32,
        text: c["text"].as_str().unwrap_or("").to_string(),
        chat_kind: chat_kind(c["kind"].as_str().unwrap_or("private")),
        reply_to_message_id: c.get("reply_to_message_id").and_then(J::as_i64).map(|v| v as i32),
        reply_to_sender_id: c.get("reply_to_sender_id").and_then(J::as_i64),
        replies_to_bot: c["replies_to_bot"].as_bool().unwrap_or(false),
        reply_text: c.get("reply_text").and_then(J::as_str).map(str::to_string),
    }
}

fn config_from(case: &J) -> Result<KoiConfig, String> {
    let text = case["config"].as_str().unwrap_or("{}");
    KoiConfig::from_yaml_str(text).map_err(|e| e.to_string())
}

fn access_json(access: Access) -> J {
    let permission = match access.permission {
        Permission::Tourist => "tourist",
        Permission::User => "user",
        Permission::Admin => "admin",
    };
    json!({"permission": permission, "private_only": access.private_only, "licensed": access.requires_license})
}

fn decision_json(decision: Decision) -> J {
    match decision {
        Decision::Handle { invocation, .. } => json!({
            "handle": {"name": invocation.name, "target": invocation.target, "args": invocation.args,
                       "raw_args": invocation.raw_args}
        }),
        Decision::Ignore(reason) => {
            let (kind, detail) = match reason {
                IgnoreReason::NotACommand => ("not_a_command", None),
                IgnoreReason::UnknownCommand(name) => ("unknown_command", Some(name)),
                IgnoreReason::NotAddressed => ("not_addressed", None),
                IgnoreReason::AddressedToOther(name) => ("addressed_to_other", Some(name)),
                IgnoreReason::BypassMode => ("bypass_mode", None),
                IgnoreReason::FloodLimited => ("flood_limited", None),
                IgnoreReason::NotInPrivateChat => ("not_in_private_chat", None),
            };
            json!({"ignore": kind, "detail": detail})
        }
        Decision::Deny { reason, reply } => {
            let reason = match reason {
                DenyReason::NotAdmin => "not_admin",
                DenyReason::NotUser => "not_user",
                DenyReason::License => "license",
                _ => "other",
            };
            json!({"deny": reason, "reply": reply})
        }
    }
}

fn handler_by_name(name: &str) -> Option<Handler> {
    Some(match name {
        "start" => builtin::start,
        "help" => builtin::help,
        "id" => builtin::id,
        "killme" => power::killme,
        "restart" => power::restart,
        "nightshift" => power::nightshift,
        "leave" => power::leave,
        "reload" => power::reload,
        "grant" => grant::grant,
        "get_cfg" => crud::get_cfg,
        "set_cfg" => crud::set_cfg,
        "del_cfg" => crud::del_cfg,
        "lang" => langcmd::lang,
        "system" => info::system,
        "license" => info::license,
        "demo" => info::demo,
        "rule_new" => rule::rule_new,
        "rule_remove" => rule::rule_remove,
        "task_stub" => task::task_stub,
        _ => return None,
    })
}

fn config_summary(config: &KoiConfig) -> J {
    json!({
        "admin": serde_json::to_value(&config.admin).unwrap_or(J::Null),
        "user": serde_json::to_value(&config.user).unwrap_or(J::Null),
        "invert": config.image.invert,
        "antiGroup": config.bot.antiGroup,
        "rules": config.rules.iter().map(|r| json!([r.name, r.url, r.owner])).collect::<Vec<_>>(),
    })
}

pub fn run(op: &str, case: &J) -> Result<J, String> {
    Ok(match op {
        "bot_decide" => {
            let config = config_from(case)?;
            let language = builtin_language();
            let usernames: Vec<String> = case["bot_usernames"]
                .as_array()
                .map(|a| a.iter().filter_map(J::as_str).map(str::to_string).collect())
                .unwrap_or_default();
            let gate = FixedGate(case.get("gate_deny").and_then(J::as_str).map(str::to_string));
            let env = DispatchEnv { bot_usernames: &usernames, config: &config, language: &language, license_gate: &gate };
            let registry = Registry::with_all();
            let mut flood = FloodLimiter::new();
            let ctx = ctx_from(case);
            let mut out = Vec::new();
            let repeat = case["repeat"].as_u64().unwrap_or(1);
            for _ in 0..repeat {
                out.push(decision_json(command::decide(&ctx, &env, &registry, &mut flood)));
            }
            J::Array(out)
        }
        "bot_registry" => {
            let registry = Registry::with_all();
            let names: Vec<&str> = case["names"].as_array().map(|a| a.iter().filter_map(J::as_str).collect()).unwrap_or_default();
            J::Array(names.iter().map(|n| registry.access(n).map(access_json).unwrap_or(J::Null)).collect())
        }
        "bot_task_handlers" => {
            let config = config_from(case)?;
            json!(command::impls::task_handler_list(&config).into_iter().collect::<Vec<_>>())
        }
        "bot_yaml_debug" => {
            let value: serde_yaml::Value =
                serde_yaml::from_str(case["input"].as_str().unwrap_or("")).map_err(|e| e.to_string())?;
            J::String(format!("{value:?}"))
        }
        "bot_handler" => {
            let config = config_from(case)?;
            let state = AppState::new(config, builtin_language());
            if let Some(dir) = case.get("resources_dir").and_then(J::as_str) {
                state.set_resources_dir(PathBuf::from(dir));
            }
            let name = case["handler"].as_str().unwrap_or("");
            let handler = handler_by_name(name).ok_or_else(|| format!("unknown handler {name}"))?;
            let ctx = ctx_from(case);
            let actions = handler(&ctx, &state);
            json!({
                "actions": normalize_json(J::Array(actions.iter().map(action_json).collect())),
                "after": config_summary(&state.config()),
            })
        }
        other => return Err(format!("unknown op {other}")),
    })
}
