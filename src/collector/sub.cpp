#include "koipy/collector/sub.hpp"

#include <curl/curl.h>

#include <cstdio>
#include <map>
#include <memory>
#include <mutex>

#include "koipy/cleaner/cleaner.hpp"
#include "koipy/log.hpp"
#include "koipy/regex.hpp"
#include "koipy/safe/safe.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/producers.hpp"
#include "koipy/subconvert/util.hpp"

namespace koipy::collector {

namespace {

CollectorError http_error(const std::string& message) { return CollectorError("HTTP request failed: " + message); }

struct Response {
    enum class Outcome { Ok, Timeout, Connect, TooLarge, Error } outcome = Outcome::Error;
    std::string error;
    long status = 0;
    std::string body;
    std::map<std::string, std::string> headers;  // lowercased names
};

struct Transfer {
    Response* response;
    std::FILE* file = nullptr;
    std::size_t written = 0;
    bool too_large = false;
    bool write_failed = false;
};

std::size_t on_body(char* data, std::size_t size, std::size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const std::size_t n = size * count;
    if (t->file != nullptr) {
        if (std::fwrite(data, 1, n, t->file) != n) {
            t->write_failed = true;
            return 0;
        }
        return n;
    }
    if (t->response->body.size() + n > SUB_SIZE_LIMIT) {
        t->too_large = true;
        return 0;
    }
    t->response->body.append(data, n);
    return n;
}

std::size_t on_header(char* data, std::size_t size, std::size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const std::size_t n = size * count;
    std::string_view line(data, n);
    if (line.starts_with("HTTP/")) t->response->headers.clear();  // a redirect starts a new header block
    const auto colon = line.find(':');
    if (colon != std::string_view::npos)
        t->response->headers[ascii_lower(trim(line.substr(0, colon)))] = std::string(trim(line.substr(colon + 1)));
    return n;
}

// GET with the collector's headers; `timeout_secs` covers the whole request,
// as reqwest's client timeout does.
Response http_get(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers,
                  long timeout_secs, const std::optional<std::string>& proxy, const char* save_path) {
    static std::once_flag init;
    std::call_once(init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    Response response;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) {
        response.error = "client build failed: curl_easy_init failed";
        return response;
    }
    curl_slist* list = nullptr;
    for (const auto& [name, value] : headers) list = curl_slist_append(list, (name + ": " + value).c_str());
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> header_list(list, &curl_slist_free_all);

    struct FileCloser {
        void operator()(std::FILE* f) const { std::fclose(f); }
    };
    std::unique_ptr<std::FILE, FileCloser> file;
    if (save_path != nullptr) {
        file.reset(std::fopen(save_path, "wb"));
        if (!file) {
            response.error = std::string("open \"") + save_path + "\": cannot create file";
            return response;
        }
    }
    Transfer transfer{&response, file.get()};
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, header_list.get());
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, timeout_secs);
    curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    if (save_path == nullptr)
        curl_easy_setopt(curl.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(SUB_SIZE_LIMIT));
    if (proxy) curl_easy_setopt(curl.get(), CURLOPT_PROXY, proxy->c_str());
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &on_body);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, &on_header);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &transfer);

    const CURLcode code = curl_easy_perform(curl.get());
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &response.status);
    if (transfer.too_large || code == CURLE_FILESIZE_EXCEEDED) {
        response.outcome = Response::Outcome::TooLarge;
    } else if (code == CURLE_OPERATION_TIMEDOUT) {
        response.outcome = Response::Outcome::Timeout;
    } else if (code == CURLE_COULDNT_CONNECT || code == CURLE_COULDNT_RESOLVE_HOST ||
               code == CURLE_COULDNT_RESOLVE_PROXY) {
        response.outcome = Response::Outcome::Connect;
        response.error = curl_easy_strerror(code);
    } else if (transfer.write_failed) {
        response.error = std::string("write \"") + save_path + "\": write failed";
    } else if (code != CURLE_OK) {
        response.error = curl_easy_strerror(code);
    } else {
        response.outcome = Response::Outcome::Ok;
    }
    return response;
}

