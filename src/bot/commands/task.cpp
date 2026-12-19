// Port of the entry of bot/src/command/impls/task.rs.
//
// The task pipeline (TaskRequestBuilder, selectors, the miaospeed executor)
// is not ported yet, so this behaves like upstream with no executor
// registered: every task command answers TASK_NOT_INTEGRATED.
#include "koipy/bot/command.hpp"

namespace koipy::bot::handlers {

std::vector<Action> task_stub(const MessageContext&, AppState&) { return {plain(TASK_NOT_INTEGRATED)}; }

}  // namespace koipy::bot::handlers
