// Port of bot/src/query/selector.rs.

#include "koipy/bot/selector.hpp"

#include <algorithm>
#include <stdexcept>

#include "koipy/strutil.hpp"
#include "koipy/types/items.hpp"

namespace koipy::bot {

namespace {

bool is_geo(std::string_view name) {
    return std::find(std::begin(types::GEO_ITEMS), std::end(types::GEO_ITEMS), name) != std::end(types::GEO_ITEMS);
}

std::string pack_text(const localization::LanguagePack& pack, std::string_view key, std::string_view fallback) {
    const std::string* v = pack.get(key);
    return v ? *v : std::string(fallback);
}

InlineButton atomic(const localization::LanguagePack& pack, std::string_view key, std::string_view fallback,
                    std::string_view callback) {
    return InlineButton::localized(pack_text(pack, key, fallback), std::string(callback));
}

void add_all(std::set<std::string>& set, std::initializer_list<std::string_view> names) {
    for (auto n : names) set.emplace(n);
}

Keyboard script_page_board(const localization::LanguagePack& pack, const std::vector<std::string>& raw,
                           const std::set<std::string>& selected, std::int64_t page) {
    const PageLang page_lang = PageLang::from_pack(pack);
    std::vector<std::string> display;
    for (const auto& name : raw) display.push_back(selected.count(name) ? "✅" + name : name);
    return page_frame(page_lang, api::SCRIPT_PAGE, api::SCRIPT, display, "", page, 5, 2, &raw);
}

}  // namespace

std::string_view guest_stage_str(GuestStage stage) {
    switch (stage) {
        case GuestStage::Slave: return "slave";
        case GuestStage::Sort: return "sort";
        case GuestStage::Script: return "script";
        case GuestStage::Ready: return "ready";
    }
    return "ready";
}

GuestStage guest_stage_next(bool has_slaves, bool has_sort, bool has_items) {
    if (!has_slaves) return GuestStage::Slave;
    if (!has_sort) return GuestStage::Sort;
    if (!has_items) return GuestStage::Script;
    return GuestStage::Ready;
}

std::string_view sort_option_from_guest_key(std::string_view key) {
    for (const auto& o : SORT_OPTIONS)
        if (o.guest_key == key) return o.value;
    throw std::logic_error("unknown guest sort key: " + std::string(key));
}

std::optional<std::string_view> sort_option_value(std::string_view normal_key) {
    for (const auto& o : SORT_OPTIONS)
        if (o.normal_key == normal_key) return o.value;
    return std::nullopt;
}

std::string normalize_invite_task_name(std::optional<std::string_view> name) {
    if (!name) return "";
    std::string_view t = trim(*name);
    if (t.starts_with('/')) t.remove_prefix(1);
    std::string normalized = unicode_lowercase(t);
    for (const auto& [from, to] : INVITE_TASK_ALIASES)
        if (normalized == from) return std::string(to);
    return normalized;
}

BuiltinTexts invite_builtin_texts(const localization::LanguagePack& lang) {
    static constexpr std::pair<std::string_view, std::string_view> keys[] = {
        {"test", "b_test"}, {"analyze", "b_topo"}, {"speed", "b_speed"},    {"uspeed", "b_uspeed"},
        {"full", "b_full"}, {"ping", "b_ping"},    {"udptype", "b_udptype"}};
    BuiltinTexts out;
    for (auto [name, key] : keys) out.emplace_back(std::string(name), lang.get_or(key, name));
    return out;
}

namespace {
std::map<std::string, const config::Command*> configured_invite_commands(const std::vector<config::Command>& commands) {
    std::map<std::string, const config::Command*> out;
    for (const auto& c : commands) {
        auto name = normalize_invite_task_name(c.name);
        if (!name.empty()) out[name] = &c;
    }
    return out;
}
}  // namespace

std::vector<InviteOption> build_invite_options(const std::vector<config::Command>& commands,
                                               const BuiltinTexts& builtin_texts) {
    const auto configured = configured_invite_commands(commands);
    auto default_text = [&](std::string_view name) {
        for (const auto& [n, t] : builtin_texts)
            if (n == name) return t;
        return std::string(name);
    };
    std::vector<InviteOption> options;
    for (auto name : BUILTIN_TASK_TYPES) {
        auto it = configured.find(std::string(name));
        const config::Command* command = it == configured.end() ? nullptr : it->second;
        if (command && (!command->enable || !command->attachToInvite)) continue;
        std::string text = command ? command->text : std::string();
        if (text.empty()) text = default_text(name);
        options.push_back({std::string(name), std::move(text), command ? command->rule : std::nullopt});
    }
    std::vector<InviteOption> custom;
    for (const auto& [name, command] : configured) {
        if (std::find(std::begin(BUILTIN_TASK_TYPES), std::end(BUILTIN_TASK_TYPES), name) != std::end(BUILTIN_TASK_TYPES))
            continue;
        if (!command->enable || !command->attachToInvite) continue;
        if (!command->rule) continue;
        custom.push_back({name, command->text.empty() ? name : command->text, command->rule});
    }
    std::stable_sort(custom.begin(), custom.end(), [](const auto& a, const auto& b) { return a.text < b.text; });
    options.insert(options.end(), custom.begin(), custom.end());
    return options;
}

std::vector<std::string> get_invite_task_types(const std::vector<config::Command>& commands,
                                               const BuiltinTexts& builtin_texts) {
    std::vector<std::string> out;
    for (auto& o : build_invite_options(commands, builtin_texts)) out.push_back(std::move(o.name));
    return out;
}

const config::Command* find_invite_command(const std::vector<config::Command>& commands, std::string_view task_name) {
    const auto normalized = normalize_invite_task_name(task_name);
    const config::Command* found = nullptr;
    for (const auto& c : commands)
        if (normalize_invite_task_name(c.name) == normalized) found = &c;
    return found;
}

std::set<std::string> invite_item_selection(std::string_view test_str, const std::vector<std::string>& script_names,
                                            const std::vector<config::Rule>& rules) {
    std::set<std::string> selected;
    std::set<std::string> items;
    for (const auto& n : script_names)
        if (!is_geo(n)) items.insert(n);
    for (const auto& r : rules)
        if (r.name && *r.name == test_str) {
            selected.insert(r.script.begin(), r.script.end());
            return selected;
        }
    if (test_str == "test") {
        selected.insert(items.begin(), items.end());
        add_all(selected, {"TEST_PING_RTT", "TEST_PING_CONN"});
    } else if (test_str == "speed") {
        add_all(selected, {"TEST_PING_RTT", "TEST_PING_CONN", "SPEED_AVERAGE", "SPEED_MAX", "SPEED_PER_SECOND", "UDP_TYPE"});
    } else if (test_str == "uspeed") {
        add_all(selected,
                {"TEST_PING_RTT", "TEST_PING_CONN", "USPEED_AVERAGE", "USPEED_MAX", "USPEED_PER_SECOND", "UDP_TYPE"});
    } else if (test_str == "analyze") {
        add_all(selected, {"GEOIP_INBOUND", "GEOIP_OUTBOUND"});
    } else if (test_str == "ping") {
        add_all(selected, {"TEST_PING_RTT", "TEST_PING_CONN", "TEST_PING_SD_RTT", "TEST_PING_MAX_RTT"});
    } else if (test_str == "full") {
        selected.insert(items.begin(), items.end());
        add_all(selected, {"TEST_PING_RTT", "TEST_PING_CONN", "TEST_PING_SD_RTT", "TEST_PING_MAX_RTT", "SPEED_AVERAGE",
                           "SPEED_MAX", "SPEED_PER_SECOND", "UDP_TYPE"});
    } else if (test_str == "udptype") {
        add_all(selected, {"UDP_TYPE"});
    }
    return selected;
}

Keyboard invite_keyboard(std::string_view username, std::string_view invite_key,
                         const std::vector<InviteOption>& options, const std::vector<std::string>* additional) {
    if (username.empty()) throw std::runtime_error("无法找到BOT的用户名，邀请测试无法进行。");
    const std::string suffix =
        additional && !additional->empty() ? "_" + join(*additional, "_") : std::string("_default");
    Keyboard rows;
    for (const auto& o : options)
        rows.push_back({InlineButton::url_button(o.text, "https://t.me/" + std::string(username) + "?start=" +
                                                             std::string(invite_key) + "_" + o.name + suffix)});
    return rows;
}

void apply_selection_cache(const SelectionCache& cache, TaskRequest& request,
                           const config::KoiConfig& config) {
    request.runtime.sort = cache.sort.value_or("订阅原序");
    request.merge_items(std::vector<std::string>(cache.selected.begin(), cache.selected.end()), config);
    std::vector<config::MiaoSpeedSlave> slaves;
    for (const auto& parsed : config.slaveConfig.parsed_slaves())
        if (const auto* ms = miaospeed_slave(parsed)) slaves.push_back(*ms);
    if (cache.slave && !cache.slave->empty()) request.set_slave({*cache.slave}, slaves, std::nullopt);
    if (!cache.slaves.empty()) request.set_slave(cache.slaves, slaves, std::nullopt);
}

TaskFlowStage SelectionCache::flow_stage() const {
    if (!slave) return TaskFlowStage::Slave;
    if (!sort) return TaskFlowStage::Sort;
    if (selected.empty()) return TaskFlowStage::Script;
    return TaskFlowStage::Submit;
}

void SelectionCache::toggle_script(const std::string& name) {
    if (!selected.erase(name)) selected.insert(name);
}

void SelectionCache::toggle_slave(const std::string& slave_id) {
    auto it = std::find(slaves.begin(), slaves.end(), slave_id);
    if (it != slaves.end()) slaves.erase(it);
    else slaves.push_back(slave_id);
}

bool SelectionCache::guest_toggle_slave_at(std::size_t index) {
    if (index >= slave_options.size()) return false;
    const std::string id = slave_options[index];
    toggle_slave(id);
    return true;
}

bool SelectionCache::guest_quick_action(std::string_view quick, const std::vector<std::string>& options,
                                        const std::map<std::string, std::vector<std::string>>& rule_item) {
    if (quick == "reverse") {
        std::set<std::string> inverted;
        for (const auto& o : options)
            if (!selected.count(o)) inverted.insert(o);
        selected = std::move(inverted);
        return false;
    }
    if (quick == "all") {
        selected.insert(options.begin(), options.end());
        if (auto it = rule_item.find("all"); it != rule_item.end()) selected.insert(it->second.begin(), it->second.end());
        return true;
    }
    if (auto it = rule_item.find(std::string(quick)); it != rule_item.end()) {
        selected.insert(it->second.begin(), it->second.end());
        return true;
    }
    return false;
}

SlaveValidation slave_selection_validate(const std::vector<std::string>& selected, bool is_standard_license,
                                         std::string_view empty_alert) {
    if (selected.empty()) throw std::runtime_error(std::string(empty_alert));
    if (is_standard_license && selected.size() > 3)
        return {{selected.begin(), selected.begin() + 3}, std::string("license_err4")};
    return {selected, std::nullopt};
}

GuestScriptView guest_script_view(const std::vector<std::string>& options, const std::set<std::string>& selected,
                                  std::int64_t requested_page) {
    constexpr std::int64_t PAGE_SIZE = 10;
    const std::int64_t max_page = std::max<std::int64_t>((static_cast<std::int64_t>(options.size()) + PAGE_SIZE - 1) / PAGE_SIZE, 1);
    GuestScriptView v;
    v.max_page = max_page;
    v.page = std::clamp<std::int64_t>(requested_page, 1, max_page);
    const std::size_t start = static_cast<std::size_t>((v.page - 1) * PAGE_SIZE);
    const std::size_t end = std::min(start + PAGE_SIZE, options.size());
    v.visible.assign(options.begin() + start, options.begin() + end);
    for (const auto& n : v.visible) v.checked.push_back(selected.count(n) > 0);
    return v;
}

Keyboard guest_script_buttons(const GuestScriptView& view) {
    Keyboard rows;
    std::vector<InlineButton> current;
    for (std::size_t offset = 0; offset < view.visible.size() && offset < view.checked.size(); ++offset) {
        const auto index = static_cast<std::size_t>(view.page - 1) * 10 + offset;
        const auto& name = view.visible[offset];
        current.push_back(InlineButton::localized(view.checked[offset] ? "✅ " + name : name,
                                                  "/api/g/i:" + std::to_string(index)));
        if (current.size() == 2) rows.push_back(std::exchange(current, {}));
    }
    if (!current.empty()) rows.push_back(std::move(current));
    rows.push_back({
        InlineButton::localized("page1", "/api/g/p:" + std::to_string(std::max<std::int64_t>(view.page - 1, 1))),
        InlineButton::localized(std::to_string(view.page) + "/" + std::to_string(view.max_page), "blank"),
        InlineButton::localized("page2", "/api/g/p:" + std::to_string(std::min(view.page + 1, view.max_page))),
    });
    return rows;
}

types::CheckSlaveCache& health_cache() {
    static types::CheckSlaveCache cache;
    return cache;
}

std::vector<std::string> script_names(const config::KoiConfig& config) {
    std::vector<std::string> out;
    for (const auto& s : config.scripts())
        if (!is_geo(s.name)) out.push_back(s.name);
    return out;
}

std::vector<VisibleSlave> visible_slaves(const config::KoiConfig& config) {
    const auto report = health_cache().snapshot(config.slaveConfig.healthCheck.cacheTime);
    return visible_slaves_with(config, &report);
}

std::vector<VisibleSlave> visible_slaves_with(const config::KoiConfig& config, const types::NetworkMetricResult* metric) {
    const bool show_id = config.slaveConfig.showID;
    const auto& health = config.slaveConfig.healthCheck;
    std::vector<VisibleSlave> out;
    for (const auto& parsed : config.slaveConfig.parsed_slaves()) {
        std::string id, comment;
        bool hidden = false, ready = false;
        if (const auto* s = std::get_if<config::MiaoSpeedSlave>(&parsed)) {
            id = s->id.value_or("");
            comment = s->comment;
            hidden = s->hidden;
            ready = s->ready();
        } else {
            const auto& w = std::get<config::AiohttpWsSlave>(parsed);
            id = w.id.value_or("");
            comment = w.comment;
            hidden = w.hidden;
            ready = w.id && w.type && w.address && w.token;
        }
        if (hidden || !ready) continue;
        const types::NetworkMetrics* current = nullptr;
        if (metric)
            for (const auto& m : metric->metrics)
                if (m.id == id) {
                    current = &m;
                    break;
                }
        if (current) {
            if (health.autoHideOnFailure && current->counts_as_failure() &&
                current->consecutive_failures >=
                    static_cast<std::uint32_t>(std::clamp<std::int64_t>(health.failureThreshold, 1, 1000)))
                continue;
            if (health.showStatusStyle == "number") {
                comment = current->available() ? "(" + types::NetworkMetrics::format_ms(current->url_test) + ")" + comment
                                               : current->status + comment;
            } else if (health.showStatusStyle == "emoji") {
                comment = current->status + comment;
            }
        }
        if (show_id) comment += "(" + id + ")";
        out.push_back({std::move(id), std::move(comment)});
    }
    return out;
}

Keyboard sort_option_rows(const localization::LanguagePack& pack,
                          const std::function<std::string(const SortOption&)>& callback) {
    auto button = [&](std::string_view normal_key) {
        const SortOption* option = nullptr;
        for (const auto& o : SORT_OPTIONS)
            if (o.normal_key == normal_key) option = &o;
        const std::string* text = option ? pack.get(option->text_key) : nullptr;
        return InlineButton::localized(text ? *text : std::string(), option ? callback(*option) : std::string());
    };
    return {{button("origin")},
            {button("rrtt"), button("rtt")},
            {button("rhttp"), button("http")},
            {button("aspeed"), button("arspeed")},
            {button("mspeed"), button("mrspeed")}};
}

Keyboard sort_selector_buttons(const localization::LanguagePack& pack) {
    auto rows = sort_option_rows(pack, [](const SortOption& o) { return std::string(api::SORT) + std::string(o.normal_key); });
    rows.push_back({atomic(pack, "b_close", "{c:danger}❌关闭页面{}", api::KEYBOARD_CLOSE)});
    return rows;
}

Keyboard slave_selector_buttons(const localization::LanguagePack& pack, const std::vector<VisibleSlave>& visible,
                                std::int64_t page) {
    const PageLang page_lang = PageLang::from_pack(pack);
    std::vector<std::string> content, call;
    for (const auto& s : visible) {
        content.push_back(s.comment);
        call.push_back(s.id);
    }
    auto board = page_frame(page_lang, api::SLAVE_PAGE, api::SLAVE_CONTENT, content, "?c=", page, 5, 1, &call);
    board.push_back({atomic(pack, "b_close", "{c:danger}❌关闭页面{}", api::KEYBOARD_CLOSE)});
    return board;
}

Keyboard slave_multi_selector_buttons(const localization::LanguagePack& pack, const std::vector<VisibleSlave>& visible,
                                      const std::set<std::string>& selected, std::int64_t page) {
    const PageLang page_lang = PageLang::from_pack(pack);
    std::vector<std::string> content, call;
    for (const auto& s : visible) {
        content.push_back(selected.count(s.id) ? "✅" + s.comment : s.comment);
        call.push_back(s.id);
    }
    auto board = page_frame(page_lang, api::SLAVE_MULTI_PAGE, api::SLAVE_MULTI_CONTENT, content, "?c=", page, 5, 1, &call);
    board.push_back({atomic(pack, "b_cancel", "{c:danger}👋取消任务{}", api::CANCEL),
                     atomic(pack, "b_ok2", "{c:success}👌完成选择{}", api::SLAVE_MULTI_OK)});
    return board;
}

Keyboard script_selector_buttons_initial(const localization::LanguagePack& pack, const std::vector<std::string>& raw,
                                         const std::set<std::string>& selected, std::int64_t page) {
    auto board = script_page_board(pack, raw, selected, page);
    board.insert(board.begin(), {atomic(pack, "b_okpage", "{c:success}🔒完成本页选择{}", api::OKPAGE)});
    board.push_back({atomic(pack, "b_speed", "{c:primary}🚗 下行速度测试{}", api::ONLYSPEED),
                     atomic(pack, "b_uspeed", "{c:primary}🚗 上行速度测试{}", api::ONLYUSPEED),
                     atomic(pack, "b_topo", "{c:primary}🔗 拓扑测试{}", api::ONLYTOPO)});
    board.push_back({atomic(pack, "b_hijack", "{c:primary}🕵️‍♂️ 劫持检测{}", api::HIJACK),
                     atomic(pack, "b_udptype", "{c:primary}📶 UDP类型{}", api::UDPTYPE),
                     atomic(pack, "b_alive", "{c:primary}🩺节点存活率{}", api::ALIVE)});
    board.push_back({atomic(pack, "b_all", "{c:primary}♾️全测{}", api::ALL)});
    board.push_back({atomic(pack, "b_cancel", "{c:danger}👋取消任务{}", api::CANCEL),
                     atomic(pack, "b_reverse", "{c:primary}🪞选项翻转{}", api::REVERSE)});
    board.push_back({atomic(pack, "b_ok", "{c:success}👌完成设置{}", api::SCRIPT_OK)});
    return board;
}

Keyboard script_selector_buttons_callback(const localization::LanguagePack& pack, const std::vector<std::string>& raw,
                                          const std::set<std::string>& selected, std::int64_t page,
                                          const std::set<std::int64_t>& locked) {
    auto board = script_page_board(pack, raw, selected, page);
    if (locked.count(page)) {
        std::vector<InlineButton> nav;
        if (!board.empty()) {
            nav = std::move(board.back());
            board.pop_back();
        }
        return {{atomic(pack, "selected", "{c:success}已完成本页提交{}", "blank")},
                std::move(nav),
                {atomic(pack, "b_cancel", "{c:danger}👋取消任务{}", api::CANCEL),
                 atomic(pack, "b_ok", "{c:success}👌完成设置{}", api::SCRIPT_OK)}};
    }
    board.insert(board.begin(), {atomic(pack, "b_okpage", "{c:success}🔒完成本页选择{}", api::OKPAGE)});
    board.push_back({atomic(pack, "b_all", "{c:primary}♾️全测{}", api::ALL),
                     atomic(pack, "b_udptype", "{c:primary}📶 UDP类型{}", api::UDPTYPE),
                     atomic(pack, "b_alive", "{c:primary}🩺节点存活率{}", api::ALIVE)});
    board.push_back({atomic(pack, "b_hijack", "{c:primary}🕵️‍♂️ 劫持检测{}", api::HIJACK)});
    board.push_back({atomic(pack, "b_cancel", "{c:danger}👋取消任务{}", api::CANCEL),
                     atomic(pack, "b_reverse", "{c:primary}🪞选项翻转{}", api::REVERSE)});
    board.push_back({atomic(pack, "b_ok", "{c:success}👌完成设置{}", api::SCRIPT_OK)});
    return board;
}

std::string submission_text(const localization::LanguagePack& pack, const TaskRequest& request) {
    std::string space = pack_text(pack, "KoiConfig_bot_bspace", " ");
    std::string spaces;
    for (int i = 0; i < 20; ++i) spaces += space;
    const std::string empty_bar =
        pack_text(pack, "KoiConfig_bot_bleft", "[`") + spaces + pack_text(pack, "KoiConfig_bot_bright", "`]");
    return pack_text(pack, "submit", "") + pack_text(pack, "task_name", "") + request.task.site +
           pack_text(pack, "items", "") + std::to_string(request.items.size()) + pack_text(pack, "ws_info10", "") +
           "\n\n" + empty_bar;
}

Keyboard submission_keyboard(const localization::LanguagePack& pack, const TaskRequest&) {
    return {{atomic(pack, "task_stop_1", "{c:danger}🛑中止测试{}", api::SPEED_STOP)}};
}

}  // namespace koipy::bot
