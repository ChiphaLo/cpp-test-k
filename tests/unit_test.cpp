// Focused unit tests for helpers whose behaviour mirrors Rust std / crates.

#include <gtest/gtest.h>

#include "koipy/config/model.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/regex.hpp"
#include "koipy/strutil.hpp"
#include "koipy/value.hpp"

using namespace koipy;

TEST(Regex, DistinguishesBadOffsetFromNoMatch) {
    Regex expression("(abc)");
    EXPECT_FALSE(expression.find("def"));
    EXPECT_FALSE(expression.is_match("def"));
    EXPECT_TRUE(expression.is_match("abc"));
    EXPECT_THROW(expression.find("abc", 4), std::runtime_error);
}

TEST(JsonWriter, FormatsFloatsLikeSerdeJson) {
    EXPECT_EQ(ryu_format(1.0), "1.0");
    EXPECT_EQ(ryu_format(0.1), "0.1");
    EXPECT_EQ(ryu_format(1e30), "1e30");
    EXPECT_EQ(ryu_format(1.5e-7), "1.5e-7");
    EXPECT_EQ(to_json_string(Value::parse(R"({"b":1,"a":[true,null,"\u0001"]})"), false),
              R"({"b":1,"a":[true,null,"\u0001"]})");
}

TEST(StrUtil, TrimIsUnicodeAware) {
    EXPECT_EQ(trim("　 hi  "), "hi");
    EXPECT_EQ(trim_start("  x "), "x ");
}

TEST(StrUtil, ParseIntegersLikeRust) {
    EXPECT_EQ(parse_i64("+5"), 5);
    EXPECT_EQ(parse_i64("-0"), 0);
    EXPECT_FALSE(parse_i64(" 5").has_value());
    EXPECT_FALSE(parse_i64("9223372036854775808").has_value());
    EXPECT_FALSE(parse_i64("").has_value());
}

TEST(StrUtil, Base64IsStrict) {
    EXPECT_EQ(base64_decode("aGk=").value(), "hi");
    EXPECT_FALSE(base64_decode("aGk").has_value());
    EXPECT_FALSE(base64_decode("aGl=").has_value());  // non-zero trailing bits
}

TEST(Value, YamlScalarResolutionMatchesSerdeYaml) {
    auto v = load_yaml("a: yes\nb: 0x10\nc: 1_000\nd: .5\ne: ~\nf: '1'\n");
    EXPECT_TRUE(v["a"].is_string());  // YAML 1.2: "yes" is a string
    EXPECT_EQ(v["b"], 16);
    EXPECT_TRUE(v["c"].is_string());
    EXPECT_DOUBLE_EQ(v["d"].get<double>(), 0.5);
    EXPECT_TRUE(v["e"].is_null());
    EXPECT_TRUE(v["f"].is_string());
    EXPECT_THROW(load_yaml("a: 1\na: 2\n"), YamlError);
}

TEST(Config, SortAlias) {
    EXPECT_EQ(config::sort_alias("rh").value(), config::SORT_HTTP_R);
    EXPECT_EQ(config::sort_alias("RTT升序").value(), config::SORT_RTT);
    EXPECT_FALSE(config::sort_alias("nope").has_value());
    EXPECT_TRUE(config::SubConverterCfg{}.islocal());
}

#include <cstdio>
#include <fstream>

#include "koipy/collector/collector.hpp"

TEST(Collector, Helpers) {
    EXPECT_EQ(collector::second_level_domain("a.b.example.com"), "example.com");
    EXPECT_EQ(collector::second_level_domain("localhost"), "");
    EXPECT_EQ(collector::parse_update_interval(std::nullopt), 0);
    EXPECT_EQ(collector::parse_update_interval(" 24 "), 24);
    EXPECT_THROW(collector::parse_update_interval("x"), collector::CollectorError);
}

#ifdef KOIPY_WITH_CURL
TEST(Collector, FetchesFileUrlAndEnforcesSizeLimit) {
    const std::string path = ::testing::TempDir() + "koipy_fetch_test.txt";
    {
        std::ofstream out(path);
        out << "ss://YWVzLTEyOC1nY206eA@1.2.3.4:443#n\n";
    }
    auto result = collector::fetch_subscription("file://" + path);
    EXPECT_EQ(result.body, "ss://YWVzLTEyOC1nY206eA@1.2.3.4:443#n\n");
    collector::FetchOptions small;
    small.size_limit = 4;
    EXPECT_THROW(collector::fetch_subscription("file://" + path, small), collector::CollectorError);
    std::remove(path.c_str());
}
#endif
