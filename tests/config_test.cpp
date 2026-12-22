// Ports of the unit tests in upstream utils/src/config/{rename,loader,hooks,model}.rs,
// plus checks for behaviour the golden corpus cannot reach (files on disk,
// environment variables, atomic save).

#include <gtest/gtest.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "koipy/config/hooks.hpp"
#include "koipy/config/loader.hpp"
#include "koipy/config/model.hpp"
#include "koipy/config/rename.hpp"
#include "koipy/config/save.hpp"
#include "koipy/error.hpp"
#include "koipy/value.hpp"

namespace {

namespace fs = std::filesystem;
using koipy::Value;
using namespace koipy::config;

const fs::path kExample = fs::path(KOIPY_RESOURCES_DIR) / "config.example.yaml";

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

std::vector<std::string> keys(const Value& v) {
    std::vector<std::string> out;
    if (v.is_object()) {
        for (auto it = v.begin(); it != v.end(); ++it) out.push_back(it.key());
    }
    return out;
}

using Strings = std::vector<std::string>;

// A scratch directory removed at the end of the test.
struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() / ("koipy-config-test-" + std::to_string(::getpid()) + "-" +
                                            std::to_string(counter()++));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    static int& counter() {
        static int n = 0;
        return n;
    }
};

// Sets an environment variable for one scope.
struct EnvGuard {
    std::string name;
    std::optional<std::string> old;
    EnvGuard(std::string n, const char* value) : name(std::move(n)) {
        if (const char* prev = std::getenv(name.c_str())) old = prev;
        if (value) {
            ::setenv(name.c_str(), value, 1);
        } else {
            ::unsetenv(name.c_str());
        }
    }
    ~EnvGuard() {
        if (old) {
            ::setenv(name.c_str(), old->c_str(), 1);
        } else {
            ::unsetenv(name.c_str());
        }
    }
};

// --- rename.rs ---------------------------------------------------------------

TEST(Rename, DashesBecomeUnderscoresOnLoad) {
    auto out = rename_to_internal(koipy::load_yaml("bot-token: abc\nlog-level: INFO\nplain: 1\n"));
    EXPECT_EQ(keys(out), (Strings{"bot_token", "log_level", "plain"}));
}

TEST(Rename, UnderscoresBecomeDashesOnSave) {
    auto out = rename_to_yaml(koipy::load_yaml("bot_token: abc\nlog_level: INFO\nplain: 1\n"));
    EXPECT_EQ(keys(out), (Strings{"bot-token", "log-level", "plain"}));
}

TEST(Rename, NullValuesAreDropped) {
    EXPECT_EQ(keys(rename_to_internal(koipy::load_yaml("a: 1\nb: null\nc: ~\n"))), (Strings{"a"}));
}

TEST(Rename, KeepNonePreservesNullValues) {
    EXPECT_EQ(keys(rename_to_obj(koipy::load_yaml("a: 1\nb: null\n"), false, true)), (Strings{"a", "b"}));
}

TEST(Rename, KeepNoneIsNotPropagatedIntoNestedMappings) {
    auto out = rename_to_obj(koipy::load_yaml("outer:\n  inner: null\n  kept: 1\n"), false, true);
    EXPECT_EQ(keys(out.at("outer")), (Strings{"kept"}));
}

TEST(Rename, NestedKeysAreRenamedRecursively) {
    auto out = rename_to_internal(koipy::load_yaml("slave-config:\n  health-check:\n    num-samples: 10\n"));
    EXPECT_EQ(keys(out), (Strings{"slave_config"}));
    EXPECT_EQ(keys(out.at("slave_config")), (Strings{"health_check"}));
}

TEST(Rename, NonMappingIsReturnedUntouched) {
    Value v("x");
    EXPECT_EQ(rename_to_internal(v), v);
    auto seq = koipy::load_yaml("- a\n- b\n");
    EXPECT_EQ(rename_to_internal(seq), seq);
}

TEST(Rename, SequenceItemsInsideAMappingAreNotRenamed) {
    auto out = rename_to_internal(koipy::load_yaml("rules:\n  - rule-name: x\n"));
    EXPECT_EQ(keys(out.at("rules").at(0)), (Strings{"rule-name"}));
}

