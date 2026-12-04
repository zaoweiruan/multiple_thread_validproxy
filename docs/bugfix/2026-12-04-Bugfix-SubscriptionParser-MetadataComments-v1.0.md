# Bugfix 2026-12-04 订阅解析：`//` 元数据注释误判明文 / 污染 base64 解码 v1.0

- **文档编号**: `2026-12-04-Bugfix-SubscriptionParser-MetadataComments`
- **类型**: bugfix
- **模块**: `update::SubscriptionParser`
- **日期**: 2026-12-04
- **状态**: 📝 fixed（验证见 §4）
- **关联**: `docs/specs/2026-12-02-Spec-ImportProxiesFromFileTask-v1.3.md`

## 1. 现象

用户报告以下两个订阅文件"无法导入代理"，怀疑与文件开头的注释有关：

- `https://raw.githubusercontent.com/3000S-HTTP/sNSub/main/output/best59_base64.txt`
- `https://raw.githubusercontent.com/4n0nymou3/multi-proxy-config-fetcher/refs/heads/main/configs/proxy_configs.txt`

实测（2026-12-04，下载到 `temp/` 后走"从文件导入代理"）：

| 文件 | 真实格式 | 新服务导入结果 |
|------|----------|----------------|
| `best59_base64.txt` | 单行 base64；解码后 59 行（58 ss + 1 vless） | total 59 / success 49 / skipped 10（文件内自身重复） |
| `proxy_configs.txt` | 明文；开头 5 行 `//profile-*` 注释，后 710 条分享链接（vless/vmess/ss/hysteria2/trojan） | 修复前 total 715 / success 631 / skipped 78 / invalid 1 / failed 5；修复后 total 710 / failed 1（唯一无效节点） |

**结论：这两个文件的注释不是"完全无法导入"的根因**；两个文件在全新订阅下都能导入。真正的用户侧"看起来没导入"更可能是：

1. 目标订阅/数据库已存在同键节点（全局去重，见 §3.3）；或
2. 把 raw URL 当订阅 URL 更新时 GitHub 不可达（本次实测第二个 URL 首次连接超时）。

但注释确实暴露了两个解析缺陷，已修复。

## 2. 根因

### 2.1 用任意 `://` 判定"明文"

`SubscriptionParser::parse` 原实现：

```cpp
bool hasProtocol = (content.find("://") != std::string::npos);
```

`//support-url: https://t.me/An0nymou3Bot` 这类注释含 `://`，会让**带注释头的 base64 订阅**被误判为明文，从而跳过 base64 解码 → 0 节点。

### 2.2 只跳过 `#` 注释

明文循环只把 `line[0] == '#'` 计为 metadata；第二个文件的 `//profile-title:` 等 5 行落入 `unrecognizedLines`，报告因此显示 `failed: 5`，容易被误读为导入失败。

### 2.3 base64 前置注释会污染解码

即使只改判定，`decodeBase64(content)` 仍会把注释里的字母当作 base64 字母表字符，解码出乱码；必须先移除注释行再解码。

## 3. 修复

| # | 改动 | 文件 |
|---|------|------|
| 1 | 新增行感知 `hasShareScheme()`：只检查非注释行是否含支持 scheme（vmess/vless/ss/trojan/hysteria2/hy2）；`#` 与 `//...:` 行跳过 | `src/update/SubscriptionParser.cpp` |
| 2 | base64 判定改用 `hasShareScheme(content)`；解码前的正文用 `stripMetadataForBase64()` 去掉 `#` / `//...:` 行 | 同上 |
| 3 | 解码结果也用 `hasShareScheme(decoded)` 校验，避免旧 `://` 误判 | 同上 |
| 4 | 明文循环把 `//...:` 行计入 `metadataCommentLines`，不再算 `unrecognizedLines` | 同上 |
| 5 | 新增解析器用例：`//` 元数据不计数、带 `//` 注释的 base64 仍解码 | `tests/test_subscription_parser.cpp` |
| 6 | 新增服务用例：含 `//` 注释的明文/base64 文件端到端导入 | `tests/test_proxy_file_import.cpp` |

### 3.1 关于"导入 0 条"

`SubitemUpdaterV2::updateProfileItems` 的去重键是**全局**的（Address/Port/ConfigType/Id/Network，不含 Subid）。因此：

- `best59` 自身 59 行中有 10 条完全重复 → 实际新增 49；
- `proxy_configs` 710 条中有 78 条与库内/文件内已有节点重复 → 实际新增 631；
- 若把节点导入到**另一个**订阅，而这些节点已属于别的订阅，则新增 0，`skippedOtherSub` 计数并在摘要/报告中显示"其中 N 已属于其他订阅"。

这不是导入失败；是既有全局去重语义。未改去重键（见 Spec v1.3 D10）。

## 4. 验证

| 项目 | 结果 |
|------|------|
| `SubscriptionParserTest` | 22/22 passed |
| `ProxyFileImportServiceTest` | 22/22 passed（新增 2 例） |
| 真实文件 `best59_base64.txt` | 49 新增 / 10 重复，0 失败 |
| 真实文件 `proxy_configs.txt` | 631 新增 / 78 重复 / 1 无效，`failedOnly=0` |
| 非 UI 全量 | **71/71 passed**（109.53 s） |
| UI 门禁 | **18/18 passed**，`scripts/build-and-test.bat` **EXIT 0**（221.09 s） |
| Release 构建/打包 | EXIT 0；`validproxy.exe` 31,508,141 B `68F8E952…D42E`，`validproxy-cli.exe` 10,023,106 B `30C96493…55BC` |
| Release 冒烟 | `ProxyFileImportServiceTest` / `SubscriptionParserTest` / `UI_MENUACTION` 3/3 passed |

版本自报：`v1.6.3-15-g86d6df4-dirty`（`Git commit: 86d6df4`；`-dirty` 仅因既有的未提交 `bin/config.json`）。

## 5. 备注

- 第二个 raw URL 在本机首次下载超时（`curl (28)`，仅收到部分内容后重试完成）；把它当**订阅 URL** 更新仍受网络/代理影响，本次未改网络层。
- 本地文件导入的 16 MiB / 10 万行上限不变；这两个文件远低于上限。
