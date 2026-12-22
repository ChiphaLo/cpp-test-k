// Port of utils/src/export/emoji.rs.
#include "koipy/export/emoji.hpp"

#include <unistd.h>

#include <chrono>

#include <thread>

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_set>

#ifdef KOIPY_WITH_CURL
#include <curl/curl.h>
#endif

#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::embedded {
extern const unsigned char export_emoji_list[];
extern const std::size_t export_emoji_list_len;
}  // namespace koipy::embedded

namespace koipy::exporter {

namespace fs = std::filesystem;

namespace {

struct EmojiTable {
    std::unordered_set<std::string> set;
    std::unordered_set<char32_t> first_chars;
    std::size_t max_len = 0;
};

const EmojiTable& table() {
    static const EmojiTable t = [] {
        EmojiTable t;
        std::string_view all(reinterpret_cast<const char*>(embedded::export_emoji_list), embedded::export_emoji_list_len);
        std::size_t pos = 0;
        while (pos < all.size()) {
            auto nl = all.find('\n', pos);
            if (nl == std::string_view::npos) nl = all.size();
            auto line = all.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            pos = nl + 1;
            if (line.empty()) continue;
            auto cps = utf8_decode(line);
            t.first_chars.insert(cps.front());
            t.max_len = std::max(t.max_len, cps.size());
            t.set.emplace(line);
        }
        return t;
    }();
    return t;
}

// Longest emoji at chars[i..], 0 when none.
std::size_t match_at(const std::u32string& chars, std::size_t i) {
    const auto& t = table();
    if (!t.first_chars.count(chars[i])) return 0;
    std::size_t upper = std::min(t.max_len, chars.size() - i);
    std::string cand;
    for (std::size_t l = upper; l >= 1; --l) {
        cand = utf8_encode(std::u32string_view(chars).substr(i, l));
        if (t.set.count(cand)) return l;
    }
    return 0;
}

constexpr char32_t kVariationSelector = 0xFE0F;

std::string hex_join(const std::vector<char32_t>& cps, bool upper4) {
    std::string out;
    char buf[16];
    for (std::size_t i = 0; i < cps.size(); ++i) {
        if (i) out += '-';
        std::snprintf(buf, sizeof buf, upper4 ? "%04X" : "%x", unsigned(cps[i]));
        out += buf;
    }
    return out;
}

using AssetIndex = std::map<std::vector<char32_t>, std::string>;

AssetIndex build_asset_index(const fs::path& dir) {
    AssetIndex index;
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    if (ec) return index;
    std::vector<std::string> names;
    for (const auto& entry : it) names.push_back(entry.path().filename().string());
    for (const auto& name : names) {
        if (!name.ends_with(".png")) continue;
        std::string stem = name.substr(0, name.size() - 4);
        std::vector<char32_t> cps;
        bool ok = true;
        for (const auto& part : split(stem, "-")) {
            // u32::from_str_radix(part, 16): optional '+', hex digits only.
            std::string_view p = part;
            if (!p.empty() && p[0] == '+') p.remove_prefix(1);
            if (p.empty() || p.size() > 8 ||
                !std::all_of(p.begin(), p.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); })) {
                ok = false;
                break;
            }
            cps.push_back(char32_t(std::stoul(std::string(p), nullptr, 16)));
        }
        if (!ok) continue;
        std::vector<char32_t> key;
        for (auto c : cps)
            if (c != kVariationSelector) key.push_back(c);
        index.emplace(std::move(key), name);  // or_insert: first one wins
    }
    return index;
}

std::shared_ptr<const AssetIndex> asset_index(const fs::path& dir) {
    static std::mutex mu;
    static std::map<fs::path, std::shared_ptr<const AssetIndex>> cache;
    std::lock_guard<std::mutex> lock(mu);
    auto it = cache.find(dir);
    if (it != cache.end()) return it->second;
    auto index = std::make_shared<const AssetIndex>(build_asset_index(dir));
    if (!index->empty()) cache.emplace(dir, index);
    return index;
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

}  // namespace

bool is_emoji(std::string_view s) { return !s.empty() && table().set.count(std::string(s)) > 0; }
std::size_t emoji_table_size() { return table().set.size(); }
std::size_t emoji_max_len() { return table().max_len; }

