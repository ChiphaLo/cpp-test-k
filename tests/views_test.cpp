// Unit tests ported from the upstream #[test] functions in
// query/config_selector.rs and query/guest_view.rs.

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "koipy/bot/config_selector.hpp"
#include "koipy/bot/guest_view.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/value.hpp"

using namespace koipy;
using namespace koipy::bot;
namespace cs = koipy::bot::config_selector;

namespace {

Value raw() {
    return load_yaml(
        "log-level: INFO\nslaveConfig:\n  slaves:\n    - id: s1\n      comment: 本地\n    - id: s2\n      comment: "
        "远端\nrules:\n  - name: myrule\n    url: https://a.b/sub\n");
}

bool has_text(const Keyboard& board, const std::string& text) {
    for (const auto& row : board)
        for (const auto& b : row)
            if (b.text == text) return true;
    return false;
}

bool has_callback_prefix(const Keyboard& board, const std::string& prefix) {
    for (const auto& row : board)
        for (const auto& b : row)
            if (b.callback_data.starts_with(prefix)) return true;
    return false;
}

std::string guest(const char* suffix) { return std::string(api::GUEST) + suffix; }

}  // namespace

TEST(ConfigSelector, PathExtractPrefersWholeTextThenPrefix) {
    const auto lang = builtin_language();
    EXPECT_EQ(cs::path_extract(lang, "$.slaveConfig"), "$.slaveConfig");
    EXPECT_EQ(cs::path_extract(lang, "  $.a.b  "), std::nullopt);
    EXPECT_EQ(cs::path_extract(lang, "$.a.b\n"), "$.a.b");
    EXPECT_EQ(cs::path_extract(lang, cs::build_path_text(lang, "$.slaveConfig")), "$.slaveConfig");
    EXPECT_EQ(cs::path_extract(lang, "没有路径的文本"), std::nullopt);
}

TEST(ConfigSelector, RootPageListsTopLevelKeys) {
    const auto lang = builtin_language();
    const auto page = cs::page(lang, raw(), "🧰 koipy控制面板", 1);
    EXPECT_TRUE(has_text(page.board, "log-level"));
    EXPECT_TRUE(has_text(page.board, "slaveConfig"));
    EXPECT_TRUE(has_text(page.board, "rules"));
    ASSERT_EQ(page.board.back().size(), 1U);
    EXPECT_EQ(page.board.back()[0].callback_data, api::KEYBOARD_CLOSE);
}

TEST(ConfigSelector, AcceptEntersMappingAndList) {
    const auto lang = builtin_language();
    const auto page = cs::accept(lang, raw(), cs::build_path_text(lang, "$."), "1");
    EXPECT_NE(page.text.find("$.slaveConfig"), std::string::npos);
    ASSERT_EQ(page.board.back().size(), 2U);
    EXPECT_EQ(page.board.back()[0].callback_data, api::COMEBACK);

    const auto inner = cs::accept(lang, raw(), page.text, "0");
    EXPECT_NE(inner.text.find("$.slaveConfig.slaves"), std::string::npos);
    const auto sub = cs::accept(lang, raw(), inner.text, "0");
    EXPECT_NE(sub.text.find("$.slaveConfig.slaves[0]"), std::string::npos);
    EXPECT_EQ(sub.board.back()[0].callback_data, api::COMEBACK);
    const auto leaf = cs::accept(lang, raw(), sub.text, "0");
    EXPECT_NE(leaf.text.find("$.slaveConfig.slaves[0].id"), std::string::npos);
    ASSERT_EQ(leaf.board.size(), 3U);
    EXPECT_EQ(leaf.board[0][0].callback_data, api::CFG_EDIT);
    EXPECT_EQ(leaf.board[1][0].callback_data, api::CFG_DEL);
    EXPECT_NE(leaf.text.find("类型："), std::string::npos);
    EXPECT_NE(leaf.text.find("s1"), std::string::npos);
}

TEST(ConfigSelector, ComeBackRendersParentAtPageOne) {
    const auto lang = builtin_language();
    const auto parent = cs::come_back(lang, raw(), cs::build_path_text(lang, "$.slaveConfig.slaves[0]"));
    ASSERT_TRUE(parent.has_value());
    EXPECT_NE(parent->text.find("$.slaveConfig\n"), std::string::npos);
    EXPECT_EQ(parent->board.back().size(), 2U);
}

