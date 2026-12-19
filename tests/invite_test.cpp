// Tests for invitations (bot/src/cache_invite.rs and the Telegram-free parts
// of bot/src/telegram/invite.rs), ported from upstream's unit tests.
#include <gtest/gtest.h>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/invite.hpp"
#include "koipy/collector/blacklist.hpp"
#include "koipy/config/model.hpp"
#include "koipy/value.hpp"

namespace bot = koipy::bot;
using bot::ChatKind;
using bot::InviteOrigin;

namespace {

bot::MessageHandle handle(std::int64_t chat_id, std::int32_t message_id) { return {chat_id, message_id}; }

bot::InviteSessionPtr waiting_session(std::int64_t uid, const std::string& key = "KEY") {
    auto session = std::make_shared<bot::InviteSession>(std::to_string(uid), key);
    session->state = "waiting";
    session->pass = bot::InvitePass{};
    bot::put_invite_session(std::to_string(uid), session);
    return session;
}

}  // namespace

TEST(InviteCache, ContextRoundTrip) {
    bot::put_invite_context("cache-key", "invite-key", handle(1, 10), handle(2, 20));
    auto [source, bot_msg] = bot::pop_invite_context("cache-key", "invite-key");
    EXPECT_EQ(source, handle(1, 10));
    EXPECT_EQ(bot_msg, handle(2, 20));
    auto again = bot::pop_invite_context("cache-key", "invite-key");
    EXPECT_FALSE(again.first);
    EXPECT_FALSE(again.second);
}

TEST(InviteCache, PutClosesThePreviousDifferentSession) {
    auto first = std::make_shared<bot::InviteSession>("910001", "k1");
    first->source_msg = handle(1, 1);
    first->state = "waiting";
    bot::put_invite_session("910001", first);
    auto second = std::make_shared<bot::InviteSession>("910001", "k2");
    bot::put_invite_session("910001", second);
    EXPECT_EQ(first->state, "closed");
    EXPECT_FALSE(first->source_msg);
    EXPECT_EQ(bot::get_invite_session("910001"), second);
    bot::pop_invite_session("910001");
}

TEST(InviteCache, PuttingTheSameSessionAgainKeepsIt) {
    auto session = std::make_shared<bot::InviteSession>("910002", "k1");
    session->state = "waiting";
    bot::put_invite_session("910002", session);
    bot::put_invite_session("910002", session);
    EXPECT_EQ(session->state, "waiting");
    bot::pop_invite_session("910002");
}

TEST(InviteCache, PopClosesTheSession) {
    auto session = std::make_shared<bot::InviteSession>("910003", "k1");
    bot::put_invite_session("910003", session);
    EXPECT_EQ(bot::pop_invite_session("910003"), session);
    EXPECT_EQ(session->state, "closed");
    EXPECT_EQ(bot::get_invite_session("910003"), nullptr);
}

TEST(InviteCache, PopIfCurrentChecksIdentity) {
    auto session = std::make_shared<bot::InviteSession>("910004", "k1");
    bot::put_invite_session("910004", session);
    auto other = std::make_shared<bot::InviteSession>("910004", "kx");
    EXPECT_EQ(bot::pop_invite_session_if_current("910004", other), nullptr);
    EXPECT_EQ(session->state, "pending");
    EXPECT_NE(bot::get_invite_session("910004"), nullptr);
    EXPECT_EQ(bot::pop_invite_session_if_current("910004", session), session);
    EXPECT_EQ(session->state, "closed");
}

TEST(InviteCache, CleanupRemovesNothingFresh) {
    bot::put_invite_context("c", "i", handle(1, 1), handle(2, 2));
    bot::put_invite_session("910005", std::make_shared<bot::InviteSession>("910005", "k1"));
    EXPECT_EQ(bot::cleanup_invite_caches(), std::make_tuple(0u, 0u, 0u));
    bot::pop_invite_context("c", "i");
    bot::pop_invite_session("910005");
}

TEST(InviteCache, ExpiredPassesAreTheWaitingOnesPastTheirDeadline) {
    auto due = waiting_session(910006);
    due->pass->deadline = 100;
    auto later = waiting_session(910007);
    later->pass->deadline = 200;
    auto pending = std::make_shared<bot::InviteSession>("910008", "k");
    bot::put_invite_session("910008", pending);
    auto expired = bot::expired_invite_passes(150);
    ASSERT_EQ(expired.size(), 1u);
    EXPECT_EQ(expired[0].first, "910006");
    EXPECT_EQ(expired[0].second, due);
    for (const char* uid : {"910006", "910007", "910008"}) bot::pop_invite_session(uid);
}

