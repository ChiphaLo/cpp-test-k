// koipy command-line tool: `koipy run` starts the Telegram bot (see
// bot_main.cpp); the other commands expose the core library offline.

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "bot_main.hpp"
#include "koipy/cleaner/cleaner.hpp"
#include "koipy/collector/collector.hpp"
#include "koipy/json_writer.hpp"
#include "koipy/parser/command.hpp"
#include "koipy/parser/yaml_path.hpp"
#include "koipy/safe/safe.hpp"
#include "koipy/subconvert/parsers.hpp"
#include "koipy/subconvert/producers.hpp"
#include "koipy/subconvert/yaml_dump.hpp"
#include "koipy/value.hpp"

namespace {

constexpr const char* kUsage = R"(koipy 3.0.0 (C++ port)

Usage:
  koipy run [-c CONFIG] [--data-dir DIR] [--resources-dir DIR] [--tdjson LIBTDJSON]
            [--check-config] [--probe]
      Start the Telegram bot. Needs TDLib's libtdjson at run time ($KOIPY_TDJSON
      or the system library path). --check-config validates the configuration
      and exits; --probe signs in once and exits.
  koipy convert [-t TARGET] [--strict] [--key AGE_SECRET_KEY] [SOURCE]
      Convert a subscription to ClashMeta YAML (default) or JSON.
      SOURCE is a file path, an http(s) URL, or "-"/absent for stdin.
  koipy parse LINE...
      Parse share links (ss://, vmess://, ...) and print them as JSON.
  koipy yaml FILE COMMAND...
      Run /get, /set and /del commands (e.g. "/set a.b 1") on a YAML file
      and print each result, then the updated document.
  koipy site TEXT          Print the masked site name of a subscription URL.
  koipy hide TEXT          Mask IP addresses and domain names in TEXT.
  koipy --version | --help
)";

std::string read_stream(std::istream& in) {
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string read_source(const std::string& source) {
    if (source.empty() || source == "-") {
        return read_stream(std::cin);
    }
    if (source.rfind("http://", 0) == 0 || source.rfind("https://", 0) == 0) {
#ifdef KOIPY_WITH_CURL
        return koipy::collector::fetch_subscription(source).body;
#else
        throw std::runtime_error("this build has no HTTP support (KOIPY_WITH_CURL=OFF)");
#endif
    }
    std::ifstream file(source, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open " + source);
    }
    return read_stream(file);
}

int cmd_convert(const std::vector<std::string>& args) {
    std::string target = "ClashMeta";
    std::string key;
    std::string source;
    bool strict = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if ((a == "-t" || a == "--target") && i + 1 < args.size()) {
            target = args[++i];
        } else if (a == "--key" && i + 1 < args.size()) {
            key = args[++i];
        } else if (a == "--strict") {
            strict = true;
        } else {
            source = a;
        }
    }
    auto raw = koipy::safe::decrypt_age_if_needed(read_source(source), key);
    std::cout << koipy::subconvert::convert(koipy::subconvert::ensure_text(raw), target, strict);
    return 0;
}

int cmd_parse(const std::vector<std::string>& args) {
    koipy::Value out = koipy::Value::array();
    int status = 0;
    for (const auto& line : args) {
        try {
            out.push_back(koipy::subconvert::parse_line(line));
        } catch (const std::exception& e) {
            std::cerr << "error: " << line << ": " << e.what() << '\n';
            status = 1;
        }
    }
    std::cout << koipy::to_json_string(out, true) << '\n';
    return status;
}

int cmd_yaml(const std::vector<std::string>& args) {
    if (args.empty()) {
        std::cerr << kUsage;
        return 2;
    }
    auto handler = koipy::parser::YamlPathHandler::from_yaml(read_source(args[0]));
    koipy::parser::YamlCommandExecutor exec(handler);
    int status = 0;
    for (std::size_t i = 1; i < args.size(); ++i) {
        auto r = exec.execute(args[i]);
        std::cerr << (r.ok ? "ok: " : "error: ") << r.message;
        if (r.value) std::cerr << ' ' << koipy::to_json_string(*r.value, false);
        std::cerr << '\n';
        if (!r.ok) status = 1;
    }
    std::cout << koipy::subconvert::yaml_dump(handler.data());
    return status;
}

}  // namespace

int main(int argc, char** argv) {
#if defined(__GLIBC__)
    // Every task runs on its own thread, and glibc gives threads their own
    // arenas that keep freed memory: RSS then grows run after run although
    // little is in use. Two arenas keep it flat (MALLOC_ARENA_MAX overrides).
    if (std::getenv("MALLOC_ARENA_MAX") == nullptr) mallopt(M_ARENA_MAX, 2);
#endif
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty() || args[0] == "-h" || args[0] == "--help") {
        std::cout << kUsage;
        return args.empty() ? 2 : 0;
    }
    if (args[0] == "--version") {
        std::cout << "koipy 3.0.0\n";
        return 0;
    }
    const std::string command = args[0];
    args.erase(args.begin());
    try {
        if (command == "run") return cmd_run(args);
        if (command == "convert") return cmd_convert(args);
        if (command == "parse") return cmd_parse(args);
        if (command == "yaml") return cmd_yaml(args);
        if (command == "site" && args.size() == 1) {
            std::cout << koipy::cleaner::parse_site(args[0]) << '\n';
            return 0;
        }
        if (command == "hide" && args.size() == 1) {
            std::cout << koipy::cleaner::hide_sensitive_address(args[0]) << '\n';
            return 0;
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
    std::cerr << kUsage;
    return 2;
}
