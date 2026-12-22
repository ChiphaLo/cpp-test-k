#pragma once

// Port of utils/src/config/model.rs: every configuration section with its
// defaults, validation and export rules.
//
// Field names keep upstream's spelling (camelCase, as in config.yaml), so the
// YAML keys and the C++ members read the same.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "koipy/serde.hpp"
#include "koipy/value.hpp"

namespace koipy::config {

inline constexpr std::string_view DEFAULT_SPEEDFILE =
    "https://dl.google.com/dl/android/studio/install/3.4.1.0/android-studio-ide-183.5522156-windows.exe";
inline constexpr std::string_view DEFAULT_UPLOAD_SPEEDFILE = "https://speed.cloudflare.com/__up";
inline constexpr std::string_view DEFAULT_PING_ADDRESS = "https://cp.cloudflare.com/generate_204";
inline constexpr std::string_view DEFAULT_FONT_PATH = "./resources/alibaba-Regular.otf";
inline constexpr std::string_view DEFAULT_GEOIP_PATH = "resources/scripts/geo/geoip.js";

inline constexpr std::string_view SORT_ORIGIN = "订阅原序";
inline constexpr std::string_view SORT_HTTP = "HTTP升序";
inline constexpr std::string_view SORT_HTTP_R = "HTTP降序";
inline constexpr std::string_view SORT_AVERAGE_SPEED = "平均速度升序";
inline constexpr std::string_view SORT_AVERAGE_SPEED_R = "平均速度降序";
inline constexpr std::string_view SORT_MAX_SPEED = "最大速度升序";
inline constexpr std::string_view SORT_MAX_SPEED_R = "最大速度降序";
inline constexpr std::string_view SORT_RTT = "RTT升序";
inline constexpr std::string_view SORT_RTT_R = "RTT降序";

/// Maps a sort name or short alias to its canonical sort order.
std::optional<std::string_view> sort_alias(std::string_view raw);

inline constexpr std::string_view SPEED_FORMAT_BYTE_BINARY = "byte/binary";
inline constexpr std::string_view SPEED_FORMAT_BYTE_DECIMAL = "byte/decimal";
inline constexpr std::string_view SPEED_FORMAT_BIT_BINARY = "bit/binary";
inline constexpr std::string_view SPEED_FORMAT_BIT_DECIMAL = "bit/decimal";

/// Parses the speed display format (unknown → byte/decimal).
std::string_view speed_format_from_str(std::string_view raw);

inline constexpr std::string_view SCRIPT_TYPE_CPYTHON = "cpython";
inline constexpr std::string_view SCRIPT_TYPE_GOJAJS = "gojajs";
inline constexpr std::string_view SCRIPT_TYPE_GOFUNC = "gofunc";

inline constexpr std::string_view LOG_DISABLE = "DISABLE";
inline constexpr std::string_view LOG_DEBUG = "DEBUG";
inline constexpr std::string_view LOG_INFO = "INFO";
inline constexpr std::string_view LOG_WARNING = "WARNING";
inline constexpr std::string_view LOG_ERROR = "ERROR";
inline constexpr std::string_view LOG_CRITICAL = "CRITICAL";

bool is_valid_log_level(std::string_view level);
/// Numeric severity (DISABLE is +infinity); nullopt for unknown levels.
std::optional<double> log_level_no(std::string_view level);

#define KOIPY_SERDE_NAME(Name) static constexpr const char* serde_name = #Name

struct CoreCfg {
    KOIPY_SERDE_NAME(CoreCfg);
    std::optional<std::string> vendor;
    std::optional<std::string> path;
    template <class V>
    void serde_fields(V& v) {
        v("vendor", vendor);
        v("path", path);
    }
};

struct ClashCfg {
    KOIPY_SERDE_NAME(ClashCfg);
    std::optional<std::string> vendor = "clash";
    std::optional<std::string> path;
    std::optional<std::string> branch = "origin";
    template <class V>
    void serde_fields(V& v) {
        v("vendor", vendor);
        v("path", path);
        v("branch", branch);
    }
};

struct MihomoCfg {
    KOIPY_SERDE_NAME(MihomoCfg);
    std::optional<std::string> vendor = "clash";
    std::optional<std::string> path;
    std::optional<std::string> branch = "meta";
    template <class V>
    void serde_fields(V& v) {
        v("vendor", vendor);
        v("path", path);
        v("branch", branch);
    }
};

struct FullTCoreCfg {
    KOIPY_SERDE_NAME(FullTCoreCfg);
    std::optional<std::string> vendor = "fulltcore";
    std::optional<std::string> path;
    std::optional<std::string> buildtoken =
        "c7004ded9db897e538405c67e50e0ef0c3dbad717e67a92d02f6ebcfd1022a5ad1d2c4419541f538ff623051759ec000d2f426e03f970"
        "9a6608570c5b9141a6b";
    template <class V>
    void serde_fields(V& v) {
        v("vendor", vendor);
        v("path", path);
        v("buildtoken", buildtoken);
    }
};

struct SubConverterTemplateCfg {
    KOIPY_SERDE_NAME(SubConverterTemplateCfg);
    std::string backend;
    template <class V>
    void serde_fields(V& v) {
        v("backend", backend);
    }
};

struct SubConverterCfg {
    KOIPY_SERDE_NAME(SubConverterCfg);
    bool enable = false;
    std::string mode = "builtin";
    SubConverterTemplateCfg template_;
    /// Free-form defaults; an empty mapping when unset.
    Value defaults = Value::object();