// reqwest outcomes: timeout and connect failures are logged and skipped;
// anything else is an error.
bool skip_transport_failure(const Response& r) {
    if (r.outcome == Response::Outcome::Timeout) {
        log::info("获取订阅超时");
        return true;
    }
    if (r.outcome == Response::Outcome::Connect) {
        log::warn(r.error);
        return true;
    }
    if (r.outcome == Response::Outcome::Error) throw http_error(r.error);
    return false;
}

const Regex& title_regex() {
    static const Regex title("(?s)<title>(.*?)</title>", true);
    return title;
}

}  // namespace

SubCollector::SubCollector(std::string_view suburl, const config::KoiConfig* config, bool convert)
    : headers{{"user-agent", std::string(DEFAULT_SUB_UA)}}, raw_url(suburl) {
    if (config != nullptr) {
        network = config->network;
        if (network.userAgent) headers = {{"user-agent", *network.userAgent}};
        if (config->subscription.age.enable) {
            sub_age = config->subscription.age;
            const auto public_key = trim(sub_age->publicKey);
            const auto public_key_header = trim(sub_age->publicKeyHeader);
            if (!public_key.empty() && !public_key_header.empty())
                headers.emplace_back(std::string(public_key_header), std::string(public_key));
        }
        // A task with nocvt or disableSubCvt fetches the subscription unconverted.
        if (convert && config->subconverter.enable) subcvt_conf = config->subconverter;
    }
    if (raw_url.find("target=") != std::string::npos)
        cvt_url = raw_url;
    else if (subcvt_conf)
        cvt_url = cleaner::sub_convert(raw_url, *subcvt_conf);
}

std::string SubCollector::local_subconvet_target() const {
    if (subcvt_conf && subcvt_conf->defaults.is_object()) {
        const auto it = subcvt_conf->defaults.find("target");
        if (it != subcvt_conf->defaults.end() && !it->is_null()) return subconvert::py_str(*it);
    }
    return "ClashMeta";
}

std::optional<std::string> SubCollector::decrypt(std::string data) const {
    if (!sub_age || !sub_age->enable) return data;
    try {
        return safe::decrypt_age_if_needed(data, sub_age->effective_secret_key());
    } catch (const std::exception& e) {
        log::warn(std::string("age 订阅解密失败: ") + e.what());
        return std::nullopt;
    }
}

SubConfigResult SubCollector::after_download(std::string data) const {
    auto plain = decrypt(std::move(data));
    if (!plain) return SubConfigResult::failed();
    if (!subcvt_conf) return SubConfigResult::of(std::move(*plain));
    if (subcvt_conf->islocal() && subcvt_conf->enable) {
        log::info("正在使用原生编写的订阅转换器（实验性）");
        if (!is_valid_utf8(*plain)) throw http_error("invalid utf-8 sequence");
        std::string converted;
        try {
            converted = subconvert::convert(*plain, local_subconvet_target(), false);
        } catch (const std::exception& e) {
            throw http_error(e.what());
        }
        if (converted.empty()) return SubConfigResult::failed();
        return SubConfigResult::of(std::move(converted));
    }
    return SubConfigResult::of(std::move(*plain));
}

