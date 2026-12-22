# koipy C++ 移植版（cpp-test-k）

这是 [koipy-org/koipy](https://github.com/koipy-org/koipy) 的 C++20 移植，对应上游 Rust 重写版的发行版本
3.0.2（提交 `d17d317`），并带上了之后滚动预览版到提交 `89bac28` 的改动，反向连接池的重写除外
（见「与上游的已知差异」）。最初的移植基准是提交 `ff7198eb9476366313fc01cb491ee922e6b4c13d`（3.0.0）。

已移植上游 `utils`（`koipy-core`）的大部分核心逻辑、Telegram 机器人的命令层，以及测速任务链路：
`koipy run` 能用 TDLib 登录机器人，接收命令，弹出后端、排序和测试项的选择按钮，
向 miaospeed 后端提交任务、显示进度（含实时进度图），并把结果以图片、视频或 JSON 文档发回。
反向连接池、邀请测试、访客内联、`/subinfo`、Web 配置页、出图性能统计和下载模块也已移植。上游除了构建脚本 `xtask/`（这里由 CMake 替代）之外，都已移植。

TDLib 适配器只在单元测试里对着假的传输层验证过，还没有连真实的 Telegram 测试。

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
| `bot/src/miaospeed/`（task_types、request builder、task builder、submit、service、client、progress） | `src/bot/` | 任务类型、请求构造、任务拆分、向后端提交、连接与停止、实时进度 |
| `bot/src/backend/`（executor、health、merge、results、geo） | `src/bot/` | 执行器、健康指标、多后端结果合并、拓扑入口/出口表 |
| `bot/src/command/impls/task.rs`、`/re` | `src/bot/commands/task.cpp` | 测速类命令的完整流程与重复上次任务 |
| `bot/src/telegram/callback.rs` 的任务页面 | `src/telegram/callback.cpp` | 后端单选/多选、排序、测试项选择与翻页、预设、实时开关、停止测速、重载配置 |
| `bot/src/query/`（selector、router、config_selector、guest_view、speed_controls、connections） | `src/bot/` | 回调 URI 路由、选择键盘、实时与停止按钮、连接表 |
| `bot/src/cron.rs` 的编辑队列和图片队列、`publishing.rs`、任务作业 | `src/bot/cron.cpp`、`publishing.cpp`、`job.cpp` | 进度编辑限速、结果发送、作业在工作线程运行，Telegram 调用回到主循环 |
| `bot/src/cache.rs` | `src/bot/cache.cpp` | 选择缓存、历史任务、订阅缓存 |
| `utils/src/cleaner/clash.rs`、`result.rs` | `src/cleaner/` | Clash 配置清洗、结果整理 |
| `utils/src/collector` 的 sub 与 netmetrics | `src/collector/` | 订阅收集、代理与站点探测 |
| `utils/src/export/`（canvas、font、koi_draw、pro、anime、metrics_draw、emoji、delivery 等） | `src/export/` | 结果图、多后端图、拓扑图、网络指标图、动画结果（FFmpeg 管道）、emoji 本地源、文件命名；用 FreeType 光栅化；PNG 编码移植自上游 png 0.18 与 fdeflate（输出与上游逐字节一致），解码用 libpng |
| `utils/src/logo/` | `src/export/logo*.cpp` | 各协议的后端图标与光栅化 |
| `utils/src/miaospeed/reverse_pool.rs` | `src/miaospeed/reverse_pool.cpp` | 反向连接池：TLS 监听、握手校验、连接池、控制链路扩容、按配置刷新端点 |
| `bot/src/miaospeed/realtime.rs`、`publishing.rs` 的出图 | `src/bot/realtime.cpp`、`publishing.cpp` | 任务结果发图片或视频、出图失败退回文字、测速中实时编辑进度图 |
| `app/src/main.rs` | `app/bot_main.cpp` | `koipy run` 启动入口 |
| `bot/src/command/impls/sub.rs` | `src/bot/commands/sub.cpp` | `/subinfo`（`/traffic`、`/流量查询`）、`/checkslave(s)` 后端健康检查 |
| `bot/src/command/impls/born.rs`、`schemes.rs` | `src/bot/commands/born.cpp`、`schemes.cpp` | 生成后端配置、`miaospeed://` 链接的解析与生成 |
| `bot/src/background.rs`、`background_tasks.rs` | `src/bot/background.cpp` | 后台定时任务：命令列表同步、黑名单刷新等 |
| `utils/src/collector/blacklist.rs` | `src/collector/blacklist.cpp` | 域名黑名单下载与匹配 |
| `bot/src/callbacks.rs` | `src/bot/callbacks.cpp` | 任务完成后的 HTTP 回调钩子 |
| `bot/src/cache_invite.rs`、`telegram/invite.rs` | `src/bot/invite.cpp`、`src/telegram/invite.cpp` | 邀请测试：邀请链接、受邀人提交订阅或文件、超时取消 |
| `bot/src/telegram/callback.rs` 的规则、配置编辑、语言、示例图片页面，`demo.rs` | `src/telegram/pages.cpp`、`src/bot/demo.cpp` | 规则菜单、配置编辑器（下一条消息作为新值）、语言切换、示例结果图 |
| `bot/src/command/impls/guest.rs`、`telegram/guest.rs` | `src/bot/guest.cpp`、`src/telegram/guest.cpp` | 访客内联流程：在机器人不在的群里 @ 机器人发起测试，在一条内联消息上选后端、排序、测试项，再显示进度和结果 |
| `bot/src/webapi/`（mod、auth、envelope） | `src/bot/webapi/` | Web 配置页：HTTP/HTTPS 服务（Boost.Beast、OpenSSL）、口令鉴权与失败锁定、CORS 与安全响应头、配置读取、校验、按路径修改与保存 |
| `bot/src/perf.rs` | `src/bot/perf.cpp` | 出图性能统计：耗时、线程 CPU 时间、内存峰值采样，在每个出图位置记一条 INFO 日志 |
| `utils/src/collector/download.rs` | `src/collector/download.cpp` | 通用文件下载（libcurl，跟随重定向，低速超时） |

## 尚未移植

| 上游 | 说明 |
| --- | --- |
| `xtask/` | 上游构建脚本，这里由 CMake 替代 |

## 与上游的已知差异

- Telegram 客户端用 TDLib 代替 grammers。会话保存在 `数据目录/.tdlib/`；代理通过 TDLib 的 `addProxy` 设置，支持 socks5 和 http(s)。
- TDLib 没有上游的富文本消息，原本发富文本的地方改发纯文本备用内容和按钮。
- `/about` 的文字改写为介绍这个 C++ 移植。
- 小写转换用 Unicode 简单映射（C.UTF-8 的 `towlower`），少数需要多字符映射的字母与 Rust 不同。
- YAML 中非字符串的键会被转成字符串。
- 发送消息的 30 秒超时和错误回调的 5 秒超时没有强制执行（传输层是阻塞调用）。
- 文件发送不支持话题（topic）选项；`protect_content` 已支持。
- 机器人主循环是单线程的（TDLib 客户端不是线程安全的）；测速作业在独立线程运行，需要调用 Telegram 时把操作交回主循环执行。
- 反向连接池的「代」编号来自进程级计数器，上游在注销后会从 1 重新计。
- 实时进度图通过主循环编辑任务消息；还没发出的旧图会被最新一张替换，不会排队。TDLib 把这条消息之后的文字编辑改成编辑图片说明（上游 MTProto 的 editMessage 自动如此）。
- TDLib 客户端记住的消息信息（发送时间、是否已换成图片）在 48 小时没用到后清掉，之后再查时间会重新请求 `getMessage`；超时请求迟到的应答和发送结果直接丢弃。这样长时间运行时内存不随发出的消息数增长。
- 私聊限流记录在超过限流间隔后会被清掉，上游会一直保留见过的每个私聊。
- 结果图与上游逐像素对照的用例都关掉了 emoji（时钟 emoji 随当前时间变化）。
- YAML 解析错误的具体文案与 serde_yaml 不同（只保证都会报错）；vmess JSON 解析失败时只有错误前缀相同。
- `/subinfo` 的订阅查询在工作线程运行；健康检查缓存用互斥锁保护。
- 后台任务用停止令牌结束；延迟测量用 TDLib 的 `pingProxy`。
- 任务回调钩子和后台作业要改消息时，把操作交回主循环执行。
- 邀请等待和「下一条消息作为输入」（配置编辑、新建规则）是会话状态，由定时器过期，不是上游的异步等待。
- Web API 登录失败按客户端地址计数；上游按「地址:端口」计数，换一个连接就重新计数，锁定不起作用。
- Web API 读取配置（`GET /api/config`、`/api/config/export`、按路径读取）时，bot token、api hash、订阅解密密钥和 Web API 口令，以及各后端（slaveConfig.slaves）的 token，都显示为 `***`；保存时收到 `***` 会保留原值。上游原样返回这些值。
- 任务的订阅地址只接受 http(s) 地址或节点链接，不读本地文件（同上游 32c8e73）；下载到的订阅正文也不会被当成文件路径打开。
- 退出时先取消运行中的测速任务并等待其结束，再销毁全局对象。
- 在 glibc 上把 malloc arena 数限制为 2（可用环境变量 MALLOC_ARENA_MAX 覆盖），避免每个任务线程各占一个 arena 导致常驻内存只涨不降。
- 从选择页发起的邀请不带话题（topic）。
- 访客流程用的 TDLib 接口（`updateNewGuestQuery`、`answerGuestQuery`、`editInlineMessage*`）取自 TDLib master，还没有在真实 TDLib 上跑过。访客回复的消息不在查询附带的引用里时，只能取回文字，取不到文件。
- 「选择完成」按钮（`/api/ok`）和上游一样走未知回调提示。
- Web 配置页用 Boost.Beast 和 OpenSSL 代替 hyper 和 rustls；每个连接有 30 秒读写超时，请求体上限 16 MiB。
- Web 配置页修改配置时等待编辑锁，上游用 `try_lock`，锁被占用时不等待，直接继续处理。
- 口令失败锁定按连接的「IP:端口」计数，和上游一样。
- 出图内存采样读 `/proc/self/statm`，只在 Linux 上有数据。
- 下载超时用 libcurl 的低速限制（20 秒内少于 1 字节即超时）实现。
- 反向连接池还是 3.0.2 的实现，没有同步预览版 `89bac28` 对连接池的重写（按后端分代管理空闲与借出连接、
  接收缓冲用背压和 10 秒停滞超时代替溢出即断开等）；同一提交里客户端一侧的改动（取用超时跟随调用方、
  反向后端的进度显示节流、按传输键诊断、请求版本补丁、只对就绪后端提示明文传输）已同步。
- 反向后端的进度显示在测速线程里同步执行，所以节流（每 250 毫秒最多一次，外加第一个和最后一个节点）
  期间到达的帧在显示结束后才读取；上游在显示期间继续读取帧。
- 连接后端失败时，各阶段（DNS lookup、TCP connect、HTTP CONNECT、TLS handshake、WebSocket handshake）的
  名称与上游一致，阶段后面的具体错误文字来自 Boost/OpenSSL，与 tungstenite 不同。

## 构建

依赖：CMake ≥ 3.20、C++20 编译器（GCC 13 / Clang 18 已验证）、libyaml、nlohmann/json、OpenSSL 3、PCRE2、
Boost（头文件，Beast/Asio）、libcurl（可用 `-DKOIPY_WITH_CURL=OFF` 关闭）、GoogleTest（测试用）。

在 Linux 上，libcurl 和 FreeType 默认在第一次用到时才加载（`dlopen` libcurl.so.4 / libfreetype.so.6），
启动时不再载入它们和它们依赖的约 30 个库；运行环境仍需装有这两个库。`-DKOIPY_LAZY_LIBS=OFF` 改回直接链接。

默认使用 PCRE2 解释器匹配，避免 JIT 路径在 Memcheck 下触发未初始化值告警。需要原生 JIT 时可显式设置 `-DKOIPY_PCRE2_JIT=ON`。正则执行错误不再当作无匹配；非法偏移或超限等错误会抛出带 PCRE2 错误码的异常。节点筛选先完成全部匹配再移动数据，匹配失败保留原节点并报告筛选失败。

直接 WebSocket 请求发送默认上限 30 秒，健康探测发送与接收共享响应预算；直连读取不接受超过截止时间的帧。任务取消会中断等待连接、重试、反向连接租借和直接读写。主机名由 4 个共享 DNS 工作线程解析，取消后调用方可提前返回，已发起的系统解析可能继续至完成。反向连接沿用异步入队发送。

```bash
sudo apt-get install cmake ninja-build libyaml-dev nlohmann-json3-dev libssl-dev \
  libpcre2-dev libcurl4-openssl-dev libboost-dev libgtest-dev libgmock-dev \
  libfreetype-dev libpng-dev zlib1g-dev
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

`run` 也读取 `KOIPY_CONFIG`、`KOIPY_DATA_DIR`、`KOIPY_RESOURCES_DIR`；没有给出 `-c` 时，先在数据目录、
再在 `KOIPY_CONFIG_FALLBACK_DIR` 里找配置文件。后端的 `proxy` 字段为这个后端设置 HTTP 代理，
没有设置时用 `KOIPY_HTTP_PROXY`。收到 SIGINT/SIGTERM 时退出；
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