    /// True when the built-in converter is selected.
    bool islocal() const;

    /// serde_yaml::from_value. Throws serde::DeError on a wrong field type.
    static SubConverterCfg from_value(const Value& value);

    template <class V>
    void serde_fields(V& v) {
        v("enable", enable);
        v("mode", mode);
        v("template", template_);
        v("defaults", defaults);
    }
};

struct AgeCfg {
    KOIPY_SERDE_NAME(AgeCfg);
    bool enable = false;
    std::string secretKey;
    std::string publicKey;
    std::string publicKeyHeader = "X-Age-Public-Key";

    /// Trims surrounding whitespace from the age secret key.
    std::string effective_secret_key() const;

    template <class V>
    void serde_fields(V& v) {
        v("enable", enable);
        v("secretKey", secretKey);
        v("publicKey", publicKey);
        v("publicKeyHeader", publicKeyHeader);
    }
};

struct SubscriptionCfg {
    KOIPY_SERDE_NAME(SubscriptionCfg);
    AgeCfg age;
    template <class V>
    void serde_fields(V& v) {
        v("age", age);
    }
};

struct Command {
    KOIPY_SERDE_NAME(Command);
    std::string name;
    std::string title;
    bool pin = false;
    std::optional<std::string> rule;
    std::string text;
    bool enable = true;
    bool attachToInvite = true;
    template <class V>
    void serde_fields(V& v) {
        v("name", name);
        v("title", title);
        v("pin", pin);
        v("rule", rule);
        v("text", text);
        v("enable", enable);
        v("attachToInvite", attachToInvite);
    }
};

struct BotCfg {
    KOIPY_SERDE_NAME(BotCfg);
    std::optional<std::int64_t> api_id;
    std::optional<std::string> api_hash;
    std::optional<std::string> bot_token;
    std::optional<std::string> proxy;
    std::int64_t cacheTime = 60;
    double echoLimit = 0.8;
    bool ipv6 = false;
    bool antiGroup = false;
    bool strictMode = false;
    bool bypassMode = false;
    bool autoResetCommands = false;
    std::optional<std::string> parseMode;
    std::vector<Value> inviteGroup;
    std::optional<std::vector<Value>> inviteBlacklistURL;
    std::optional<std::vector<Value>> inviteBlacklistDomain;
    std::vector<Command> commands;
    template <class V>
    void serde_fields(V& v) {
        v("api_id", api_id);
        v("api_hash", api_hash);
        v("bot_token", bot_token);
        v("proxy", proxy);
        v("cacheTime", cacheTime);
        v("echoLimit", echoLimit);
        v("ipv6", ipv6);
        v("antiGroup", antiGroup);
        v("strictMode", strictMode);
        v("bypassMode", bypassMode);
        v("autoResetCommands", autoResetCommands);
        v("parseMode", parseMode);
        v("inviteGroup", inviteGroup);
        v("inviteBlacklistURL", inviteBlacklistURL);
        v("inviteBlacklistDomain", inviteBlacklistDomain);
        v("commands", commands);
    }
};

struct RuntimeCfg {
    KOIPY_SERDE_NAME(RuntimeCfg);
    std::optional<std::string> pingURL = "https://www.gstatic.com/generate_204";
    std::optional<std::vector<std::string>> speedFiles = std::vector<std::string>{std::string(DEFAULT_SPEEDFILE)};
    std::optional<std::int64_t> speedNodes = 300;
    std::optional<std::int64_t> speedThreads = 4;
    std::optional<bool> ipstack = true;
    std::optional<std::int64_t> duration = 10;
    std::optional<bool> entrance = true;
    std::optional<std::string> includeFilter = std::string();
    std::optional<std::string> excludeFilter = std::string();
    std::optional<std::string> sort = std::string(SORT_ORIGIN);
    std::optional<std::string> output;
    std::optional<bool> realtime;
    std::optional<bool> disableSubCvt = false;
    std::optional<bool> protectContent = false;
    std::optional<bool> enableDNSInject = false;

