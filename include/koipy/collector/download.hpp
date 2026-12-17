#pragma once

// Port of utils/src/collector/download.rs: download a remote file to disk.
// Upstream only calls it from its own tests; it is kept for completeness.

#include <optional>
#include <string>

#include "koipy/collector/collector.hpp"

namespace koipy::collector {

/// Thrown for an empty URL (upstream's CollectorError::InvalidUrl).
class InvalidUrlError : public CollectorError {
public:
    using CollectorError::CollectorError;
};

/// Download request and destination settings.
struct Download {
    std::optional<std::string> url;
    std::optional<std::string> savepath;
    /// Defaults to "download-%Y-%m-%dT%H-%M-%S" in local time.
    std::string savename;

    explicit Download(std::optional<std::string> url = std::nullopt, std::optional<std::string> savepath = std::nullopt,
                      std::optional<std::string> savename = std::nullopt);

    /// Downloads `url` (or this->url) into savepath/savename (savepath defaults to ".")
    /// and returns the written path. Blocking (libcurl). Throws InvalidUrlError for an
    /// empty URL and CollectorError("Download failed: ...", "Resources not found: 404==>\t<url>",
    /// "Error Status:<n>" or "Download timeout: <url>") otherwise. A transfer that receives
    /// nothing for 20 seconds times out, as upstream's per-chunk timeout does.
    std::string download_common(std::optional<std::string> url = std::nullopt,
                                std::optional<std::string> savepath = std::nullopt) const;
    /// Same as download_common (upstream spells it `dowload`).
    std::string download(std::optional<std::string> url = std::nullopt,
                         std::optional<std::string> savepath = std::nullopt) const {
        return download_common(std::move(url), std::move(savepath));
    }
};

}  // namespace koipy::collector
