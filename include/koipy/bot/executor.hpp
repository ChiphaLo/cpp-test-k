// Port of bot/src/miaospeed/executor.rs and the TaskExecutor interface from
// bot/src/command/impls/task.rs: task command → request → backend run.
#pragma once

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/context.hpp"
#include "koipy/bot/cron.hpp"
#include "koipy/bot/service.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/bot/task_types.hpp"

namespace koipy::bot {

// Reply used when no task executor is registered.
inline constexpr std::string_view TASK_NOT_INTEGRATED = "❌任务执行链路尚未接入，请稍后再试";

// Upstream returns Result<_, String>; the C++ side throws this with that text.
struct TaskExecutorError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct TaskPlan {
    TaskRequest request;
    std::string reply_text;
};

class TaskExecutor {
public:
    virtual ~TaskExecutor() = default;
    virtual TaskPlan plan(const MessageContext& ctx, const AppState& state, std::string_view command,
                          const std::vector<std::string>& args, const Value& options) const = 0;
    virtual TaskResult execute(TaskRequest& request, std::string_view app_version, std::string_view invoker) const = 0;
    // Defaults ignore the observer or sink, as upstream's do.
    virtual TaskResult execute_with_observer(TaskRequest& request, std::string_view app_version,
                                             std::string_view invoker,
                                             std::shared_ptr<ProgressObserver> observer) const {
        (void)observer;
        return execute(request, app_version, invoker);
    }
    virtual TaskResult execute_with_sink(TaskRequest& request, std::string_view app_version, std::string_view invoker,
                                         std::shared_ptr<ProgressSink> sink) const {
        (void)sink;
        return execute(request, app_version, invoker);
    }
};

class MiaoSpeedTaskExecutor final : public TaskExecutor {
public:
    explicit MiaoSpeedTaskExecutor(std::shared_ptr<MiaoSpeedTaskService> service) : service(std::move(service)) {}

    // Throws TaskExecutorError.
    TaskRequest build_task_request(const AppState& state, const MessageContext& ctx, std::string_view command,
                                   const std::vector<std::string>& args, const Value& options) const;

    TaskPlan plan(const MessageContext& ctx, const AppState& state, std::string_view command,
                  const std::vector<std::string>& args, const Value& options) const override;
    TaskResult execute(TaskRequest& request, std::string_view app_version, std::string_view invoker) const override;
    TaskResult execute_with_observer(TaskRequest& request, std::string_view app_version, std::string_view invoker,
                                     std::shared_ptr<ProgressObserver> observer) const override;
    TaskResult execute_with_sink(TaskRequest& request, std::string_view app_version, std::string_view invoker,
                                 std::shared_ptr<ProgressSink> sink) const override;

    std::shared_ptr<MiaoSpeedTaskService> service;
};

// install_task_executor without the live-render factory, which needs the
// Telegram client: progress goes to the hub's edit queue, results are cleaned
// with the configured speed format, and runtime defaults come from the config.
std::shared_ptr<MiaoSpeedTaskExecutor> make_task_executor(const AppState& state,
                                                          std::shared_ptr<ConnectionRegistry> registry,
                                                          std::shared_ptr<CronHub> hub);

}  // namespace koipy::bot
