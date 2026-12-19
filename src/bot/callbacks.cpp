#include "koipy/bot/callbacks.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <mutex>

#include "koipy/cleaner/cleaner.hpp"
#include "koipy/log.hpp"
#include "koipy/serde.hpp"

namespace koipy::bot {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::string_view trim_char(std::string_view s, char c) {
    while (!s.empty() && s.front() == c) s.remove_prefix(1);
    while (!s.empty() && s.back() == c) s.remove_suffix(1);
    return s;
}

Value kebab_keys(const Value& value) {
    if (value.is_object()) {
        Value out = Value::object();
        for (const auto& [k, v] : value.items()) {
            std::string key = k;
            std::replace(key.begin(), key.end(), '_', '-');
            out[key] = kebab_keys(v);
        }
        return out;
    }
    if (value.is_array()) {
        Value out = Value::array();
        for (const auto& item : value) out.push_back(kebab_keys(item));
        return out;
    }
    return value;
}

template <class T>
Value opt(const std::optional<T>& v) {
    return v ? Value(*v) : Value(nullptr);
}

std::string guess_name(std::optional<std::string_view> content_disposition, std::string_view url) {
    if (content_disposition) {
        const auto at = content_disposition->find("filename=");
        if (at != std::string_view::npos) {
            auto rest = content_disposition->substr(at + 9);
            rest = rest.substr(0, rest.find("filename="));  // Rust split(..).nth(1)
            const auto name = trim(trim_char(trim_char(trim(rest), '"'), '\''));
            if (!name.empty()) return std::string(name);
        }
    }
    const auto slash = url.rfind('/');
    const auto last = slash == std::string_view::npos ? url : url.substr(slash + 1);
    return last.empty() ? "callback_file" : std::string(last);
}

std::vector<std::uint8_t> bytes_of(std::string_view body) { return {body.begin(), body.end()}; }

struct HttpReply {
    std::string body;
    std::string content_type;
    std::optional<std::string> disposition;
};

std::size_t on_body(char* data, std::size_t size, std::size_t count, void* user) {
    static_cast<HttpReply*>(user)->body.append(data, size * count);
    return size * count;
}

std::size_t on_header(char* data, std::size_t size, std::size_t count, void* user) {
    auto* reply = static_cast<HttpReply*>(user);
    const std::string_view line(data, size * count);
    const auto colon = line.find(':');
    if (line.rfind("HTTP/", 0) == 0) {
        // A new response (after a redirect): forget the previous headers.
        reply->content_type.clear();
        reply->disposition.reset();
    } else if (colon != std::string_view::npos) {
        std::string name(trim(line.substr(0, colon)));
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
        const std::string value(trim(line.substr(colon + 1)));
        if (name == "content-type") reply->content_type = value;
        if (name == "content-disposition") reply->disposition = value;
    }
    return size * count;
}

}  // namespace

HookUrls HookUrls::from_config(const config::KoiConfig& config) {
    return {std::string(trim(config.callbacks.onMessage)), std::string(trim(config.callbacks.onPreSend)),
            std::string(trim(config.callbacks.onResult))};
}

std::optional<std::string> parse_hook_url(std::string_view raw) {
    const auto url = trim(raw);
    if (url.starts_with("http://") || url.starts_with("https://")) return std::string(url);
    return std::nullopt;
}

Value message_json(const MessageContext& ctx) {
    Value out = Value::object();
    out["id"] = ctx.message_id;
    out["chat_id"] = ctx.chat_id;
    out["from_id"] = opt(ctx.sender_id);
    out["text"] = ctx.text;
    out["reply_to_message_id"] = opt(ctx.reply_to_message_id);
    return out;
}

Value config_json(const config::KoiConfig& config) {
    try {
        return kebab_keys(serde::ser(config));
    } catch (const std::exception&) {
        return Value(nullptr);
    }
}

Value request_json(const TaskRequest& request) {
    Value items = Value::array();
    for (const auto& item : request.items) items.push_back(item.name);
    Value slaves = Value::array();
    for (const auto& s : request.slaves) {
        Value slave = Value::object();
        slave["id"] = opt(s.id);
        slave["comment"] = s.comment;
        slave["type"] = opt(s.type);
        slave["hidden"] = s.hidden;
        slaves.push_back(std::move(slave));
    }
    const auto& t = request.task;
    Value task = Value::object();
    task["taskID"] = t.taskID;
    task["url"] = t.url;
    task["site"] = t.site;
    task["name"] = t.name;
    task["creator"] = opt(t.creator);
    task["messageID"] = opt(t.messageID);
    task["chatID"] = opt(t.chatID);
    task["botMsgID"] = opt(t.botMsgID);
    task["botMsgChatID"] = opt(t.botMsgChatID);
    task["createTime"] = t.createTime;
    task["addons"] = t.addons;
    const auto& r = request.runtime;
    Value runtime = Value::object();
    runtime["output"] = opt(r.output);
    runtime["sort"] = opt(r.sort);
    runtime["speedNodes"] = opt(r.speedNodes);
    runtime["speedThreads"] = opt(r.speedThreads);
    runtime["pingURL"] = opt(r.pingURL);
    runtime["includeFilter"] = r.includeFilter;
    runtime["excludeFilter"] = r.excludeFilter;
    runtime["realtime"] = r.realtime;
    Value out = Value::object();
    out["task"] = std::move(task);
    out["command"] = opt(request.command);
    out["items"] = std::move(items);
    out["slaves"] = std::move(slaves);
    out["runtime"] = std::move(runtime);
    out["nodes"] = request.proxies.size();
    return out;
}