TEST(Rename, RemoveNoneDropsEmptyMappingsButKeepsEmptySequences) {
    auto out = remove_none_values(koipy::load_yaml("empty_map: {}\nempty_list: []\nkept: 1\n"));
    EXPECT_EQ(keys(out), (Strings{"empty_list", "kept"}));
}

TEST(Rename, RemoveNoneFiltersNullItemsFromSequences) {
    auto out = remove_none_values(koipy::load_yaml("a:\n  - 1\n  - null\n  - 2\n"));
    EXPECT_EQ(out.at("a").size(), 2U);
}

TEST(Rename, RemoveNoneReturnsNullForNullInput) { EXPECT_TRUE(remove_none_values(Value(nullptr)).is_null()); }

TEST(Rename, RealExampleConfigSurvivesARoundTrip) {
    auto original = koipy::load_yaml(read_file(kExample));
    auto back = rename_to_yaml(rename_to_internal(original));
    auto before = keys(original);
    auto after = keys(back);
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    EXPECT_EQ(before, after);
    EXPECT_NE(std::find(before.begin(), before.end(), "slaveConfig"), before.end());
}

TEST(Rename, RealExampleConfigHasExpectedTopLevelKeys) {
    auto got = keys(rename_to_internal(koipy::load_yaml(read_file(kExample))));
    for (const char* expected : {"license", "admin", "network", "subscription", "webapi", "bot", "image", "runtime",
                                 "scriptConfig", "slaveConfig", "rules", "subconverter", "translation", "log_level",
                                 "user"}) {
        EXPECT_NE(std::find(got.begin(), got.end(), expected), got.end()) << expected;
    }
}

TEST(Rename, CompactJsonMatchesPythonSeparators) {
    EXPECT_EQ(to_compact_json(koipy::load_yaml("a: 1\nb:\n  - x\n  - y\n")), R"({"a":1,"b":["x","y"]})");
}

TEST(Rename, CompactJsonEscapesNonAscii) { EXPECT_EQ(to_compact_json(Value("节点")), "\"\\u8282\\u70b9\""); }

TEST(Rename, CompactJsonEscapesAstralCharsAsSurrogatePairs) {
    EXPECT_EQ(to_compact_json(Value("😀")), "\"\\ud83d\\ude00\"");
}

TEST(Rename, AsciiEscapingLeavesAsciiAndEscapesUntouched) {
    EXPECT_EQ(ensure_ascii_escape(R"({"a":"b\n"})"), R"({"a":"b\n"})");
    EXPECT_EQ(ensure_ascii_escape("a😀b"), "a\\ud83d\\ude00b");
}

// --- loader.rs ---------------------------------------------------------------

TEST(Loader, CandidatesFollowTheDocumentedOrder) {
    EXPECT_EQ(default_candidates("/tmp/app"),
              (Strings{"/tmp/app/config.yaml", "/tmp/app/config.yaml.backup", "/tmp/app/config.yml"}));
}

TEST(Loader, LoadsTheExampleConfigFromDisk) {
    auto loaded = load_file(kExample.string());
    EXPECT_EQ(loaded.config.log_level, "INFO");
    EXPECT_EQ(loaded.source.kind, ConfigSource::Kind::File);
}

TEST(Loader, MissingFileReportsThePath) {
    try {
        load_file("/definitely/not/here.yaml");
        FAIL() << "a missing path must be an error";
    } catch (const koipy::Error& e) {
        EXPECT_NE(std::string(e.what()).find("here.yaml"), std::string::npos) << e.what();
        EXPECT_EQ(std::string(e.what()),
                  "文件读写失败 /definitely/not/here.yaml: No such file or directory (os error 2)");
    }
}

TEST(Loader, MissingBotTokenIsReported) {
    try {
        BotCredentials::from_config(BotCfg{});
        FAIL();
    } catch (const koipy::Error& e) {
        EXPECT_NE(std::string(e.what()).find("bot.bot-token"), std::string::npos);
    }
}

TEST(Loader, ApiIdAndHashFallBackToBuiltinDefaults) {
    BotCfg bot;
    bot.bot_token = "111:AAA";
    auto creds = BotCredentials::from_config(bot);
    EXPECT_EQ(creds.api_id, DEFAULT_APP_ID);
    EXPECT_EQ(creds.api_hash, DEFAULT_APP_HASH);
}

