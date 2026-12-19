// Helpers of bot/src/telegram/callback.rs that the button handlers share.
// BotRunner::handle_callback (src/telegram/callback.cpp) uses them for the
// task selector pages, the config reload page and the speed-test controls.
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "koipy/bot/selector.hpp"
#include "koipy/bot/state.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"

namespace koipy::telegram {

// Copies the cached sort, test items and backends into the request.
void apply_selection_cache(const bot::SelectionCache& cache, bot::TaskRequest& request,
                           const config::KoiConfig& config);
// The invite session is keyed by the task creator, never by a group chat id.
std::int64_t invite_owner_id(const bot::SelectionCache& cache, std::int64_t fallback);
// The script names on one selector page (10 a page).
std::vector<std::string> script_page_slice(const std::vector<std::string>& raw, std::int64_t page);
// Python's repr of a set of strings: set() or {'a', 'b'}.
std::string python_set_repr(const std::set<std::string>& set);
// Saves the current config (save) or reads it again from disk; false on failure.
bool reload_config(bot::AppState& state, bool save);

}  // namespace koipy::telegram
