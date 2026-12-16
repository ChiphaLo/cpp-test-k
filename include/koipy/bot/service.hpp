// Port of bot/src/miaospeed/service.rs: runs a task on one or more MiaoSpeed
// backends, sends progress, then cleans, merges and publishes the results.
//
// The original runs backends as tokio tasks; here each backend of a multi-backend
// task runs on its own std::thread and the calling thread waits for all of them.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "koipy/bot/client.hpp"
#include "koipy/bot/connections.hpp"
#include "koipy/bot/cron.hpp"
#include "koipy/bot/progress.hpp"
#include "koipy/bot/request.hpp"
#include "koipy/bot/results.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/cleaner/result.hpp"
#include "koipy/config/model.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/miaospeed/types.hpp"

namespace koipy::bot {

// Processes task results before publication.
class ResultCleanHook {
public:
    virtual ~ResultCleanHook() = default;
    virtual Value clean(Value data, std::optional<std::string_view> sort, std::string_view ping_url) const = 0;
};

// Passes results through unchanged.
class IdentityCleaner final : public ResultCleanHook {
public:
    Value clean(Value data, std::optional<std::string_view>, std::string_view) const override { return data; }
};

// Cleans result columns with the configured display settings.
class CoreResultCleaner final : public ResultCleanHook {
public:
    CoreResultCleaner(std::shared_ptr<const localization::LanguagePack> lang, std::string_view speed_format)
        : inner_(std::move(lang), speed_format) {}
    Value clean(Value data, std::optional<std::string_view> sort, std::string_view) const override {
        return inner_.start(std::move(data), sort.value_or(""));
    }

private:
    cleaner::ResultCleaner inner_;
};

// Receives finished results for publication. Throws BackendError on failure.
class ResultPublisherHook {
public:
    virtual ~ResultPublisherHook() = default;
    virtual void publish(const TaskRequest& request, const TaskResult& result,
                         const miaospeed::SlaveRequestConfigs& source_config) = 0;
};

// Logs that a result is ready for delivery.
class TextResultPublisher final : public ResultPublisherHook {
public:
    void publish(const TaskRequest& request, const TaskResult& result,
                 const miaospeed::SlaveRequestConfigs& source_config) override;
};

// Client texts from the active language pack, with the original fallbacks.
class PackLangTexts final : public LangTexts {
public:
    explicit PackLangTexts(std::shared_ptr<const localization::LanguagePack> pack) : pack_(std::move(pack)) {}
    std::string error() const override;
    std::string ws_conn_err5() const override;
    std::string ws_conn_err4() const override;
    std::string ws_conn_err6() const override;
    std::string no_backend_progress() const override;

private:
    std::shared_ptr<const localization::LanguagePack> pack_;
};

// A LanguagePack seen as ProgressLang that keeps the pack alive.
class SharedPackProgressLang final : public ProgressLang {
public:
    explicit SharedPackProgressLang(std::shared_ptr<const localization::LanguagePack> pack)
        : pack_(std::move(pack)), inner_(*pack_) {}
    std::string get(std::string_view key) const override { return inner_.get(key); }

private:
    std::shared_ptr<const localization::LanguagePack> pack_;
    PackProgressLang inner_;
};

// Makes the live-rendering hook for a task (realtime.rs RealtimeFactory).
class RealtimeFactory {
public:
    virtual ~RealtimeFactory() = default;
    virtual std::shared_ptr<RealtimeHook> create(const TaskRequest& request, std::int64_t chat_id,
                                                 std::int32_t message_id) = 0;
};

// The output format that is actually produced: video falls back to image for
// geo tests, tests without speed, or more than REALTIME_LIMIT nodes (publishing.rs).
std::string effective_output(const TaskRequest& request);

class MiaoSpeedTaskService {
public:
    MiaoSpeedTaskService(std::shared_ptr<ConnectionRegistry> registry,
                         std::shared_ptr<const localization::LanguagePack> lang);

    MiaoSpeedTaskService& with_progress_hub(std::shared_ptr<CronHub> hub);
    MiaoSpeedTaskService& with_realtime_factory(std::shared_ptr<RealtimeFactory> factory);
    MiaoSpeedTaskService& with_cleaner(std::shared_ptr<ResultCleanHook> cleaner);
    MiaoSpeedTaskService& with_publisher(std::shared_ptr<ResultPublisherHook> publisher);
    MiaoSpeedTaskService& with_speed_scheduling(std::string mode);
    MiaoSpeedTaskService& with_runtime_defaults(config::RuntimeCfg defaults);

    // All of these throw BackendError; a backend's own failure is in result.data["error"].
    TaskResult execute(TaskRequest& task_request, std::string_view app_version, std::string_view default_invoker,
                       std::shared_ptr<ProgressObserver> observer = nullptr);
    // Progress goes to `sink` (guest inline queries), with live rendering off.
    TaskResult execute_with_sink(TaskRequest& task_request, std::string_view app_version,
                                 std::string_view default_invoker, std::shared_ptr<ProgressSink> sink);
    TaskResult execute_single(TaskRequest& task_request, std::string_view app_version,
                              std::string_view default_invoker, std::shared_ptr<ProgressObserver> observer);
    TaskResult execute_multi(TaskRequest& task_request, std::string_view app_version,
                             std::string_view default_invoker, std::shared_ptr<ProgressSink> sink);

    SingleBackendProgressObserver build_single_observer(const TaskRequest& request,
                                                        std::shared_ptr<ProgressSink> sink) const;

    MiaoSpeedRequestFactory request_factory;
    ResultKeys keys;
    std::shared_ptr<ConnectionRegistry> registry;
    std::shared_ptr<ResultCleanHook> cleaner;
    std::shared_ptr<ResultPublisherHook> publisher;
    std::shared_ptr<const localization::LanguagePack> lang;
    std::optional<std::string> speed_scheduling;
    std::optional<config::RuntimeCfg> runtime_defaults;
    std::shared_ptr<CronHub> progress_hub;
    std::shared_ptr<RealtimeFactory> realtime_factory;
    // Test seam with no counterpart upstream: when set, every client opens its
    // socket through the opener this returns for its backend.
    std::function<MiaoSpeedClient::SocketOpener(const config::MiaoSpeedSlave&)> socket_opener;

private:
    std::shared_ptr<ProgressSink> progress_sink_for(const TaskRequest& request) const;
    TaskResult process_multi_results(const TaskRequest& task_request,
                                     const std::vector<BackendExecution>& executions) const;
    BuiltRequest build_request(const TaskRequest& task_request, const config::MiaoSpeedSlave& slave,
                               std::size_t index, std::size_t total, std::string_view app_version,
                               std::string_view default_invoker) const;
    std::shared_ptr<const ProgressLang> progress_lang_;
};

}  // namespace koipy::bot
