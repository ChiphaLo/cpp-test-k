// Port of bot/src/backend/merge.rs: merges several backends' task results
// into one table, row by reference node and column by backend.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "koipy/bot/results.hpp"
#include "koipy/bot/task_types.hpp"

namespace koipy::bot {

struct BackendResultMerger {
    ResultKeys keys;

    TaskResult merge(const std::vector<TaskResult>& results, const std::vector<std::string>& slave_names,
                     const std::vector<Value>* reference_nodes) const;

private:
    TaskResult empty_or_error_result(const std::vector<TaskResult>& results,
                                     const std::vector<std::string>& slave_names) const;
    void merge_scalar_metadata(Value& merged, const std::vector<TaskResult>& results,
                               const std::vector<std::string>& slave_names) const;
};

TaskResult merge_geo_results(const std::vector<TaskResult>& results, const std::vector<std::string>& slave_names,
                             std::int64_t download_threads, const ResultKeys& keys);

}  // namespace koipy::bot
