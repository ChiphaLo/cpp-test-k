// Port of utils/src/collector/sub.rs: subscription download with the
// configured user agent, proxy, age decryption and subscription conversion.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "koipy/collector/collector.hpp"
#include "koipy/config/model.hpp"
#include "koipy/types/subinfo.hpp"

namespace koipy::collector {

struct SubConfigResult {
    enum class Kind { Data, Saved, Failed } kind = Kind::Failed;
    std::string data;  // Kind::Data only

    static SubConfigResult of(std::string bytes) { return {Kind::Data, std::move(bytes)}; }
    static SubConfigResult saved() { return {Kind::Saved, {}}; }
    static SubConfigResult failed() { return {Kind::Failed, {}}; }
    bool operator==(const SubConfigResult&) const = default;
};

class SubCollector {
public:
    SubCollector(std::string_view suburl, const config::KoiConfig* config, bool convert = true);

    std::string local_subconvet_target() const;
    // Throws CollectorError for a failure that is not a timeout or a refused connection.
    SubConfigResult get_sub_config(const char* save_path = nullptr, const char* proxy = nullptr);
    std::optional<types::SubInfo> get_sub_traffic(const char* proxy = nullptr) const;
    std::string get_site_title(const char* proxy = nullptr) const;

    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<config::SubConverterCfg> subcvt_conf;
    std::optional<config::AgeCfg> sub_age;
    config::NetworkCfg network;
    std::string raw_url;
    std::string cvt_url;

private:
    std::optional<std::string> decrypt(std::string data) const;
    SubConfigResult after_download(std::string data) const;
};

// Throws CollectorError on a value that is not a float.
types::SubInfo parse_userinfo_header(std::string_view header);

}  // namespace koipy::collector
