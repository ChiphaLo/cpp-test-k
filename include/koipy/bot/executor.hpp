// Port of bot/src/miaospeed/executor.rs and the TaskExecutor interface from
// bot/src/command/impls/task.rs: task command → request → backend run.
#pragma once

#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/command.hpp"
#include "koipy/bot/context.hpp"
#include "koipy/bot/cron.hpp"
#include "koipy/bot/service.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/bot/task_types.hpp"

namespace koipy::bot {

// Reply used when no task executor is registered.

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
// With `post` set, image and video tasks also get live result images
// (realtime.rs), whose photo edits run where `post` hands them.
class TaskJobOps;
using TaskOpsPoster = std::function<void(std::function<void(TaskJobOps&)>)>;
// The service for one configuration, including its speed scheduling mode.
std::shared_ptr<MiaoSpeedTaskService> task_service(const AppState& state, std::shared_ptr<ConnectionRegistry> registry,
                                                  std::shared_ptr<CronHub> hub, const TaskOpsPoster& post,
                                                  std::shared_ptr<const config::KoiConfig> config);
// An executor for the current configuration.
std::shared_ptr<MiaoSpeedTaskExecutor> make_task_executor(const AppState& state,
                                                          std::shared_ptr<ConnectionRegistry> registry,
                                                          std::shared_ptr<CronHub> hub, TaskOpsPoster post = {});
// Installs a factory so every task gets an executor for the configuration it was created with.
void install_task_executor(AppState& state, std::shared_ptr<ConnectionRegistry> registry,
                           std::shared_ptr<CronHub> hub, TaskOpsPoster post = {});

}  // namespace koipy::bot
