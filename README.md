# koipy C++ 移植版（cpp-test-k）

这是 [koipy-org/koipy](https://github.com/koipy-org/koipy) 的 C++20 移植，基准是上游提交
`ff7198eb9476366313fc01cb491ee922e6b4c13d`（上游当时已是 Rust 重写版 3.0.0）。

目前移植的是上游 `utils`（`koipy-core`）里**不依赖 Telegram 和网络后端的核心逻辑**，并配了一个命令行工具。
Telegram 机器人本体、图片导出、miaospeed 后端通信等尚未移植，见下文「尚未移植」。

## 已移植

| 上游（Rust） | C++ | 说明 |
| --- | --- | --- |
| `utils/src/subconvet/*`（订阅转换） | `src/subconvert/` | ss / ssr / vmess / vless / trojan / hysteria / hysteria2 / tuic / anytls / socks / http / wireguard 等分享链接，Surge/QX 风格行，Clash YAML 订阅；输出 ClashMeta YAML（PyYAML 风格 dumper 完整移植）和 JSON |
| `utils/src/parser/*`（配置命令） | `src/parser/` | `/get` `/set` `/del` 路径命令、值类型推断、YAML 路径读写 |
| `utils/src/cleaner/mod.rs` | `src/cleaner/` | 命令参数解析、订阅地址提取、站点名打码、订阅转换后端 URL 模板、地址脱敏、路径校验 |
| `utils/src/safe/mod.rs` | `src/safe/` | age（X25519、ASCII armor）解密、Fernet 解密、XOR、`sha256_32bytes` |
| `utils/src/miaospeed/signature.rs` 的 `hash_ms` | `src/miaospeed/` | 请求摘要算法 |
| `utils/src/config/model.rs` 的一部分 | `src/config/` | 排序常量与别名、`SubConverterCfg` |
| `utils/src/collector` 的一部分 | `src/collector/` | 订阅下载（libcurl，含 50MB 上限）、`second_level_domain`、`parse_update_interval` |

## 尚未移植

| 上游 | 规模（含测试，行） | 原因 |
| --- | --- | --- |
| `bot/`（Telegram 机器人：命令、回调、队列、缓存、定时任务、webapi） | 约 31,000 | 依赖 grammers（MTProto）和大量异步运行时代码；C++ 侧需要另选 MTProto 库（如 TDLib），工作量大，未在本次完成 |
| `utils/src/miaospeed/`（types、transport、reverse、reverse_pool） | 约 5,000 | WebSocket 测速后端协议与反向连接池；只移植了签名摘要 |
| `utils/src/export/`、`utils/src/logo/` | 约 7,300 | 测试结果绘图（字体、emoji 图片） |
| `utils/src/localization/` | 约 1,800 | 多语言文案 |
| `utils/src/config/` 其余部分（完整配置模型、loader、rename、hooks） | 约 2,000 | 只移植了已移植模块用到的部分 |
| `utils/src/cleaner/clash.rs`、`result.rs` | 约 1,100 | 结果整理与 Clash 配置清洗，依赖未移植的类型 |
| `utils/src/collector` 其余部分（代理、黑名单、网络测量、站点标题） | 约 900 | |
| `utils/src/types/`、`tls.rs`、`resolve.rs` | 约 1,900 | |
| `xtask/`、`app/` | 约 2,500 | 上游构建脚本与启动入口；这里由 CMake 和 `koipy` 命令行替代 |

按行数算，已移植部分约占上游的一成，但覆盖了订阅解析/转换、配置命令和加解密这些可离线验证的核心功能。

## 与上游的已知差异

- 大小写转换只处理 ASCII（上游用 Unicode `to_lowercase`/`to_uppercase`），只影响含非 ASCII 字母的模式名、排序名、密钥等少见输入。
- YAML 由 yaml-cpp 解析，按 serde_yaml 0.9 的规则解析标量；**非字符串的映射键会变成字符串**，YAML 解析错误的具体文案与 serde_yaml 不同（只保证都会报错）。
- vmess 链接里 JSON 解析失败时，错误前缀相同（`invalid vmess json:`），后面的细节文案不同。
- `YamlPathHandler::to_yaml`（上游用 `serde_yaml::to_string`）未移植；命令行 `koipy yaml` 用 PyYAML 风格的 dumper 输出。

## 构建

依赖：CMake ≥ 3.20、C++20 编译器（GCC 13 / Clang 18 已验证）、yaml-cpp、nlohmann/json、OpenSSL 3、PCRE2、libcurl（可用 `-DKOIPY_WITH_CURL=OFF` 关闭）、GoogleTest（测试用）。

```bash
sudo apt-get install cmake ninja-build libyaml-cpp-dev nlohmann-json3-dev libssl-dev \
  libpcre2-dev libcurl4-openssl-dev libgtest-dev libgmock-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

选库理由：PCRE2 开启 UTF/UCP 后与 Rust `regex` 的 Unicode 语义最接近；nlohmann `ordered_json` 对应上游的 `serde_json`（`preserve_order`）和 `serde_yaml::Mapping` 的插入顺序；OpenSSL 3 提供 X25519、HKDF、ChaCha20-Poly1305、AES-CBC、SHA 系列。

## 命令行

```bash
koipy convert [-t ClashMeta|json] [--strict] [--key AGE-SECRET-KEY-...] [文件|URL|-]
koipy parse 'trojan://pw@example.com:443#name'
koipy yaml config.yaml '/set a.b 1' '/get a'
koipy site https://sub.example.com/api
koipy hide '连接 1.2.3.4 失败'
```

## 测试与对照

`tests/golden/*.json` 里有 495 条用例，每条的期望结果都由 `tools/rust-oracle`（直接调用上游 `koipy-core`）生成；
C++ 测试逐条运行并要求结果一致。重新生成：

```bash
cargo build --release --manifest-path tools/rust-oracle/Cargo.toml
for f in tests/golden/*.json; do
  tools/rust-oracle/target/release/koipy-rust-oracle < "$f" > "$f.new" && mv "$f.new" "$f"
done
```

其中 age 用例使用的是专门生成的测试密钥，不对应任何真实订阅。

## 许可

MIT，见 `LICENSE`。原项目版权归 koipy-org 及其贡献者。
