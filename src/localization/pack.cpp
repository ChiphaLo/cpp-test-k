#include "koipy/localization/pack.hpp"

#include <cerrno>
#include <fstream>
#include <sstream>

#include "koipy/error.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/strutil.hpp"
#include "koipy/value.hpp"

namespace koipy::localization {

std::string normalize_key(std::string_view key) { return replace_all(key, "-", "_"); }
std::string denormalize_key(std::string_view key) { return replace_all(key, "_", "-"); }

namespace {

std::string stringify(const Value& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_number()) return number_to_string(value);
    if (value.is_null()) return "";
    return std::string(trim_end(to_yaml_string(value)));
}

}  // namespace

void LanguagePack::insert(std::string key, std::string value) {
    if (auto it = index_.find(key); it != index_.end()) {
        entries_[it->second].second = std::move(value);
        return;
    }
    index_.emplace(key, entries_.size());
    entries_.emplace_back(std::move(key), std::move(value));
}

LanguagePack LanguagePack::from_yaml_str(std::string_view text) {
    Value value;
    try {
        value = load_yaml(text);
    } catch (const YamlError& err) {
        throw Error::yaml(err.what());
    }
    if (!value.is_object()) throw Error::localization("语言包根节点必须是映射");
    LanguagePack pack;
    pack.entries_.reserve(value.size());
    for (auto it = value.begin(); it != value.end(); ++it) pack.insert(normalize_key(it.key()), stringify(it.value()));
    return pack;
}

LanguagePack LanguagePack::from_yaml_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw Error::io(path, errno ? errno : ENOENT);
    std::stringstream buffer;
    buffer << in.rdbuf();
    return from_yaml_str(buffer.str());
}

const std::string* LanguagePack::get(std::string_view key) const {
    auto it = index_.find(std::string(key));
    return it == index_.end() ? nullptr : &entries_[it->second].second;
}

std::string LanguagePack::get_or(std::string_view key, std::string_view fallback) const {
    const std::string* found = get(key);
    return found ? *found : std::string(fallback);
}

void LanguagePack::merge_over(const LanguagePack& other) {
    for (const auto& [k, v] : other.entries_) insert(k, v);
}

LocMetadata LanguagePack::render(std::string_view key, const std::vector<std::string>& args) const {
    const std::string* raw = get(key);
    return raw ? parse_loc(*raw, args) : LocMetadata{};
}

std::string LanguagePack::text(std::string_view key, const std::vector<std::string>& args) const {
    return render(key, args).text;
}

bool LanguagePack::operator==(const LanguagePack& other) const {
    if (entries_.size() != other.entries_.size()) return false;
    for (const auto& [k, v] : entries_) {
        const std::string* theirs = other.get(k);
        if (!theirs || *theirs != v) return false;
    }
    return true;
}

std::vector<std::string> LanguagePack::keys() const {
    std::vector<std::string> out;
    out.reserve(entries_.size());
    for (const auto& entry : entries_) out.push_back(entry.first);
    return out;
}

std::string LanguagePack::to_yaml() const {
    Value map = Value::object();
    for (const auto& [k, v] : entries_) map[denormalize_key(k)] = v;
    return to_yaml_string(map);
}

}  // namespace koipy::localization
