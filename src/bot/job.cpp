#include "koipy/bot/job.hpp"

#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>

#include "koipy/bot/cache.hpp"
#include "koipy/bot/publishing.hpp"
#include "koipy/collector/sub.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"
#include "koipy/subconvert/producers.hpp"

namespace koipy::bot {

namespace {

// std::fs::read_to_string, with io::Error's display text.
std::string read_text_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        const int err = errno;
        throw JobError("读取 " + path + " 失败: " + std::strerror(err) + " (os error " + std::to_string(err) + ")");
    }
    std::ostringstream buf;
    buf << in.rdbuf();
    std::string text = buf.str();
    if (!is_valid_utf8(text)) throw JobError("读取 " + path + " 失败: stream did not contain valid UTF-8");
    return text;
}

}  // namespace

std::optional<std::string> pre_render_fallback_text(const localization::LanguagePack& lang,
                                                    const TaskRequest& request, const TaskResult& result) {
    if (auto error = result_error_text(lang, result)) return error;
    if (!has_required_result_columns(request, lang, result)) return invalid_result_text(lang);
    return std::nullopt;
}

cleaner::ClashCleaner load_cleaner(const config::KoiConfig& config, const std::string& url) {
    if (trim(url).empty()) throw JobError("缺少订阅地址");
    std::string raw;
    if (url.starts_with("http://") || url.starts_with("https://")) {
        if (auto cached = cached_sub_raw(url, config.bot.cacheTime, now_secs())) {
            log::info("订阅命中缓存（bot.cacheTime） url=" + url);
            raw = std::move(*cached);
        } else {
            collector::SubCollector collector(url, &config);
            collector::SubConfigResult fetched;
            try {
                fetched = collector.get_sub_config();
            } catch (const std::exception& e) {
                throw JobError(e.what());
            }
            if (fetched.kind != collector::SubConfigResult::Kind::Data) throw JobError("订阅获取失败");
            raw = utf8_lossy(fetched.data);
            if (config.bot.cacheTime > 0) store_sub_raw(url, raw, now_secs());
        }
    } else {
        raw = read_text_file(url);
    }
    return cleaner_from_raw(raw);
}

cleaner::ClashCleaner load_task_cleaner(const config::KoiConfig& config, const localization::LanguagePack& lang,
                                        const TaskRequest& request) {
    const auto& url = request.task.url;
    if (!url.starts_with("tg://") && !url.starts_with("invite://")) return load_cleaner(config, url);
    if (auto raw = cached_document_subscription(url)) return cleaner_from_raw(*raw);
    log::warn("内存订阅正文缓存未命中 url=" + url);
    throw JobError(lang.get_or("subget_err", "❌获取订阅失败，出错域名:"));
}

cleaner::ClashCleaner cleaner_from_raw(std::string_view raw) {
    cleaner::ClashCleaner cleaner(std::nullopt, false);
    cleaner.load(raw);
    cleaner.check();
    const auto proxies = cleaner.get_proxies();
    if (proxies.is_array() && !proxies.empty()) return cleaner;

    // Converter output puts #! comments before structured documents; the
    // line path does not, so carry pass-info over.
    const auto pass_info = cleaner.pass_info;
    try {
        const auto text = subconvert::convert(raw, "clashmeta", false);
        if (!trim(text).empty()) {
            cleaner::ClashCleaner converted(std::nullopt, false);
            converted.load(text);
            converted.check();
            converted.pass_info = pass_info;
            return converted;
        }
    } catch (const std::exception&) {
    }
    return cleaner;
}

Value load_proxies(const config::KoiConfig& config, const std::string& url) {
    auto proxies = load_cleaner(config, url).get_proxies();
    return proxies.is_array() ? proxies : Value::array();
}

}  // namespace koipy::bot