// Return links for public and private chats (upstream invite_origin_links_match_pyrogram).
TEST(InviteOrigin, LinksMatchUpstream) {
    const InviteOrigin priv{42, 7, 8, ChatKind::Private, std::nullopt, std::nullopt};
    EXPECT_FALSE(priv.message_link());
    EXPECT_FALSE(priv.back_url());

    const InviteOrigin pub{-1'001'234'567'890, 7, 8, ChatKind::Channel, "demo", std::nullopt};
    EXPECT_EQ(pub.message_link(), "https://t.me/demo/7");
    EXPECT_EQ(pub.back_url(), "https://t.me/demo");

    const InviteOrigin private_super{-1'001'724'124'748, 55, 56, ChatKind::Channel, std::nullopt, std::nullopt};
    EXPECT_EQ(private_super.message_link(), "https://t.me/c/1724124748/55");
    EXPECT_EQ(private_super.back_url(), private_super.message_link());

    const InviteOrigin topic{-1'001'724'124'748, 56, 57, ChatKind::Channel, std::nullopt, 42};
    EXPECT_EQ(topic.message_link(), "https://t.me/c/1724124748/42/56");

    const InviteOrigin public_topic{-1'001'234'567'890, 7, 8, ChatKind::Channel, "demo", 42};
    EXPECT_EQ(public_topic.back_url(), "https://t.me/demo/42/7");

    const InviteOrigin basic{-1'234'567, 9, 10, ChatKind::Group, std::nullopt, std::nullopt};
    EXPECT_FALSE(basic.message_link());
    EXPECT_FALSE(basic.back_url());

    const InviteOrigin public_basic{-1'234'567, 9, 10, ChatKind::Group, "basicpub", std::nullopt};
    EXPECT_EQ(public_basic.message_link(), "https://t.me/basicpub/9");
    EXPECT_EQ(public_basic.back_url(), "https://t.me/basicpub");
}

TEST(InviteOrigin, FromHandleGuessesTheChatKind) {
    EXPECT_EQ(InviteOrigin::from_handle(handle(5, 1)).chat_kind, ChatKind::Private);
    EXPECT_EQ(InviteOrigin::from_handle(handle(-1234, 1)).chat_kind, ChatKind::Group);
    const auto channel = InviteOrigin::from_handle(handle(-1'001'000'000'001, 9));
    EXPECT_EQ(channel.chat_kind, ChatKind::Channel);
    EXPECT_EQ(channel.command_message_id, 9);
}

TEST(Invite, UrlDomainMatchesNetloc) {
    EXPECT_EQ(bot::invite_url_domain("https://a.b/sub?x=1"), "a.b");
    EXPECT_EQ(bot::invite_url_domain("http://user:pw@host:8080/p"), "host:8080");
    EXPECT_EQ(bot::invite_url_domain("a.b/c"), "");
    EXPECT_EQ(bot::invite_url_domain(""), "");
    EXPECT_EQ(bot::invite_url_domain("https://A.B/x"), "a.b");
}

TEST(Invite, RulePrintListsFourFields) {
    koipy::config::Rule rule;
    rule.name = "r1";
    rule.script = {"s1"};
    rule.slaveid = {"id1"};
    const std::string printed = bot::invite_rule_print(rule);
    EXPECT_EQ(printed,
              "Rule.name: `r1`\nRule.script: `['s1']`\nRule.slaveid: `['id1']`\nRule.runtime: `None`\n");
}

TEST(Invite, RulePrintMasksTestUrls) {
    koipy::config::Rule rule;
    rule.name = "myrule";
    rule.script = {"netflix"};
    rule.slaveid = {"s1"};
    rule.runtime = koipy::load_yaml(
        "pingURL: https://secret.example/generate_204\nspeedFiles: [https://secret.example/10mb]\nduration: 10\n");
    const std::string text = bot::invite_rule_print(rule);
    EXPECT_TRUE(text.starts_with("Rule.name: `myrule`\n")) << text;
    EXPECT_NE(text.find("RuntimeCFG("), std::string::npos) << text;
    EXPECT_NE(text.find("\rpingURL=***"), std::string::npos) << text;
    EXPECT_NE(text.find("\rspeedFiles=***"), std::string::npos) << text;
    EXPECT_NE(text.find("\rduration=10"), std::string::npos) << text;
    EXPECT_EQ(text.find("secret.example"), std::string::npos) << text;
}

