// Ported from bot/src/command/impls/born.rs and schemes.rs tests, plus the
// runner side of both.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

#include "koipy/bot/command.hpp"
#include "koipy/bot/languages.hpp"
#include "koipy/bot/schemes.hpp"
#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/config/loader.hpp"

namespace bot = koipy::bot;
namespace config = koipy::config;
using koipy::Value;

namespace {

constexpr const char* PAYLOAD =
    "eyJUb2tlbiI6ICJ0b2sxMjMiLCAiQmluZGVyIjogImV4YW1wbGUuY29tOjQ0MyIsICJNaWFvS29TaWduZWRUTFMiOiB0cnVlLCAiUGF0aCI6ICIv"
    "bXMifQ==";

bot::MessageContext ctx(std::optional<std::int64_t> sender, std::optional<std::string> username,
                        std::string text = "hi") {
    bot::MessageContext c;
    c.chat_id = 1;
    c.sender_id = sender;
    c.sender_username = std::move(username);
    c.message_id = 3;
    c.text = std::move(text);
    return c;
}

bot::AppState state_with_admin(std::vector<std::int64_t> admin) {
    config::KoiConfig cfg;
    for (auto id : admin) cfg.admin.push_back(Value(id));
    return bot::AppState(std::move(cfg), bot::builtin_language());
}

std::vector<std::int64_t> admins(const bot::AppState& st) {
    std::vector<std::int64_t> out;
    for (const auto& v : st.config()->admin)
        if (v.is_number_integer()) out.push_back(v.get<std::int64_t>());
    return out;
}

std::size_t slave_count(const bot::AppState& st) {
    const auto& slaves = st.config()->slaveConfig.slaves;
    return slaves ? slaves->size() : 0;
}

}  // namespace

// --- born ---

TEST(Born, PromotionTargetNeedsEmptyAdminAndNonZeroId) {
    EXPECT_EQ(bot::promotion_target({}, 42), 42);
    EXPECT_EQ(bot::promotion_target({}, std::nullopt), std::nullopt);
    EXPECT_EQ(bot::promotion_target({}, 0), std::nullopt);
    EXPECT_EQ(bot::promotion_target({Value(1)}, 42), std::nullopt);
}

TEST(Born, ArmedOnlyWhileAdminIsEmpty) {
    config::KoiConfig cfg;
    EXPECT_TRUE(bot::born_armed(cfg));
    cfg.admin = {Value(1)};
    EXPECT_FALSE(bot::born_armed(cfg));
}

TEST(Born, PromotesTheFirstPrivateSender) {
    auto st = state_with_admin({});
    const auto actions = bot::handlers::born(ctx(42, "bob"), st);
    ASSERT_EQ(actions.size(), 2u);
    EXPECT_EQ(std::get<bot::action::Reply>(actions[0]).text,
              "✅初始化成功，您已被确定成管理员，已将您的身份写入到配置文件~\nUID: 42\n用户名: bob");
    const auto& stop = std::get<bot::action::Shutdown>(actions[1]);
    EXPECT_TRUE(stop.restart);
    ASSERT_TRUE(stop.text);
    EXPECT_NE(stop.text->first.find("重启"), std::string::npos) << stop.text->first;
    EXPECT_EQ(admins(st), std::vector<std::int64_t>{42});
}

TEST(Born, MissingUsernameRendersPythonNone) {
    auto st = state_with_admin({});
    const auto actions = bot::handlers::born(ctx(7, std::nullopt), st);
    ASSERT_FALSE(actions.empty());
    EXPECT_NE(std::get<bot::action::Reply>(actions[0]).text.find("用户名: None"), std::string::npos);
}

TEST(Born, NoopWhenAdminExistsOrSenderUnknown) {
    auto with_admin = state_with_admin({1});
    EXPECT_TRUE(bot::handlers::born(ctx(42, "bob"), with_admin).empty());
    EXPECT_EQ(admins(with_admin), std::vector<std::int64_t>{1});
    auto empty = state_with_admin({});
    EXPECT_TRUE(bot::handlers::born(ctx(std::nullopt, std::nullopt), empty).empty());
    EXPECT_TRUE(empty.config()->admin.empty());
}