    /// Formats runtime settings while masking the requested fields.
    std::string to_display(const std::vector<std::string>& masked) const;
    /// An all-None set of runtime overrides for a rule.
    static RuntimeCfg null();

    template <class V>
    void serde_fields(V& v) {
        v("pingURL", pingURL);
        v("speedFiles", speedFiles);
        v("speedNodes", speedNodes);
        v("speedThreads", speedThreads);
        v("ipstack", ipstack);
        v("duration", duration);
        v("entrance", entrance);
        v("includeFilter", includeFilter);
        v("excludeFilter", excludeFilter);
        v("sort", sort);
        v("output", output);
        v("realtime", realtime);
        v("disableSubCvt", disableSubCvt);
        v("protectContent", protectContent);
        v("enableDNSInject", enableDNSInject);
    }
};

void de_color_label(const Value& v, double& out);
void de_color_alpha(const Value& v, std::int64_t& out);

struct Color {
    KOIPY_SERDE_NAME(Color);
    double label = 0.0;
    std::string name;
    std::string value = "#ffffff";
    std::int64_t alpha = 255;
    std::string end_color = "#ffffff";

    static Color with(std::string value, std::string end_color = "#ffffff", std::int64_t alpha = 255) {
        Color c;
        c.value = std::move(value);
        c.end_color = std::move(end_color);
        c.alpha = alpha;
        return c;
    }