Value build_payload(const MessageContext& ctx, const config::KoiConfig& config, const TaskRequest* request,
                    const Value* result, const std::map<std::string, Value>* addons) {
    Value payload = Value::object();
    payload["message"] = message_json(ctx);
    payload["config"] = config_json(config);
    if (request) payload["slaveRequest"] = request_json(*request);
    if (result) payload["result"] = *result;
    if (addons) {
        Value map = Value::object();
        for (const auto& [k, v] : *addons) map[k] = v;
        payload["addons"] = std::move(map);
    }
    return payload;
}

HookOutcome interpret_response(long status, std::string_view content_type,
                               std::optional<std::string_view> content_disposition, std::string_view body,
                               std::string_view url, const localization::LanguagePack& lang) {
    const auto ct = trim(content_type.substr(0, content_type.find(';')));
    if (status == 204) return HookOutcome::pass();
    if (status >= 400) {
        return HookOutcome::blocked(hook_reply::Text{lang.get_or("error", "❌错误") + "\n\n" +
                                                     lang.get_or("http_status", "HTTP状态码：") +
                                                     std::to_string(status) + "\n" +
                                                     lang.get_or("http_text", "HTTP返回内容：") + std::string(trim(body))});
    }
    if (ct == "application/json") {
        const Value parsed = Value::parse(body, nullptr, false);
        if (parsed.is_object() && !parsed.empty()) return {true, std::monostate{}, parsed};
        return HookOutcome::pass();  // empty object, empty body or not JSON
    }
    if (ct == "text/plain") {
        const auto text = trim(body);
        if (text.empty()) return HookOutcome::pass();
        return {true, hook_reply::Text{std::string(text)}, std::nullopt};
    }
    if (body.empty()) return HookOutcome::pass();
    if (ct.starts_with("image/"))
        return {true, hook_reply::Image{bytes_of(body), guess_name(content_disposition, url)}, std::nullopt};
    return {true, hook_reply::Document{bytes_of(body), guess_name(content_disposition, url)}, std::nullopt};
}

HookOutcome post_callback(const config::KoiConfig& config, const std::string& raw_url, const Value& payload,
                          const localization::LanguagePack& lang) {
    const auto error_text = lang.get_or("error", "❌错误");
    const auto error_9 = lang.get_or("error_9", "请求失败，请检查网络或回调地址是否正确");
    const auto url = parse_hook_url(raw_url);
    if (!url) return HookOutcome::blocked(hook_reply::Text{error_text + " " + error_9});

    static std::once_flag init;
    std::call_once(init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) return HookOutcome::blocked(hook_reply::Text{error_text + error_9 + "\n\n`curl_easy_init failed`"});

    const std::string body = payload.dump();
    HttpReply reply;
    curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> header_guard(headers, &curl_slist_free_all);
    curl_easy_setopt(curl.get(), CURLOPT_URL, url->c_str());
    curl_easy_setopt(curl.get(), CURLOPT_POST, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &on_body);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &reply);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, &on_header);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &reply);
    std::string user_agent;
    if (config.network.userAgent) user_agent = std::string(trim(*config.network.userAgent));
    if (!user_agent.empty()) curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, user_agent.c_str());
    std::string proxy;
    if (config.network.httpProxy) proxy = std::string(trim(*config.network.httpProxy));
    if (!proxy.empty()) curl_easy_setopt(curl.get(), CURLOPT_PROXY, proxy.c_str());

    const CURLcode code = curl_easy_perform(curl.get());
    if (code != CURLE_OK) {
        const auto safe = cleaner::hide_sensitive_address(std::string(curl_easy_strerror(code)) + " (" + *url + ")");
        return HookOutcome::blocked(hook_reply::Text{error_text + error_9 + "\n\n`" + safe + "`"});
    }
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    char* effective = nullptr;
    curl_easy_getinfo(curl.get(), CURLINFO_EFFECTIVE_URL, &effective);
    const std::string final_url = effective ? effective : *url;
    return interpret_response(status, reply.content_type,
                              reply.disposition ? std::optional<std::string_view>(*reply.disposition) : std::nullopt,
                              reply.body, final_url, lang);
}

void merge_result_patch(TaskResult& result, const Value& patch) {
    if (!patch.is_object()) return;
    if (!result.data.is_object()) result.data = Value::object();
    for (const auto& [k, v] : patch.items()) result.data[k] = v;
}

