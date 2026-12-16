#include "koipy/bot/service.hpp"

#include <algorithm>
#include <exception>
#include <thread>

#include "koipy/bot/speed_controls.hpp"
#include "koipy/bot/merge.hpp"
#include "koipy/error.hpp"
#include "koipy/log.hpp"
#include "koipy/strutil.hpp"

namespace koipy::bot {

// --- hooks ---

void TextResultPublisher::publish(const TaskRequest& request, const TaskResult& result,
                                  const miaospeed::SlaveRequestConfigs&) {
    std::size_t nodes = 0;
    if (result.data.is_object()) {
        const auto it = result.data.find("节点名称");
        if (it != result.data.end() && it->is_array()) nodes = it->size();
    }
    log::info("结果已就绪，交由发布链路渲染并投递 task=" + request.task.site + " nodes=" + std::to_string(nodes) +
              " output=" + effective_output(request));
}

std::string PackLangTexts::error() const { return pack_->get_or("error", "❌发生错误:"); }
std::string PackLangTexts::ws_conn_err5() const { return pack_->get_or("ws_conn_err5", "❌测速任务已取消"); }
std::string PackLangTexts::ws_conn_err4() const { return pack_->get_or("ws_conn_err4", "连接超时: 主端 --X--> *:"); }
std::string PackLangTexts::ws_conn_err6() const {
    return pack_->get_or("ws_conn_err6", "❌发生错误: WebSocket连接已断开");
}
std::string PackLangTexts::no_backend_progress() const {
    return pack_->get_or("backend_no_progress", "Backend produced no new node results");
}

namespace {

std::string_view requested_output(const TaskRequest& request) {
    if (request.runtime.output) {
        const std::string_view output = trim(*request.runtime.output);
        if (!output.empty()) return output;
    }
    return OUTPUT_IMAGE;
}

bool has_error(const Value& data) { return data.is_object() && data.contains("error"); }

TaskResult error_data_result(std::string message, double start, double end, double time_used) {
    TaskResult result;
    result.data = Value::object();
    result.data["error"] = std::move(message);
    result.startTime = start;
    result.endTime = end;
    result.timeUsed = time_used;
    return result;
}

std::string task_connection_key(const TaskRequest& request) {
    return backend_connection_key(request.task.taskID, request.task.botMsgChatID.value_or(0),
                                  request.task.botMsgID.value_or(0));
}

// run_backend in service.rs.
BackendExecution run_backend(const TaskRequest& task_request, const BackendRunSpec& spec,
                             const miaospeed::SlaveRequestConfigs& built_config,
                             const std::shared_ptr<ConnectionRegistry>& registry, ProgressObserver* observer,
                             const LangTexts& lang_texts, const MiaoSpeedClient::SocketOpener* opener) {
    const double start = now_secs();
    try {
        MiaoSpeedClient client(spec.slave, spec.request, spec.nodes, spec.metadata);
        if (opener && *opener) client.opener = *opener;
        if (task_request.contain_geo()) client.set_geo(task_request.runtime);
        TaskResult result = client.start(task_connection_key(task_request), registry, observer, lang_texts);
        return BackendExecution{spec.slave, std::move(result), built_config.to_wire_value()};
    } catch (const BackendError& error) {
        log::error("Failed to initialize backend " + spec.slave.comment + ": " + error.what());
        const double now = now_secs();
        return BackendExecution{spec.slave,
                                error_data_result(std::string("❌发生错误: ") + error.what(), start, now,
                                                  std::max(now - start, 0.0)),
                                built_config.to_wire_value()};
    }
}

}  // namespace

std::string effective_output(const TaskRequest& request) {
    const std::string_view output = requested_output(request);
    if (output == OUTPUT_VIDEO &&
        (request.contain_geo() || !request.contain_speed() || request.proxies.size() > REALTIME_LIMIT))
        return std::string(OUTPUT_IMAGE);
    return std::string(output);
}

// --- MiaoSpeedTaskService ---

MiaoSpeedTaskService::MiaoSpeedTaskService(std::shared_ptr<ConnectionRegistry> registry_,
                                           std::shared_ptr<const localization::LanguagePack> lang_)
    : keys(ResultKeys::from_pack(*lang_)),
      registry(std::move(registry_)),
      cleaner(std::make_shared<IdentityCleaner>()),
      publisher(std::make_shared<TextResultPublisher>()),
      lang(std::move(lang_)),
      progress_lang_(std::make_shared<SharedPackProgressLang>(lang)) {}

MiaoSpeedTaskService& MiaoSpeedTaskService::with_progress_hub(std::shared_ptr<CronHub> hub) {
    progress_hub = std::move(hub);
    return *this;
}
MiaoSpeedTaskService& MiaoSpeedTaskService::with_realtime_factory(std::shared_ptr<RealtimeFactory> factory) {
    realtime_factory = std::move(factory);
    return *this;
}
MiaoSpeedTaskService& MiaoSpeedTaskService::with_cleaner(std::shared_ptr<ResultCleanHook> c) {
    cleaner = std::move(c);
    return *this;
}
MiaoSpeedTaskService& MiaoSpeedTaskService::with_publisher(std::shared_ptr<ResultPublisherHook> p) {
    publisher = std::move(p);
    return *this;
}
MiaoSpeedTaskService& MiaoSpeedTaskService::with_speed_scheduling(std::string mode) {
    speed_scheduling = std::move(mode);
    return *this;
}
MiaoSpeedTaskService& MiaoSpeedTaskService::with_runtime_defaults(config::RuntimeCfg defaults) {
    runtime_defaults = std::move(defaults);
    return *this;
}

// The edit-queue progress sink for a task; null without coordinates or a hub.
std::shared_ptr<ProgressSink> MiaoSpeedTaskService::progress_sink_for(const TaskRequest& request) const {
    if (!progress_hub || !request.task.botMsgChatID || !request.task.botMsgID) return nullptr;
    return std::make_shared<EditQueueProgressSink>(progress_hub, *request.task.botMsgChatID, *request.task.botMsgID);
}

SingleBackendProgressObserver MiaoSpeedTaskService::build_single_observer(const TaskRequest& request,
                                                                          std::shared_ptr<ProgressSink> sink) const {
    SingleBackendProgressObserver observer(progress_lang_, keys);
    observer.sink = std::move(sink);
    observer.core_label = task_core_label(request);
    observer.chat_id = request.task.botMsgChatID.value_or(0);
    observer.message_id = request.task.botMsgID.value_or(0);
    observer.request = std::make_shared<const TaskRequest>(request);
    if (realtime_factory)
        observer.realtime =
            realtime_factory->create(request, observer.chat_id, static_cast<std::int32_t>(observer.message_id));
    const std::string_view output = requested_output(request);
    observer.realtime_possible = request.contain_speed() && (output == OUTPUT_IMAGE || output == OUTPUT_VIDEO);
    return observer;
}

TaskResult MiaoSpeedTaskService::execute(TaskRequest& task_request, std::string_view app_version,
                                         std::string_view default_invoker,
                                         std::shared_ptr<ProgressObserver> observer) {
    if (task_request.slaves.size() > 1) return execute_multi(task_request, app_version, default_invoker, nullptr);
    if (!task_request.slave && !task_request.slaves.empty()) task_request.slave = task_request.slaves.front();
    return execute_single(task_request, app_version, default_invoker, std::move(observer));
}

TaskResult MiaoSpeedTaskService::execute_with_sink(TaskRequest& task_request, std::string_view app_version,
                                                   std::string_view default_invoker,
                                                   std::shared_ptr<ProgressSink> sink) {
    if (task_request.slaves.size() > 1)
        return execute_multi(task_request, app_version, default_invoker, std::move(sink));
    if (!task_request.slave && !task_request.slaves.empty()) task_request.slave = task_request.slaves.front();
    auto observer = std::make_shared<SingleBackendProgressObserver>(build_single_observer(task_request, sink));
    observer->realtime_possible = false;
    observer->inline_guest = true;
    return execute_single(task_request, app_version, default_invoker, std::move(observer));
}

TaskResult MiaoSpeedTaskService::execute_single(TaskRequest& task_request, std::string_view app_version,
                                                std::string_view default_invoker,
                                                std::shared_ptr<ProgressObserver> observer) {
    if (!task_request.slave)
        throw BackendError(BackendErrorKind::Configuration,
                           "SlaveType must be MiaoSpeed. Please check your SlaveRequest Object.");
    const config::MiaoSpeedSlave slave = *task_request.slave;
    task_request.runtime =
        resolve_runtime_options(task_request.runtime, runtime_defaults ? &*runtime_defaults : nullptr);
    const BuiltRequest built = build_request(task_request, slave, 0, 1, app_version, default_invoker);
    task_request.configs = built.config;
    std::optional<MiaoSpeedClient> client;
    try {
        client.emplace(built.spec.slave, built.spec.request, built.spec.nodes, built.spec.metadata);
    } catch (const BackendError& e) {
        throw BackendError(BackendErrorKind::Configuration, e.what());
    }
    if (socket_opener) client->opener = socket_opener(built.spec.slave);
    if (task_request.contain_geo()) client->set_geo(task_request.runtime);
    const std::string task_key = task_connection_key(task_request);
    if (!observer) {
        // The live path: progress goes out through the edit queue.
        if (auto sink = progress_sink_for(task_request))
            observer = std::make_shared<SingleBackendProgressObserver>(build_single_observer(task_request, sink));
        else
            observer = std::make_shared<NullProgressObserver>();
    }
    const PackLangTexts lang_texts(lang);
    TaskResult result = client->start(task_key, registry, observer.get(), lang_texts);
    if (has_error(result.data)) return result;
    const std::optional<std::string> sort = task_request.runtime.sort;
    result.data = cleaner->clean(std::move(result.data),
                                 sort ? std::optional<std::string_view>(*sort) : std::nullopt, built.config.PingAddress);
    publisher->publish(task_request, result, built.config);
    return result;
}

TaskResult MiaoSpeedTaskService::execute_multi(TaskRequest& task_request, std::string_view app_version,
                                               std::string_view default_invoker, std::shared_ptr<ProgressSink> sink) {
    if (task_request.slaves.empty()) throw BackendError(BackendErrorKind::Configuration, "ms_no_slave");
    if (task_request.slaves.size() == 1) {
        task_request.slave = task_request.slaves.front();
        std::shared_ptr<ProgressObserver> observer;
        if (sink) {
            auto single = std::make_shared<SingleBackendProgressObserver>(build_single_observer(task_request, sink));
            single->inline_guest = true;
            single->realtime_possible = false;
            observer = std::move(single);
        }
        return execute_single(task_request, app_version, default_invoker, std::move(observer));
    }
    task_request.runtime =
        resolve_runtime_options(task_request.runtime, runtime_defaults ? &*runtime_defaults : nullptr);
    const std::vector<config::MiaoSpeedSlave> slaves = task_request.slaves;
    std::vector<BuiltRequest> built_requests;
    built_requests.reserve(slaves.size());
    for (std::size_t index = 0; index < slaves.size(); ++index)
        built_requests.push_back(
            build_request(task_request, slaves[index], index, slaves.size(), app_version, default_invoker));
    task_request.configs = built_requests.front().config;

    const bool is_speed = task_request.contain_speed();
    std::optional<std::string_view> mode;
    if (is_speed && speed_scheduling) mode = *speed_scheduling;
    const auto scheduler = create_scheduler(mode, slaves.size());
    std::vector<std::pair<std::string, std::string>> comments;
    comments.reserve(slaves.size());
    for (const auto& s : slaves) comments.emplace_back(s.id.value_or(""), s.comment);
    // Keep the stop button while several backends measure speed.
    std::optional<Keyboard> multi_keyboard;
    if (is_speed) multi_keyboard = stop_ikm(*progress_lang_);
    if (!sink) sink = progress_sink_for(task_request);
    auto shared = std::make_shared<MultiObserverHandle::Shared>(MultiBackendProgressObserver(
        task_request.task.botMsgChatID.value_or(0), task_request.task.botMsgID.value_or(0),
        task_request.proxies.size(), comments, std::move(multi_keyboard), progress_lang_, std::move(sink)));
    auto observer_handle = std::make_shared<MultiObserverHandle>(shared, scheduler, keys);
    const PackLangTexts lang_texts(lang);

    std::vector<BackendExecution> executions(built_requests.size());
    std::vector<std::thread> workers;
    workers.reserve(built_requests.size());
    for (std::size_t i = 0; i < built_requests.size(); ++i) {
        MiaoSpeedClient::SocketOpener opener;
        if (socket_opener) opener = socket_opener(built_requests[i].spec.slave);
        workers.emplace_back([&, i, snapshot = task_request, opener = std::move(opener)] {
            const BuiltRequest& built = built_requests[i];
            const std::size_t index = built.spec.metadata.index;
            try {
                scheduler->wait(index);
                executions[i] = run_backend(snapshot, built.spec, built.config, registry, observer_handle.get(),
                                            lang_texts, &opener);
                scheduler->on_finished(index);
            } catch (const std::exception& e) {
                // tokio's JoinError in the original: the backend task died.
                log::error(std::string("backend task join failed: ") + e.what());
                const double now = now_secs();
                executions[i] = BackendExecution{config::MiaoSpeedSlave{},
                                                 error_data_result(std::string("join failed: ") + e.what(), now,
                                                                   now, 0.0),
                                                 Value::object()};
            }
        });
    }
    for (auto& worker : workers) worker.join();
    {
        std::lock_guard lock(shared->mu);
        for (const auto& execution : executions)
            if (!has_error(execution.result.data)) shared->observer.mark_finished(execution.slave.id.value_or(""));
    }

    TaskResult final_result = process_multi_results(task_request, executions);
    publisher->publish(task_request, final_result, built_requests.front().config);
    return final_result;
}

TaskResult MiaoSpeedTaskService::process_multi_results(const TaskRequest& task_request,
                                                       const std::vector<BackendExecution>& executions) const {
    std::vector<TaskResult> results;
    std::vector<std::string> names;
    for (const auto& e : executions) {
        results.push_back(e.result);
        names.push_back(e.slave.comment);
    }
    if (task_request.contain_geo()) {
        const std::int64_t threads =
            executions.empty()
                ? 4
                : miaospeed::SlaveRequestConfigs::from_obj(executions.front().request_config).DownloadThreading;
        return merge_geo_results(results, names, threads, keys);
    }
    std::vector<TaskResult> cleaned;
    cleaned.reserve(results.size());
    for (const auto& execution : executions) {
        TaskResult result = execution.result;
        const bool failed = result.data.is_object() && result.data.contains("error") && !result.data["error"].is_null();
        if (!failed) {
            const std::string ping_url =
                miaospeed::SlaveRequestConfigs::from_obj(execution.request_config).PingAddress;
            result.data = cleaner->clean(std::move(result.data), config::SORT_ORIGIN, ping_url);
        }
        cleaned.push_back(std::move(result));
    }
    return BackendResultMerger{keys}.merge(cleaned, names,
                                           task_request.proxies.empty() ? nullptr : &task_request.proxies);
}

BuiltRequest MiaoSpeedTaskService::build_request(const TaskRequest& task_request, const config::MiaoSpeedSlave& slave,
                                                 std::size_t index, std::size_t total, std::string_view app_version,
                                                 std::string_view default_invoker) const {
    try {
        return request_factory.build(task_request, slave, index, total, app_version, default_invoker);
    } catch (const BackendError&) {
        throw;
    } catch (const std::exception& e) {
        throw BackendError(BackendErrorKind::Configuration, e.what());
    }
}

}  // namespace koipy::bot