TEST(Invite, ApplyRuleSetsItemsRuntimeAndKnownBackends) {
    koipy::config::KoiConfig config;
    config.slaveConfig.slaves = std::vector<koipy::Value>{
        koipy::load_yaml("type: miaospeed\nid: a\naddress: 127.0.0.1:1\ntoken: t\n"),
        koipy::load_yaml("type: miaospeed\nid: b\naddress: 127.0.0.1:2\ntoken: t\n")};
    koipy::config::Rule rule;
    rule.script = {"Netflix", "Youtube"};
    rule.slaveid = {"x", "b", "a"};
    rule.runtime = koipy::load_yaml("duration: 7\n");
    bot::SelectionCache entry;
    bot::TaskRequest request;
    bot::apply_invite_rule(entry, request, rule, config);
    EXPECT_EQ(entry.selected, (std::set<std::string>{"Netflix", "Youtube"}));
    EXPECT_EQ(entry.slave, "b");
    EXPECT_EQ(entry.slaves, (std::vector<std::string>{"b", "a"}));
    EXPECT_EQ(request.runtime.duration, 7);
}

TEST(InviteDeliver, WithoutASessionItIsNotAnInvite) {
    koipy::config::KoiConfig config;
    auto d = bot::deliver_invite_input(config, 900001, "https://a.b/sub", std::nullopt);
    EXPECT_EQ(d.kind, bot::InviteDeliveryKind::NotInvite);
    EXPECT_FALSE(bot::invite_waiting_for(900001));
}

TEST(InviteDeliver, IgnoresASessionThatIsNotWaiting) {
    koipy::config::KoiConfig config;
    auto session = std::make_shared<bot::InviteSession>("900002", "KEY");
    bot::put_invite_session("900002", session);
    EXPECT_EQ(bot::deliver_invite_input(config, 900002, "https://a.b/sub", std::nullopt).kind,
              bot::InviteDeliveryKind::NotInvite);
    EXPECT_FALSE(bot::invite_waiting_for(900002));

    session->state = "waiting";
    EXPECT_TRUE(bot::invite_waiting_for(900002));
    auto d = bot::deliver_invite_input(config, 900002, "https://a.b/sub", std::nullopt);
    EXPECT_EQ(d.kind, bot::InviteDeliveryKind::Reply);
    EXPECT_EQ(d.reply_key, "invite_11");
    bot::pop_invite_session("900002");
}

TEST(InviteDeliver, ParsesUrlsAndFilters) {
    koipy::config::KoiConfig config;
    auto session = waiting_session(900003);
    auto bad = bot::deliver_invite_input(config, 900003, "hello world", std::nullopt);
    EXPECT_EQ(bad.kind, bot::InviteDeliveryKind::Reply);
    EXPECT_EQ(bad.reply_key, "invite_12");

    auto d = bot::deliver_invite_input(config, 900003, "https://a.b/sub  inc  exc", std::nullopt);
    ASSERT_EQ(d.kind, bot::InviteDeliveryKind::Delivered);
    EXPECT_EQ(d.session, session);
    ASSERT_TRUE(d.input);
    EXPECT_EQ(d.input->include, "inc");
    EXPECT_EQ(d.input->exclude, "exc");
    EXPECT_EQ(std::get<std::vector<std::string>>(d.input->data), std::vector<std::string>{"https://a.b/sub"});
    EXPECT_EQ(d.input->raw, "https://a.b/sub  inc  exc");
    bot::pop_invite_session("900003");
}

TEST(InviteDeliver, DocumentKeepsItsNameAndCaptionFilters) {
    koipy::config::KoiConfig config;
    waiting_session(900004, "k");
    auto d = bot::deliver_invite_input(config, 900004, "香港 直连",
                                       bot::InviteDocument{"my-subscription.yaml", "proxies: []"});
    ASSERT_EQ(d.kind, bot::InviteDeliveryKind::Delivered);
    EXPECT_EQ(d.input->raw, "my-subscription.yaml");
    EXPECT_EQ(d.input->include, "香港");
    EXPECT_EQ(d.input->exclude, "直连");
    EXPECT_EQ(std::get<bot::InviteDocumentInput>(d.input->data).bytes, "proxies: []");

    auto unnamed = bot::deliver_invite_input(config, 900004, "", bot::InviteDocument{"  ", "x"});
    EXPECT_EQ(unnamed.input->raw, "subscription.yaml");
    bot::pop_invite_session("900004");
}

