// Port of utils/src/localization/pack.rs: language packs (resources/localization/*.yml).
#pragma once

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "koipy/localization/parser.hpp"

namespace koipy::localization {

// YAML key to attribute name: '-' becomes '_'.
std::string normalize_key(std::string_view key);
// Attribute name back to the YAML key: '_' becomes '-'.
std::string denormalize_key(std::string_view key);

class LanguagePack {
public:
    // Throws koipy::Error (Yaml for parse errors, Localization for a non-mapping root).
    static LanguagePack from_yaml_str(std::string_view text);
    static LanguagePack from_yaml_file(const std::string& path);

    // Raw text by underscore key, e.g. "Export_NodeName".
    const std::string* get(std::string_view key) const;
    std::string get_or(std::string_view key, std::string_view fallback) const;
    // Entries of `other` override this pack's; missing keys are kept.
    void merge_over(const LanguagePack& other);
    LocMetadata render(std::string_view key, const std::vector<std::string>& args) const;
    std::string text(std::string_view key, const std::vector<std::string>& args) const;

    std::size_t len() const { return entries_.size(); }
    bool is_empty() const { return entries_.empty(); }
    std::vector<std::string> keys() const;
    // Serializes with dashed keys.
    std::string to_yaml() const;

    // Same entries, in any order (IndexMap equality).
    bool operator==(const LanguagePack& other) const;

private:
    void insert(std::string key, std::string value);
    // Insertion-ordered, like IndexMap.
    std::vector<std::pair<std::string, std::string>> entries_;
    std::unordered_map<std::string, std::size_t> index_;
};

}  // namespace koipy::localization
