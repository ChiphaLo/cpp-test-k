// Golden-case runner for the third phase: result and Clash cleaning, callback
// pages and the task pipeline.
#include <memory>
#include <optional>
#include <string>

#include "koipy/bot/request.hpp"
#include "koipy/bot/router.hpp"
#include "koipy/bot/task_builder.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/cleaner/clash.hpp"
#include "koipy/cleaner/result.hpp"
#include "koipy/error.hpp"
#include "koipy/serde.hpp"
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

namespace bot = koipy::bot;

std::vector<koipy::types::ItemType> items_of(const Value& c) {
    std::vector<koipy::types::ItemType> out;
    auto it = c.find("items");
    if (it == c.end()) return out;
    for (const auto& v : *it) {
        koipy::types::ItemType item{v.value("name", std::string()), std::nullopt};
        auto sc = v.find("script");
        if (sc != v.end() && !sc->is_null()) {
            koipy::config::Script script;
            koipy::serde::de(*sc, script);
            item.script = script;
        }
        out.push_back(std::move(item));
    }
    return out;
}

bot::SlaveRuntimeOption runtime_of(const Value& c) {
    auto it = c.find("runtime");
    return bot::SlaveRuntimeOption::from_obj(it != c.end() && it->is_object() ? *it : Value::object());
}

Value runtime_view(const bot::SlaveRuntimeOption& r) {
    return Value{{"ipstack", opt(r.ipstack)},        {"entrance", opt(r.entrance)},
                 {"output", opt(r.output)},          {"speedFiles", r.speedFiles},
                 {"protectContent", opt(r.protectContent)}, {"enableDNSInject", opt(r.enableDNSInject)},
                 {"pingURL", opt(r.pingURL)},        {"speedThreads", opt(r.speedThreads)},
                 {"duration", opt(r.duration)},      {"stunURL", opt(r.stunURL)}};
}

Value matrix_view(const std::vector<koipy::miaospeed::SlaveRequestMatrixEntry>& m) {
    Value out = Value::array();
    for (const auto& e : m) out.push_back(e.to_wire_value());
    return out;
}

koipy::config::MiaoSpeedSlave slave_of(const Value& c) {
    koipy::config::MiaoSpeedSlave slave;
    koipy::serde::de(c.at("slave"), slave);
    return slave;
}

Value full_runtime_view(const bot::SlaveRuntimeOption& r) {
    return Value{{"pingURL", opt(r.pingURL)},         {"speedFiles", r.speedFiles},
                 {"speedThreads", opt(r.speedThreads)}, {"speedNodes", opt(r.speedNodes)},
                 {"stunURL", opt(r.stunURL)},         {"ipstack", opt(r.ipstack)},
                 {"duration", opt(r.duration)},       {"entrance", opt(r.entrance)},
                 {"includeFilter", r.includeFilter},  {"excludeFilter", r.excludeFilter},
                 {"sort", opt(r.sort)},               {"output", opt(r.output)},
                 {"realtime", r.realtime},            {"disableSubCvt", r.disableSubCvt},
                 {"protectContent", opt(r.protectContent)}, {"enableDNSInject", opt(r.enableDNSInject)}};
}

std::vector<koipy::config::MiaoSpeedSlave> slaves_of(const Value& c) {
    std::vector<koipy::config::MiaoSpeedSlave> out;
    if (auto it = c.find("slaves"); it != c.end())
        for (const auto& v : *it) {
            koipy::config::MiaoSpeedSlave slave;
            koipy::serde::de(v, slave);
            out.push_back(std::move(slave));
        }
    return out;
}

std::vector<std::string> strings_of(const Value& c, const char* key) {
    std::vector<std::string> out;
    if (auto it = c.find(key); it != c.end())
        for (const auto& v : *it)
            if (v.is_string()) out.push_back(v.get<std::string>());
    return out;
}

Value slave_pair(const koipy::config::MiaoSpeedSlave& x) { return Value::array({opt(x.id), x.comment}); }

Value name_or_null(const std::optional<std::string>& v) { return opt(v); }