void apply_request_patch(TaskRequest& request, const Value& patch) {
    if (!patch.is_object()) return;
    const auto it = patch.find("runtime");
    if (it == patch.end() || !it->is_object()) return;
    const Value& runtime = *it;
    auto str = [&](const char* name) -> std::optional<std::string> {
        const auto f = runtime.find(name);
        if (f != runtime.end() && f->is_string()) return f->get<std::string>();
        return std::nullopt;
    };
    auto i64 = [&](const char* name) -> std::optional<std::int64_t> {
        const auto f = runtime.find(name);
        // serde_json as_i64: integers that fit, not floats.
        if (f != runtime.end() && f->is_number_integer()) {
            if (f->is_number_unsigned() && f->get<std::uint64_t>() > static_cast<std::uint64_t>(INT64_MAX))
                return std::nullopt;
            return f->get<std::int64_t>();
        }
        return std::nullopt;
    };
    if (auto v = str("output")) request.runtime.output = *v;
    if (auto v = str("sort")) request.runtime.sort = *v;
    if (auto v = i64("speedNodes")) request.runtime.speedNodes = *v;
    if (auto v = i64("speedThreads")) request.runtime.speedThreads = *v;
    if (auto v = str("includeFilter")) request.runtime.includeFilter = *v;
    if (auto v = str("excludeFilter")) request.runtime.excludeFilter = *v;
}

std::optional<HookRunner> HookRunner::create(std::shared_ptr<const config::KoiConfig> config,
                                             std::shared_ptr<const localization::LanguagePack> lang, Poster poster) {
    auto urls = HookUrls::from_config(*config);
    if (!urls.any()) return std::nullopt;
    if (!poster) {
        poster = [config, lang](const std::string& url, const Value& payload) {
            return post_callback(*config, url, payload, *lang);
        };
    }
    return HookRunner(std::move(urls), std::move(config), std::move(lang), std::move(poster));
}

bool HookRunner::on_message(const TaskJobEnv& env, const MessageContext& ctx, const TaskRequest& request,
                            std::int64_t chat_id, std::int32_t bot_msg_id) const {
    if (urls_.on_message.empty()) return true;
    const auto payload = build_payload(ctx, *config_, &request, nullptr, nullptr);
    return finish(env, chat_id, bot_msg_id, poster_(urls_.on_message, payload));
}

bool HookRunner::on_pre_send(const TaskJobEnv& env, const MessageContext& ctx, TaskRequest& request,
                             std::int64_t chat_id, std::int32_t bot_msg_id) const {
    if (urls_.on_pre_send.empty()) return true;
    std::map<std::string, Value> addons{{"task", request.task.addons}};
    request.task.addons = Value::object();
    const auto payload = build_payload(ctx, *config_, &request, nullptr, &addons);
    auto out = poster_(urls_.on_pre_send, payload);
    if (out.patch) apply_request_patch(request, *out.patch);
    return finish(env, chat_id, bot_msg_id, std::move(out));
}

bool HookRunner::on_result(const TaskJobEnv& env, const MessageContext& ctx, const TaskRequest& request,
                           TaskResult& result, std::int64_t chat_id, std::int32_t bot_msg_id) const {
    if (urls_.on_result.empty()) return true;
    std::map<std::string, Value> addons{{"task", request.task.addons}};
    const auto payload = build_payload(ctx, *config_, &request, &result.data, &addons);
    auto out = poster_(urls_.on_result, payload);
    if (out.patch) merge_result_patch(result, *out.patch);
    return finish(env, chat_id, bot_msg_id, std::move(out));
}

bool HookRunner::finish(const TaskJobEnv& env, std::int64_t chat_id, std::int32_t bot_msg_id, HookOutcome out) const {
    if (auto* text = std::get_if<hook_reply::Text>(&out.reply)) {
        env.post([chat_id, bot_msg_id, body = std::move(text->text)](TaskJobOps& ops) {
            try {
                ops.send_reply_text(chat_id, body, bot_msg_id);
            } catch (const std::exception& e) {
                log::warn(std::string("回调回复发送失败 error=") + e.what());
            }
        });
    } else if (auto* image = std::get_if<hook_reply::Image>(&out.reply)) {
        env.hub->image_queue->put_image(chat_id, std::move(image->data), "callback result", bot_msg_id,
                                        std::move(image->name), false, false, ImageSendPriority::High, std::nullopt,
                                        static_cast<std::int64_t>(now_secs()));
    } else if (auto* doc = std::get_if<hook_reply::Document>(&out.reply)) {
        env.post([chat_id, data = std::move(doc->data), name = std::move(doc->name)](TaskJobOps& ops) {
            try {
                ops.send_document_bytes(chat_id, data, name, "callback result");
            } catch (const std::exception& e) {
                log::warn(std::string("回调文件发送失败 error=") + e.what());
            }
        });
    }
    return out.ok;
}

}  // namespace koipy::bot
