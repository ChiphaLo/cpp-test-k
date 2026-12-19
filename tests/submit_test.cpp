// Ports of the tests in bot/src/miaospeed/submit.rs.
#include <gtest/gtest.h>

#include "koipy/bot/state.hpp"
#include "koipy/bot/submit.hpp"

using namespace koipy;
using namespace koipy::bot;

namespace {

constexpr const char* CLASH =
    "proxies:\n  - name: HK-01\n    type: ss\n    server: 1.2.3.4\n    port: 8388\n    cipher: aes-256-gcm\n"
    "    password: pw\n  - name: JP-01\n    type: ss\n    server: 5.6.7.8\n    port: 8388\n    cipher: aes-256-gcm\n"
    "    password: pw\n";

cleaner::ClashCleaner make_cleaner(const char* raw) {
    cleaner::ClashCleaner c(std::nullopt, false);
    c.load(raw);
    c.check();
    return c;
}

std::string text(const localization::LanguagePack& lang, std::string_view key) {
    const std::string* value = lang.get(key);
    return value ? *value : std::string("<missing ") + std::string(key) + ">";
}

struct Fixture {
    config::KoiConfig config;
    localization::LanguagePack lang = builtin_language();
    TaskSubmissionService svc{config, lang};
};

}  // namespace

TEST(Submit, NoFilterKeepsAllNodes) {
    Fixture f;
    TaskRequest request;
    auto c = make_cleaner(CLASH);
    f.svc.apply_nodes(request, c);
    EXPECT_EQ(request.proxies.size(), 2u);
    EXPECT_FALSE(request.error.has_value());
}

TEST(Submit, IncludeFilterKeepsMatchingNodes) {
    Fixture f;
    TaskRequest request;
    request.runtime.includeFilter = "HK";
    auto c = make_cleaner(CLASH);
    f.svc.apply_nodes(request, c);
    ASSERT_EQ(request.proxies.size(), 1u);
    EXPECT_EQ(request.proxies[0]["name"], "HK-01");
}

TEST(Submit, ExcludeFilterRemovesMatchingNodes) {
    Fixture f;
    TaskRequest request;
    request.runtime.excludeFilter = "JP";
    auto c = make_cleaner(CLASH);
    f.svc.apply_nodes(request, c);
    ASSERT_EQ(request.proxies.size(), 1u);
    EXPECT_EQ(request.proxies[0]["name"], "HK-01");
}

TEST(Submit, EmptyResultSetsError4) {
    Fixture f;
    TaskRequest request;
    request.runtime.includeFilter = "NOPE";
    auto c = make_cleaner(CLASH);
    f.svc.apply_nodes(request, c);
    EXPECT_TRUE(request.proxies.empty());
    EXPECT_EQ(request.error, text(f.lang, "error_4"));
}

TEST(Submit, NodeLimitSetsSubgetErr2) {
    Fixture f;
    TaskRequest request;
    request.runtime.speedNodes = 1;
    auto c = make_cleaner(CLASH);
    f.svc.apply_nodes(request, c);
    EXPECT_EQ(request.error, text(f.lang, "subget_err2"));
}

TEST(Submit, TaskNameFallback) {
    Fixture f;
    TaskRequest request;
    f.svc.set_task_name(request);
    EXPECT_EQ(request.task.name, text(f.lang, "test"));

    TaskRequest named;
    named.task.name = "自定义";
    f.svc.set_task_name(named);
    EXPECT_EQ(named.task.name, "自定义");
}

TEST(Submit, NotReadyReportsSubmit2) {
    Fixture f;
    TaskRequest request;
    auto c = make_cleaner(CLASH);
    EXPECT_EQ(f.svc.prepare_for_execution(request, c, false), text(f.lang, "submit2"));
}

// DNS injection turns on for configured users who did not set it, and never for invites.
TEST(Submit, DnsInjectionDefaultsOnForConfiguredUsers) {
    Fixture f;
    f.config.user = {Value(42), Value(" 7 ")};
    auto c = make_cleaner(CLASH);
    for (std::int64_t creator : {42, 7}) {
        TaskRequest request;
        request.task.creator = creator;
        f.svc.apply_dns(request, c, false);
        EXPECT_EQ(request.runtime.enableDNSInject, true) << creator;
        EXPECT_EQ(request.dns_conf, Value::object());
        EXPECT_EQ(request.hosts_conf, Value::object());
    }
    TaskRequest invited;
    invited.task.creator = 42;
    f.svc.apply_dns(invited, c, true);
    EXPECT_FALSE(invited.runtime.enableDNSInject.has_value());
    TaskRequest stranger;
    stranger.task.creator = 9;
    f.svc.apply_dns(stranger, c, false);
    EXPECT_FALSE(stranger.runtime.enableDNSInject.has_value());
}