std::vector<std::vector<Node>> to_nodes(std::string_view text) {
    std::vector<std::vector<Node>> lines;
    for (const auto& raw : split(text, "\n")) {
        std::string_view line = raw;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        auto chars = utf8_decode(line);
        std::vector<Node> nodes;
        std::size_t i = 0;
        while (i < chars.size()) {
            if (std::size_t l = match_at(chars, i)) {
                nodes.push_back({true, utf8_encode(std::u32string_view(chars).substr(i, l))});
                i += l;
                continue;
            }
            std::size_t j = i + 1;
            while (j < chars.size() && match_at(chars, j) == 0) ++j;
            nodes.push_back({false, utf8_encode(std::u32string_view(chars).substr(i, j - i))});
            i = j;
        }
        lines.push_back(std::move(nodes));
    }
    return lines;
}

EmojiSource EmojiSource::twemoji(const fs::path& resources_dir) {
    return {Kind::Twemoji, resources_dir / "emoji" / "twemoji" / "assets" / "72x72"};
}
EmojiSource EmojiSource::openmoji(const fs::path& resources_dir) {
    return {Kind::Openmoji, resources_dir / "emoji" / "openmoji"};
}
EmojiSource EmojiSource::from_config_name(std::string_view name, const fs::path& resources_dir) {
    return name == "OpenmojiLocalSource" ? openmoji(resources_dir) : twemoji(resources_dir);
}

std::string_view EmojiSource::kind_name() const {
    return kind_ == Kind::Twemoji ? "TwemojiLocalSource" : "OpenmojiLocalSource";
}

std::optional<fs::path> EmojiSource::get_file_path(std::string_view emoji) const {
    if (kind_ == Kind::Openmoji) {
        auto u = utf8_decode(emoji);
        return assets_dir_ / (hex_join(std::vector<char32_t>(u.begin(), u.end()), true) + ".png");
    }
    if (emoji.empty()) return std::nullopt;
    auto u = utf8_decode(emoji);
    std::vector<char32_t> cps(u.begin(), u.end());
    auto candidate = [&](const std::vector<char32_t>& parts) { return assets_dir_ / (hex_join(parts, false) + ".png"); };
    auto path = candidate(cps);
    if (is_file(path)) return path;
    std::vector<char32_t> stripped;
    for (auto c : cps)
        if (c != kVariationSelector) stripped.push_back(c);
    path = candidate(stripped);
    if (is_file(path)) return path;
    auto index = asset_index(assets_dir_);
    if (auto it = index->find(stripped); it != index->end()) return assets_dir_ / it->second;
    if (cps.size() > 2) {
        cps.erase(cps.end() - 2);
        path = candidate(cps);
        if (is_file(path)) return path;
    }
    cps.pop_back();
    path = candidate(cps);
    if (is_file(path)) return path;
    return std::nullopt;
}

// ---- zip ---------------------------------------------------------------------

namespace {

std::uint16_t rd16(const unsigned char* p) { return std::uint16_t(p[0] | (p[1] << 8)); }
std::uint32_t rd32(const unsigned char* p) { return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24); }
std::uint64_t rd64(const unsigned char* p) { return std::uint64_t(rd32(p)) | (std::uint64_t(rd32(p + 4)) << 32); }

bool inflate_raw(const unsigned char* src, std::size_t len, std::size_t expect, std::string& out) {
    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
    out.clear();
    out.reserve(expect);
    zs.next_in = const_cast<Bytef*>(src);
    zs.avail_in = uInt(len);
    unsigned char buf[65536];
    int rc;
    do {
        zs.next_out = buf;
        zs.avail_out = sizeof buf;
        rc = inflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) {
            inflateEnd(&zs);
            return false;
        }
        out.append(reinterpret_cast<char*>(buf), sizeof buf - zs.avail_out);
    } while (rc != Z_STREAM_END && (zs.avail_in > 0 || zs.avail_out == 0));
    inflateEnd(&zs);
    return rc == Z_STREAM_END;
}

}  // namespace