    template <class V>
    void serde_fields(V& v) {
        v.custom("label", label, &de_color_label);
        v("name", name);
        v("value", value);
        v.custom("alpha", alpha, &de_color_alpha);
        v("end_color", end_color);
    }
};

struct BackGroundColor {
    KOIPY_SERDE_NAME(BackGroundColor);
    Color script;
    Color inbound;
    Color outbound;
    Color speed;
    Color speedTitle = Color::with("#EAEAEA");
    Color scriptTitle = Color::with("#EAEAEA");
    Color topoTitle = Color::with("#EAEAEA");
    template <class V>
    void serde_fields(V& v) {
        v("script", script);
        v("inbound", inbound);
        v("outbound", outbound);
        v("speed", speed);
        v("speedTitle", speedTitle);
        v("scriptTitle", scriptTitle);
        v("topoTitle", topoTitle);
    }
};

struct ColorCfg {
    KOIPY_SERDE_NAME(ColorCfg);
    std::vector<Color> speed;
    std::vector<Color> delay;
    std::vector<Color> outColor;
    Color yes = Color::with("#bee47e", "#bee47e");
    Color no = Color::with("#ee6b73", "#ee6b73");
    Color na = Color::with("#8d8b8e", "#8d8b8e");
    Color wait = Color::with("#dcc7e1", "#dcc7e1");
    Color ipriskLow;
    Color ipriskMedium;
    Color ipriskHigh;
    Color ipriskVeryHigh;
    Color warn = Color::with("#fcc43c", "#fcc43c");
    BackGroundColor background;
    Color xline = Color::with("#E1E1E1");
    Color yline = Color::with("#EAEAEA");
    Color font = Color::with("#000000");
    template <class V>
    void serde_fields(V& v) {
        v("speed", speed);
        v("delay", delay);
        v("outColor", outColor);
        v("yes", yes);
        v("no", no);
        v("na", na);
        v("wait", wait);
        v("ipriskLow", ipriskLow);
        v("ipriskMedium", ipriskMedium);
        v("ipriskHigh", ipriskHigh);
        v("ipriskVeryHigh", ipriskVeryHigh);
        v("warn", warn);
        v("background", background);
        v("xline", xline);
        v("yline", yline);
        v("font", font);
    }
};

struct WmCfg {
    KOIPY_SERDE_NAME(WmCfg);
    bool enable = false;
    std::string text = "只是一个水印";
    Color color = Color::with("#000000", "#ffffff", 16);
    std::int64_t alpha = 16;
    std::int64_t size = 64;
    double angle = -16.0;
    std::int64_t row_spacing = 1;
    std::int64_t start_y = 0;
    bool shadow = false;
    bool trace = false;
    template <class V>
    void serde_fields(V& v) {
        v("enable", enable);
        v("text", text);
        v("color", color);
        v("alpha", alpha);
        v("size", size);
        v("angle", angle);
        v("row_spacing", row_spacing);
        v("start_y", start_y);
        v("shadow", shadow);
        v("trace", trace);
    }
};

struct EmojiCfg {
    KOIPY_SERDE_NAME(EmojiCfg);
    bool enable = true;
    std::string source = "TwemojiLocalSource";
    template <class V>
    void serde_fields(V& v) {
        v("enable", enable);
        v("source", source);
    }
};

struct Pixel {
    KOIPY_SERDE_NAME(Pixel);
    std::int64_t width = 2500;
    std::int64_t height = 3500;

    /// Parses "WxH", keeping the defaults for invalid or non-positive parts.
    static Pixel from_threshold(std::string_view raw);

    template <class V>
    void serde_fields(V& v) {
        v("width", width);
        v("height", height);
    }
};

struct ImageCfg {
    KOIPY_SERDE_NAME(ImageCfg);
    std::string title = "Koipy";
    bool logo = true;
    std::string speedFormat = std::string(SPEED_FORMAT_BYTE_DECIMAL);
    std::string pixelThreshold = "2500x3500";
    std::string font = std::string(DEFAULT_FONT_PATH);
    EmojiCfg emoji;
    bool speedEndColorSwitch = false;
    bool endColorsSwitch = false;
    bool compress = false;
    bool invert = false;
    bool save = true;
    std::uint32_t cornerRadius = 24;
    /// Enable render memory sampling (omitted from output when false).
    bool memoryMonitor = false;
    bool showUnsafeTips = true;
    std::optional<ColorCfg> color = ColorCfg{};
    WmCfg watermark;

    /// Selects a fallback font when the configured font file is missing.
    void apply_font_fallback(const Value& normalized);

    template <class V>
    void serde_fields(V& v) {
        v("title", title);
        v("logo", logo);
        v("speedFormat", speedFormat);
        v("pixelThreshold", pixelThreshold);
        v("font", font);
        v("emoji", emoji);
        v("speedEndColorSwitch", speedEndColorSwitch);
        v("endColorsSwitch", endColorsSwitch);
        v("compress", compress);
        v("invert", invert);
        v("save", save);
        v("cornerRadius", cornerRadius);
        v.skip_if_false("memoryMonitor", memoryMonitor);
        v("showUnsafeTips", showUnsafeTips);
        v("color", color);
        v("watermark", watermark);
    }
};

struct SlaveOption {
    KOIPY_SERDE_NAME(SlaveOption);
    std::int64_t downloadDuration = 8;
    std::int64_t downloadThreading = 4;
    std::int64_t pingAverageOver = 5;
    std::int64_t taskRetry = 3;
    std::string downloadURL = std::string(DEFAULT_SPEEDFILE);
    std::string pingAddress = std::string(DEFAULT_PING_ADDRESS);
    std::string stunURL = "udp://stunserver2025.stunprotocol.org:3478";
    std::int64_t taskTimeout = 5000;
    std::vector<std::string> dnsServer;
    std::int64_t apiVersion = 1;
    std::string uploadURL = std::string(DEFAULT_UPLOAD_SPEEDFILE);
    std::int64_t uploadDuration = 8;
    std::int64_t uploadThreading = 4;