SubConfigResult SubCollector::get_sub_config(const char* save_path, const char* proxy) {
    std::optional<std::string> effective_proxy =
        proxy != nullptr ? std::optional<std::string>(proxy) : network.httpProxy;
    for (;;) {
        const std::string suburl = (subcvt_conf && subcvt_conf->enable) ? cvt_url : raw_url;
        if (subcvt_conf) {
            const auto scheme = subconvert::urlsplit(suburl).scheme;
            if (subcvt_conf->islocal() && subcvt_conf->enable && scheme != "http" && scheme != "https") {
                try {
                    return SubConfigResult::of(subconvert::convert(suburl, "ClashMeta", false));
                } catch (const std::exception& e) {
                    throw http_error(e.what());
                }
            }
        }
        auto response = http_get(suburl, headers, 20, effective_proxy, save_path);
        if (response.outcome == Response::Outcome::TooLarge) {
            log::warn("订阅文件大小超过了" + std::to_string(SUB_SIZE_LIMIT / 1024 / 1024) + "MB的阈值，已取消获取。");
            return SubConfigResult::failed();
        }
        if (skip_transport_failure(response)) return SubConfigResult::failed();
        if (response.status >= 200 && response.status < 400) {
            log::info("获取订阅成功");
            if (save_path != nullptr) return SubConfigResult::saved();
            return after_download(std::move(response.body));
        }
        if (raw_url == cvt_url) return SubConfigResult::failed();
        // Retry with the original URL, keeping the proxy and save path.
        cvt_url = raw_url;
    }
}

std::optional<types::SubInfo> SubCollector::get_sub_traffic(const char* proxy) const {
    std::optional<std::string> effective_proxy =
        proxy != nullptr ? std::optional<std::string>(proxy) : network.httpProxy;
    auto response = http_get(raw_url, headers, 20, effective_proxy, nullptr);
    if (response.outcome == Response::Outcome::TooLarge) response.outcome = Response::Outcome::Ok;
    if (skip_transport_failure(response)) return std::nullopt;
    auto header = [&](const char* name) -> std::optional<std::string> {
        auto it = response.headers.find(name);
        return it == response.headers.end() ? std::nullopt : std::optional<std::string>(it->second);
    };
    auto info = parse_userinfo_header(header("subscription-userinfo").value_or(""));
    auto site = header("profile-web-page-url");
    info.site = (site && !site->empty()) ? site : std::nullopt;
    const auto interval = header("profile-update-interval");
    info.update_interval = parse_update_interval(interval ? std::optional<std::string_view>(*interval) : std::nullopt);
    return info;
}

std::string SubCollector::get_site_title(const char* proxy) const {
    std::optional<std::string> effective_proxy =
        proxy != nullptr ? std::optional<std::string>(proxy) : network.httpProxy;
    auto fetch_title = [&](const std::string& url) -> std::string {
        auto response = http_get(url, headers, 5, effective_proxy, nullptr);
        if (response.outcome != Response::Outcome::Ok) return {};
        auto m = title_regex().find(response.body);
        if (!m || m->groups.size() < 2 || !m->groups[1]) return {};
        std::string title(trim(*m->groups[1]));
        if (ascii_lower(title).find("just a moment") != std::string::npos) return "Cloudflare WAF";
        return title;
    };
    const auto parsed = subconvert::urlsplit(raw_url);
    const auto domain = cleaner::netloc_of(raw_url);
    const auto domain2 = second_level_domain(domain);
    std::string domain_title;
    if (!domain.empty()) {
        const auto url = parsed.scheme + "://" + domain;
        log::info("获取域名的站点标题: " + url);
        domain_title = fetch_title(url);
    }
    if (domain_title.empty() && !domain2.empty()) {
        const auto url = parsed.scheme + "://" + domain2;
        log::info("尝试获取二级域名站点标题: " + url);
        domain_title = fetch_title(url);
    }
    return domain_title;
}

types::SubInfo parse_userinfo_header(std::string_view header) {
    Value info = Value::object();
    info["upload"] = 0.0;
    info["download"] = 0.0;
    info["total"] = 0.0;
    info["expire"] = 0.0;
    for (auto part : split(header, ";")) {
        auto pieces = split(trim(part), "=");
        if (pieces.size() < 2) continue;
        const std::string& value = pieces[1];
        double parsed = 0.0;
        if (!value.empty()) {
            auto v = rust_parse_f64(trim(value));
            if (!v) throw CollectorError("invalid subscription header: invalid float in userinfo: \"" + value + "\"");
            parsed = *v;
        }
        info[pieces[0]] = parsed;
    }
    return types::SubInfo::from_obj(info);
}

}  // namespace koipy::collector
