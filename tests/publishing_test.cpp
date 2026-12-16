// Ports of bot/src/miaospeed/publishing.rs tests (text and caption parts) and
// utils/src/export/mod.rs sanitize tests. Image rendering is not ported.
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "koipy/bot/publishing.hpp"
#include "koipy/bot/results.hpp"
#include "koipy/bot/service.hpp"
#include "koipy/export/naming.hpp"
#include "koipy/strutil.hpp"
#include "koipy/types/items.hpp"

using namespace koipy;
using namespace koipy::bot;

namespace {

localization::LanguagePack zh() {
    return localization::LanguagePack::from_yaml_file(std::string(KOIPY_RESOURCES_DIR) + "/localization/zh-CN.yml");
}
localization::LanguagePack en() {
    return localization::LanguagePack::from_yaml_file(std::string(KOIPY_RESOURCES_DIR) + "/localization/en-us.yml");
}

Value data_koi() {
    Value data = Value::object();
    data["节点名称"] = Value::array({"香港01", "日本02"});
    data["类型"] = Value::array({"vmess", "trojan"});
    data["HTTP(S)延迟"] = Value::array({"12.3ms", "N/A"});
    data["地区解锁"] = Value::array({Value::array({"解锁", "N/A"}), Value::array({"失败", "失败"})});
    return data;
}

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> out;
    std::string::size_type start = 0;
    while (true) {
        auto pos = text.find('\n', start);
        out.push_back(text.substr(start, pos == std::string::npos ? std::string::npos : pos - start));
        if (pos == std::string::npos) break;
        start = pos + 1;
    }
    return out;
}

bool starts_with(const std::string& s, std::string_view p) { return s.rfind(p, 0) == 0; }
bool contains(const std::string& s, std::string_view p) { return s.find(p) != std::string::npos; }

}  // namespace

TEST(Publishing, RenderKindFollowsOriginalBranchOrder) {
    TaskRequest request;
    EXPECT_EQ(select_render_kind(request, data_koi()), RenderKind::Koi);
    auto with_names = data_koi();
    with_names["_slave_names"] = Value::array({"A"});
    EXPECT_EQ(select_render_kind(request, with_names), RenderKind::KoiPro);
    types::ItemType geo;
    geo.name = std::string(types::GEO_ITEMS[0]);
    request.items = {geo};
    EXPECT_EQ(select_render_kind(request, data_koi()), RenderKind::Topo);
    EXPECT_EQ(select_render_kind(request, with_names), RenderKind::TopoPro);
}

TEST(Publishing, TextFallbackRendersColumns) {
    TaskResult result;
    result.data = data_koi();
    result.timeUsed = 3.5;
    result.endTime = 3.5;
    const auto text = render_result_text(zh(), result);
    EXPECT_TRUE(starts_with(text, "✅任务完成，耗时 3s")) << text;
    EXPECT_TRUE(contains(text, "1. 香港01")) << text;
    EXPECT_TRUE(contains(text, "HTTP(S)延迟: 12.3ms")) << text;
    EXPECT_TRUE(contains(text, "2. 日本02")) << text;
}

TEST(Publishing, TextFallbackSurfacesBackendError) {
    TaskResult result;
    result.data["error"] = "后端连接失败";
    EXPECT_EQ(render_result_text(zh(), result), "❌发生错误: 后端连接失败");
    result.data["error"] = "❌后端连接失败";
    EXPECT_EQ(render_result_text(zh(), result), "❌后端连接失败");
}

TEST(Publishing, TextFallbackReportsMissingPrimaryKey) {
    TaskResult result;
    result.data["thread"] = Value::array({4});
    EXPECT_EQ(render_result_text(zh(), result), invalid_result_text(zh()));
}

TEST(Publishing, RenderFailureTextKeepsReasonAndResult) {
    TaskResult result;
    result.data = data_koi();
    result.timeUsed = 2.0;
    const auto text = render_result_fallback_text(zh(), "allinfo 缺少主键列 节点名称", result);
    EXPECT_TRUE(starts_with(text, "⚠️结果图生成失败，已改为文本结果。\n原因：allinfo 缺少主键列 节点名称")) << text;
    EXPECT_TRUE(contains(text, "1. 香港01")) << text;
}

