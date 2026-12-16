// Golden-case runner for the third phase: result and Clash cleaning, callback
// pages and the task pipeline.
#include <memory>
#include <optional>
#include <string>

#include "koipy/bot/state.hpp"
#include "koipy/cleaner/clash.hpp"
#include "koipy/cleaner/result.hpp"
#include "koipy/value.hpp"

using koipy::Value;
namespace cl = koipy::cleaner;

namespace {

std::string s(const Value& c, const char* key) {
    auto it = c.find(key);
    return it != c.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::optional<std::string> opt_s(const Value& c, const char* key) {
    auto it = c.find(key);
    if (it == c.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

template <typename T>
Value opt(const std::optional<T>& v) {
    return v ? Value(*v) : Value(nullptr);
}

std::shared_ptr<const koipy::localization::LanguagePack> lang() {
    static auto pack = std::make_shared<const koipy::localization::LanguagePack>(koipy::bot::builtin_language());
    return pack;
}

Value data_of(const Value& c) {
    auto it = c.find("data");
    return it != c.end() && it->is_object() ? *it : Value::object();
}

Value clash_state(const cl::ClashCleaner& c) {
    return Value{{"yaml", c.yaml},          {"names", opt(c.nodes_name())}, {"proxies", c.get_proxies()},
                 {"pass_info", opt(c.pass_info)}, {"extras", c.extras()}, {"dns", c.dns()},
                 {"hosts", c.hosts()}};
}

}  // namespace

std::optional<Value> run_rest_case(const std::string& op, const Value& c) {
    if (op == "result_start") return cl::ResultCleaner(lang(), s(c, "speed_format")).start(data_of(c), s(c, "sort"));
    if (op == "result_sort") {
        Value d = data_of(c);
        cl::ResultCleaner(lang(), s(c, "speed_format")).sort(d, s(c, "sort"));
        return d;
    }
    if (op == "result_padding") {
        Value d = data_of(c);
        cl::ResultCleaner(lang(), s(c, "speed_format")).padding(d);
        return d;
    }
    if (op == "result_format_size") {
        const Value& size = c.at("size");
        return cl::ResultCleaner(lang(), s(c, "speed_format")).format_size(size.is_number() ? size.get<double>() : 0.0);
    }
    if (op == "result_normalize_type") return cl::normalize_proxy_type(c.at("value"));
    if (op == "result_py_str") return cl::result_py_str(c.at("value"));
    if (op == "clash_new") {
        auto config = opt_s(c, "config");
        cl::ClashCleaner cleaner(config ? std::optional<std::string_view>(*config) : std::nullopt,
                                 c.value("strict", false));
        return clash_state(cleaner);
    }
    if (op == "clash_filter") {
        auto config = opt_s(c, "config");
        cl::ClashCleaner cleaner(config ? std::optional<std::string_view>(*config) : std::nullopt, false);
        auto out = cleaner.node_filter(s(c, "include"), s(c, "exclude"), false);
        return Value{{"out", opt(out)}, {"state", clash_state(cleaner)}};
    }
    if (op == "clash_pass_info") return opt(cl::ClashCleaner::extract_pass_info(s(c, "input")));
    if (op == "clash_raw_bytes") {
        std::string bytes;
        for (const auto& b : c.at("bytes")) bytes.push_back(static_cast<char>(b.get<int>()));
        return cl::ClashCleaner::read_raw_bytes(bytes);
    }
    return std::nullopt;
}