TEST(Loader, ExplicitApiCredentialsWinOverDefaults) {
    BotCfg bot;
    bot.bot_token = "111:AAA";
    bot.api_id = 999;
    bot.api_hash = "custom";
    auto creds = BotCredentials::from_config(bot);
    EXPECT_EQ(creds.api_id, 999);
    EXPECT_EQ(creds.api_hash, "custom");
}

TEST(Loader, CredentialsAreExtractedWhenComplete) {
    BotCfg bot;
    bot.api_id = 12345;
    bot.api_hash = "  abcdef  ";
    bot.bot_token = " 111:AAA  ";
    auto creds = BotCredentials::from_config(bot);
    EXPECT_EQ(creds.api_id, 12345);
    EXPECT_EQ(creds.api_hash, "abcdef");
    EXPECT_EQ(creds.bot_token, "111:AAA");
}

TEST(Loader, TokenRedactionKeepsIdAndTailOnly) {
    EXPECT_EQ(redact_token("123456:AAFsecret9xyz"), "123456:***9xyz");
    EXPECT_EQ(redact_token("short"), "***");
    EXPECT_EQ(redact_token(""), "***");
}

TEST(Loader, DirectoryPrefersConfigYamlThenFallsBackToEnvironment) {
    TempDir dir;
    std::ofstream(dir.path / "config.yml") << "license: from-yml\n";
    std::ofstream(dir.path / "config.yaml.backup") << "license: from-backup\n";
    EXPECT_EQ(load_from_dir(dir.path.string()).config.license, "from-backup");
    std::ofstream(dir.path / "config.yaml") << "license: from-yaml\n";
    EXPECT_EQ(load_from_dir(dir.path.string()).config.license, "from-yaml");

    TempDir empty;
    EnvGuard license("KOIPY_LICENSE", "env-license");
    EnvGuard token("KOIPY_BOT_TOKEN", "1:abc");
    EnvGuard id("KOIPY_API_ID", " 42 ");
    EnvGuard hash("KOIPY_API_HASH", "  ");
    auto loaded = load_from_dir(empty.path.string());
    EXPECT_EQ(loaded.source.kind, ConfigSource::Kind::Environment);
    EXPECT_EQ(loaded.source.display(), "环境变量 KOIPY_LICENSE + KOIPY_BOT_TOKEN");
    EXPECT_FALSE(loaded.path.has_value());
    EXPECT_EQ(loaded.config.license, "env-license");
    EXPECT_EQ(loaded.config.bot.bot_token, std::optional<std::string>("1:abc"));
    EXPECT_EQ(loaded.config.bot.api_id, std::optional<std::int64_t>(42));
    EXPECT_FALSE(loaded.config.bot.api_hash.has_value());
}

TEST(Loader, EnvironmentWithoutTokenIsAnError) {
    EnvGuard license("KOIPY_LICENSE", "x");
    EnvGuard token("KOIPY_BOT_TOKEN", nullptr);
    try {
        load_from_env();
        FAIL();
    } catch (const koipy::Error& e) {
        EXPECT_EQ(e.kind(), koipy::Error::Kind::Config);
        EXPECT_NE(std::string(e.what()).find("KOIPY_BOT_TOKEN"), std::string::npos);
    }
}

TEST(Loader, ParseErrorsNameTheFileAndShowContext) {
    TempDir dir;
    auto path = (dir.path / "config.yaml").string();
    std::ofstream(path) << "a: 1\nb: [1, 2\nc: 3\n";
    try {
        load_file(path);
        FAIL();
    } catch (const koipy::Error& e) {
        EXPECT_EQ(e.kind(), koipy::Error::Kind::ConfigParse);
        std::string text = e.what();
        EXPECT_EQ(text.rfind("配置文件解析失败 (" + path + ": 第 ", 0), 0U) << text;
        EXPECT_NE(text.find(" | c: 3"), std::string::npos) << text;
    }
}

// --- hooks.rs ----------------------------------------------------------------

TEST(Hooks, RunInRegistrationOrder) {
    ReloadHooks hooks;
    std::vector<int> order;
    for (int tag : {1, 2, 3}) {
        hooks.add(std::make_shared<const std::function<void()>>([&order, tag] { order.push_back(tag); }));
    }
    EXPECT_EQ(hooks.len(), 3U);
    hooks.notify();
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
}