TEST(Born, PersistsToTheConfigFile) {
    const auto dir = std::filesystem::temp_directory_path() / ("koipy_born_" + std::to_string(::getpid()));
    std::filesystem::create_directories(dir);
    const auto path = dir / "config.yaml";
    std::ofstream(path) << "admin: []\n";
    auto loaded = config::load_file(path.string());
    bot::AppState st(loaded.config, bot::builtin_language());
    st.set_config_path(path.string());
    st.set_data_dir(dir.string());
    (void)bot::handlers::born(ctx(99, "alice"), st);
    std::stringstream on_disk;
    on_disk << std::ifstream(path).rdbuf();
    EXPECT_NE(on_disk.str().find("99"), std::string::npos) << on_disk.str();
    std::filesystem::remove_all(dir);
}

// --- schemes ---

TEST(Schemes, SchemeOfMatchesPythonSplit) {
    EXPECT_EQ(bot::scheme_of("miaospeed://abc"), "miaospeed://");
    EXPECT_EQ(bot::scheme_of("miaospeed://miaospeed://abc"), "miaospeed://");
    EXPECT_EQ(bot::scheme_of("hello"), "hello://");
    EXPECT_EQ(bot::scheme_of("http://x"), "http://");
}

TEST(Schemes, IsSchemeMessageMatchesRegisteredPrefix) {
    EXPECT_TRUE(bot::is_scheme_message("miaospeed://eyJ4IjoxfQ=="));
    EXPECT_FALSE(bot::is_scheme_message("http://example.com"));
    EXPECT_FALSE(bot::is_scheme_message("/test https://a.b/sub"));
    EXPECT_FALSE(bot::is_scheme_message(""));
}

TEST(Schemes, DecodeAcceptsSingleAndDoublePrefix) {
    const Value expected = Value::parse(R"({"Token":"tok123","Binder":"example.com:443","MiaoKoSignedTLS":true,"Path":"/ms"})");
    EXPECT_EQ(bot::decode_scheme_payload(std::string("miaospeed://") + PAYLOAD), expected);
    EXPECT_EQ(bot::decode_scheme_payload(std::string("miaospeed://miaospeed://") + PAYLOAD), expected);
}

TEST(Schemes, DecodeRejectsBadInput) {
    EXPECT_FALSE(bot::decode_scheme_payload("miaospeed://!!!not-base64!!!"));
    EXPECT_FALSE(bot::decode_scheme_payload("miaospeed://aGVsbG8="));  // base64, not JSON
}

