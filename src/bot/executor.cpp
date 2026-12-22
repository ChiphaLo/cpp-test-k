#include "koipy/bot/executor.hpp"

#include "koipy/bot/cache.hpp"
#include "koipy/bot/realtime.hpp"
#include "koipy/bot/task_builder.hpp"
#include "koipy/types/items.hpp"
#include "koipy/version.hpp"

namespace koipy::bot {

namespace {

template <class F>
auto as_executor_error(F&& f) -> decltype(f()) {
    try {
        return f();
    } catch (const TaskExecutorError&) {
        throw;
    } catch (const std::exception& e) {
        throw TaskExecutorError(e.what());
    }
}

}  // namespace

TaskRequest MiaoSpeedTaskExecutor::build_task_request(const AppState& state, const MessageContext& ctx,
                                                      std::string_view command,
                                                      const std::vector<std::string>& args,
                                                      const Value& options) const {
    const auto config = state.config();
    const auto language = state.language();

    TaskInvocation invocation;
    invocation.actor_id = ctx.sender_id;
    invocation.command = std::string(command);
    if (args.size() > 1) invocation.arguments.assign(args.begin() + 1, args.end());
    invocation.options = options;
    invocation.text = ctx.text;
    invocation.reply_text = ctx.reply_text;
    if (ctx.reply_to_message_id) {
        if (auto id = reply_document_id(ctx.chat_id, *ctx.reply_to_message_id))
            invocation.document = TaskDocument{std::to_string(*id), std::nullopt};
    }

    TaskRequestBuilder builder(*config, *language);
    TaskRequest request =
        as_executor_error([&] { return builder.build_with(invocation, std::nullopt, false, true).request; });

    if (request.items.empty()) {
        std::vector<std::string> all;
        for (auto item : types::BuiltinItemPresetCatalog::items("all")) all.emplace_back(item);
        request.merge_items(all, *config);
    }
    if (request.slaves.empty()) {
        std::vector<config::MiaoSpeedSlave> slaves;
        for (const auto& parsed : config->slaveConfig.parsed_slaves())
            if (const auto* s = miaospeed_slave(parsed)) slaves.push_back(*s);
        if (slaves.empty()) throw TaskExecutorError("❌没有可用的 miaospeed 后端");
        request.slave = slaves.front();
        request.slaves = std::move(slaves);
    }

    request.snapshot = config;
    request.task.taskID = new_task_id();
    request.task.messageID = static_cast<std::int64_t>(ctx.reply_to_message_id.value_or(ctx.message_id));
    request.task.chatID = ctx.chat_id;
    request.task.botMsgID = static_cast<std::int64_t>(ctx.message_id);
    request.task.botMsgChatID = ctx.chat_id;
    return request;
}

TaskPlan MiaoSpeedTaskExecutor::plan(const MessageContext& ctx, const AppState& state, std::string_view command,
                                     const std::vector<std::string>& args, const Value& options) const {
    return TaskPlan{build_task_request(state, ctx, command, args, options), "⏳任务已提交"};
}

TaskResult MiaoSpeedTaskExecutor::execute(TaskRequest& request, std::string_view app_version,
                                          std::string_view invoker) const {
    return as_executor_error([&] {
        return request.slaves.size() > 1 ? service->execute_multi(request, app_version, invoker, nullptr)
                                         : service->execute_single(request, app_version, invoker, nullptr);
    });
}

TaskResult MiaoSpeedTaskExecutor::execute_with_observer(TaskRequest& request, std::string_view app_version,
                                                        std::string_view invoker,
                                                        std::shared_ptr<ProgressObserver> observer) const {
    // Multi-backend runs go through execute too: it dispatches by backend count.
    return as_executor_error([&] { return service->execute(request, app_version, invoker, std::move(observer)); });
}

TaskResult MiaoSpeedTaskExecutor::execute_with_sink(TaskRequest& request, std::string_view app_version,
                                                    std::string_view invoker,
                                                    std::shared_ptr<ProgressSink> sink) const {
    return as_executor_error(
        [&] { return service->execute_with_sink(request, app_version, invoker, std::move(sink)); });
}

std::shared_ptr<MiaoSpeedTaskService> task_service(const AppState& state, std::shared_ptr<ConnectionRegistry> registry,
                                                  std::shared_ptr<CronHub> hub, const TaskOpsPoster& post,
                                                  std::shared_ptr<const config::KoiConfig> config) {
    auto cleaner = std::make_shared<CoreResultCleaner>(state.language(), config->image.speedFormat);
    auto service = std::make_shared<MiaoSpeedTaskService>(std::move(registry), state.language());
    service->with_progress_hub(std::move(hub))
        .with_cleaner(cleaner)
        .with_runtime_defaults(config->runtime)
        .with_speed_scheduling(config->slaveConfig.speedScheduling);
    // Live rendering needs a Telegram thread to edit on; offline callers have none.
    if (post) {
        const std::filesystem::path resources = state.resources_dir().value_or("resources");
        service->with_realtime_factory(std::make_shared<ImageRealtimeFactory>(
            config, state.language(), resources, cleaner, std::string(koipy::VERSION), post));
    }
    return service;
}

std::shared_ptr<MiaoSpeedTaskExecutor> make_task_executor(const AppState& state,
                                                          std::shared_ptr<ConnectionRegistry> registry,
                                                          std::shared_ptr<CronHub> hub, TaskOpsPoster post) {
    return std::make_shared<MiaoSpeedTaskExecutor>(
        task_service(state, std::move(registry), std::move(hub), post, state.config()));
}

void install_task_executor(AppState& state, std::shared_ptr<ConnectionRegistry> registry,
                           std::shared_ptr<CronHub> hub, TaskOpsPoster post) {
    state.set_task_executor_factory(
        [registry = std::move(registry), hub = std::move(hub), post = std::move(post)](
            const AppState& st, std::shared_ptr<const config::KoiConfig> config) -> std::shared_ptr<const TaskExecutor> {
            return std::make_shared<MiaoSpeedTaskExecutor>(task_service(st, registry, hub, post, std::move(config)));
        });
}

}  // namespace koipy::bot
