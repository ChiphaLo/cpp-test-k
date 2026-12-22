// Port of bot/src/telegram/callback.rs: button presses on the bot's messages.
//
// Ported: closing and cancelling keyboards, the task selector pages (backend,
// sort, test items, presets) and submitting from them, the config reload page,
// the speed-test controls (stop, realtime toggle) and invitations from the
// selector. The config editor, rule menu, language page and demo image are in
// pages.cpp. Not ported yet: guest (inline) sessions, which answer with an alert.
#include "koipy/telegram/callback.hpp"

#include <algorithm>
#include <utility>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/command.hpp"
#include "koipy/bot/filters.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/router.hpp"
#include "koipy/bot/speed_controls.hpp"
#include "koipy/config/loader.hpp"
#include "koipy/log.hpp"
#include "koipy/telegram/runner.hpp"
#include "koipy/types/items.hpp"

namespace koipy::telegram {

std::int64_t invite_owner_id(const bot::SelectionCache& cache, std::int64_t fallback) {
    if (cache.request && cache.request->task.creator) return *cache.request->task.creator;
    return fallback;
}

std::vector<std::string> script_page_slice(const std::vector<std::string>& raw, std::int64_t page) {
    constexpr std::int64_t PER_PAGE = 10;
    page = std::max<std::int64_t>(page, 1);
    const auto start = static_cast<std::size_t>((page - 1) * PER_PAGE);
    if (start >= raw.size()) return {};
    const auto end = std::min(start + static_cast<std::size_t>(PER_PAGE), raw.size());
    return {raw.begin() + static_cast<std::ptrdiff_t>(start), raw.begin() + static_cast<std::ptrdiff_t>(end)};
}

std::string python_set_repr(const std::set<std::string>& set) {
    if (set.empty()) return "set()";
    std::string out = "{";
    bool first = true;
    for (const auto& s : set) {
        if (!first) out += ", ";
        first = false;
        out += "'" + s + "'";
    }
    return out + "}";
}

bool reload_config(bot::AppState& state, bool save) {
    if (save) {
        try {
            state.commit_config(*state.config());
            return true;
        } catch (const std::exception& e) {
            log::warn(std::string("保存配置失败: ") + e.what());
            return false;
        }
    }
    const auto path = state.config_path();
    if (!path) return false;
    try {
        state.replace_config(config::load_file(*path).config);
        return true;
    } catch (const std::exception& e) {
        log::warn(std::string("重载配置失败: ") + e.what());
        return false;
    }
}

namespace {

std::string lang_or(const bot::AppState& state, std::string_view key, std::string_view fallback) {
    return bot::lang_text_or(state, key, fallback);
}

std::string lang_get(const bot::AppState& state, std::string_view key) {
    const auto pack = state.language();
    const std::string* s = pack->get(key);
    return s ? *s : std::string();
}

}  // namespace

// The selector message replies to the command, whose id keys the cache.
std::string BotRunner::selection_key(const CallbackQuery& query, std::int32_t& target_id) {
    target_id = query.message_id;
    try {
        if (auto reply = transport_.get_reply(query.chat_id, query.message_id); reply && reply->message_id != 0)
            target_id = reply->message_id;
    } catch (const std::exception&) {
        // The selector was not sent as a reply.
    }
    return std::to_string(query.chat_id) + ":" + std::to_string(target_id);
}

void BotRunner::edit_callback_message(const CallbackQuery& query, const std::string& text,
                                      const bot::Keyboard* buttons) {
    ops_.edit_message_text(query.chat_id, query.message_id, text, buttons);
}

void BotRunner::edit_script_selector(const CallbackQuery& query, const bot::SelectionCache& cache) {
    const auto config = state_.config();
    const auto buttons = bot::script_selector_buttons_callback(*state_.language(), bot::script_names(*config),
                                                               cache.selected, cache.page.value_or(1), cache.locked);
    transport_.edit_reply_markup(query.chat_id, query.message_id, &buttons);
}

void BotRunner::show_script_selector(const CallbackQuery& query, const bot::SelectionCache& cache) {
    const auto config = state_.config();
    const auto buttons =
        bot::script_selector_buttons_initial(*state_.language(), bot::script_names(*config), cache.selected, 1);
    edit_callback_message(query, lang_get(state_, "script_select"), &buttons);
}

void BotRunner::edit_slave_multi_selector(const CallbackQuery& query, const bot::SelectionCache& cache) {
    const auto config = state_.config();
    const std::set<std::string> selected(cache.slaves.begin(), cache.slaves.end());
    const auto buttons = bot::slave_multi_selector_buttons(*state_.language(), bot::visible_slaves(*config), selected,
                                                           cache.page.value_or(1));
    edit_callback_message(query, lang_get(state_, "slave_multi_select"), &buttons);
}

// The selector is done: the invitee gets the deep-link keyboard. The selector
// cache stays, keyed by the command, for invite_pass to read.
void BotRunner::invite_after_selector(const CallbackQuery& query, std::int32_t command_id,
                                      const bot::SelectionCache& cache) {
    std::int32_t target_id = command_id;
    if (cache.request && cache.request->task.messageID)
        target_id = static_cast<std::int32_t>(*cache.request->task.messageID);
    const std::int64_t owner_id = invite_owner_id(cache, query.chat_id);
    const std::int64_t target_user_id = cache.invite_target_uid.value_or(owner_id);
    const std::string owner_name = sender_display(owner_id);
    try {
        transport_.delete_message(query.chat_id, query.message_id, true);
    } catch (const std::exception& e) {
        log::debug(std::string("删除选择器消息失败: ") + e.what());
    }
    try {
        // CallbackQuery carries no topic, so the invitation goes to the main thread.
        start_invite(InviteTarget{query.chat_id, target_id, command_id, target_user_id, owner_id, owner_name,
                                  std::nullopt});
    } catch (const std::exception& e) {
        log::warn(std::string("发送邀请消息失败: ") + e.what());
    }
}

void BotRunner::advance_after_slave(const CallbackQuery& query, const std::string& key, std::int32_t target_id,
                                    const bot::SelectionCache& cache) {
    if (cache.sort) {
        if (!cache.selected.empty()) return submit_from_cache(query, key, target_id);
        if (cache.invite) return invite_after_selector(query, target_id, cache);
        return show_script_selector(query, cache);
    }
    const auto buttons = bot::sort_selector_buttons(*state_.language());
    edit_callback_message(query, lang_get(state_, "sort_select"), &buttons);
}

void BotRunner::apply_preset_and_submit(const CallbackQuery& query, const std::string& key, std::int32_t target_id,
                                        std::optional<std::string_view> preset,
                                        const std::vector<std::string>& items, bool include_configured) {
    auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
    if (include_configured)
        for (auto& name : bot::script_names(*state_.config())) cache.selected.insert(std::move(name));
    if (preset)
        for (const auto item : types::BuiltinItemPresetCatalog::items(*preset)) cache.selected.emplace(item);
    cache.selected.insert(items.begin(), items.end());
    bot::set_selection_cache(key, std::move(cache));
    submit_from_cache(query, key, target_id);
}

void BotRunner::submit_from_cache(const CallbackQuery& query, const std::string& key, std::int32_t target_id) {
    const auto cache = bot::selection_cache(key);
    if (!cache || !cache->request) {
        log::warn("cache_not_found: " + key);
        return;
    }
    bot::TaskRequest request = *cache->request;
    const auto config = request.config(state_);
    const auto lang = state_.language();
    apply_selection_cache(*cache, request, *config);

    if (!request.task.messageID || !request.task.chatID) {
        try {
            edit_callback_message(query, lang_get(state_, "parse_task_name"), nullptr);
        } catch (const std::exception&) {
        }
        return;
    }
    try {
        transport_.delete_message(query.chat_id, query.message_id, true);
    } catch (const std::exception&) {
    }
    const SentMessage sent = send_task_receipt(request, query.chat_id, target_id);

    bot::remove_selection_cache(key);
    spawn_job([chat_id = query.chat_id, sent, request = std::move(request)](const bot::TaskJobEnv& env) mutable {
        bot::run_selected_task_job(env, chat_id, sent.message_id, std::move(request));
    });
}

void BotRunner::handle_callback(const CallbackQuery& query) {
    using bot::RouteKind;
    const bot::CallbackRoute route = bot::route(query.data);
    auto alert = [&](const std::string& text) { transport_.answer_callback(query.query_id, text, true); };

    switch (route.kind) {
        case RouteKind::RuleSettingPage:
        case RouteKind::RuleSetting:
        case RouteKind::RuleNew:
        case RouteKind::RuleClose:
            // Answers the press itself: an alert when the presser may not use the menu.
            try {
                handle_rule_page(query, route);
            } catch (const std::exception& e) {
                log::warn(std::string("规则按钮处理失败: ") + e.what());
            }
            return;
        case RouteKind::Guest:
            try {
                handle_guest_button(query, route.guest);
            } catch (const std::exception& e) {
                log::warn(std::string("访客按钮处理失败: ") + e.what());
            }
            return;
        case RouteKind::SelectOk:  // upstream has no page for it either
        case RouteKind::Unknown:
            return alert(lang_or(state_, "unknown_callback", "❌ 未知的回调类型"));
        default:
            break;
    }

    const auto config = state_.config();
    // Reload buttons are for admins only (upstream f4531fd).
    if ((route.kind == RouteKind::CfgReloadPage || route.kind == RouteKind::CfgSaveAndReload ||
         route.kind == RouteKind::CfgReload) &&
        !bot::is_actor_in(config->admin, query.sender_id, query.sender_username)) {
        return alert(lang_or(state_, "is_not_admin", std::string(bot::IS_NOT_ADMIN_FALLBACK)));
    }
    // strictMode: only the task's owner and admins may press its buttons (upstream 8bef730).
    if (config->bot.strictMode && !query.inline_message_id) {
        std::optional<std::int64_t> owner;
        if (query.chat_id > 0) {
            owner = query.chat_id;
        } else {
            std::int32_t target = query.message_id;
            const auto cached = bot::selection_cache(selection_key(query, target));
            if (cached && cached->request && cached->request->task.creator) {
                owner = cached->request->task.creator;
            } else {
                try {
                    if (auto reply = transport_.get_reply(query.chat_id, query.message_id)) owner = reply->sender_id;
                } catch (const std::exception&) {
                }
            }
        }
        if (!bot::callback_master_allows(config->user, true, config->admin, owner, query.sender_id,
                                         query.sender_username))
            return alert(std::string(bot::CALLBACK_DENY_TEXT));
    }
    // The panel's About button replies like /about.
    if (route.kind == RouteKind::LicenseAbout) {
        try {
            transport_.answer_callback(query.query_id, "", false);
        } catch (const std::exception&) {
        }
        IncomingMessage msg;
        msg.ctx.chat_id = query.chat_id;
        msg.ctx.message_id = query.message_id;
        msg.ctx.chat_kind = query.chat_id > 0 ? bot::ChatKind::Private : bot::ChatKind::Group;
        msg.ctx.sender_id = state_.bot_id();
        run_actions(msg, bot::handlers::about(msg.ctx, state_));
        return;
    }

    std::int32_t target_id = query.message_id;
    const std::string key = selection_key(query, target_id);
    const auto lang = state_.language();
    try {
        switch (route.kind) {
            case RouteKind::KeyboardClose:
                bot::remove_selection_cache(key);
                transport_.delete_message(query.chat_id, query.message_id, true);
                break;
            case RouteKind::Cancel:
                bot::remove_selection_cache(key);
                edit_callback_message(query, lang_or(state_, "b_cancel2", "✅测试任务已取消"), nullptr);
                break;
            case RouteKind::CfgReloadPage: {
                const auto [text, buttons] = bot::handlers::reload_page(state_);
                edit_callback_message(query, text, &buttons);
                break;
            }
            case RouteKind::CfgSaveAndReload:
            case RouteKind::CfgReload: {
                const bool ok = reload_config(state_, route.kind == RouteKind::CfgSaveAndReload);
                edit_callback_message(query,
                                      ok ? lang_or(state_, "reload_ok", "✅配置重载成功~")
                                         : lang_or(state_, "reload_err", "❌配置重载失败"),
                                      nullptr);
                break;
            }
            case RouteKind::CfgPage:
            case RouteKind::CfgContent:
            case RouteKind::CfgComeback:
            case RouteKind::CfgDel:
            case RouteKind::CfgEdit:
                handle_cfg_page(query, route);
                break;
            case RouteKind::LangSelect:
                handle_lang_select(query, route.text);
                break;
            case RouteKind::DemoImage:
                // send_demo_image answers the press itself.
                send_demo_image(query);
                return;
            case RouteKind::ScriptPage: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                cache.page = route.page;
                bot::set_selection_cache(key, cache);
                edit_script_selector(query, cache);
                break;
            }
            case RouteKind::ScriptToggle: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                cache.toggle_script(route.text);
                bot::set_selection_cache(key, cache);
                edit_script_selector(query, cache);
                break;
            }
            case RouteKind::ScriptOkPage: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                const std::int64_t page = cache.page.value_or(1);
                cache.lock_page(page);
                bot::set_selection_cache(key, cache);
                const auto buttons = bot::script_selector_buttons_callback(
                    *lang, bot::script_names(*state_.config()), cache.selected, page, cache.locked);
                edit_callback_message(query, lang_get(state_, "selected_script") + python_set_repr(cache.selected),
                                      &buttons);
                break;
            }
            case RouteKind::Sort: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                if (auto value = bot::sort_option_value(route.text)) cache.sort = std::string(*value);
                bot::set_selection_cache(key, cache);
                if (cache.invite) invite_after_selector(query, target_id, cache);
                else if (!cache.selected.empty()) submit_from_cache(query, key, target_id);
                else show_script_selector(query, cache);
                break;
            }
            case RouteKind::SlaveSelect: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                cache.slave = route.text;
                bot::set_selection_cache(key, cache);
                advance_after_slave(query, key, target_id, cache);
                break;
            }
            case RouteKind::SlavePage: {
                // The page shows the single-select keyboard, so the multi-select title goes.
                const auto buttons = bot::slave_selector_buttons(*lang, bot::visible_slaves(*state_.config()),
                                                                 route.page);
                edit_callback_message(query, lang_get(state_, "slave_select"), &buttons);
                break;
            }
            case RouteKind::SlaveMultiToggle: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                if (auto it = std::find(cache.slaves.begin(), cache.slaves.end(), route.text); it != cache.slaves.end())
                    cache.slaves.erase(it);
                else
                    cache.slaves.push_back(route.text);
                bot::set_selection_cache(key, cache);
                edit_slave_multi_selector(query, cache);
                break;
            }
            case RouteKind::SlaveMultiPage: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                cache.page = route.page;
                bot::set_selection_cache(key, cache);
                edit_slave_multi_selector(query, cache);
                break;
            }
            case RouteKind::SlaveMultiOk: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                try {
                    cache.slaves = bot::slave_selection_validate(cache.slaves, false, lang_get(state_, "error_4")).selected;
                } catch (const std::runtime_error& e) {
                    return alert(e.what());
                }
                cache.slave = "multi";
                bot::set_selection_cache(key, cache);
                advance_after_slave(query, key, target_id, cache);
                break;
            }
            case RouteKind::Reverse: {
                auto cache = bot::selection_cache(key).value_or(bot::SelectionCache{});
                for (const auto& name : script_page_slice(bot::script_names(*state_.config()), cache.page.value_or(1)))
                    cache.toggle_script(name);
                bot::set_selection_cache(key, cache);
                edit_script_selector(query, cache);
                break;
            }
            case RouteKind::TestAll: apply_preset_and_submit(query, key, target_id, "all", {}, true); break;
            case RouteKind::Alive: apply_preset_and_submit(query, key, target_id, "ping", {}, false); break;
            case RouteKind::OnlySpeed: apply_preset_and_submit(query, key, target_id, "speed", {}, false); break;
            case RouteKind::OnlyUSpeed: apply_preset_and_submit(query, key, target_id, "uspeed", {}, false); break;
            case RouteKind::OnlyTopo: apply_preset_and_submit(query, key, target_id, "topo", {}, false); break;
            case RouteKind::UdpType:
                apply_preset_and_submit(query, key, target_id, std::nullopt, {"UDP_TYPE"}, false);
                break;
            case RouteKind::Hijack:
                apply_preset_and_submit(query, key, target_id, std::nullopt, {"TEST_HIJACK_DETECTION"}, false);
                break;
            case RouteKind::ScriptOk: submit_from_cache(query, key, target_id); break;
            case RouteKind::SpeedRealtimeToggle: {
                if (!bot::is_user_actor(state_.config()->user, query.sender_id, std::nullopt))
                    return alert(lang_or(state_, "realtime3", "❌没有权限执行此操作"));
                const auto target = bot::realtime_toggle_target(query.data);
                const bot::PackProgressLang progress_lang(*lang);
                const auto buttons = bot::realtime_keyboard(target, progress_lang);
                bot::set_realtime_enabled(query.chat_id, query.message_id,
                                          target == bot::RealtimeKeyboard::Realtime);
                transport_.edit_reply_markup(query.chat_id, query.message_id, &buttons);
                break;
            }
            case RouteKind::SpeedStop: {
                const auto task_id = bot::resolve_task_id_for_message(query.chat_id, query.message_id);
                if (!hub_->edit_queue.finish_message(query.chat_id, query.message_id)) break;
                const auto outcome = bot::stop_task_for_message(query.chat_id, query.message_id, task_id, *lang);
                const std::string text =
                    outcome.status.empty() ? lang_or(state_, "ws_conn_err5", "❌测速任务已取消") : outcome.status;
                try {
                    ops_.send_text(query.chat_id, query.message_id, text, bot::Format::Plain, nullptr);
                } catch (const std::exception&) {
                }
                try {
                    transport_.edit_reply_markup(query.chat_id, query.message_id, nullptr);
                } catch (const std::exception&) {
                }
                break;
            }
            default:
                break;
        }
    } catch (const std::exception& e) {
        log::warn(std::string("处理按钮回调失败: ") + e.what());
    }
    // Always answer so the client stops spinning.
    try {
        transport_.answer_callback(query.query_id, "", false);
    } catch (const std::exception&) {
    }
}

}  // namespace koipy::telegram
