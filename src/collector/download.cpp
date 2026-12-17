#include "koipy/collector/download.hpp"

#include <curl/curl.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>

namespace koipy::collector {

namespace {

std::string local_timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H-%M-%S", &tm);
    return buf;
}

struct FileCloser {
    void operator()(std::FILE* f) const {
        if (f) std::fclose(f);
    }
};

struct Sink {
    CURL* curl = nullptr;
    std::string path;
    std::unique_ptr<std::FILE, FileCloser> file;
    std::string error;  // set when the file cannot be opened or written

    bool open() {
        if (file) return true;
        file.reset(std::fopen(path.c_str(), "wb"));
        if (!file) error = std::strerror(errno);
        return static_cast<bool>(file);
    }
};

bool success(long status) { return status >= 200 && status < 300; }

std::size_t on_body(char* data, std::size_t size, std::size_t count, void* user) {
    auto& sink = *static_cast<Sink*>(user);
    const std::size_t n = size * count;
    long status = 0;
    curl_easy_getinfo(sink.curl, CURLINFO_RESPONSE_CODE, &status);
    // Like upstream, the file is only created for a successful response.
    if (!success(status)) return n;
    if (!sink.open()) return 0;
    if (std::fwrite(data, 1, n, sink.file.get()) != n) {
        sink.error = std::strerror(errno);
        return 0;
    }
    return n;
}

}  // namespace

Download::Download(std::optional<std::string> url_, std::optional<std::string> savepath_,
                   std::optional<std::string> savename_)
    : url(std::move(url_)),
      savepath(std::move(savepath_)),
      savename(savename_ ? std::move(*savename_) : "download-" + local_timestamp()) {}

std::string Download::download_common(std::optional<std::string> url_arg,
                                      std::optional<std::string> savepath_arg) const {
    const std::string target = url_arg ? *url_arg : url.value_or("");
    std::string dir = savepath_arg ? *savepath_arg : savepath.value_or(".");
    if (dir.empty() || dir.back() != '/') dir.push_back('/');
    std::string_view name = savename;
    while (!name.empty() && name.front() == '/') name.remove_prefix(1);
    const std::string write_path = dir + std::string(name);

    if (target.empty()) throw InvalidUrlError("invalid url: " + target);

    static std::once_flag init;
    std::call_once(init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) throw CollectorError("Download failed: curl_easy_init failed");
    const std::string ua = default_ua();
    Sink sink;
    sink.curl = curl.get();
    sink.path = write_path;
    char errbuf[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(curl.get(), CURLOPT_URL, target.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, ua.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, 20L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &on_body);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl.get(), CURLOPT_ERRORBUFFER, errbuf);

    const CURLcode code = curl_easy_perform(curl.get());
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (code == CURLE_OPERATION_TIMEDOUT && status != 0) throw CollectorError("Download timeout: " + target);
    if (code == CURLE_WRITE_ERROR && !sink.error.empty()) throw CollectorError("Download failed: " + sink.error);
    if (code != CURLE_OK) {
        throw CollectorError(std::string("Download failed: ") + (errbuf[0] ? errbuf : curl_easy_strerror(code)));
    }
    if (!success(status)) {
        if (status == 404) throw CollectorError("Resources not found: " + std::to_string(status) + "==>\t" + target);
        throw CollectorError("Error Status:" + std::to_string(status));
    }
    // An empty body still creates the file.
    if (!sink.open()) throw CollectorError("Download failed: " + sink.error);
    sink.file.reset();
    return write_path;
}

}  // namespace koipy::collector