    bool operator==(const SlaveOption&) const = default;

    template <class V>
    void serde_fields(V& v) {
        v("downloadDuration", downloadDuration);
        v("downloadThreading", downloadThreading);
        v("pingAverageOver", pingAverageOver);
        v("taskRetry", taskRetry);
        v("downloadURL", downloadURL);
        v("pingAddress", pingAddress);
        v("stunURL", stunURL);
        v("taskTimeout", taskTimeout);
        v("dnsServer", dnsServer);
        v("apiVersion", apiVersion);
        v("uploadURL", uploadURL);
        v("uploadDuration", uploadDuration);
        v("uploadThreading", uploadThreading);
    }
};

struct MiaoSpeedSlave {
    KOIPY_SERDE_NAME(MiaoSpeedSlave);
    std::optional<std::string> id;
    std::string comment;
    bool hidden = false;
    std::optional<std::string> token;
    std::optional<std::string> type = "miaospeed";
    std::optional<std::string> address;
    std::optional<std::string> proxy;
    bool skipCertVerify = true;
    bool tls = true;
    bool mtls = false;
    std::string clientCertFile;
    std::string clientKeyFile;
    std::string caCertFile;
    std::optional<std::string> invoker;
    std::optional<std::string> buildtoken;
    std::optional<std::string> path;
    bool reverse = false;
    std::string reverseListen;
    bool reverseTLS = false;
    std::string reverseCertFile;
    std::string reverseKeyFile;
    SlaveOption option;

    bool operator==(const MiaoSpeedSlave&) const = default;

    bool is_reverse() const { return reverse; }
    /// Identifies this backend's transport: id, else comment, trimmed.
    std::string transport_key() const;
    /// True when the backend needs a transport security warning.
    bool is_unsafe() const;
    /// True when the required connection settings are present.
    bool ready() const;

    template <class V>
    void serde_fields(V& v) {
        v("id", id);
        v("comment", comment);
        v("hidden", hidden);
        v("token", token);
        v("type", type);
        v("address", address);
        v("proxy", proxy);
        v("skipCertVerify", skipCertVerify);
        v("tls", tls);
        v("mtls", mtls);
        v("clientCertFile", clientCertFile);
        v("clientKeyFile", clientKeyFile);
        v("caCertFile", caCertFile);
        v("invoker", invoker);
        v("buildtoken", buildtoken);
        v("path", path);
        v("reverse", reverse);
        v("reverseListen", reverseListen);
        v("reverseTLS", reverseTLS);
        v("reverseCertFile", reverseCertFile);
        v("reverseKeyFile", reverseKeyFile);
        v("option", option);
    }
};

struct AiohttpWsSlave {
    KOIPY_SERDE_NAME(AiohttpWsSlave);
    std::optional<std::string> id;
    std::string comment;
    bool hidden = false;
    std::optional<std::string> token;
    std::optional<std::string> type = "websocket";
    std::optional<std::string> address;
    std::optional<std::string> proxy;
    std::string path = "/";
    /// Backend options exported as an empty object.
    Value option = Value::object();

