// Ports of bot/src/miaospeed/job.rs tests.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/job.hpp"
#include "koipy/bot/state.hpp"

using namespace koipy;
using namespace koipy::bot;

namespace {

constexpr const char* kClashSub =
    "proxies:\n  - name: HK-01\n    type: ss\n    server: 1.2.3.4\n    port: 8388\n    cipher: aes-256-gcm\n"
    "    password: pw\n";

}  // namespace

TEST(Job, TextFallbackKeepsTaskMessages) {
    EXPECT_TRUE(should_delete_task_messages(PublishOutcome::MediaQueued));
    EXPECT_FALSE(should_delete_task_messages(PublishOutcome::TextFallback));
}

TEST(Job, BackendErrorSkipsImageRendering) {
    TaskResult result;
    result.data["error"] = "后端连接失败";
    EXPECT_EQ(pre_render_fallback_text(builtin_language(), TaskRequest{}, result),
              std::optional<std::string>("❌发生错误: 后端连接失败"));
}

TEST(Job, MetadataOnlyResultReportsInvalidData) {
    TaskResult result;
    result.data["thread"] = Value::array({4});
    EXPECT_EQ(pre_render_fallback_text(builtin_language(), TaskRequest{}, result),
              std::optional<std::string>("❌任务未返回有效的测速结果，请确认测速后端已启动且连接正常"));
}

TEST(Job, ValidResultContinuesToRender) {
    TaskResult result;
    result.data["节点名称"] = Value::array({"HK-01"});
    EXPECT_EQ(pre_render_fallback_text(builtin_language(), TaskRequest{}, result), std::nullopt);
}

TEST(Job, LoadProxiesReadsClashFile) {
    const auto dir = std::filesystem::temp_directory_path() / "koipy-job-test";
    std::filesystem::create_directories(dir);
    const auto path = dir / "sub.yaml";
    std::ofstream(path) << kClashSub;
    const auto proxies = load_proxies(config::KoiConfig{}, path.string());
    ASSERT_EQ(proxies.size(), 1u) << proxies.dump();
    EXPECT_EQ(proxies[0]["name"], "HK-01");
    EXPECT_EQ(proxies[0]["type"], "ss");
    std::filesystem::remove(path);
}

TEST(Job, LoadProxiesRejectsEmptyUrl) {
    EXPECT_THROW(load_proxies(config::KoiConfig{}, "  "), JobError);
}

TEST(Job, MissingFileReportsReadError) {
    try {
        load_proxies(config::KoiConfig{}, "/nonexistent/koipy-sub.yaml");
        FAIL() << "expected JobError";
    } catch (const JobError& e) {
        EXPECT_EQ(std::string(e.what()).rfind("读取 /nonexistent/koipy-sub.yaml 失败: ", 0), 0u) << e.what();
    }
}

// Regression upstream: a cached subscription must not be fetched again.
TEST(Job, LoadCleanerHitsSubCacheWithoutNetwork) {
    config::KoiConfig config;
    const std::string url = "https://sub-cache-hit.invalid/sub";
    store_sub_raw(url, kClashSub, now_secs());
    EXPECT_EQ(load_cleaner(config, url).get_proxies().size(), 1u);

    auto no_cache = config;
    no_cache.bot.cacheTime = 0;
    EXPECT_THROW(load_cleaner(no_cache, url), JobError);
}

TEST(Job, LoadTaskCleanerReadsTgSubdocFromCache) {
    const std::string url = "tg://unit-subdoc";
    store_sub_raw(url, kClashSub, now_secs());
    TaskRequest request;
    request.task.url = url;
    EXPECT_EQ(load_task_cleaner(config::KoiConfig{}, builtin_language(), request).get_proxies().size(), 1u);
}

TEST(Job, LoadTaskCleanerReadsInviteDocumentFromCache) {
    const std::string url = "invite://unit-subscription.yaml";
    store_sub_raw(url, kClashSub, now_secs());
    TaskRequest request;
    request.task.url = url;
    EXPECT_EQ(load_task_cleaner(config::KoiConfig{}, builtin_language(), request).get_proxies().size(), 1u);
}

TEST(Job, LoadTaskCleanerMissReportsSubgetError) {
    TaskRequest request;
    request.task.url = "tg://never-stored";
    try {
        load_task_cleaner(config::KoiConfig{}, builtin_language(), request);
        FAIL() << "expected JobError";
    } catch (const JobError& e) {
        EXPECT_EQ(std::string(e.what()), builtin_language().get_or("subget_err", "❌获取订阅失败，出错域名:"));
    }
}

TEST(Job, CleanerFromRawConvertsShareLinks) {
    const auto cleaner = cleaner_from_raw("ss://YWVzLTI1Ni1nY206cHc@1.2.3.4:8388#HK-01\n");
    const auto proxies = cleaner.get_proxies();
    ASSERT_EQ(proxies.size(), 1u) << proxies.dump();
    EXPECT_EQ(proxies[0]["name"], "HK-01");
}