TEST(ConfigSelector, ComeBackAtRootIsNoop) {
    const auto lang = builtin_language();
    EXPECT_FALSE(cs::come_back(lang, raw(), cs::build_path_text(lang, "$.")).has_value());
}

namespace {

TaskRequest request_with(std::size_t slaves, bool sort, std::size_t items) {
    TaskRequest request;
    request.task.site = "example.com";
    for (std::size_t i = 0; i < slaves; ++i) {
        config::MiaoSpeedSlave s;
        s.id = "s" + std::to_string(i);
        s.comment = "后端" + std::to_string(i);
        request.slaves.push_back(std::move(s));
    }
    if (sort) request.runtime.sort = "订阅原序";
    for (std::size_t i = 0; i < items; ++i) request.items.push_back(types::ItemType{"item" + std::to_string(i), std::nullopt});
    return request;
}

config::KoiConfig config_with_scripts() {
    return config::KoiConfig::from_yaml_str(
        "scriptConfig:\n  scripts:\n    - name: ping\n    - name: speed\n");
}

}  // namespace

TEST(GuestView, InitialViewPicksStageAndBuildsButtons) {
    const auto config = config_with_scripts();
    const auto lang = builtin_language();
    {
        SelectionCache selection;
        auto [stage, view] = guest_initial_view(request_with(0, false, 0), selection, config, lang);
        EXPECT_EQ(stage, GuestStage::Slave);
        ASSERT_TRUE(view.buttons.has_value());
        const auto& last = view.buttons->back();
        EXPECT_EQ(last[0].callback_data, guest("x"));
        EXPECT_EQ(last[1].callback_data, guest("ok"));
    }
    {
        SelectionCache selection;
        auto [stage, view] = guest_initial_view(request_with(1, false, 0), selection, config, lang);
        EXPECT_EQ(stage, GuestStage::Sort);
        EXPECT_TRUE(has_callback_prefix(*view.buttons, guest("o:")));
    }
    {
        SelectionCache selection;
        auto [stage, view] = guest_initial_view(request_with(1, true, 0), selection, config, lang);
        EXPECT_EQ(stage, GuestStage::Script);
        EXPECT_TRUE(has_callback_prefix(*view.buttons, guest("i:")));
    }
    {
        SelectionCache selection;
        auto [stage, view] = guest_initial_view(request_with(1, true, 1), selection, config, lang);
        EXPECT_EQ(stage, GuestStage::Ready);
        EXPECT_FALSE(view.buttons.has_value());
        EXPECT_NE(view.text.find("example.com"), std::string::npos);
    }
}

TEST(GuestView, SortViewLayoutMatchesChatSelector) {
    const auto lang = builtin_language();
    SelectionCache selection;
    const auto view = guest_stage_view(GuestStage::Sort, TaskRequest{}, selection, config::KoiConfig{}, lang);
    ASSERT_TRUE(view.buttons.has_value());
    const auto& board = *view.buttons;
    ASSERT_EQ(board.size(), 6U);
    std::vector<std::vector<std::string>> callbacks;
    for (const auto& row : board) {
        std::vector<std::string> r;
        for (const auto& b : row) r.push_back(b.callback_data);
        callbacks.push_back(r);
    }
    const std::vector<std::vector<std::string>> expected{
        {guest("o:o")},
        {guest("o:rrtt"), guest("o:rtt")},
        {guest("o:rh"), guest("o:h")},
        {guest("o:as"), guest("o:ras")},
        {guest("o:ms"), guest("o:rms")},
        {guest("x")},
    };
    EXPECT_EQ(callbacks, expected);

    const auto chat = sort_selector_buttons(lang);
    for (std::size_t i = 0; i < 5; ++i) {
        ASSERT_EQ(board[i].size(), chat[i].size());
        for (std::size_t j = 0; j < board[i].size(); ++j) EXPECT_EQ(board[i][j].text, chat[i][j].text);
    }
}