TEST(Hooks, AFailingHookDoesNotStopTheOthers) {
    ReloadHooks hooks;
    std::atomic<int> ran{0};
    hooks.add(std::make_shared<const std::function<void()>>([&] {
        ++ran;
        throw koipy::Error::config("钩子故意失败");
    }));
    hooks.add(std::make_shared<const std::function<void()>>([&] { ++ran; }));
    hooks.notify();
    EXPECT_EQ(ran.load(), 2);
}

TEST(Hooks, TheSamePointerIsRegisteredOnce) {
    ReloadHooks hooks;
    auto hook = std::make_shared<const std::function<void()>>([] {});
    hooks.add(hook);
    hooks.add(hook);
    EXPECT_EQ(hooks.len(), 1U);
}

TEST(Hooks, CopiesShareOneRegistry) {
    ReloadHooks hooks;
    ReloadHooks copy = hooks;
    copy.add(std::make_shared<const std::function<void()>>([] {}));
    EXPECT_EQ(hooks.len(), 1U);
    EXPECT_FALSE(hooks.is_empty());
}

// --- model.rs ----------------------------------------------------------------

TEST(Model, HealthCheckLimitsAndCornerDefaults) {
    EXPECT_EQ(KoiConfig{}.image.cornerRadius, 24U);
    for (const char* field : {"concurrency: 0", "pingRetries: 6", "cacheTime: -1", "failureThreshold: 0"}) {
        EXPECT_THROW(KoiConfig::from_yaml_str(std::string("slaveConfig:\n  healthCheck:\n    ") + field),
                     koipy::Error)
            << field;
    }
    auto cfg = KoiConfig::from_yaml_str("image: {cornerRadius: 0}\nslaveConfig: {healthCheck: {cacheTime: 0}}");
    EXPECT_EQ(cfg.image.cornerRadius, 0U);
    EXPECT_EQ(cfg.slaveConfig.healthCheck.cacheTime, 0);
}

TEST(Model, LegacyWebApiKeysAreMapped) {
    auto cfg = KoiConfig::from_yaml_str(
        "webapi:\n  host: ' 0.0.0.0 '\n  port: '9000'\n  authToken: secret\n  https: true\n"
        "  certFile: c.pem\n  keyFile: ' k.pem '\n");
    EXPECT_EQ(cfg.webapi.address, "0.0.0.0:9000");
    EXPECT_EQ(cfg.webapi.password, "secret");
    EXPECT_TRUE(cfg.webapi.tls);
    EXPECT_EQ(cfg.webapi.tlsCertFile, "c.pem");
    EXPECT_EQ(cfg.webapi.tlsKeyFile, "k.pem");
    EXPECT_EQ(KoiConfig::from_yaml_str("webapp:\n  port: -1\n").webapi.address, "127.0.0.1:8899");
}

TEST(Model, FontFallsBackToTheOtherExtension) {
    TempDir dir;
    auto otf = dir.path / "f.otf";
    std::ofstream(otf) << "x";
    auto cfg = KoiConfig::from_yaml_str("image:\n  font: " + (dir.path / "f.ttf").string() + "\n");
    EXPECT_EQ(cfg.image.font, otf.string());
    auto missing = KoiConfig::from_yaml_str("image:\n  font: " + (dir.path / "none.ttf").string() + "\n");
    EXPECT_EQ(missing.image.font, std::string(DEFAULT_FONT_PATH));
}

TEST(Model, SaveWritesAtomicallyAndKeepsABackup) {
    TempDir dir;
    auto path = (dir.path / "config.yaml").string();
    std::ofstream(path) << "license: old\n";
    auto cfg = KoiConfig::from_yaml_str("license: new\n");
    cfg.save(path);
    EXPECT_EQ(read_file(path + ".backup"), "license: old\n");
    EXPECT_EQ(KoiConfig::from_yaml_str(read_file(path)).license, "new");
    for (const auto& entry : fs::directory_iterator(dir.path)) {
        EXPECT_EQ(entry.path().filename().string().find(".tmp-"), std::string::npos) << entry.path();
    }
}

