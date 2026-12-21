// Per-image memo of the texts of a table column.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "koipy/export/table.hpp"

namespace koipy::exporter {

// The renderers ask, row by row, for a whole column's texts to find merged
// runs; building them once per image keeps a render linear in its rows.
// Columns are keyed by address, so a cache lives no longer than one render
// of data that does not change during it.
class ColumnTexts {
public:
    const std::vector<std::string>& displays(const std::vector<CellValue>& col) {
        auto [it, fresh] = displays_.try_emplace(&col);
        if (fresh) {
            it->second.reserve(col.size());
            for (const auto& c : col) it->second.push_back(c.display());
        }
        return it->second;
    }
    const std::vector<std::string>& compares(const std::vector<CellValue>& col) {
        auto [it, fresh] = compares_.try_emplace(&col);
        if (fresh) {
            it->second.reserve(col.size());
            for (const auto& c : col) it->second.push_back(c.pick_compare());
        }
        return it->second;
    }

private:
    std::map<const std::vector<CellValue>*, std::vector<std::string>> displays_;
    std::map<const std::vector<CellValue>*, std::vector<std::string>> compares_;
};

}  // namespace koipy::exporter
