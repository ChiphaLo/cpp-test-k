// Ports of bot/src/miaospeed/publishing.rs tests (drawing, text and caption
// parts) and utils/src/export/mod.rs sanitize tests.
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

#include "koipy/bot/client.hpp"
#include "koipy/bot/publishing.hpp"
#include "koipy/bot/realtime.hpp"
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

// ---------------------------------------------------------------------------
// Drawing the result
// ---------------------------------------------------------------------------

namespace {

std::filesystem::path resources() { return KOIPY_RESOURCES_DIR; }

bool ffmpeg_on_path() {
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::stringstream dirs(path);
    std::string dir;
    while (std::getline(dirs, dir, ':'))
        if (!dir.empty() && std::filesystem::exists(std::filesystem::path(dir) / "ffmpeg")) return true;
    return false;
}

TaskResult koi_result() {
    TaskResult result;
    result.data = data_koi();
    result.timeUsed = 3.5;
    result.endTime = 3.5;
    return result;
}

}  // namespace

TEST(PublishingDraw, TableSkipsUnderscoreKeysAndNestsLists) {
    auto data = data_koi();
    data["_slave_names"] = Value::array({"A", "B"});
    const Value styles = Value::parse(R"({"IP类型3":[{"bg":"#ee6b73"},{"bg":"#bae67e"}]})");
    data[std::string(STYLE_KEY)] = styles;
    data["非列表"] = "x";
    const auto table = info_table_from_data(data);
    EXPECT_EQ(table.get("_slave_names"), nullptr) << "other keys starting with '_' stay out";
    ASSERT_NE(table.get(STYLE_KEY), nullptr) << "script styles are kept (upstream 94f0efa)";
    EXPECT_EQ(Value::parse((*table.get(STYLE_KEY))[0].display()), styles);
    EXPECT_EQ(table.get("非列表"), nullptr);
    ASSERT_NE(table.get("节点名称"), nullptr);
    EXPECT_EQ((*table.get("节点名称"))[0], exporter::CellValue::make_scalar("香港01"));
    EXPECT_EQ((*table.get("地区解锁"))[0], exporter::CellValue::make_nested({"解锁", "N/A"}));
    EXPECT_EQ(table.keys(),
              (std::vector<std::string>{"节点名称", "类型", "HTTP(S)延迟", "地区解锁", std::string(STYLE_KEY)}));
}

TEST(PublishingDraw, CellTextMatchesPythonStr) {
    EXPECT_EQ(result_cell_text(Value()), "None");
    EXPECT_EQ(result_cell_text(Value(true)), "True");
    EXPECT_EQ(result_cell_text(Value(false)), "False");
    EXPECT_EQ(result_cell_text(Value(3.0)), "3.0");
    EXPECT_EQ(result_cell_text(Value(7)), "7");
    EXPECT_EQ(result_cell_text(Value("x")), "x");
    EXPECT_EQ(result_cell_text(Value::array({"a", 1})), "['a', '1']");
    EXPECT_EQ(result_cell_text(Value::parse(R"({"k":1})")), R"({"k":1})");
}

TEST(PublishingDraw, RendersPngFromResultData) {
    TaskRequest request;
    request.task.name = "连通性测试";
    request.task.site = "example.com";
    const auto image = render_result_image(request, koi_result(), config::KoiConfig{}, zh(), resources(), "2.0.2-test");
    ASSERT_GT(image.bytes.size(), 8u);
    EXPECT_EQ(std::string(image.bytes.begin(), image.bytes.begin() + 4), "\x89PNG");
    EXPECT_GT(image.size.first, 100u);
    EXPECT_GT(image.size.second, 100u);
    EXPECT_FALSE(image.force_document);
}

TEST(PublishingDraw, RendersMultiBackendAndTopologyReports) {
    TaskRequest request;
    request.task.site = "example.com";
    auto result = koi_result();
    result.data["_slave_names"] = Value::array({"A", "B"});
    const auto pro = render_result_image(request, result, config::KoiConfig{}, zh(), resources(), "x");
    EXPECT_EQ(std::string(pro.bytes.begin(), pro.bytes.begin() + 4), "\x89PNG");

    types::ItemType geo;
    geo.name = std::string(types::GEO_ITEMS[0]);
    request.items = {geo};
    TaskResult topo;
    topo.data = Value::object();
    topo.data["inbound"] = Value::parse(R"({"地区":["HK"],"入口":["1.1.1.1"],"数量":[1]})");
    topo.data["outbound"] = Value::parse(R"({"入口":["1.1.1.1"],"节点名称":["香港01"],"出口":["2.2.2.2"]})");
    const auto image = render_result_image(request, topo, config::KoiConfig{}, zh(), resources(), "x");
    EXPECT_EQ(std::string(image.bytes.begin(), image.bytes.begin() + 4), "\x89PNG");
    EXPECT_GT(image.size.second, 100u);
}

TEST(PublishingDraw, EmptyResultIsRejected) {
    try {
        (void)render_result_image(TaskRequest{}, TaskResult{}, config::KoiConfig{}, zh(), resources(), "x");
        FAIL() << "an empty result cannot be drawn";
    } catch (const RenderError& e) {
        EXPECT_NE(std::string(e.what()).find("无效的测试结果数据"), std::string::npos) << e.what();
    }
}

TEST(PublishingDraw, MissingFontIsReported) {
    try {
        (void)render_result_image(TaskRequest{}, koi_result(), config::KoiConfig{}, zh(), "/nonexistent-koipy", "x");
        FAIL() << "no font, no image";
    } catch (const RenderError& e) {
        EXPECT_TRUE(std::string(e.what()).starts_with("字体加载失败: ")) << e.what();
    }
}

TEST(PublishingDraw, LargeReportsGoOutAsDocuments) {
    config::KoiConfig config;
    config.image.pixelThreshold = "100x100";
    const auto image = render_result_image(TaskRequest{}, koi_result(), config, zh(), resources(), "x");
    EXPECT_TRUE(image.force_document);
}

TEST(PublishingDraw, VideoReportIsAnMp4Document) {
    if (!ffmpeg_on_path()) GTEST_SKIP() << "ffmpeg is not installed";
    const auto video = render_result_video(TaskRequest{}, koi_result(), config::KoiConfig{}, zh(), resources(), "x");
    ASSERT_GT(video.bytes.size(), 12u);
    EXPECT_EQ(std::string(video.bytes.begin() + 4, video.bytes.begin() + 8), "ftyp");
    EXPECT_TRUE(video.force_document);
}

TEST(PublishingDraw, SortDefaultsToOriginLabel) {
    const auto cfg = build_draw_config(TaskRequest{}, TaskResult{}, config::KoiConfig{}, zh(), "resources", "2.0.2");
    EXPECT_EQ(cfg.sort, "订阅原序");
}

TEST(PublishingDraw, SortAliasIsMapped) {
    TaskRequest request;
    request.runtime.sort = "AS";
    const auto cfg = build_draw_config(request, TaskResult{}, config::KoiConfig{}, zh(), "resources", "2.0.2");
    EXPECT_EQ(cfg.sort, "平均速度升序");
}

TEST(PublishingDraw, FilterAndSlaveVersionAreWired) {
    TaskRequest request;
    request.runtime.includeFilter = "HK";
    request.runtime.excludeFilter = "JP";
    TaskResult result;
    result.data["version"] = "4.7.4";
    result.data["消耗流量"] = 12.5;
    result.timeUsed = 75.9;
    const auto cfg = build_draw_config(request, result, config::KoiConfig{}, zh(), "resources", "2.0.2");
    EXPECT_EQ(cfg.filter.include, "HK");
    EXPECT_EQ(cfg.filter.exclude, "JP");
    EXPECT_EQ(cfg.slave_version, "4.7.4");
    EXPECT_EQ(cfg.trafficused, 12.5);
    EXPECT_EQ(cfg.timeused, exporter::format_duration_bare(75));
    EXPECT_EQ(cfg.app_version, "2.0.2");
}

TEST(PublishingDraw, ThreadNumFollowsRequestConfigs) {
    TaskRequest request;
    request.configs = miaospeed::SlaveRequestConfigs{};
    request.configs->DownloadThreading = 8;
    request.configs->UploadThreading = 3;
    auto cfg = build_draw_config(request, TaskResult{}, config::KoiConfig{}, zh(), "resources", "2.0.2");
    EXPECT_EQ(cfg.thread_num, "↓8");
    EXPECT_EQ(build_draw_config(TaskRequest{}, TaskResult{}, config::KoiConfig{}, zh(), "resources", "x").thread_num,
              "↓4");
}

TEST(PublishingDraw, ReadyBackendsGetTransportWarnings) {
    TaskRequest request;
    config::MiaoSpeedSlave slave;
    slave.id = "r";
    slave.reverse = true;
    request.slave = slave;
    request.runtime.pingURL = "https://example.com";
    // A reverse backend without a token is not ready, so no warning is shown.
    auto cfg = build_draw_config(request, TaskResult{}, config::KoiConfig{}, zh(), "resources", "x");
    EXPECT_FALSE(cfg.slavereq.slave_ready);
    EXPECT_EQ(cfg.slavereq.ping_url, "https://example.com");
    // A ready reverse backend is flagged only when it runs without TLS (upstream 89bac28).
    for (bool tls : {false, true}) {
        config::MiaoSpeedSlave reverse;
        reverse.reverse = true;
        reverse.reverseTLS = tls;
        reverse.comment = "local";
        reverse.token = "test";
        request.slave = reverse;
        cfg = build_draw_config(request, TaskResult{}, config::KoiConfig{}, zh(), "resources", "x");
        EXPECT_TRUE(cfg.slavereq.slave_ready);
        EXPECT_EQ(cfg.is_unsafe_backend(), !tls);
    }
    // A direct backend needs an id, type, address and token.
    config::MiaoSpeedSlave direct;
    direct.id = "d";
    request.slave = direct;
    cfg = build_draw_config(request, TaskResult{}, config::KoiConfig{}, zh(), "resources", "x");
    EXPECT_FALSE(cfg.slavereq.slave_ready);
    direct.type = "miaospeed";
    direct.address = "127.0.0.1:8765";
    direct.token = "t";
    request.slave = direct;
    cfg = build_draw_config(request, TaskResult{}, config::KoiConfig{}, zh(), "resources", "x");
    EXPECT_TRUE(cfg.slavereq.slave_ready);
}

// ---------------------------------------------------------------------------
// Live result images (realtime.rs)
// ---------------------------------------------------------------------------

namespace {

struct PhotoEdit {
    std::int64_t chat;
    std::int32_t msg;
    std::vector<std::uint8_t> data;
    std::string name;
    std::string caption;
};

class PhotoOps final : public TaskJobOps {
public:
    std::vector<PhotoEdit> photos;
    bool fail = false;
    std::optional<std::int64_t> message_date(std::int64_t, std::int32_t) override { return 0; }
    void edit_message_text(std::int64_t, std::int32_t, const std::string&, const Keyboard*) override {}
    void delete_message(std::int64_t, std::int32_t, bool) override {}
    void send_plain_text(std::int64_t, const std::string&) override {}
    void edit_photo(std::int64_t chat, std::int32_t msg, const std::vector<std::uint8_t>& data,
                    const std::string& name, const std::string& caption) override {
        if (fail) throw std::runtime_error("MESSAGE_NOT_MODIFIED");
        photos.push_back({chat, msg, data, name, caption});
    }
};

struct Realtime {
    std::vector<OpsTask> posted;
    std::shared_ptr<ImageRealtimeFactory> factory;
    config::MiaoSpeedSlave slave;
    miaospeed::SlaveRequest slave_request;
    TaskRequest request;

    Realtime() {
        factory = std::make_shared<ImageRealtimeFactory>(
            std::make_shared<config::KoiConfig>(),
            std::make_shared<localization::LanguagePack>(zh()), resources(), std::make_shared<IdentityCleaner>(),
            "3.0.0", [this](OpsTask call) { posted.push_back(std::move(call)); });
        slave.id = "s1";
        slave.address = "127.0.0.1:1";
        slave_request.Options.Matrices = {miaospeed::SlaveRequestMatrixEntry::ping()};
        request.task.site = "example.com";
    }
    void drain(PhotoOps& ops) {
        auto calls = std::move(posted);
        posted.clear();
        for (auto& call : calls) call(ops);
    }
};

}  // namespace

TEST(RealtimeImage, EmptySnapshotDrawsNothing) {
    Realtime rt;
    MiaoSpeedClient client(rt.slave, rt.slave_request, {});
    rt.factory->create(rt.request, 42, 7)->render(client, rt.request, "1/3");
    EXPECT_TRUE(rt.posted.empty());
}

TEST(RealtimeImage, SnapshotBecomesAPhotoEditOfTheTaskMessage) {
    Realtime rt;
    MiaoSpeedClient client(rt.slave, rt.slave_request, {});
    client.accumulator.progress_data = data_koi();
    rt.factory->create(rt.request, 42, 7)->render(client, rt.request, "⏳2/3");
    ASSERT_EQ(rt.posted.size(), 1u);
    PhotoOps ops;
    rt.drain(ops);
    ASSERT_EQ(ops.photos.size(), 1u);
    EXPECT_EQ(ops.photos[0].chat, 42);
    EXPECT_EQ(ops.photos[0].msg, 7);
    EXPECT_EQ(ops.photos[0].name, "koipy-realtime.png");
    EXPECT_EQ(ops.photos[0].caption, "⏳2/3");
    ASSERT_GT(ops.photos[0].data.size(), 8u);
    EXPECT_EQ(std::string(ops.photos[0].data.begin(), ops.photos[0].data.begin() + 4), "\x89PNG");
}

TEST(RealtimeImage, ImagesWaitingToBeSentAreReplacedByTheNewest) {
    Realtime rt;
    MiaoSpeedClient client(rt.slave, rt.slave_request, {});
    client.accumulator.progress_data = data_koi();
    auto hook = rt.factory->create(rt.request, 42, 7);
    hook->render(client, rt.request, "1/3");
    hook->render(client, rt.request, "2/3");
    ASSERT_EQ(rt.posted.size(), 1u);
    PhotoOps ops;
    rt.drain(ops);
    ASSERT_EQ(ops.photos.size(), 1u);
    EXPECT_EQ(ops.photos[0].caption, "2/3");
    // Once sent, the next render queues a new edit.
    hook->render(client, rt.request, "3/3");
    ASSERT_EQ(rt.posted.size(), 1u);
    rt.drain(ops);
    EXPECT_EQ(ops.photos.size(), 2u);
}

TEST(RealtimeImage, EditFailuresAreReportedAndDrawFailuresThrow) {
    Realtime rt;
    MiaoSpeedClient client(rt.slave, rt.slave_request, {});
    client.accumulator.progress_data = data_koi();
    rt.factory->create(rt.request, 42, 7)->render(client, rt.request, "1/3");
    PhotoOps ops;
    ops.fail = true;
    try {
        rt.drain(ops);
        FAIL() << "expected an error";
    } catch (const std::runtime_error& e) {
        EXPECT_EQ(std::string(e.what()), "实时图编辑失败: MESSAGE_NOT_MODIFIED");
    }

    ImageRealtimeFactory broken(std::make_shared<config::KoiConfig>(),
                                std::make_shared<localization::LanguagePack>(zh()), "/nonexistent-koipy-resources",
                                nullptr, "3.0.0", [](OpsTask) {});
    EXPECT_THROW(broken.create(rt.request, 1, 1)->render(client, rt.request, "x"), RenderError);
}
