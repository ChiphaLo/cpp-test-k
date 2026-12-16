#include "koipy/bot/guest_view.hpp"

#include <algorithm>

#include "koipy/localization/pack.hpp"

namespace koipy::bot {

namespace {

std::string pack_text(const localization::LanguagePack& lang, std::string_view key, std::string_view fallback) {
    const std::string* v = lang.get(key);
    return v ? *v : std::string(fallback);
}

InlineButton button(const localization::LanguagePack& lang, std::string_view key, std::string_view fallback,
                    std::string callback) {
    return InlineButton::localized(pack_text(lang, key, fallback), std::move(callback));
}

std::string guest(std::string_view suffix) { return std::string(api::GUEST) + std::string(suffix); }

GuestView slave_view(SelectionCache& selection, const config::KoiConfig& config,
                     const localization::LanguagePack& lang) {
    const auto visible = visible_slaves(config);
    selection.slave_options.clear();
    for (const auto& s : visible) selection.slave_options.push_back(s.id);
    const std::int64_t page = std::max<std::int64_t>(selection.slave_page, 1);
    const auto& selected = selection.slaves;
    std::vector<std::string> labels;
    std::vector<std::string> call_content;
    for (std::size_t i = 0; i < visible.size(); ++i) {
        const auto& s = visible[i];
        const bool on = std::find(selected.begin(), selected.end(), s.id) != selected.end();
        labels.push_back(on ? "✅ " + s.comment : s.comment);
        call_content.push_back(std::to_string(i));
    }
    Keyboard board = page_frame(PageLang::from_pack(lang), guest("p/"), guest("s:"), labels, "", page, 5, 1,
                                &call_content);
    board.push_back({button(lang, "b_cancel", "取消", guest("x")), button(lang, "b_ok2", "确定", guest("ok"))});
    return GuestView{pack_text(lang, "slave_multi_select", "请选择多个测试后端(可多选):"), std::move(board)};
}

GuestView sort_view(const localization::LanguagePack& lang) {
    Keyboard rows =
        sort_option_rows(lang, [](const SortOption& option) { return guest("o:") + std::string(option.guest_key); });
    rows.push_back({button(lang, "b_cancel", "取消", guest("x"))});
    return GuestView{pack_text(lang, "sort_select", "请选择排序方式:"), std::move(rows)};
}

GuestView script_view(SelectionCache& selection, const config::KoiConfig& config,
                      const localization::LanguagePack& lang) {
    constexpr std::int64_t PAGE_SIZE = 10;
    const auto options = script_names(config);
    const auto count = static_cast<std::int64_t>(options.size());
    const std::int64_t max_page = std::max<std::int64_t>((count + PAGE_SIZE - 1) / PAGE_SIZE, 1);
    const std::int64_t page = std::min(std::max<std::int64_t>(selection.script_page, 1), max_page);
    selection.script_page = page;
    const auto start = static_cast<std::size_t>((page - 1) * PAGE_SIZE);
    const auto end = std::min(start + static_cast<std::size_t>(PAGE_SIZE), options.size());

    Keyboard rows;
    std::vector<InlineButton> row;
    for (std::size_t index = start; index < end; ++index) {
        const auto& name = options[index];
        const std::string label = selection.selected.contains(name) ? "✅ " + name : name;
        row.push_back(InlineButton::localized(label, guest("i:") + std::to_string(index)));
        if (row.size() == 2) rows.push_back(std::exchange(row, {}));
    }
    if (!row.empty()) rows.push_back(std::move(row));
    rows.push_back({button(lang, "page1", "<", guest("p:") + std::to_string(std::max<std::int64_t>(page - 1, 1))),
                    InlineButton::localized(std::to_string(page) + "/" + std::to_string(max_page), "blank"),
                    button(lang, "page2", ">", guest("p:") + std::to_string(std::min(page + 1, max_page)))});
    rows.push_back({button(lang, "b_alive", "存活", guest("q:ping")), button(lang, "b_speed", "测速", guest("q:speed"))});
    rows.push_back({button(lang, "b_uspeed", "上传", guest("q:uspeed")), button(lang, "b_topo", "拓扑", guest("q:topo"))});
    rows.push_back({button(lang, "b_reverse", "反转", guest("q:reverse")), button(lang, "b_all", "全测", guest("q:all"))});
    rows.push_back({button(lang, "b_cancel", "取消", guest("x")), button(lang, "b_ok", "确定", guest("ok"))});
    return GuestView{pack_text(lang, "script_select", "请选择要测试的脚本名称:"), std::move(rows)};
}

}  // namespace

GuestStage next_guest_stage(const TaskRequest& request) {
    const bool has_sort = request.runtime.sort && !request.runtime.sort->empty();
    return guest_stage_next(!request.slaves.empty(), has_sort, !request.items.empty());
}

std::pair<GuestStage, GuestView> guest_initial_view(const TaskRequest& request, SelectionCache& selection,
                                                    const config::KoiConfig& config,
                                                    const localization::LanguagePack& lang) {
    const GuestStage stage = next_guest_stage(request);
    return {stage, guest_stage_view(stage, request, selection, config, lang)};
}

GuestView guest_stage_view(GuestStage stage, const TaskRequest& request, SelectionCache& selection,
                           const config::KoiConfig& config, const localization::LanguagePack& lang) {
    switch (stage) {
        case GuestStage::Slave: return slave_view(selection, config, lang);
        case GuestStage::Sort: return sort_view(lang);
        case GuestStage::Script: return script_view(selection, config, lang);
        case GuestStage::Ready: break;
    }
    return GuestView{pack_text(lang, "submit", "") + pack_text(lang, "task_name", "") + request.task.site, std::nullopt};
}

}  // namespace koipy::bot
