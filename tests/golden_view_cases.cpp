// Golden-case runner for the configuration pages and the guest selection screens.
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "koipy/bot/config_selector.hpp"
#include "koipy/bot/guest_view.hpp"
#include "koipy/bot/progress.hpp"
#include "koipy/bot/speed_controls.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/value.hpp"

using koipy::Value;
namespace bot = koipy::bot;
namespace cs = koipy::bot::config_selector;

namespace {

class MapLang final : public bot::ProgressLang {
public:
    explicit MapLang(std::map<std::string, std::string, std::less<>> m) : m_(std::move(m)) {}
    std::string get(std::string_view key) const override {
        const auto it = m_.find(key);
        return it == m_.end() ? std::string() : it->second;
    }

private:
    std::map<std::string, std::string, std::less<>> m_;
};

std::size_t uz(const Value& v) { return v.is_number_unsigned() ? v.get<std::size_t>() : 0; }

Value progress_case(const Value& c) {
    std::shared_ptr<const bot::ProgressLang> lang;
    static const auto builtin = bot::builtin_language();
    if (auto it = c.find("lang"); it != c.end() && it->is_object()) {
        std::map<std::string, std::string, std::less<>> m;
        for (const auto& [k, v] : it->items()) m[k] = v.is_string() ? v.get<std::string>() : "";
        lang = std::make_shared<MapLang>(std::move(m));
    } else {
        lang = std::make_shared<bot::PackProgressLang>(builtin);
    }
    const auto arr = [&](const char* key) { return c.value(key, Value::array()); };
    Value bars = Value::array(), singles = Value::array(), multis = Value::array(), limits = Value::array();
    for (const auto& b : arr("bars")) {
        const auto [bar, pct] = bot::progress_bar(uz(b[0]), uz(b[1]), *lang);
        bars.push_back(Value::array({bar, pct}));
    }
    for (const auto& s : arr("single"))
        singles.push_back(bot::format_single_progress(s[0].get<int>(), uz(s[1]), uz(s[2]), s[3].get<std::int64_t>(),
                                                      s[4].get<std::string>(), *lang));
    for (const auto& m : arr("multi")) {
        std::vector<std::pair<std::string, std::string>> comments;
        for (const auto& s : m) comments.emplace_back(s["id"].get<std::string>(), s["comment"].get<std::string>());
        bot::MultiBackendProgressObserver obs(0, 0, 0, comments, std::nullopt, lang, nullptr);
        for (std::size_t i = 0; i < obs.states.size(); ++i) {
            obs.states[i].total = uz(m[i]["total"]);
            obs.states[i].current = uz(m[i]["current"]);
            obs.states[i].queuing = m[i]["queuing"].get<std::int64_t>();
            obs.states[i].error = m[i]["error"].get<std::string>();
        }
        multis.push_back(obs.build_text());
    }
    for (const auto& r : arr("rl")) limits.push_back(bot::realtime_limit(uz(r[0]), uz(r[1])));
    return Value{{"bars", bars}, {"single", singles}, {"multi", multis}, {"rl", limits}};
}

Value opt_str(const std::optional<std::string>& v) { return v ? Value(*v) : Value(nullptr); }

Value kb(const bot::Keyboard& rows) {
    Value out = Value::array();
    for (const auto& row : rows) {
        Value r = Value::array();
        for (const auto& b : row) r.push_back(Value::array({b.text, b.callback_data, opt_str(b.url)}));
        out.push_back(r);
    }
    return out;
}

koipy::localization::LanguagePack pack_of(const Value& c) {
    if (auto it = c.find("pack"); it != c.end() && it->is_string())
        return koipy::localization::LanguagePack::from_yaml_str(it->get<std::string>());
    return bot::builtin_language();
}

std::vector<std::string> strs(const Value& c, const char* key) {
    std::vector<std::string> out;
    if (auto it = c.find(key); it != c.end() && it->is_array())
        for (const auto& v : *it)
            if (v.is_string()) out.push_back(v.get<std::string>());
    return out;
}

std::string str_or(const Value& c, const char* key, const char* fallback) {
    auto it = c.find(key);
    return it != c.end() && it->is_string() ? it->get<std::string>() : std::string(fallback);
}

Value page_view(const cs::ConfigPage& p) { return Value{{"text", p.text}, {"board", kb(p.board)}}; }

bot::GuestStage stage_of(const std::string& name) {
    if (name == "slave") return bot::GuestStage::Slave;
    if (name == "sort") return bot::GuestStage::Sort;
    if (name == "script") return bot::GuestStage::Script;
    return bot::GuestStage::Ready;
}

const char* stage_name(bot::GuestStage s) {
    switch (s) {
        case bot::GuestStage::Slave: return "slave";
        case bot::GuestStage::Sort: return "sort";
        case bot::GuestStage::Script: return "script";
        case bot::GuestStage::Ready: break;
    }
    return "ready";
}

template <class F>
Value or_error(F&& f) {
    try {
        return f();
    } catch (const cs::ConfigPageError& e) {
        return Value{{"error", e.what()}};
    }
}

}  // namespace