Value build_view(const bot::TaskRequestBuildResult& r) {
    const auto& t = r.request.task;
    Value items = Value::array();
    for (const auto& i : r.request.items)
        items.push_back(Value::array({i.name, i.script ? Value(i.script->name) : Value(nullptr)}));
    Value slaves = Value::array();
    for (const auto& x : r.request.slaves) slaves.push_back(slave_pair(x));
    const auto& res = r.resolution;
    return Value{
        {"command", opt(r.request.command)},
        {"task", Value{{"taskID", t.taskID}, {"url", t.url}, {"site", t.site}, {"name", t.name},
                       {"creator", opt(t.creator)}, {"addons", t.addons}}},
        {"runtime", full_runtime_view(r.request.runtime)},
        {"items", items},
        {"slaves", slaves},
        {"slave", r.request.slave ? opt(r.request.slave->id) : Value(nullptr)},
        {"command_cfg", res.command_cfg ? Value(res.command_cfg->name) : Value(nullptr)},
        {"command_rule", res.command_rule ? name_or_null(res.command_rule->name) : Value(nullptr)},
        {"positional_rule", res.positional_rule ? name_or_null(res.positional_rule->name) : Value(nullptr)},
        {"selected_items", r.selected_items},
        {"slave_ids", r.slave_ids}};
}

Value route_view(const bot::CallbackRoute& r) {
    using K = bot::RouteKind;
    Value out{{"kind", std::string(bot::route_kind_name(r.kind))}};
    switch (r.kind) {
        case K::ScriptToggle: case K::Sort: case K::SlaveSelect: case K::SlaveMultiToggle: case K::LangSelect:
        case K::Unknown: out["text"] = r.text; break;
        case K::ScriptPage: case K::SlavePage: case K::SlaveMultiPage: case K::RuleSettingPage: case K::CfgPage:
            out["page"] = r.page; break;
        case K::CfgContent: out["index"] = r.index; break;
        case K::RuleSetting: out["action"] = opt(r.action); out["name"] = opt(r.name); break;
        case K::Guest: {
            using G = bot::GuestRouteKind;
            Value g{{"kind", std::string(bot::guest_route_kind_name(r.guest.kind))}};
            switch (r.guest.kind) {
                case G::SlaveToggle: case G::ScriptToggle: g["index"] = r.guest.index; break;
                case G::SlavePage: case G::ScriptPage: g["page"] = r.guest.page; break;
                case G::Sort: case G::Quick: g["text"] = r.guest.text; break;
                default: break;
            }
            out["guest"] = g;
            break;
        }
        default: break;
    }
    return out;
}

std::optional<Value> run_task_case(const std::string& op, const Value& c) {
    if (op == "task_profile") {
        auto p = bot::get_builtin_task_profile(s(c, "command"));
        return Value{{"items", p.items}, {"sort", opt(p.sort)}};
    }
    if (op == "task_build") {
        auto config = koipy::config::KoiConfig::from_yaml_str(opt_s(c, "config").value_or("{}"));
        bot::TaskInvocation inv;
        if (auto it = c.find("actor"); it != c.end() && it->is_number_integer()) inv.actor_id = it->get<std::int64_t>();
        inv.command = s(c, "command");
        inv.arguments = strings_of(c, "arguments");
        inv.options = c.value("options", Value());
        inv.reply_text = opt_s(c, "reply_text");
        if (auto it = c.find("document"); it != c.end() && !it->is_null())
            inv.document = bot::TaskDocument{opt_s(*it, "file_id"), opt_s(*it, "file_unique_id")};
        const bool enforce = c.value("enforce", true);
        const bool materialize = c.value("materialize", true);
        try {
            return build_view(bot::TaskRequestBuilder(config, *lang()).build_with(inv, std::nullopt, enforce, materialize));
        } catch (const bot::TaskBuildError& e) {
            return Value{{e.kind == bot::TaskBuildError::Kind::Invalid ? "invalid" : "forbidden", e.what()}};
        }
    }
    if (op == "task_runtime") {
        auto r = runtime_of(c);
        if (auto it = c.find("defaults"); it != c.end()) {
            koipy::config::RuntimeCfg cfg;
            koipy::serde::de(*it, cfg);
            r.from_runtime(cfg);
        }
        return full_runtime_view(r);
    }
    if (op == "task_flags") {
        bot::TaskRequest tr;
        tr.items = items_of(c);
        auto slaves = slaves_of(c);
        if (!slaves.empty()) tr.slave = slaves.front();
        tr.task.taskID = s(c, "task_id");
        tr.task.url = s(c, "url");
        tr.task.site = s(c, "site");
        if (auto it = c.find("creator"); it != c.end() && it->is_number_integer()) tr.task.creator = it->get<std::int64_t>();
        return Value{{"speed", tr.contain_speed()}, {"uspeed", tr.contain_uspeed()}, {"geo", tr.contain_geo()},
                     {"script", tr.contain_script()}, {"ping", tr.contain_ping()},  {"ready", tr.is_ready()},
                     {"task_ready", tr.task.ready()}};
    }
    if (op == "task_set_slave") {
        bot::TaskRequest tr;
        tr.set_slave(strings_of(c, "ids"), slaves_of(c), opt_s(c, "comment"));
        Value list = Value::array();
        for (const auto& x : tr.slaves) list.push_back(slave_pair(x));
        return Value{{"slaves", list}, {"slave", tr.slave ? slave_pair(*tr.slave) : Value(nullptr)}};
    }
    if (op == "task_merge_items") {
        auto config = koipy::config::KoiConfig::from_yaml_str(opt_s(c, "config").value_or("{}"));
        bot::TaskRequest tr;
        tr.items = items_of(c);
        tr.merge_items(strings_of(c, "list"), config);
        Value out = Value::array();
        for (const auto& i : tr.items)
            out.push_back(Value{{"name", i.name},
                                {"script", i.script ? Value::array({i.script->name, i.script->rank, i.script->content})
                                                    : Value(nullptr)}});
        return out;
    }
    return std::nullopt;
}