TEST(Model, ExampleConfigReloadsToTheSameExport) {
    auto first = KoiConfig::from_yaml_str(read_file(kExample));
    auto second = KoiConfig::from_yaml_str(first.to_yaml_string());
    EXPECT_EQ(first.to_yaml_string(), second.to_yaml_string());
}

}  // namespace

// Ports of upstream cdd4160 tests (config/loader.rs, config/save.rs).
namespace {

std::filesystem::path fresh_dir(const std::string& tag) {
    auto dir = std::filesystem::temp_directory_path() /
               ("koipy-" + tag + "-" + std::to_string(::getpid()) + "-" + std::to_string(std::rand()));
    std::filesystem::create_directories(dir);
    return dir;
}

void put(const std::filesystem::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }

std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

TEST(ConfigSearch, UsesTheFirstDirectoryAndPropagatesErrors) {
    namespace fs = std::filesystem;
    const auto root = fresh_dir("search");
    const auto data = root / "data";
    fs::create_directories(data);
    const auto legacy = root / "config.yml";
    const auto primary = data / "config.yaml";
    auto load = [&] { return koipy::config::load_from_dirs({data.string(), root.string()}); };
    put(legacy, "{}");
    EXPECT_EQ(load().path, legacy.string());
    put(primary, "{}");
    EXPECT_EQ(load().path, primary.string());
    put(primary, "bot: [");
    EXPECT_THROW(load(), koipy::Error);
    fs::remove(primary);
    fs::create_directory(primary);
    try {
        load();
        ADD_FAILURE() << "a directory named config.yaml must be an error";
    } catch (const koipy::Error& e) {
        EXPECT_EQ(e.kind(), koipy::Error::Kind::ConfigPath);
    }
    fs::remove_all(root);
}

TEST(ConfigSave, BackupFailurePreservesConfigAndCleansStagingFile) {
    namespace fs = std::filesystem;
    const auto root = fresh_dir("backup");
    const auto path = root / "config.yaml";
    put(path, "original");
    fs::create_directory(root / "config.yaml.backup");
    EXPECT_THROW(koipy::config::write_config(path, "new"), koipy::Error);
    EXPECT_EQ(slurp(path), "original");
    std::size_t entries = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(root)) ++entries;
    EXPECT_EQ(entries, 2u) << "no staging file is left behind";
    fs::remove_all(root);
}

TEST(ConfigSave, WritesBackupAndPrivateFile) {
    namespace fs = std::filesystem;
    const auto root = fresh_dir("save");
    const auto path = root / "config.yaml";
    koipy::config::write_config(path, "first");
    EXPECT_FALSE(fs::exists(root / "config.yaml.backup"));
    koipy::config::write_config(path, "second");
    EXPECT_EQ(slurp(path), "second");
    EXPECT_EQ(slurp(root / "config.yaml.backup"), "first");
    EXPECT_EQ(fs::status(path).permissions() & fs::perms::all, fs::perms::owner_read | fs::perms::owner_write);
    fs::remove_all(root);
}

TEST(ConfigSave, InterruptedMountWriteRestoresPreviousBytes) {
    std::string data = "old";
    const int rc = koipy::config::detail::overwrite_with_rollback("new", "old", [&](std::string_view bytes) -> int {
        if (bytes == "new") {
            data[0] = bytes[0];
            return EIO;
        }
        data.assign(bytes);
        return 0;
    });
    EXPECT_EQ(rc, EIO);
    EXPECT_EQ(data, "old");
}

TEST(ConfigSave, MountedUpdatePreservesInodeAndRemovesOldTail) {
    namespace fs = std::filesystem;
    const auto root = fresh_dir("mount");
    const auto path = root / "config.yaml";
    const std::string original = "original: long value\n";
    put(path, original);
    struct stat before {};
    ASSERT_EQ(::stat(path.c_str(), &before), 0);
    const ino_t inode = before.st_ino;
    const int fd = ::open(path.c_str(), O_RDWR);
    ASSERT_GE(fd, 0);
    EXPECT_EQ(koipy::config::detail::update_mount(fd, "{}\n", original), 0);
    EXPECT_FALSE(koipy::config::detail::is_file_mount(path, fd));
    ::close(fd);
    EXPECT_EQ(slurp(path), "{}\n");
    struct stat st {};
    ::stat(path.c_str(), &st);
    EXPECT_EQ(st.st_ino, inode);
    fs::remove_all(root);
}
