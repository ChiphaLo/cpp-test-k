#include "koipy/bot/submit.hpp"

#include <charconv>

#include "koipy/strutil.hpp"

namespace koipy::bot {

std::string TaskSubmissionService::lang(std::string_view key, std::string_view fallback) const {
    return language_.get_or(key, fallback);
}

void TaskSubmissionService::prepare(TaskRequest& request, cleaner::ClashCleaner& cleaner, bool is_invite) const {
    apply_nodes(request, cleaner);
    if (request.error) return;
    apply_dns(request, cleaner, is_invite);
    set_task_name(request);
}

std::optional<std::string> TaskSubmissionService::prepare_for_execution(TaskRequest& request,
                                                                        cleaner::ClashCleaner& cleaner,
                                                                        bool is_invite) const {
    prepare(request, cleaner, is_invite);
    if (request.error) return request.error;
    if (!request.is_ready()) return lang("submit2", "❌任务提交失败，尝试检查指令上的参数是否正确");
    return std::nullopt;
}

void TaskSubmissionService::apply_nodes(TaskRequest& request, cleaner::ClashCleaner& cleaner) const {
    request.proxies.clear();
    if (!cleaner.try_node_filter(request.runtime.includeFilter, request.runtime.excludeFilter, false)) {
        request.error = lang("regex_err", "❌节点过滤正则表达式无效，已取消测试。");
        return;
    }
    const Value nodes = cleaner.get_proxies();
    if (nodes.is_array())
        for (const auto& node : nodes) request.proxies.push_back(node);
    request.extra = cleaner.extras();

    // limit_n = runtime.speedNodes or config.runtime.speedNodes
    const std::int64_t limit_n = request.runtime.speedNodes.has_value() ? *request.runtime.speedNodes
                                                                         : config_.runtime.speedNodes.value_or(0);
    if (request.proxies.empty())
        request.error = lang("error_4", "❌节点数量为空，请检查你的过滤器或者订阅格式是否正确。");
    else if (limit_n > 0 && static_cast<std::int64_t>(request.proxies.size()) > limit_n)
        request.error = lang("subget_err2", "❌节点数量超出限制，已取消测试");
}

void TaskSubmissionService::apply_dns(TaskRequest& request, const cleaner::ClashCleaner& cleaner,
                                      bool is_invite) const {
    const Value dns = cleaner.dns();
    request.dns_conf = dns.is_object() ? dns : Value::object();
    const Value hosts = cleaner.hosts();
    request.hosts_conf = hosts.is_object() && !hosts.empty() ? hosts : Value::object();

    // Ordinary users (not invited) get DNS injection unless they set it.
    if (!request.runtime.enableDNSInject && !is_invite && is_configured_user(request.task.creator))
        request.runtime.enableDNSInject = true;
}

void TaskSubmissionService::set_task_name(TaskRequest& request) const {
    if (!request.task.name.empty()) return;
    if (request.contain_speed())
        request.task.name = lang("speed", "速度测试");
    else if (request.contain_geo())
        request.task.name = lang("topo", "节点拓扑分析");
    else
        request.task.name = lang("test", "连通性测试");
}

bool TaskSubmissionService::is_configured_user(std::optional<std::int64_t> actor) const {
    if (!actor) return false;
    for (const auto& v : config_.user) {
        if (v.is_number_integer()) {
            if (v.get<std::int64_t>() == *actor) return true;
        } else if (v.is_number_unsigned()) {
            if (v.get<std::uint64_t>() <= static_cast<std::uint64_t>(INT64_MAX) &&
                static_cast<std::int64_t>(v.get<std::uint64_t>()) == *actor)
                return true;
        } else if (v.is_string()) {
            std::string_view s = trim(v.get_ref<const std::string&>());
            if (s.size() > 1 && s.front() == '+' && s[1] != '-') s.remove_prefix(1);  // Rust's parse takes "+5"
            std::int64_t parsed = 0;
            const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), parsed);
            if (ec == std::errc{} && ptr == s.data() + s.size() && parsed == *actor) return true;
        }
    }
    return false;
}

}  // namespace koipy::bot