TEST(Publishing, RequiredColumnsFollowRenderKind) {
    const auto lang = zh();
    TaskRequest request;
    TaskResult valid;
    valid.data = data_koi();
    EXPECT_TRUE(has_required_result_columns(request, lang, valid));
    TaskResult missing;
    missing.data["thread"] = Value::array({4});
    EXPECT_FALSE(has_required_result_columns(request, lang, missing));
    TaskResult empty;
    empty.data["节点名称"] = Value::array();
    EXPECT_FALSE(has_required_result_columns(request, lang, empty));
}

TEST(Publishing, TextFallbackUsesEnglishPack) {
    const auto lang = en();
    const auto keys = ResultKeys::from_pack(lang);
    TaskResult result;
    result.data[keys.node_name] = Value::array({"HK-01"});
    result.data[keys.http_s_delay] = Value::array({"12ms"});
    result.timeUsed = 3.0;
    const auto text = render_result_text(lang, result);
    EXPECT_TRUE(starts_with(text, "✅Task completed in 3s")) << text;
    EXPECT_TRUE(contains(text, "1. HK-01")) << text;
}

TEST(Publishing, EffectiveOutputDowngradesVideoWithoutSpeed) {
    TaskRequest request;
    request.runtime.output = std::string(OUTPUT_VIDEO);
    EXPECT_EQ(effective_output(request), "image");
    types::ItemType speed;
    speed.name = "SPEED_AVERAGE";
    request.items = {speed};
    EXPECT_EQ(effective_output(request), OUTPUT_VIDEO);
    request.runtime.output.reset();
    EXPECT_EQ(effective_output(request), "image");
}

TEST(Publishing, GuestCompactTextListsNodesAndMetrics) {
    const auto lang = zh();
    const auto keys = ResultKeys::from_pack(lang);
    TaskResult result;
    result.data[keys.node_name] = Value::array({"HK-01", "JP-02", "US-03", "SG-04", "DE-05", "FR-06", "UK-07",
                                                "IT-08", "ES-09", "NL-10", "KR-11", "TW-12", "CA-13", "AU-14"});
    result.data["延迟RTT"] = Value::array({"123ms", "45ms", "999ms", "1ms", "2ms", "3ms", "4ms", "5ms", "6ms", "7ms",
                                           "8ms", "9ms", "10ms", "11ms"});
    result.data["非列表"] = "不是列表";
    result.timeUsed = 12.34;
    result.endTime = 12.34;
    TaskRequest request;
    request.task.name = "测速";
    request.task.site = "example.com";

    const auto lines = lines_of(guest_compact_text(lang, request, result));
    ASSERT_GE(lines.size(), 18u);
    EXPECT_EQ(lines[0], "测速: 成功");
    EXPECT_EQ(lines[1], "");
    EXPECT_EQ(lines[2], "🎉任务名称: example.com");
    EXPECT_EQ(lines[3], "14个节点");
    EXPECT_TRUE(starts_with(lines[4], "⏱️测试耗时=")) << lines[4];
    EXPECT_TRUE(lines[4].ends_with("12.3s")) << lines[4];
    EXPECT_EQ(lines[5], "1. HK-01 | 延迟RTT: 123ms");
    EXPECT_EQ(lines[6], "2. JP-02 | 延迟RTT: 45ms");
    EXPECT_EQ(lines[16], "12. TW-12 | 延迟RTT: 9ms");
    EXPECT_EQ(lines[17], "... +2个节点");
}

TEST(Publishing, GuestCompactTextTruncatesLongValues) {
    const auto lang = zh();
    const auto keys = ResultKeys::from_pack(lang);
    TaskResult result;
    result.data[keys.node_name] = Value::array({"A"});
    result.data["字段"] = Value::array({std::string(60, 'x')});
    result.timeUsed = 0.5;
    result.endTime = 0.5;
    const auto lines = lines_of(guest_compact_text(lang, TaskRequest{}, result));
    ASSERT_GE(lines.size(), 6u);
    EXPECT_TRUE(starts_with(lines[0], "连通性测试: ")) << lines[0];
    EXPECT_EQ(lines[5], "1. A | 字段: " + std::string(45, 'x') + "...");
}

