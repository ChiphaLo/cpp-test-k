#pragma once

#include <string>
#include <vector>

// `koipy run [-c CONFIG] [--data-dir DIR] [--resources-dir DIR] [--tdjson LIB] [--check-config] [--probe]`
int cmd_run(const std::vector<std::string>& args);
