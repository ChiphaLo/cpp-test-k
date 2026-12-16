// Ported from bot/src/cache.rs tests.
#include <gtest/gtest.h>

#include "koipy/bot/cache.hpp"

using namespace koipy::bot;

TEST(ProcessCache, ConstantsMatchPython) {
    EXPECT_EQ(TASK_CACHE_MAX_SIZE, 256u);
    EXPECT_EQ(TASK_CACHE_TTL_SECONDS, 1800u);
}

TEST(ProcessCache, AcceptCacheCapacityIs100AndEvictsOldest) {
    ProcessCaches caches;
    std::lock_guard lock(caches.accept.mu);
    auto& accept = caches.accept.value;
    for (int i = 0; i < 100; ++i) accept.insert("k" + std::to_string(i), SelectionCache{});
    EXPECT_EQ(accept.size(), 100u);
    accept.insert("overflow", SelectionCache{});
    EXPECT_EQ(accept.size(), 100u);
    EXPECT_FALSE(accept.contains_key("k0"));
    EXPECT_TRUE(accept.contains_key("overflow"));
}

TEST(ProcessCache, SlaveReqCacheCapacityIs100) {
    ProcessCaches caches;
    std::lock_guard lock(caches.slave_req.mu);
    auto& cache = caches.slave_req.value;
    for (int i = 0; i < 100; ++i) cache.insert("m" + std::to_string(i), TaskRequest{});
    EXPECT_EQ(cache.size(), 100u);
    cache.insert("m100", TaskRequest{});
    EXPECT_EQ(cache.size(), 100u);
    EXPECT_FALSE(cache.contains_key("m0"));
}

TEST(ProcessCache, StartsEmpty) {
    ProcessCaches caches;
    EXPECT_TRUE(caches.check_slave.value.empty());
    EXPECT_EQ(caches.invite.value.size(), 0u);
    EXPECT_EQ(caches.bot_message.value.size(), 0u);
    EXPECT_EQ(caches.task_session_repo.value.session_count(), 0u);
    EXPECT_EQ(caches.task_session_repo.value.target_count(), 0u);
    EXPECT_TRUE(process_caches().check_slave.value.snapshot(0).metrics.empty());
}

TEST(ProcessCache, TaskSessionRegistersResolvesAndUnregisters) {
    {
        auto guard = register_task_session("t-cache-unit", 4242, 99);
        EXPECT_EQ(resolve_task_id_for_message(4242, 99), std::optional<std::string>("t-cache-unit"));
        EXPECT_EQ(guard.task_id(), "t-cache-unit");
    }
    EXPECT_EQ(resolve_task_id_for_message(4242, 99), std::nullopt);
}

TEST(ProcessCache, SlaveRequestRoundTrip) {
    TaskRequest request;
    request.task.taskID = "abc";
    store_slave_request(31337, request);
    auto loaded = load_slave_request(31337);
    ASSERT_TRUE(loaded);
    EXPECT_EQ(loaded->task.taskID, "abc");
    EXPECT_FALSE(load_slave_request(31338));
}

TEST(ProcessCache, SubCacheRespectsTtl) {
    const std::string url = "https://example.invalid/sub-ttl";
    store_sub_raw(url, "proxies: []", 1000.0);
    EXPECT_EQ(cached_sub_raw(url, 60, 1030.0), std::optional<std::string>("proxies: []"));
    EXPECT_EQ(cached_sub_raw(url, 60, 1060.0), std::optional<std::string>("proxies: []"));
    EXPECT_EQ(cached_sub_raw(url, 60, 1061.0), std::nullopt);
}

TEST(ProcessCache, SubCacheZeroAndNegativeTtlNeverHit) {
    const std::string url = "https://example.invalid/sub-zero";
    store_sub_raw(url, "x", 10.0);
    EXPECT_EQ(cached_sub_raw(url, 0, 10.0), std::nullopt);
    EXPECT_EQ(cached_sub_raw(url, -1, 10.0), std::nullopt);
}

TEST(ProcessCache, ReplyDocumentIdRoundTrip) {
    store_reply_document(7001, 99, 123456);
    EXPECT_EQ(reply_document_id(7001, 99), std::optional<std::int64_t>(123456));
    EXPECT_EQ(reply_document_id(7001, 100), std::nullopt);
}

TEST(ProcessCache, SubscriptionSweepEvictsExpiredEntriesWithoutALookup) {
    SubCache cache(100);
    cache.insert("expired", {"old", 100.0});
    cache.insert("fresh", {"new", 200.0});
    remove_expired_subscriptions(cache, 60, 210.0);
    EXPECT_FALSE(cache.contains("expired"));
    EXPECT_TRUE(cache.contains("fresh"));
    remove_expired_subscriptions(cache, 0, 210.0);
    EXPECT_TRUE(cache.is_empty());
}

TEST(ProcessCache, DocumentSubscriptionExpiresWithItsTaskSession) {
    const double now = now_secs();
    const std::string url = "tg://cache-duration-test";
    store_sub_raw(url, "proxies: []", now - 1.0);
    EXPECT_EQ(cached_document_subscription(url), std::optional<std::string>("proxies: []"));
    store_sub_raw(url, "expired", now - static_cast<double>(TASK_CACHE_TTL_SECONDS) - 1.0);
    EXPECT_FALSE(cached_document_subscription(url));
}