TEST(Publishing, GuestCaptionAndTrace) {
    const auto lang = zh();
    EXPECT_EQ(image_delivery_caption(lang, 5, 0, std::nullopt), "⏱️测试耗时= 5s");
    EXPECT_EQ(image_delivery_caption(lang, 5, 9, std::nullopt), "⏱️测试耗时= 5s\n⏱️总体耗时= 9s");
    EXPECT_EQ(image_delivery_caption(lang, 5, 9, std::string_view("#uid_42")),
              "⏱️测试耗时= 5s\n⏱️总体耗时= 9s\n#uid_42");

    TaskRequest request;
    request.task.creator = 42;
    request.task.createTime = 1699999999.7;
    config::KoiConfig config;
    EXPECT_EQ(result_trace_caption(config, request), std::nullopt);
    config.image.watermark.trace = true;
    EXPECT_EQ(result_trace_caption(config, request), std::optional<std::string>("#uid_42 #timestamp_1699999999"));
}

TEST(Publishing, ResultCaptionMatchesDeliveryPolicy) {
    const auto lang = zh();
    TaskRequest request;
    request.task.site = "*.example.com";
    request.task.creator = 42;
    config::KoiConfig config;
    TaskResult result;
    result.timeUsed = 5.9;
    EXPECT_EQ(result_delivery_caption(lang, config, request, result, false), "⏱️测试耗时= 5s");
    request.task.createTime = 1.0;
    const auto caption = result_delivery_caption(lang, config, request, result, true);
    EXPECT_TRUE(starts_with(caption, "⏱️测试耗时= 5s\n⏱️总体耗时= ")) << caption;
    config.image.watermark.trace = true;
    EXPECT_EQ(result_delivery_caption(lang, config, request, result, false), "⏱️测试耗时= 5s\n#uid_42 #timestamp_1");
}

TEST(Publishing, MediaFilenameMatchesExportTimeFormat) {
    TaskRequest request;
    request.task.site = "*.example.com";
    const auto name = result_media_filename(request, "png");
    const auto dot = name.rfind('.');
    ASSERT_NE(dot, std::string::npos);
    EXPECT_EQ(name.substr(dot + 1), "png");
    const auto stem = name.substr(0, dot);
    ASSERT_TRUE(stem.ends_with("-example.com")) << name;
    const auto time = stem.substr(0, stem.size() - std::string("-example.com").size());
    ASSERT_EQ(time.size(), 23u) << time;
    for (std::size_t i : {4u, 7u, 13u, 16u}) EXPECT_EQ(time[i], '-') << time;
    EXPECT_EQ(time[10], 'T') << time;
    EXPECT_EQ(time[19], '.') << time;
}

TEST(Publishing, ResultMediaFilenameMatchesOriginal) {
    TaskRequest request;
    request.task.site = "*.example.com";
    auto name = result_media_filename(request, "png");
    EXPECT_FALSE(contains(name, ":")) << name;
    EXPECT_TRUE(name.ends_with("-example.com.png")) << name;
    request.task.site = "rule:name/sub";
    name = result_media_filename(request, "png");
    EXPECT_FALSE(contains(name, ":")) << name;
    EXPECT_TRUE(name.ends_with("-rule-name-sub.png")) << name;
}

TEST(ExportNaming, SanitizeReplacesWindowsIllegalChars) {
    EXPECT_EQ(exporter::sanitize_file_stem("sub:8080/path?x=1"), "sub-8080-path-x=1");
    EXPECT_EQ(exporter::sanitize_file_stem("a<b>c\"d|e?f*g"), "a-b-c-d-e-f-g");
}

TEST(ExportNaming, SanitizeTrimsTrailingSpaceAndDot) {
    EXPECT_EQ(exporter::sanitize_file_stem("site. "), "site");
    EXPECT_EQ(exporter::sanitize_file_stem("  "), "unnamed");
}

TEST(ExportNaming, SanitizeHandlesReservedNamesAndLongUnicode) {
    EXPECT_EQ(exporter::sanitize_file_stem("  LpT9.test  "), "_LpT9.test");
    EXPECT_EQ(exporter::sanitize_file_stem("NUL"), "_NUL");
    std::string hundred, thirty_seven;
    for (int i = 0; i < 100; ++i) hundred += "节";
    for (int i = 0; i < 37; ++i) thirty_seven += "节";
    EXPECT_EQ(exporter::sanitize_file_stem(hundred), thirty_seven);
}