TEST(Schemes, GenMsServerBuildsExpectedFields) {
    const auto slave = bot::gen_ms_server(
        Value::parse(R"({"Token":"tok123","Binder":"example.com:443","MiaoKoSignedTLS":true,"Path":"/ms"})"),
        "临时本地后端8号");
    EXPECT_EQ(slave.comment, "临时本地后端8号");
    EXPECT_EQ(slave.token, "tok123");
    EXPECT_EQ(slave.address, "example.com:443");
    EXPECT_TRUE(slave.tls);
    EXPECT_TRUE(slave.skipCertVerify);
    EXPECT_EQ(slave.path, "/ms");
    const auto id = slave.id.value_or("");
    ASSERT_EQ(id.size(), 32u) << id;
    for (char c : id) EXPECT_TRUE((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) << id;
    EXPECT_EQ(id[12], '4');  // uuid4 version nibble
    EXPECT_FALSE(slave.hidden);
    EXPECT_EQ(slave.type, std::optional<std::string>("miaospeed"));
}

TEST(Schemes, GenMsServerDefaults) {
    const auto empty = bot::gen_ms_server(Value::object(), "x");
    EXPECT_EQ(empty.token, "");
    EXPECT_EQ(empty.address, "");
    EXPECT_TRUE(empty.tls);
    EXPECT_TRUE(empty.skipCertVerify);
    EXPECT_EQ(empty.path, std::nullopt);
    const auto unsigned_tls =
        bot::gen_ms_server(Value::parse(R"({"Token":"t2","Binder":"h","MiaoKoSignedTLS":false})"), "x");
    EXPECT_TRUE(unsigned_tls.tls);
    EXPECT_TRUE(unsigned_tls.skipCertVerify);
    EXPECT_EQ(unsigned_tls.path, std::nullopt);
}

TEST(Schemes, TmpSlaveCommentIsOneBased) {
    const auto lang = bot::builtin_language();
    EXPECT_EQ(bot::tmp_slave_comment(lang, 7), "临时本地后端8号");
    EXPECT_EQ(bot::tmp_slave_comment(lang, 0), "临时本地后端1号");
}

TEST(Schemes, UnknownSchemeReply) {
    auto st = state_with_admin({2});
    const auto actions = bot::parse_scheme(ctx(2, std::nullopt, "http://example.com"), st);
    ASSERT_EQ(actions.size(), 1u);
    EXPECT_EQ(std::get<bot::action::Reply>(actions[0]).text, "无法处理此URI");
}

TEST(Schemes, MiaospeedLinkAppendsSlaveAndRepliesWithButton) {
    auto st = state_with_admin({2});
    const auto actions = bot::parse_scheme(ctx(2, std::nullopt, std::string("miaospeed://") + PAYLOAD), st);
    ASSERT_EQ(actions.size(), 2u);
    const auto& debug = std::get<bot::action::Reply>(actions[0]).text;
    EXPECT_TRUE(debug.starts_with("Received data: \n\n `")) << debug;
    EXPECT_NE(debug.find("'Token': 'tok123'"), std::string::npos) << debug;
    const auto& detail = std::get<bot::action::ReplyKeyboard>(actions[1]);
    EXPECT_NE(detail.text.find("tok123"), std::string::npos) << detail.text;
    EXPECT_NE(detail.text.find("example.com:443"), std::string::npos) << detail.text;
    EXPECT_NE(detail.text.find("加密通信：`True`"), std::string::npos) << detail.text;
    ASSERT_EQ(detail.buttons.size(), 1u);
    EXPECT_EQ(detail.buttons[0][0].callback_data, std::string(bot::api::CFG_RELOAD_PAGE));
    ASSERT_EQ(slave_count(st), 1u);
    const auto parsed = st.config()->slaveConfig.parsed_slaves();
    ASSERT_EQ(parsed.size(), 1u);
    const auto& slave = std::get<config::MiaoSpeedSlave>(parsed[0]);
    EXPECT_EQ(slave.comment, "临时本地后端1号");
    EXPECT_EQ(slave.address, "example.com:443");
    EXPECT_EQ(slave.path, "/ms");
}

TEST(Schemes, BadPayloadRepliesErrorAndKeepsConfig) {
    auto st = state_with_admin({2});
    const auto actions = bot::parse_scheme(ctx(2, std::nullopt, "miaospeed://!!!not-base64!!!"), st);
    ASSERT_EQ(actions.size(), 1u);
    EXPECT_TRUE(std::holds_alternative<bot::action::Reply>(actions[0]));
    EXPECT_EQ(slave_count(st), 0u);
}

TEST(Schemes, ReprMatchesPython) {
    EXPECT_EQ(bot::scheme_repr(Value()), "None");
    EXPECT_EQ(bot::scheme_repr(Value(true)), "True");
    EXPECT_EQ(bot::scheme_repr(Value(false)), "False");
    EXPECT_EQ(bot::scheme_repr(Value(42)), "42");
    EXPECT_EQ(bot::scheme_repr(Value("x")), "'x'");
    EXPECT_EQ(bot::scheme_repr(Value::parse(R"([1, "a", true])")), "[1, 'a', True]");
    EXPECT_EQ(bot::scheme_repr(Value::parse(R"({"k": "it's"})")), "{'k': 'it\\'s'}");
}