TEST(InviteDeliver, EmptyDocumentIsAnError) {
    koipy::config::KoiConfig config;
    waiting_session(900005, "k");
    auto d = bot::deliver_invite_input(config, 900005, "", bot::InviteDocument{"empty.yaml", ""});
    EXPECT_EQ(d.kind, bot::InviteDeliveryKind::Reply);
    EXPECT_EQ(d.reply_key, "subget_err");
    bot::pop_invite_session("900005");
}

TEST(InviteDeliver, BlocklistedSubscriptionsAreRefused) {
    koipy::config::KoiConfig config;
    waiting_session(900006);
    koipy::collector::sub_url_black_list().update({"https://blocked.example/sub"});
    koipy::collector::sub_domain_black_list().update({"https://evil.example/whatever\nbad.example"});
    EXPECT_TRUE(bot::invite_url_blacklisted("https://BLOCKED.example/sub"));
    EXPECT_TRUE(bot::invite_url_blacklisted("https://evil.example/other"));
    EXPECT_TRUE(bot::invite_url_blacklisted("https://bad.example/x"));
    EXPECT_FALSE(bot::invite_url_blacklisted("https://good.example/x"));
    auto d = bot::deliver_invite_input(config, 900006, "https://evil.example/s", std::nullopt);
    EXPECT_EQ(d.kind, bot::InviteDeliveryKind::Reply);
    EXPECT_EQ(d.reply_key, "invite_15");
    koipy::collector::sub_url_black_list().clear();
    koipy::collector::sub_domain_black_list().clear();
    bot::pop_invite_session("900006");
}

TEST(InviteRequest, UrlInputBuildsTheTask) {
    koipy::config::KoiConfig config;
    bot::InvitePass pass;
    pass.params = "KEY_test_default";
    pass.msg_key = "-1001:7";
    pass.selected = {"TEST_PING_RTT"};
    pass.request.task.creator = 42;
    pass.request.task.addons["keep"] = 1;
    pass.origin = InviteOrigin{-1001, 41, 7, ChatKind::Group, std::nullopt, 3};
    bot::set_selection_cache("-1001:7", bot::SelectionCache{});

    bot::InviteInput input{std::vector<std::string>{"https://a.b/sub"}, "香港", "", "https://a.b/sub 香港"};
    const auto request = bot::build_invite_request(pass, "KEY", input, config);
    EXPECT_EQ(request.task.url, "https://a.b/sub");
    EXPECT_EQ(request.runtime.includeFilter, "香港");
    EXPECT_TRUE(request.runtime.excludeFilter.empty());
    EXPECT_EQ(request.task.addons["start_params"], koipy::Value::array({"KEY_test_default"}));
    EXPECT_EQ(request.task.addons["is_invite"], true);
    EXPECT_EQ(request.task.addons["topic_id"], 3);
    EXPECT_EQ(request.task.addons["keep"], 1);
    EXPECT_EQ(request.task.creator, 42);
    EXPECT_EQ(request.task.messageID, 41);
    EXPECT_EQ(request.task.chatID, -1001);
    EXPECT_FALSE(request.task.taskID.empty());
    EXPECT_EQ(request.runtime.sort, "订阅原序");
    EXPECT_FALSE(bot::selection_cache("-1001:7").has_value());
}

TEST(InviteRequest, UploadedFileIsStoredAsAnInviteSource) {
    koipy::config::KoiConfig config;
    bot::InvitePass pass;
    pass.params = "K_test_default";
    pass.origin = InviteOrigin{-1002, 5, 5, ChatKind::Group, std::nullopt, std::nullopt};
    bot::InviteInput input{bot::InviteDocumentInput{"proxies: []\n"}, "", "", "mine.yaml"};
    const auto request = bot::build_invite_request(pass, "K", input, config);
    EXPECT_EQ(request.task.url, "invite://K/mine.yaml");
    EXPECT_EQ(request.task.site, "mine.yaml");
    EXPECT_EQ(bot::cached_document_subscription("invite://K/mine.yaml"), "proxies: []\n");
    EXPECT_FALSE(request.task.addons.contains("topic_id"));
}