std::optional<Value> run_export_case(const std::string& op, const Value& c);

std::optional<Value> run_view_case(const std::string& op, const Value& c) {
    if (op == "cfgsel") {
        const auto lang = pack_of(c);
        const Value raw = koipy::load_yaml(str_or(c, "raw", "{}"));
        Value out = Value::array();
        for (const auto& step : c.value("steps", Value::array())) {
            const std::string given = str_or(step, "text", "");
            const bool built = step.value("built", false);
            const std::string text = built ? cs::build_path_text(lang, given) : given;
            const std::string sop = str_or(step, "op", "");
            Value r;
            if (sop == "path") r = opt_str(cs::path_extract(lang, text));
            else if (sop == "build") r = cs::build_path_text(lang, text);
            else if (sop == "items") r = cs::render_items(koipy::load_yaml(text));
            else if (sop == "result") r = kb(cs::result_board(lang));
            else if (sop == "page")
                r = or_error([&] { return page_view(cs::page(lang, raw, text, step.value("page", std::int64_t{1}))); });
            else if (sop == "accept")
                r = or_error([&] { return page_view(cs::accept(lang, raw, text, str_or(step, "idx", ""))); });
            else if (sop == "back")
                r = or_error([&] {
                    auto p = cs::come_back(lang, raw, text);
                    return p ? page_view(*p) : Value(nullptr);
                });
            else if (sop == "del") r = opt_str(cs::delete_target(lang, text));
            else throw std::runtime_error("unknown cfgsel step " + sop);
            out.push_back(std::move(r));
        }
        return out;
    }
    if (op == "guest_view") {
        const auto lang = pack_of(c);
        const auto config = koipy::config::KoiConfig::from_yaml_str(str_or(c, "config", "{}"));
        bot::TaskRequest request;
        request.task.site = str_or(c, "site", "");
        const auto req_slaves = strs(c, "req_slaves");
        for (std::size_t i = 0; i < req_slaves.size(); ++i) {
            koipy::config::MiaoSpeedSlave s;
            s.id = "s" + std::to_string(i);
            s.comment = req_slaves[i];
            request.slaves.push_back(std::move(s));
        }
        if (auto it = c.find("sort"); it != c.end() && it->is_string()) request.runtime.sort = it->get<std::string>();
        for (const auto& name : strs(c, "items")) request.items.push_back(koipy::types::ItemType{name, std::nullopt});
        bot::SelectionCache selection;
        selection.slaves = strs(c, "sel_slaves");
        for (const auto& s : strs(c, "selected")) selection.selected.insert(s);
        selection.slave_page = c.value("slave_page", std::int64_t{0});
        selection.script_page = c.value("script_page", std::int64_t{0});
        bot::GuestStage stage;
        bot::GuestView view;
        if (auto it = c.find("stage"); it != c.end() && it->is_string()) {
            stage = stage_of(it->get<std::string>());
            view = bot::guest_stage_view(stage, request, selection, config, lang);
        } else {
            std::tie(stage, view) = bot::guest_initial_view(request, selection, config, lang);
        }
        return Value{{"stage", stage_name(stage)},
                     {"text", view.text},
                     {"buttons", view.buttons ? kb(*view.buttons) : Value(nullptr)},
                     {"slave_options", selection.slave_options},
                     {"script_page", selection.script_page}};
    }
    if (op == "progress") return progress_case(c);
    return run_export_case(op, c);
}