std::optional<std::string> extract_twemoji_zip(const fs::path& zip_path, const fs::path& emoji_dir) {
    std::ifstream in(zip_path, std::ios::binary);
    if (!in) return "打开 zip 失败: " + zip_path.string();
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto* d = reinterpret_cast<const unsigned char*>(data.data());
    const std::size_t n = data.size();
    if (n < 22) return std::string("读取 zip 失败: invalid Zip archive");
    std::size_t eocd = std::string::npos;
    for (std::size_t i = n - 22 + 1; i-- > 0 && n - i <= 65557;) {
        if (rd32(d + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    }
    if (eocd == std::string::npos) return std::string("读取 zip 失败: invalid Zip archive");
    std::uint64_t count = rd16(d + eocd + 10);
    std::uint64_t cd_off = rd32(d + eocd + 16);
    if ((count == 0xFFFF || cd_off == 0xFFFFFFFF) && eocd >= 20 && rd32(d + eocd - 20) == 0x07064b50) {
        std::uint64_t z64 = rd64(d + eocd - 20 + 8);
        if (z64 + 56 <= n && rd32(d + z64) == 0x06064b50) {
            count = rd64(d + z64 + 32);
            cd_off = rd64(d + z64 + 48);
        }
    }
    const fs::path target_root = emoji_dir / "twemoji";
    std::uint64_t p = cd_off;
    for (std::uint64_t idx = 0; idx < count; ++idx) {
        if (p + 46 > n || rd32(d + p) != 0x02014b50) return std::string("读取 zip 条目失败: invalid central directory");
        std::uint16_t method = rd16(d + p + 10);
        std::uint64_t csize = rd32(d + p + 20), usize = rd32(d + p + 24);
        std::uint16_t nlen = rd16(d + p + 28), xlen = rd16(d + p + 30), clen = rd16(d + p + 32);
        std::uint64_t loff = rd32(d + p + 42);
        if (p + 46 + nlen + xlen + clen > n) return std::string("读取 zip 条目失败: truncated");
        std::string name(reinterpret_cast<const char*>(d + p + 46), nlen);
        // zip64 extended information
        const unsigned char* x = d + p + 46 + nlen;
        for (std::size_t q = 0; q + 4 <= xlen;) {
            std::uint16_t id = rd16(x + q), sz = rd16(x + q + 2);
            if (q + 4 + sz > xlen) break;
            if (id == 0x0001) {
                std::size_t r = q + 4;
                if (usize == 0xFFFFFFFF && r + 8 <= q + 4 + sz) { usize = rd64(x + r); r += 8; }
                if (csize == 0xFFFFFFFF && r + 8 <= q + 4 + sz) { csize = rd64(x + r); r += 8; }
                if (loff == 0xFFFFFFFF && r + 8 <= q + 4 + sz) { loff = rd64(x + r); }
            }
            q += 4 + std::size_t(sz);
        }
        p += 46 + std::uint64_t(nlen) + xlen + clen;

        auto slash = name.find('/');
        if (slash == std::string::npos) continue;
        std::string rest = name.substr(slash + 1);
        if (name.back() == '/' || rest.find_first_of("\\:") != std::string::npos) continue;
        bool bad_segment = false;
        for (const auto& seg : split(rest, "/"))
            if (seg.empty() || seg == "." || seg == "..") bad_segment = true;
        if (bad_segment) continue;
        fs::path out = target_root / rest;
        std::error_code ec;
        fs::create_directories(out.parent_path(), ec);
        if (ec) return "创建目录 " + out.parent_path().string() + " 失败: " + ec.message();
        if (loff + 30 > n || rd32(d + loff) != 0x04034b50) return std::string("读取 zip 条目失败: bad local header");
        std::uint64_t start = loff + 30 + rd16(d + loff + 26) + rd16(d + loff + 28);
        if (start + csize > n) return std::string("读取 zip 条目失败: truncated");
        std::string body;
        if (method == 0) {
            body.assign(reinterpret_cast<const char*>(d + start), csize);
        } else if (method == 8) {
            if (!inflate_raw(d + start, csize, usize, body)) return "写入 " + out.string() + " 失败: invalid deflate data";
        } else {
            return std::string("读取 zip 条目失败: unsupported compression method");
        }
        std::ofstream o(out, std::ios::binary | std::ios::trunc);
        if (!o) return "创建 " + out.string() + " 失败";
        o.write(body.data(), std::streamsize(body.size()));
        if (!o) return "写入 " + out.string() + " 失败";
    }
    if (!twemoji_is_complete(emoji_dir)) return std::string("解压后的 Twemoji 资源不完整");
    return std::nullopt;
}

bool twemoji_is_complete(const fs::path& emoji_dir) {
    static constexpr std::string_view required[] = {"1f600.png", "2705.png", "274c.png", "26a0.png"};
    const fs::path assets = emoji_dir / "twemoji" / "assets" / "72x72";
    std::error_code ec;
    for (auto name : required)
        if (!fs::is_regular_file(assets / name, ec)) return false;
    std::size_t count = 0;
    for (fs::directory_iterator it(assets, ec), end; !ec && it != end && count < MIN_TWEMOJI_ASSETS; it.increment(ec))
        if (it->path().extension() == ".png") ++count;
    return count >= MIN_TWEMOJI_ASSETS;
}

namespace {

bool install_local_twemoji(const fs::path& emoji_dir) {
    for (auto name : TWEMOJI_ARCHIVES) {
        const fs::path path = emoji_dir / name;
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) continue;
        log::info("正在解压本地 emoji 资源包：" + path.string());
        if (auto err = extract_twemoji_zip(path, emoji_dir)) {
            log::warn("本地 emoji 资源包 " + path.string() + " 不可用，已跳过：" + *err);
            continue;
        }
        return true;
    }
    return false;
}

}  // namespace

#ifdef KOIPY_WITH_CURL
namespace {
std::size_t write_file(char* data, std::size_t size, std::size_t count, void* user) {
    auto* f = static_cast<std::FILE*>(user);
    return std::fwrite(data, 1, size * count, f);
}
}  // namespace
#endif

namespace {

// Downloads the archive to a private name so a manual download is never overwritten.
std::optional<std::string> download_and_extract_twemoji(const fs::path& emoji_dir,
                                                        const std::optional<std::string>& proxy) {
    std::error_code ec;
    fs::create_directories(emoji_dir, ec);
    if (ec) return "创建 " + emoji_dir.string() + " 失败: " + ec.message();
#ifdef KOIPY_WITH_CURL
    const fs::path zip_path = emoji_dir / (".twemoji-download-" + std::to_string(::getpid()) + ".zip");
    std::FILE* f = std::fopen(zip_path.c_str(), "wb");
    if (!f) return "写入 " + zip_path.string() + " 失败";
    static std::once_flag init;
    std::call_once(init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    CURLcode code = CURLE_FAILED_INIT;
    long status = 0;
    if (curl) {
        curl_easy_setopt(curl.get(), CURLOPT_URL, std::string(TWEMOJI_DOWNLOAD_URL).c_str());
        curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "curl/8.0 koipy/1.0");
        curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 20L);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 180L);
        std::string px = proxy ? std::string(trim(*proxy)) : std::string();
        if (!px.empty()) curl_easy_setopt(curl.get(), CURLOPT_PROXY, px.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &write_file);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, f);
        code = curl_easy_perform(curl.get());
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    }
    std::fclose(f);
    std::optional<std::string> err;
    if (code != CURLE_OK)
        err = std::string("下载 emoji 资源包失败: ") + curl_easy_strerror(code);
    else if (status < 200 || status >= 300)
        err = "下载 emoji 资源包失败: HTTP status " + std::to_string(status);
    else
        err = extract_twemoji_zip(zip_path, emoji_dir);
    fs::remove(zip_path, ec);
    return err;
