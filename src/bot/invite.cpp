// Port of bot/src/cache_invite.rs and the Telegram-free parts of
// bot/src/telegram/invite.rs.

#include "koipy/bot/invite.hpp"

#include <chrono>
#include <mutex>

#include "koipy/cleaner/cleaner.hpp"
#include "koipy/collector/blacklist.hpp"
#include "koipy/serde.hpp"
#include "koipy/strutil.hpp"
#include "koipy/types/cache.hpp"

namespace koipy::bot {

namespace {

constexpr std::int64_t kChannelOffset = 1'000'000'000'000;
const std::vector<std::string> RUNTIME_URL_FIELDS = {"pingURL", "speedFiles"};

double wall_secs() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

// The invitation sessions by invitee user id (ProcessCaches::invite_session upstream).
struct SessionCache {
    std::mutex mu;
    types::TimedBoundedCache<std::string, InviteSessionPtr> value{TASK_CACHE_MAX_SIZE, TASK_CACHE_TTL_SECONDS};
};

SessionCache& sessions() {
    static SessionCache cache;
    return cache;
}

std::string py_list(const std::vector<std::string>& values) {
    std::string out = "[";
    for (std::size_t i = 0; i < values.size(); ++i) out += (i ? ", '" : "'") + values[i] + "'";
    return out + "]";
}

std::optional<config::RuntimeCfg> runtime_of(const Value& value) {
    try {
        config::RuntimeCfg runtime;
        serde::de(value, runtime);
        return runtime;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::optional<std::string> non_blank(const std::optional<std::string>& value) {
    if (!value) return std::nullopt;
    const auto t = trim(*value);
    if (t.empty()) return std::nullopt;
    return std::string(t);
}

}  // namespace

ChatKind chat_kind_from_id(std::int64_t chat_id) {
    if (chat_id > 0) return ChatKind::Private;
    if (chat_id > -kChannelOffset) return ChatKind::Group;
    return ChatKind::Channel;
}

// --- InviteOrigin ---

InviteOrigin InviteOrigin::from_handle(MessageHandle handle) {
    return InviteOrigin{handle.chat_id, handle.message_id, handle.message_id, chat_kind_from_id(handle.chat_id),
                        std::nullopt, std::nullopt};
}

std::optional<std::int64_t> InviteOrigin::internal_channel_id() const {
    if (chat_kind != ChatKind::Channel || chat_id < -2 * kChannelOffset || chat_id > -kChannelOffset)
        return std::nullopt;
    return -kChannelOffset - chat_id;
}

std::optional<std::string> InviteOrigin::message_link() const {
    if (chat_kind == ChatKind::Private) return std::nullopt;
    const std::string topic = topic_id ? "/" + std::to_string(*topic_id) : std::string();
    const std::string suffix = topic + "/" + std::to_string(message_id);
    if (auto username = non_blank(chat_username)) return "https://t.me/" + *username + suffix;
    if (auto id = internal_channel_id()) return "https://t.me/c/" + std::to_string(*id) + suffix;
    return std::nullopt;
}

std::optional<std::string> InviteOrigin::back_url() const {
    if (chat_kind == ChatKind::Private) return std::nullopt;
    // In a topic the link goes to the message, not to the group's main view.
    if (topic_id) return message_link();
    if (auto username = non_blank(chat_username)) return "https://t.me/" + *username;
    return message_link();
}

// --- InviteSession and the caches ---

InviteSession::InviteSession(std::string user, std::string key)
    : user_id(std::move(user)), invite_key(std::move(key)), created_at(wall_secs()) {}

void InviteSession::cleanup() {
    source_msg.reset();
    origin.reset();
    bot_msg.reset();
    success_msg.reset();
    pass.reset();
    state = "closed";
}

std::tuple<std::size_t, std::size_t, std::size_t> cleanup_invite_caches() {
    auto& caches = process_caches();
    std::size_t invite = 0, bot_message = 0, session = 0;
    {
        std::lock_guard lock(caches.invite.mu);
        invite = caches.invite.value.cleanup();
    }
    {
        std::lock_guard lock(caches.bot_message.mu);
        bot_message = caches.bot_message.value.cleanup();
    }
    {
        std::lock_guard lock(sessions().mu);
        session = sessions().value.cleanup();
    }
    return {invite, bot_message, session};
}

void put_invite_context(const std::string& cache_key, const std::string& invite_key, MessageHandle source_msg,
                        MessageHandle bot_msg) {
    auto& caches = process_caches();
    {
        std::lock_guard lock(caches.invite.mu);
        caches.invite.value.insert(cache_key, source_msg);
    }
    std::lock_guard lock(caches.bot_message.mu);
    caches.bot_message.value.insert(invite_key, bot_msg);
}

std::pair<std::optional<MessageHandle>, std::optional<MessageHandle>> pop_invite_context(
    const std::string& cache_key, const std::string& invite_key) {
    auto& caches = process_caches();
    std::optional<MessageHandle> source, bot;
    {
        std::lock_guard lock(caches.invite.mu);
        source = caches.invite.value.pop(cache_key);
    }
    {
        std::lock_guard lock(caches.bot_message.mu);
        bot = caches.bot_message.value.pop(invite_key);
    }
    return {source, bot};
}

InviteSessionPtr put_invite_session(const std::string& user_id, InviteSessionPtr session) {
    std::lock_guard lock(sessions().mu);
    auto& cache = sessions().value;
    if (const auto* old = cache.get(user_id); old && *old && *old != session) (*old)->cleanup();
    cache.insert(user_id, session);
    return session;
}

InviteSessionPtr get_invite_session(const std::string& user_id) {
    std::lock_guard lock(sessions().mu);
    if (const auto* found = sessions().value.get(user_id)) return *found;
    return nullptr;
}

InviteSessionPtr pop_invite_session(const std::string& user_id) {
    InviteSessionPtr session;
    {
        std::lock_guard lock(sessions().mu);
        session = sessions().value.pop(user_id).value_or(nullptr);
    }
    if (session) session->cleanup();
    return session;
}

InviteSessionPtr pop_invite_session_if_current(const std::string& user_id, const InviteSessionPtr& session) {
    if (!session || get_invite_session(user_id) != session) return nullptr;
    return pop_invite_session(user_id);
}

std::vector<std::pair<std::string, InviteSessionPtr>> expired_invite_passes(std::int64_t now) {
    std::vector<std::pair<std::string, InviteSessionPtr>> out;
    std::lock_guard lock(sessions().mu);
    auto& cache = sessions().value;
    for (const auto& key : cache.keys()) {
        const auto* session = cache.get(key);
        if (!session || !*session) continue;
        const auto& s = **session;
        if (s.state == "waiting" && s.pass && s.pass->deadline <= now) out.emplace_back(key, *session);
    }
    return out;
}

bool invite_waiting_for(std::int64_t chat_id) {
    const auto session = get_invite_session(std::to_string(chat_id));
    return session && session->state == "waiting";
}

// --- telegram/invite.rs ---

std::string invite_rule_print(const config::Rule& rule) {
    std::string runtime = "None";
    if (rule.runtime) {
        if (auto parsed = runtime_of(*rule.runtime)) runtime = parsed->to_display(RUNTIME_URL_FIELDS);
        else runtime = std::string(trim(to_yaml_string(*rule.runtime)));
    }
    return "Rule.name: `" + rule.name.value_or("None") + "`\nRule.script: `" + py_list(rule.script) +
           "`\nRule.slaveid: `" + py_list(rule.slaveid) + "`\nRule.runtime: `" + runtime + "`\n";
}

void apply_invite_rule(SelectionCache& entry, TaskRequest& request, const config::Rule& rule,
                       const config::KoiConfig& config) {
    if (!rule.script.empty()) entry.selected = std::set<std::string>(rule.script.begin(), rule.script.end());
    if (rule.runtime && rule.runtime->is_object()) {
        if (auto runtime = runtime_of(*rule.runtime)) request.runtime.from_runtime(*runtime);
    }
    if (!rule.slaveid.empty()) {
        std::vector<std::string> known;
        for (const auto& slave : config.slaveConfig.parsed_slaves()) {
            const auto id = std::visit([](const auto& s) { return s.id; }, slave);
            if (id) known.push_back(*id);
        }
        std::vector<std::string> matched;
        for (const auto& id : rule.slaveid)
            if (std::find(known.begin(), known.end(), id) != known.end()) matched.push_back(id);
        if (!matched.empty()) {
            entry.slave = matched.front();
            entry.slaves = std::move(matched);
        }
    }
}

std::string invite_url_domain(std::string_view url) {
    const auto sep = url.find("://");
    if (sep == std::string_view::npos) return {};
    std::string_view rest = url.substr(sep + 3);
    rest = rest.substr(0, rest.find_first_of("/?#"));
    if (const auto at = rest.rfind('@'); at != std::string_view::npos) rest = rest.substr(at + 1);
    return unicode_lowercase(rest);
}

bool invite_url_blacklisted(std::string_view url) {
    if (collector::sub_url_black_list().contains(url)) return true;
    const std::string domain = invite_url_domain(url);
    if (domain.empty()) return false;
    for (const auto& entry : collector::sub_domain_black_list().entries()) {
        if (domain == invite_url_domain(entry) || domain == entry) return true;
    }
    return false;
}

InviteDelivery deliver_invite_input(const config::KoiConfig& config, std::int64_t chat_id, std::string_view text,
                                    std::optional<InviteDocument> document) {
    InviteDelivery out;
    auto session = get_invite_session(std::to_string(chat_id));
    if (!session || session->state != "waiting") return out;
    out.session = session;
    auto reply = [&](std::string key) {
        out.kind = InviteDeliveryKind::Reply;
        out.reply_key = std::move(key);
        return out;
    };
    if (!session->pass) return reply("invite_11");

    const std::vector<std::string> parts = split_whitespace(text);
    auto part = [&](std::size_t i) { return i < parts.size() ? parts[i] : std::string(); };

    if (document) {
        if (document->bytes.empty()) return reply("subget_err");
        std::string raw = trim(document->name).empty() ? std::string("subscription.yaml") : document->name;
        out.kind = InviteDeliveryKind::Delivered;
        out.input = InviteInput{InviteDocumentInput{std::move(document->bytes)}, part(0), part(1), std::move(raw)};
        return out;
    }

    auto url = cleaner::parse_url(text, &config.subconverter);
    if (!url) return reply("invite_12");
    if (!parts.empty() && invite_url_blacklisted(parts.front())) return reply("invite_15");
    out.kind = InviteDeliveryKind::Delivered;
    out.input = InviteInput{std::vector<std::string>{*url}, part(1), part(2), std::string(text)};
    return out;
}

TaskRequest build_invite_request(const InvitePass& pass, const std::string& invite_key, const InviteInput& input,
                                 const config::KoiConfig& config) {
    TaskRequest request = pass.request;
    SelectionCache entry = pass.entry;
    if (!input.include.empty()) request.runtime.includeFilter = input.include;
    if (!input.exclude.empty()) request.runtime.excludeFilter = input.exclude;
    std::set<std::string> selected = pass.selected;
    selected.insert(entry.selected.begin(), entry.selected.end());
    entry.selected = std::move(selected);
    // Sort, items and backends go on the request as for submit_from_cache.
    apply_selection_cache(entry, request, config);
    if (const auto* doc = std::get_if<InviteDocumentInput>(&input.data)) {
        const std::string url = "invite://" + invite_key + "/" + input.raw;
        store_sub_raw(url, utf8_lossy(doc->bytes), now_secs());
        request.task.url = url;
        request.task.site = input.raw;
    } else {
        const auto& urls = std::get<std::vector<std::string>>(input.data);
        request.task.url = urls.empty() ? std::string() : urls.front();
        request.task.site = cleaner::parse_site(input.raw);
    }
    Value params = Value::array();
    for (const auto& p : split(pass.params, " ")) params.push_back(p);
    request.task.addons["start_params"] = std::move(params);
    request.task.addons["is_invite"] = true;
    if (pass.origin.topic_id) request.task.addons["topic_id"] = static_cast<std::int64_t>(*pass.origin.topic_id);
    // The creator stays the /invite sender, not the invitee.
    if (request.task.taskID.empty()) request.task.taskID = new_task_id();
    request.task.messageID = pass.origin.message_id;
    request.task.chatID = pass.origin.chat_id;
    remove_selection_cache(pass.msg_key);
    return request;
}

}  // namespace koipy::bot
