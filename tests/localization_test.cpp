// Ports of the resource-file tests in upstream utils/src/localization/pack.rs.
// Parser, color and Markdown behaviour is covered case by case in
// tests/golden/localization.json.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>

#include "koipy/error.hpp"
#include "koipy/localization/pack.hpp"

namespace {

using koipy::localization::LanguagePack;
namespace fs = std::filesystem;

LanguagePack load(const char* name) {
    return LanguagePack::from_yaml_file((fs::path(KOIPY_RESOURCES_DIR) / "localization" / name).string());
}

TEST(LanguagePack, KeyNormalizationRoundTrip) {
    EXPECT_EQ(koipy::localization::normalize_key("Export-NodeName"), "Export_NodeName");
    EXPECT_EQ(koipy::localization::normalize_key("NetworkMetrics-std-dev-rtt"), "NetworkMetrics_std_dev_rtt");
    EXPECT_EQ(koipy::localization::denormalize_key("NetworkMetrics_std_dev_rtt"), "NetworkMetrics-std-dev-rtt");
}

TEST(LanguagePack, LoadsRealResourceFiles) {
    auto zh = load("zh-CN.yml");
    EXPECT_GT(zh.len(), 400U);
    ASSERT_NE(zh.get("Export_NodeName"), nullptr);
    EXPECT_EQ(*zh.get("Export_NodeName"), "节点名称");
    EXPECT_EQ(*zh.get("Export_AS"), "AS编号");
    EXPECT_EQ(*load("en-us.yml").get("Export_NodeName"), "Node Name");
}

TEST(LanguagePack, EnUsMissesExactlyTheKnownUntranslatedKeys) {
    auto zh = load("zh-CN.yml");
    auto en = load("en-us.yml");
    std::vector<std::string> missing;
    for (const auto& k : zh.keys()) {
        if (!en.get(k)) missing.push_back(k);
    }
    std::sort(missing.begin(), missing.end());
    EXPECT_EQ(missing, (std::vector<std::string>{"dns_ok", "dns_ok2"}));
    for (const auto& k : en.keys()) EXPECT_NE(zh.get(k), nullptr) << k;
}

TEST(LanguagePack, MergeOverKeepsMissingKeys) {
    auto base = LanguagePack::from_yaml_str("a: 1\nb: 2\n");
    base.merge_over(LanguagePack::from_yaml_str("b: 3\n"));
    EXPECT_EQ(*base.get("a"), "1");
    EXPECT_EQ(*base.get("b"), "3");
}

TEST(LanguagePack, MissingKeyRendersEmpty) {
    auto zh = load("zh-CN.yml");
    EXPECT_EQ(zh.text("NoSuchKey", {}), "");
    EXPECT_EQ(zh.get("NoSuchKey"), nullptr);
    EXPECT_EQ(zh.get_or("NoSuchKey", "fallback"), "fallback");
}

TEST(LanguagePack, RoundTripPreservesAllEntries) {
    auto zh = load("zh-CN.yml");
    EXPECT_EQ(LanguagePack::from_yaml_str(zh.to_yaml()), zh);
}

TEST(LanguagePack, RootMustBeMapping) {
    EXPECT_THROW(LanguagePack::from_yaml_str("- a\n- b\n"), koipy::Error);
    EXPECT_THROW(LanguagePack::from_yaml_str("just a string"), koipy::Error);
}

}  // namespace