std::optional<Value> run_request_case(const std::string& op, const Value& c) {
    if (op == "request_matrix") {
        if (!c.contains("items")) return matrix_view(bot::build_request_matrix(nullptr));
        auto items = items_of(c);
        return matrix_view(bot::build_request_matrix(&items));
    }
    if (op == "request_resolve_runtime") {
        std::optional<koipy::config::RuntimeCfg> defaults;
        if (auto it = c.find("defaults"); it != c.end()) {
            defaults.emplace();
            koipy::serde::de(*it, *defaults);
        }
        return runtime_view(bot::resolve_runtime_options(runtime_of(c), defaults ? &*defaults : nullptr));
    }
    if (op == "request_python_repr") return Value(bot::python_repr(c.at("value")));
    if (op == "request_normalize_slave") {
        auto n = bot::normalize_slave(slave_of(c));
        return Value{{"path", opt(n.path)}, {"slave", koipy::serde::ser(n)}};
    }
    if (op == "request_build") {
        bot::TaskRequest tr;
        tr.items = items_of(c);
        tr.task.site = s(c, "site");
        tr.runtime = runtime_of(c);
        if (auto it = c.find("proxies"); it != c.end() && it->is_array())
            for (const auto& p : *it) tr.proxies.push_back(p);
        if (auto it = c.find("extra"); it != c.end() && it->is_object()) tr.extra = *it;
        tr.dns_conf = c.value("dns", Value());
        tr.hosts_conf = c.value("hosts", Value());
        const auto index = c.value("index", std::size_t{0});
        const auto total = c.value("total", std::size_t{1});
        try {
            auto b = bot::MiaoSpeedRequestFactory{}.build(tr, slave_of(c), index, total, s(c, "version"),
                                                          s(c, "invoker"));
            return Value{{"request", b.spec.request.to_wire_value()},
                         {"path", opt(b.spec.slave.path)},
                         {"nodes", b.spec.nodes.size()},
                         {"metadata", Value::array({b.spec.metadata.index, b.spec.metadata.total})},
                         {"config", b.config.to_wire_value()}};
        } catch (const koipy::Error& e) {
            return Value{{"error", e.what()}};
        }
    }
    return std::nullopt;
}

}  // namespace

std::optional<Value> run_rest_case(const std::string& op, const Value& c) {
    if (op.starts_with("request_")) return run_request_case(op, c);
    if (op.starts_with("task_")) return run_task_case(op, c);
    if (op == "route") {
        std::string data;
        if (auto it = c.find("bytes"); it != c.end() && it->is_array())
            for (const auto& b : *it) data.push_back(static_cast<char>(b.get<int>()));
        else
            data = s(c, "data");
        return route_view(bot::route(data));
    }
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