    template <class V>
    void serde_fields(V& v) {
        v("id", id);
        v("comment", comment);
        v("hidden", hidden);
        v("token", token);
        v("type", type);
        v("address", address);
        v("proxy", proxy);
        v("path", path);
        v("option", option);
    }
};

struct HealtCheckCfg {
    KOIPY_SERDE_NAME(HealtCheckCfg);
    std::int64_t numSamples = 10;
    std::int64_t concurrency = 16;
    std::int64_t sampleInterval = 100;
    std::int64_t connectTimeout = 3000;
    std::int64_t pingTimeout = 10000;
    std::int64_t pingRetries = 1;
    std::int64_t maxConsecutiveFailures = 3;
    std::int64_t cacheTime = 60;
    std::int64_t failureThreshold = 2;
    std::string showStatusStyle = "default";
    bool autoHideOnFailure = false;
    template <class V>
    void serde_fields(V& v) {
        v("numSamples", numSamples);
        v("concurrency", concurrency);
        v("sampleInterval", sampleInterval);
        v("connectTimeout", connectTimeout);
        v("pingTimeout", pingTimeout);
        v("pingRetries", pingRetries);
        v("maxConsecutiveFailures", maxConsecutiveFailures);
        v("cacheTime", cacheTime);
        v("failureThreshold", failureThreshold);
        v("showStatusStyle", showStatusStyle);
        v("autoHideOnFailure", autoHideOnFailure);
    }
};

/// Backend settings parsed according to the transport type.
using ParsedSlave = std::variant<MiaoSpeedSlave, AiohttpWsSlave>;

struct SlaveConfig {
    KOIPY_SERDE_NAME(SlaveConfig);
    HealtCheckCfg healthCheck;
    bool showID = true;
    std::optional<std::vector<Value>> slaves;
    std::string speedScheduling = "pipeline";
    bool geoClustering = true;

    /// The configured backends in parsed form (merged by id and type).
    std::vector<ParsedSlave> parsed_slaves() const;

    template <class V>
    void serde_fields(V& v) {
        v("healthCheck", healthCheck);
        v("showID", showID);
        v("slaves", slaves);
        v("speedScheduling", speedScheduling);
        v("geoClustering", geoClustering);
    }
};

struct Script {
    KOIPY_SERDE_NAME(Script);
    std::string type = std::string(SCRIPT_TYPE_GOJAJS);
    std::string name;
    std::int64_t rank = 0;
    std::string content;

    bool operator==(const Script&) const = default;

    template <class V>
    void serde_fields(V& v) {
        v("type", type);
        v("name", name);
        v("rank", rank);
        v("content", content);
    }
};

struct ScriptCfg {
    KOIPY_SERDE_NAME(ScriptCfg);
    std::vector<Script> scripts;
    template <class V>
    void serde_fields(V& v) {
        v("scripts", scripts);
    }
};

struct Rule {
    KOIPY_SERDE_NAME(Rule);
    std::optional<std::string> name;
    std::optional<std::string> url;
    std::vector<std::string> script;
    std::vector<std::string> slaveid;
    std::optional<Value> runtime;
    std::optional<std::int64_t> owner;
    template <class V>
    void serde_fields(V& v) {
        v("name", name);
        v("url", url);
        v("script", script);
        v("slaveid", slaveid);
        v("runtime", runtime);
        v("owner", owner);
    }
};

struct TranslationCfg {
    KOIPY_SERDE_NAME(TranslationCfg);
    std::string lang = "zh_CN";
    std::map<std::string, std::string> resources;
    template <class V>
    void serde_fields(V& v) {
        v("lang", lang);
        v("resources", resources);
    }
};

struct NetworkCfg {
    KOIPY_SERDE_NAME(NetworkCfg);
    std::optional<std::string> socks5Proxy;
    std::optional<std::string> httpProxy;
    std::optional<std::string> userAgent;
    template <class V>
    void serde_fields(V& v) {
        v("socks5Proxy", socks5Proxy);
        v("httpProxy", httpProxy);
        v("userAgent", userAgent);
    }
};

struct WebApiCfg {
    KOIPY_SERDE_NAME(WebApiCfg);
    bool enable = false;
    std::string address = "127.0.0.1:8899";
    std::string password;
    bool tls = false;
    std::string tlsCertFile;
    std::string tlsKeyFile;
    std::vector<std::string> allowOrigins = {"http://127.0.0.1:8899", "http://localhost:8899",
                                             "https://127.0.0.1:8899", "https://localhost:8899"};