#else
    (void)proxy;
    return std::string("下载 emoji 资源包失败: built without libcurl");
#endif
}

}  // namespace

bool ensure_twemoji(const fs::path& resources_dir, std::optional<std::string> proxy) {
    const fs::path emoji_dir = resources_dir / "emoji";
    if (twemoji_is_complete(emoji_dir)) return true;
    constexpr int max_attempts = 3;
    for (int attempt = 1; attempt <= max_attempts; ++attempt) {
        if (install_local_twemoji(emoji_dir)) {
            log::info("已从本地压缩包初始化 emoji 资源，无需下载");
            return true;
        }
        log::info("正在下载 emoji 资源包，下载地址：" + std::string(TWEMOJI_DOWNLOAD_URL) +
                  " attempt=" + std::to_string(attempt));
        auto err = download_and_extract_twemoji(emoji_dir, proxy);
        if (!err) {
            log::info("emoji 资源包初始化完成 attempt=" + std::to_string(attempt));
            return true;
        }
        log::warn("初始化 emoji 资源包失败：" + *err + " attempt=" + std::to_string(attempt));
        if (attempt == 1)
            log::warn("可在配置文件中设置 HTTP 代理 network.httpProxy，或手动下载 " + std::string(TWEMOJI_DOWNLOAD_URL) +
                      " 并保存为 " + (emoji_dir / std::string(TWEMOJI_ARCHIVES[0])).string() + "。重启后自动解压。");
        if (attempt < max_attempts) std::this_thread::sleep_for(std::chrono::seconds(attempt));
    }
    log::warn("emoji 资源仍未就绪，图片中的非内置 emoji 将退化显示");
    return false;
}

}  // namespace koipy::exporter
