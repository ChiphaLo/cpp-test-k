# koipy C++ 移植版（cpp-test-k）

这是 [koipy-org/koipy](https://github.com/koipy-org/koipy) 的 C++20 移植，基准是上游提交
`ff7198eb9476366313fc01cb491ee922e6b4c13d`（上游当时已是 Rust 重写版 3.0.0）。

已移植上游 `utils`（`koipy-core`）的大部分核心逻辑，以及 Telegram 机器人的命令层：
`koipy run` 能用 TDLib 登录机器人、接收命令并按上游规则回复。
测速任务的执行链路、回调页面、结果图片等尚未移植，见下文「尚未移植」。

## 已移植

| 上游（Rust） | C++ | 说明 |
| --- | --- | --- |
| `utils/src/subconvet/*`（订阅转换） | `src/subconvert/` | 各类分享链接、Surge/QX 风格行、Clash YAML 订阅；输出 ClashMeta YAML（PyYAML 风格 dumper）和 JSON |
| `utils/src/parser/*`（配置命令） | `src/parser/` | `/get` `/set` `/del` 路径命令、值类型推断、YAML 路径读写 |
| `utils/src/cleaner/mod.rs` | `src/cleaner/` | 命令参数、订阅地址提取、打码、订阅转换后端 URL、脱敏、路径校验 |
| `utils/src/safe/mod.rs` | `src/safe/` | age、Fernet、XOR、`sha256_32bytes` |
| `utils/src/config/` | `src/config/` | 完整配置模型、loader、重命名规则、重载钩子 |
| `utils/src/localization/` | `src/localization/` | 语言包加载与合并、颜色标签、Markdown 转 Telegram 实体（UTF-16 偏移） |
| `utils/src/types/`、`resolve.rs` | `src/types/`、`src/core/resolve.cpp` | 健康指标、测试项、订阅信息、缓存 |
| `utils/src/miaospeed/`（signature、types、transport、reverse 握手帧） | `src/miaospeed/` | 请求签名、请求/响应类型、DNS 注入、WebSocket 客户端（Boost.Beast） |
| `utils/src/collector` 的一部分 | `src/collector/` | 订阅下载（libcurl，50MB 上限）、`second_level_domain`、`parse_update_interval` |
| `bot/src/filters`、`command`、`query/callback_uri`、`keyboard` | `src/bot/` | 过滤器、命令解析与分发、管理员/用户/游客命令、回调 URI、键盘 |
| `bot/src/state.rs`、`ops.rs`、`queue/` 的删除队列 | `src/bot/` | 机器人状态、构建信息、内置语言包、限速计数、定时删除队列 |
| `bot/src/telegram`（grammers） | `src/telegram/` | Telegram 传输接口、更新循环、TDLib 适配器 |
| `app/src/main.rs` | `app/bot_main.cpp` | `koipy run` 启动入口 |

## 尚未移植

| 上游 | 说明 |
| --- | --- |
| `bot/src/query/`（回调页面：配置选择、规则选择、实时页、停止测速等） | 回调目前只应答、不翻页 |
| `bot/src/miaospeed/`、`backend/`、`background*.rs` | 测速任务的提交、执行、进度与结果发布；任务命令目前回复「任务执行链路尚未接入」 |
| `utils/src/miaospeed/reverse_pool.rs` | 反向连接池（握手帧已移植） |
| `utils/src/export/`、`utils/src/logo/` | 测试结果绘图 |
| `bot/src/cron.rs` 的编辑队列、`cache_invite.rs`、`webapi/`、`demo.rs` | 邀请测试、born、方案消息、Web 配置页等 |
| `utils/src/cleaner/clash.rs`、`result.rs`，`collector` 其余部分 | 结果整理、Clash 配置清洗、代理与站点探测 |
| `xtask/` | 上游构建脚本，这里由 CMake 替代 |

## 与上游的已知差异

- Telegram 客户端用 TDLib 代替 grammers。会话保存在 `数据目录/.tdlib/`；代理通过 TDLib 的 `addProxy` 设置，支持 socks5 和 http(s)。
- TDLib 没有上游的富文本消息，原本发富文本的地方改发纯文本备用内容和按钮。
- `/about` 的文字改写为介绍这个 C++ 移植。
- 小写转换用 Unicode 简单映射（C.UTF-8 的 `towlower`），少数需要多字符映射的字母与 Rust 不同。
- YAML 解析错误的具体文案与 serde_yaml 不同（只保证都会报错）；vmess JSON 解析失败时只有错误前缀相同。

## 构建

依赖：CMake ≥ 3.20、C++20 编译器（GCC 13 / Clang 18 已验证）、libyaml、nlohmann/json、OpenSSL 3、PCRE2、
Boost（头文件，Beast/Asio）、libcurl（可用 `-DKOIPY_WITH_CURL=OFF` 关闭）、GoogleTest（测试用）。

```bash
sudo apt-get install cmake ninja-build libyaml-dev nlohmann-json3-dev libssl-dev \
  libpcre2-dev libcurl4-openssl-dev libboost-dev libgtest-dev libgmock-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

运行机器人还需要 TDLib 1.8 的 `libtdjson`。它在运行时用 `dlopen` 加载，编译时不需要；
按 `--tdjson` 参数、`KOIPY_TDJSON` 环境变量、系统库路径的顺序查找。

选 TDLib 的理由：它是 Telegram 官方客户端库，和上游的 grammers 一样走 MTProto、用机器人 token 登录，
能按 id 读取和编辑消息、上传最大 2GB 的文件、使用代理；Bot API 封装库做不到按 id 读取消息。

## 命令行

```bash
koipy run -c config.yaml [--data-dir DIR] [--resources-dir DIR] [--tdjson PATH]
koipy run -c config.yaml --check-config   # 只校验配置并打印摘要
koipy run -c config.yaml --probe          # 登录后打印机器人身份并退出
koipy convert [-t ClashMeta|json] [--strict] [--key AGE-SECRET-KEY-...] [文件|URL|-]
koipy parse 'trojan://pw@example.com:443#name'
koipy yaml config.yaml '/set a.b 1' '/get a'
koipy site https://sub.example.com/api
koipy hide '连接 1.2.3.4 失败'
```

`run` 也读取 `KOIPY_CONFIG`、`KOIPY_DATA_DIR`、`KOIPY_RESOURCES_DIR`。收到 SIGINT/SIGTERM 时退出；
`/restart` 以退出码 0 结束，由外部的进程管理器重启，与上游一致。

## 测试与对照

`tests/golden/*.json` 里的用例由 `tools/rust-oracle`（直接调用上游 crate）生成期望结果，
C++ 测试逐条运行并要求结果一致。重新生成：

```bash
cargo build --release --manifest-path tools/rust-oracle/Cargo.toml
for f in tests/golden/*.json; do
  tools/rust-oracle/target/release/koipy-rust-oracle < "$f" > "$f.new" && mv "$f.new" "$f"
done
```

TDLib 适配器用脚本化的假 TDLib 测试（`tests/tdlib_test.cpp`），没有在测试里连接真实的 Telegram。
age 用例使用专门生成的测试密钥，不对应任何真实订阅。

## 许可

MIT，见 `LICENSE`。原项目版权归 koipy-org 及其贡献者。TDLib 采用 Boost Software License，运行时由用户自行提供。