    /// Normalizes older Web API field names (host/port/authToken/https/...).
    void apply_legacy_keys(const Value& normalized);

    template <class V>
    void serde_fields(V& v) {
        v("enable", enable);
        v("address", address);
        v("password", password);
        v("tls", tls);
        v("tlsCertFile", tlsCertFile);
        v("tlsKeyFile", tlsKeyFile);
        v("allowOrigins", allowOrigins);
    }
};

struct CallbackCfg {
    KOIPY_SERDE_NAME(CallbackCfg);
    std::string onPreSend;
    std::string onMessage;
    std::string onResult;
    template <class V>
    void serde_fields(V& v) {
        v("onPreSend", onPreSend);
        v("onMessage", onMessage);
        v("onResult", onResult);
    }
};

struct UserbotCfg {
    KOIPY_SERDE_NAME(UserbotCfg);
    bool enable = false;
    std::optional<std::int64_t> uid;
    std::vector<std::int64_t> whitelist;
    template <class V>
    void serde_fields(V& v) {
        v("enable", enable);
        v("uid", uid);
        v("whitelist", whitelist);
    }
};

struct KoiConfig {
    KOIPY_SERDE_NAME(KoiConfig);
    std::string license;
    std::vector<Value> admin;
    std::vector<Value> user;
    NetworkCfg network;
    WebApiCfg webapi;
    BotCfg bot;
    SubscriptionCfg subscription;
    SubConverterCfg subconverter;
    RuntimeCfg runtime;
    SlaveConfig slaveConfig;
    TranslationCfg translation;
    /// Settings for configured test scripts (None after safe_copy()).
    std::optional<ScriptCfg> scriptConfig = ScriptCfg{};
    ImageCfg image;
    std::vector<Rule> rules;
    std::string log_level = std::string(LOG_INFO);
    CallbackCfg callbacks;
    /// Raw settings retained for configuration edits (not serialized).
    std::optional<Value> raw_config;

    /// Parses bot configuration from YAML text. Throws koipy::Error.
    static KoiConfig from_yaml_str(std::string_view text);
    /// Parses a named YAML source; parse errors carry the location and a snippet.
    static KoiConfig from_yaml_str_named(std::string_view text, const std::string& source);
    /// Loads from an already parsed YAML value.
    static KoiConfig from_raw_value(const Value& raw);

    /// The scripts in effect (empty after safe_copy()).
    const std::vector<Script>& scripts() const;

    /// Exports the configuration as a structured value.
    Value to_dict_value(bool retain_raw) const;
    std::string to_yaml_string() const { return to_yaml_string_with(true, true); }
    std::string to_yaml_string_with(bool retain_raw, bool remove_none) const;
    /// Compact, ASCII-escaped JSON export.
    std::string to_json_string() const { return to_json_string_with(true, true); }
    std::string to_json_string_with(bool retain_raw, bool remove_none) const;

    /// Applies a partial update (deep merge; slaves merged by id and type).
    void apply_patch(const Value& patch);
    /// Redacts secrets for API and callback use while keeping the license.
    KoiConfig safe_copy() const;
    /// Saves the configuration with a backup of the previous contents (see config/save.hpp).
    void save(const std::string& path) const;

    template <class V>
    void serde_fields(V& v) {
        v("license", license);
        v("admin", admin);
        v("user", user);
        v("network", network);
        v("webapi", webapi);
        v("bot", bot);
        v("subscription", subscription);
        v("subconverter", subconverter);
        v("runtime", runtime);
        v("slaveConfig", slaveConfig);
        v("translation", translation);
        v("scriptConfig", scriptConfig);
        v("image", image);
        v("rules", rules);
        v("log_level", log_level);
        v("callbacks", callbacks);
    }

private:
    void post_load(const Value& normalized);
};

/// The administrator IDs as strings (numbers and strings; other entries skipped).
std::vector<std::string> admin_ids(const std::vector<Value>& values);

#undef KOIPY_SERDE_NAME

}  // namespace koipy::config
