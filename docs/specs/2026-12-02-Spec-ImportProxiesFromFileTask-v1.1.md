# Spec 2026-12-02 从本地文本文件批量导入代理（TaskQueue 队列任务） v1.1

- **文档编号**: `2026-12-02-Spec-ImportProxiesFromFileTask`
- **类型**: spec
- **模块**: `TaskType` / `TaskQueue` / `AppController` / `SubscriptionPanel` / `MainFrame` / 新增 `ProxyFileImportService`
- **日期**: 2026-12-02
- **状态**: 🟡 draft（评审后修订，未实现）
- **取代**: `docs/specs/2026-12-02-Spec-ImportProxiesFromFileTask-v1.0.md`（v1.0 保留作审计）
- **评审**: `docs/reviews/2026-12-02-Review-ImportProxiesFromFileTask-v1.0.md`
- **关联**:
  - `docs/specs/2026-11-06-Spec-TaskQueueAdmissionAndFinishedHistory-v1.2.md`（`isBusy()` 同步 DB 写门禁 G10/G11/G12）
  - `docs/specs/2026-11-24-Spec-TaskReportHover-v1.0.md`（任务完成报告 + 悬停）
  - `docs/specs/2026-08-05-Spec-ImportProxyValidation-v1.0.md`（导入时的代理有效性过滤）

## 1. 背景与目标

### 1.1 现状（已核验）

| 事实 | 证据 |
|------|------|
| GUI 只能导入**订阅 URL**：`AppController::importSubscription` 同步调用 `Importer::importSingleUrl`，要求 `http(s)://` 且域名合法 | `src/ui/AppController.cpp:460-473`、`src/update/Importer.cpp:183-233` |
| CLI `-IS <file>` 导入的也是**订阅配置**（每行一个订阅 URL + 可选备注），不是代理分享链接 | `src/main_cli.cpp:592-599`、`src/update/Importer.cpp:64-181` |
| 代理分享链接解析器已存在，支持明文逐行 `vmess://` / `vless://` / `ss://` / `trojan://` / `hy2://`，也支持整段 base64 与 `#` 元数据行 | `src/update/SubscriptionParser.cpp:173-775` |
| 解析器先判 `line.empty()` 再剥 `\r`；`"\r\n"` 空行会落到 `unrecognizedLines` | `src/update/SubscriptionParser.cpp:222-226`、`:768-771` |
| 解析结果写入 `ProfileItem` 的唯一批量入口是 `SubitemUpdaterV2::updateProfileItems`（事务、去重、`isValidProxy` 过滤、`ProfileExItem` 初始化） | `src/SubitemUpdaterV2.cpp:874-1039` |
| 该入口**忽略 `subid` 形参**，实际使用每条 `Profileitem::subid` | `src/SubitemUpdaterV2.cpp:875` |
| 去重键是**全局**的：`Address + Port + ConfigType + Id + Network`，SQL 不含 `Subid`；`Port`/`Network` 还有空值通配 | `src/SubitemUpdaterV2.cpp:902-908` |
| `TaskQueue` 只有一个 worker 线程，任务天然串行；`submit()` 内部**不调用** `MutexPolicy` | `src/task/TaskQueue.cpp:111-160` |
| **`TaskContext::cancelFlag` 目前是死通道**：`submit()` 的包装把 `ctx.cancelFlag` 覆盖为提交时创建的原子量，而 `cancel()/cancelCurrent()` 置位的是 worker 的 `localCancel`；任务体读到的是永不置位的那个 | `src/task/TaskQueue.cpp:126-131`、`:150-155`、`:499-500`、`:520`；`src/ui/AppController.cpp:1015-1020` 注释亦承认 "task bodies never poll ctx.isCancelled()" |
| `cancelTest()` 置 `cancelRequested_` 并 `cancelCurrent() + forceRelease()`；`forceRelease` 立即 `busy_=false` 并把当前任务归档为 `CANCELLED` | `src/ui/AppController.cpp:941-960`、`src/task/TaskQueue.cpp:227-264` |
| 排队取消（`TaskQueue::cancel/cancelAllPending/stop`）只调用 `onComplete`，**不调用** `TaskFinishedSink` | `src/task/TaskQueue.cpp:162-220`、`:79-85` |
| `isBusy() = isRunning() || queueDepth() > 0`；编辑/删除订阅、删除代理在 `isBusy()` 时拒绝，但**添加订阅/导入订阅链接没有门禁** | `src/ui/AppController.h:127`、`src/ui/SubscriptionPanel.cpp:428/454/515`、`src/ui/MainFrame.cpp:1253-1261`、`src/ui/SubscriptionPanel.cpp:545-555` |
| `kRowsChanged` 会把 `statusTextPending_` 设为"数据已更新"并置 `statusTextProtected_`；异步 `ProxyListLoadedEvent` 回来时再把它写回状态栏 | `src/ui/MainFrame.cpp:1863-1868`、`:391-408`、`:1931-1937` |

### 1.2 目标

1. 新增入口：选择本地文本文件，把文件中的分享链接批量导入到**已存在的订阅**下。
2. 导入动作作为新的 `TaskType::IMPORT_PROXY_FILE` 进入 `TaskQueue`：
   - UI 线程只做文件选择与入队，**不读取文件、不解析、不写库**；
   - 任务在 worker 线程执行，与更新/测试/去重等任务**串行**，避免共享 `db_` 上的写-写竞态；
   - 支持排队可见、排队取消、运行中取消、完成报告（复用 `TaskFinishedSink`）。
3. 导入后代理列表与订阅计数自动刷新，状态栏给出**不会被异步刷新覆盖**的最终摘要。

### 1.3 非目标

- 不把 `file://...` 或本地路径当作订阅 URL。
- **不创建新订阅**（理由见 §5 D1）。
- 不实现拖放文件、不支持 GBK 转码、不做断点续传、不解析 Clash/sing-box JSON。
- 不新增报告格式；只填充既有 `TaskStats`。
- 不改变 `MutexPolicy` 的运行时准入（`TaskQueue` 不调用 `decide()`）。

## 2. 术语

| 术语 | 定义 |
|------|------|
| 导入文件 | UTF-8/ASCII 文本；每行一条分享链接，允许整体 base64，允许空行与 `#` 开头元数据行，允许 CRLF/CR |
| 目标订阅 | 已存在的 `SubItem` 行（`Subitem.Id`） |
| 重复（全局） | `updateProfileItems` 去重键：`lower(Address)` + `Port`（空值通配）+ `ConfigType`（大小写敏感）+ `lower(Id)` + `Network`（空值通配），**不区分 Subid** |
| 同订阅重复 | 去重命中行的 `Subid == 目标 subId` |
| 跨订阅重复 | 去重命中行的 `Subid != 目标 subId`（含空 Subid） |
| 未解析行 | 非空、非 `#` 注释，但解析器落入 `vmessFailParse + vmessSkipEmpty + unrecognizedLines + droppedMalformedLine` 之一的行 |
| 无效节点 | 解析出 `Profileitem` 但被 `isValidProxy` 过滤（私网地址、非 UUID、非法 network、不可打印 Security/Id 等） |

## 3. 需求

### R0 前置修复：让 `TaskContext::cancelFlag` 真实可用

**问题**：`submit()` 在包装 lambda 中执行 `ctx.cancelFlag = flag.get()`（`TaskQueue.cpp:152-155`），覆盖了 `workerLoop` 刚设置的 `&localCancel`（`:520`）。`cancel()/cancelCurrent()` 置位的是 `localCancel`（`:170-173`、`:222-225`），因此任务体通过 `ctx.isCancelled()` 永远读不到取消。

**修复**：

- 删除 `submit()` 中 `std::make_shared<std::atomic<bool>>` 与包装 lambda（`TaskQueue.cpp:126-131`、`:147-155`），直接把原 `TaskFunc` 入队。
- 保留 `workerLoop` 的 `ctx.cancelFlag = &localCancel`。
- `cancel(taskId)` 对当前任务继续置 `cancelRequested_ + currentCancelFlag_`；`cancelCurrent()` 同理。
- 回归测试：任务体循环 `while (!ctx.isCancelled())`，主线程 `cancelCurrent()`，断言任务在 2 s 内退出、sink 收到 `CANCELLED`。
- 该修复不改变任何既有调用点行为（当前无任务体读取 `ctx.cancelFlag`），但它是 R8/AC-16 成立的前提。

### R1 任务类型

- 新增 `task::TaskType::IMPORT_PROXY_FILE`，**追加在枚举末尾**（不改既有枚举值）。
- `taskTypeToString` 必须覆盖，返回 i18n 标签（`导入代理文件 (IMPORT_PROXY_FILE)`），不得落到 `UNKNOWN`。
- `MutexPolicy.cpp` 的 `isWorkerTask()` 归入 worker task（静态语义；不改变运行时准入）。
- `tests/test_task_type.cpp` 的 `kAllTypes` 与 `enumName()` 必须同步加入新枚举（否则覆盖表漏项）。
- i18n 通过 `resources/i18n/strings.json` + `scripts/gen-i18n.ps1` 生成；禁止手改生成文件。

### R2 入队接口

```cpp
// src/ui/AppController.h
void importProxiesFromFileAsync(const std::string& filePath,
                                const std::string& subId,
                                wxEvtHandler* wxHandler);
```

- `taskQueue_.submit(TaskType::IMPORT_PROXY_FILE, lambda, 1, callbacks, subId)`。
- 优先级 `1`（normal），不插队。
- 任务体：`ScopeGuard` 复位 `isRunning_`/`currentTaskType_`；**不再重复重置 `cancelRequested_`**（`workerLoop` 已在任务启动前重置，任务体内再置 false 会吞掉 RUNNING 后立刻发生的取消）；调用服务时传 `ctx.cancelFlag`（R0 修复后真实有效）。
- 不新增线程；不阻塞 UI。
- `onQueued` 只写日志（`TaskQueue` 已自动记录 `TaskQueue: queued ...`），不发模态消息。

### R3 目标订阅与跨订阅重复

- 入口必须提供非空 `subId`；为空 → 提示、**不入队**。
- 入队前只读校验目标存在；不存在 → 提示、不入队。
- 任务体开始后再次校验；不存在 → `FAILED{error="sub-missing"}`。
- **不写 `SubItem` 表**。
- 全局去重是既有设计，**本功能不改变**。因此：
  - 命中同订阅重复 → 计入 `skippedSameSub`；
  - 命中跨订阅重复 → 计入 `skippedOtherSub`（属于 `skipped` 的子集，但单独展示）；
  - 若 `success == 0 && skippedOtherSub > 0`，摘要必须明确写"目标订阅未新增：N 个节点已属于其他订阅"，不得只显示"完成"。
- 文档明确：**一个节点全局只保留一份，归属首次入库的订阅**；导入不会把节点从其它订阅移动过来。

### R4 文件读取与规范化

- worker 线程 `std::ifstream(path, std::ios::binary)` 读取；**路径必须走宽字符/`std::filesystem::path`**，禁止把 `wxString::ToStdString()` 的 ANSI 结果直接当文件路径（中文用户名/目录会打不开）。建议 UI 传 `wxString::ToStdWstring()`，service 接受 `std::filesystem::path`；测试用 ASCII 路径。
- 大小上限 `kMaxImportFileBytes = 16 MiB`：先 `seekg/tellg`；超限 → `FAILED{too-large}`，不读入内存。
- 打不开 → `FAILED{open-failed}`。
- 去开头 UTF-8 BOM（`EF BB BF`）。
- **换行归一化**：`\r\n` → `\n`，孤立 `\r` → `\n`。目的：避免解析器把 `"\r\n"` 空行计入 `unrecognizedLines`（现状见 §1.1）。
- 空内容（仅空白）→ `FAILED{no-proxies}`。
- 不做其他转码；非 UTF-8 字节按原样交给解析器（链接仍为 ASCII，备注可能乱码）。

### R5 解析与节点上限

- `update::SubscriptionParser::parse(content, subId, stats)`。
- 结果为空 → `FAILED{no-proxies}`。
- **节点上限** `kMaxImportProfiles = 200000`：解析后 `profiles.size() > 上限` → `FAILED{too-many-nodes}`，不进入写库。用于约束 16 MiB 内极短行造成的内存/单事务膨胀。
- 解析后、写库前逐条强制 `profile.subid = subId`（防御解析器未来变更；不得依赖 `updateProfileItems` 的 `subid` 形参）。
- 未解析行不中止；按 R7 计数。

### R6 写库

调用扩展后的入口：

```cpp
namespace update {
struct ProfileWriteStats {
    int inserted = 0;
    int duplicates = 0;        // 全部去重命中
    int duplicatesOtherSub = 0;// 其中 Subid != 目标（新增）
    int invalid = 0;           // isValidProxy 过滤
    int failed = 0;            // sqlite3_step 失败
    bool cancelled = false;    // 写库中检测到取消并已 ROLLBACK
    bool transactionFailed = false;
    std::vector<std::string> invalidSamples; // 最多 10 条 "address:port"
};

bool updateProfileItems(const std::string& subid,
                        const std::vector<db::models::Profileitem>& profiles,
                        ProfileWriteStats* stats = nullptr,
                        const std::atomic<bool>* cancelFlag = nullptr);
}
```

- 既有调用点传默认参数，行为不变。
- 去重查询增加 `Subid` 列（`SELECT IndexId, Subid ...`），用于区分同/跨订阅重复；比较 `Subid` 字符串，空值算跨订阅。
- 取消：每处理 256 条检查一次 `cancelFlag`；命中则 `sqlite3_exec(db_, "ROLLBACK;")`、finalize、`stats->cancelled = true`、返回 `false`。这样**写库中取消也不会留下部分数据**（比 v1.0 的"已提交不回滚"更强）。
- `isValidProxy` 过滤时累加 `invalid` 并收集前 10 个 `address:port` 样本。
- 写库返回 `false` 且非取消 → `FAILED{write-failed}`。
- 不重写事务结构（`db::Transaction` RAII 仍是后续项，见 §8 R1）。

### R7 统计口径

```text
parsed      = profiles.size()
unparsed    = stats.vmessFailParse + stats.vmessSkipEmpty
            + stats.unrecognizedLines + stats.droppedMalformedLine
invalid     = writeStats.invalid
inserted    = writeStats.inserted
duplicates  = writeStats.duplicates          // 含 otherSub
otherSub    = writeStats.duplicatesOtherSub
insertFail  = writeStats.failed

total   = parsed + unparsed
success = inserted
skipped = duplicates
failed  = unparsed + invalid + insertFail
```

- 必须满足 `total == success + skipped + failed`；实现时断言并在不闭合时写 `WARN`（clamp 兜底，不抛异常）。
- `TaskStats.failures` 填充前 10 条 `invalidSamples`（`name = sample`，`id` 空）与未解析行样本（`name = "line <N>"`），让悬停报告能区分"格式坏"与"被策略拒"。
- `ctx.stats` 填 `total/success/skipped/failed/failures`；`ctx.updateMethods` 留空。
- 报告由既有 `TaskFinishedSink` 生成；本功能不新增报告代码。

### R8 终态与取消

| 情况 | 终态 | 数据 |
|------|------|------|
| 打开失败 / 超限 / 节点超限 / 无节点 / 目标不存在 / 写库失败 | `FAILED` | 不写或事务回滚 |
| 部分行未解析 / 部分节点无效 / 部分重复 | `COMPLETED` | 有效节点入库；统计体现 failed/skipped |
| 排队中取消 | `CANCELLED` | 未执行，不写库；**不生成报告**（`TaskQueue::cancel` 不调用 sink，既有行为） |
| 运行中取消（读取/解析/写库前） | `CANCELLED` | 不写库 |
| 运行中取消（写库中） | `CANCELLED` | `updateProfileItems` 检测到后 `ROLLBACK`，零写入 |
| `cancelTest()` 的 `forceRelease` 先归档为 CANCELLED | 最终以 worker 收尾为准 | 因 R0 修复，任务体能看到取消；写库回滚 |

- 任务体在收到 `ProxyFileImportResult::Cancelled` 时直接 `return`，由 `TaskQueue` 按取消意图归档；不设 `ctx.outcome`（避免与取消判定竞争）。
- 排队取消没有 sink/report 是既有队列行为；本功能不补造报告。UI 仍显示 CANCELLED 行。

### R9 UI 反馈与刷新

- 任务体结束后（成功/失败）投递：
  1. `StatusUpdateEvent(0, ui::refresh_cmd::kRowsChanged)`；
  2. `StatusUpdateEvent(0, summary)`，summary 由 `i18n::u8f` 生成。
- **修复状态栏覆盖**：`MainFrame::onStatusUpdate` 的未知文本分支（`:1922-1923`）在 `setStatusText` 前清空 `statusTextPending_` 并置 `statusTextProtected_ = false`；这样后续 `ProxyListLoadedEvent` 的 `rewriteRefreshStatusText()` 不会用"数据已更新"覆盖摘要。该修复同时修掉其它显式状态消息被刷新文案覆盖的同类问题。
- 成功摘要（5 个参数）：
  `导入完成：新增 {}，重复跳过 {}（其中 {} 已属于其他订阅），无效 {}，失败 {}`
- 失败摘要：`导入失败：{}`（稳定错误码）。
- 取消：不发摘要（任务列表已有 CANCELLED 行）。
- 不弹成功/失败模态框（D4）。

### R10 入口

| 入口 | 改动 | 可用性 |
|------|------|--------|
| 主菜单「文件」 | `ID_MENU_IMPORT_PROXY_FILE = wxID_HIGHEST + 115`，文案「从文件导入代理…」 | 始终可点；无选中订阅时提示后返回 |
| 订阅面板右键 | `ID_SUB_IMPORT_PROXY_FILE = wxID_HIGHEST + 407`，文案同上 | 仅有选中订阅时可用 |

- 文件对话框 wildcard：`文本/订阅文件 (*.txt;*.list)|*.txt;*.list|所有文件 (*.*)|*.*`。**不支持 `*.json`**（解析器无 JSON 分支，避免误导）。
- 默认目录：进程内静态「上次成功导入目录」，不落盘。
- 选择并确认后立即入队并返回；对话框期间不做 DB 操作。
- 任务运行/排队时入口保持可用；导入排在队尾。

### R11 i18n

| id | zh | en |
|----|----|----|
| `MainFrame.Menu.ImportProxyFile` | `从文件导入代理…` | `Import Proxies from File…` |
| `Subscription.Menu.ImportProxyFile` | `从文件导入代理…` | `Import Proxies from File…` |
| `TaskType.ImportProxyFile` | `导入代理文件 (IMPORT_PROXY_FILE)` | `Import proxies from file (IMPORT_PROXY_FILE)` |
| `ImportProxy.Dialog.Title` | `从文件导入代理` | `Import Proxies from File` |
| `ImportProxy.Message.NoSubscription` | `请先选择一个订阅。` | `Select a subscription first.` |
| `ImportProxy.Message.SubscriptionMissing` | `所选订阅不存在，请刷新后重试。` | `The selected subscription no longer exists. Refresh and try again.` |
| `ImportProxy.Status.Imported` | `导入完成：新增 {}，重复跳过 {}（其中 {} 已属于其他订阅），无效 {}，失败 {}` | `Import finished: {} added, {} duplicates skipped ({} in other subscriptions), {} invalid, {} failed` |
| `ImportProxy.Status.Failed` | `代理导入失败：{}` | `Proxy import failed: {}` |
| `ImportProxy.FileDialog.Wildcard` | `文本/订阅文件 (*.txt;*.list)\|*.txt;*.list\|所有文件 (*.*)\|*.*` | `Text/subscription files (*.txt;*.list)\|*.txt;*.list\|All files (*.*)\|*.*` |

- 生成后运行 `scripts/gen-i18n.ps1 -Check`。
- 任务日志/报告中的类型名与错误码用英文稳定标识。

### R12 既有「添加订阅」门禁（本次一并修复）

**理由**：本功能让导入在 worker 上持 `db_` 开启事务；既有「添加订阅」是同步 `insertSubItem`（`Importer.cpp:220`），无 `isBusy()` 门禁，会在导入的 `BEGIN..COMMIT` 窗口内插入同一连接。虽然 SQLite 串行化语句，但该 INSERT 会被并入导入事务：异步 `loadSubscriptionsAsync`（独立连接）读不到，极端情况下随事务回滚一起消失。R2 的"串行即安全"不能无条件成立。

- `MainFrame::onMenuImportSub`（`:1253`）与 `SubscriptionPanel::onImportSubscription`（`:545`）入口增加：

```cpp
if (controller_->isBusy()) {
    wxMessageBox(i18n::wx(i18n::StrId::Subscription_Message_QueueBusySave),
                 i18n::wx(i18n::StrId::Subscription_Dialog_TaskInProgress),
                 wxOK | wxICON_WARNING);
    return;
}
```

- 与 G10/G11 使用同一文案与口径；不改变 `importSubscription` 的同步实现。
- 该修复是导入任务安全性的一部分，不是可选清理。

## 4. 边界与场景

| # | 场景 | 期望 |
|---|------|------|
| E1 | 没有选中订阅点入口 | 提示、不入队、DB 不变 |
| E2 | 已有批量测试在跑，点导入 | 任务 `QUEUED`；UI 不阻塞；测试结束后执行 |
| E3 | 导入排队/运行期间编辑/删除订阅、删除代理、添加订阅 | 全部被 `isBusy()` 拒绝（R12 补齐添加订阅） |
| E4 | 文件不存在/无权限 | `FAILED{open-failed}`，报告 total=0 |
| E5 | 文件 >16 MiB | `FAILED{too-large}`，不读入内存 |
| E6 | UTF-8 BOM + CRLF + 空行 | 正常解析；空行计入 `droppedEmptyLine`；`failed==0` |
| E7 | 整段 base64 | 正常解析 |
| E8 | 只有空行/`#` 注释 | `FAILED{no-proxies}` |
| E9 | 全部同订阅重复 | `COMPLETED`，`success=0, skipped=N, otherSub=0` |
| E10 | 有效行 + 畸形行 | `COMPLETED`，`success>0, failed>0` |
| E11 | 全部节点已存在于**其他订阅** | `COMPLETED`，`success=0, skippedOtherSub=N`；摘要明确"目标订阅未新增" |
| E12 | 目标订阅在排队后被删除 | 删除被 `isBusy()` 拒绝；任务体二次校验失败则 `FAILED`，零写入 |
| E13 | 导入完成前退出应用 | 排队任务取消；运行中任务在检查点/写库回滚后退出；不产生半写 |
| E14 | 同一文件连续导入两次 | 第二次全部重复，不新增 |
| E15 | 导入后对同一订阅执行网络更新 | 网络更新只增补自身节点，不删除导入节点 |
| E16 | 文件含 GBK 备注 | 链接仍解析；备注可能乱码；不崩溃 |
| E17 | 排队中取消 | 从队列移除，`CANCELLED`，不写库；无报告（既有队列行为） |
| E18 | 写库事务中取消 | `ROLLBACK`，零写入，终态 `CANCELLED` |
| E19 | 文件 >200000 个极短节点 | `FAILED{too-many-nodes}`，不写库 |
| E20 | 选择 `.json` 文件 | 解析 0 条 → `FAILED{no-proxies}`（UI 不主动提供 json 过滤器） |
| E21 | 导入完成后状态栏 | 最终显示导入摘要，不被"数据已更新"覆盖 |

## 5. 设计决策

| # | 决策 | 理由 |
|---|------|------|
| D1 | 目标订阅必须已存在，不自动创建 | 伪造/留空 `SubItem.Url` 会让后续更新请求空 URL/file://，并破坏编辑校验；归属应由用户显式选择 |
| D2 | 优先级 normal，不插队 | 不打断长任务；排队语义可见 |
| D3 | 不做 `MutexPolicy` 准入拒绝 | 单 worker 串行即安全；拒绝会丢失用户动作 |
| D4 | 不弹成功/失败模态框 | 任务行 + 状态栏 + 报告已足够；避免批量任务期间叠加模态 |
| D5 | 16 MiB + 200000 节点双上限 | 分别约束字节与对象数；防止内存峰值与超长单事务 |
| D6 | 只支持 UTF-8/ASCII | 与解析器和既有订阅链路一致 |
| D7 | 写库前强制覆盖 `subid` | `updateProfileItems` 忽略形参，可靠性落在每条记录上 |
| D8 | 修复 `TaskContext::cancelFlag` 接线 | 不修则 R8/AC-16 无法实现；当前无消费者，改动风险低且有回归测试 |
| D9 | 写库中取消执行 `ROLLBACK` | 避免"显示已取消但数据已入库"；比尽力而为更可解释 |
| D10 | 保留全局去重 | 一个节点全局一份是既有设计；本功能只把"跨订阅重复"显式展示，不改变归属 |

## 6. 验收标准

| AC | 内容 | 验证 |
|----|------|------|
| AC-1 | `IMPORT_PROXY_FILE` 有 i18n 标签，不返回 UNKNOWN | `TaskTypeLabelTest` + `gen-i18n -Check` |
| AC-2 | `MutexPolicy` 将其视为 worker | `MutexPolicyTest` |
| AC-3 | 无选中订阅时拒绝且不入队 | UI/手工 + 代码审查 |
| AC-4 | 已有长任务时导入行为 `QUEUED`，UI 不阻塞；空闲时断言行出现即可 | UI 用例（先压长任务） |
| AC-5 | N 条有效链接 → 目标订阅新增 N 条 | 服务单测 |
| AC-6 | 同订阅重复 → 0 新增、`skipped` 计数 | 服务单测 |
| AC-7 | 节点已存在于其他订阅 → `skippedOtherSub` 计数，目标订阅不新增，摘要明确 | 服务单测 + 摘要断言 |
| AC-8 | 畸形行 → `failed>0`，有效行入库 | 服务单测 |
| AC-9 | 缺失/空文件/无链接/JSON → `FAILED` + 稳定 error | 服务单测 |
| AC-10 | 报告含 total/success/failed/skipped，前 10 条失败样本可悬停查看 | 服务单测 + UI/报告断言 |
| AC-11 | 完成后代理列表与订阅计数自动刷新 | UI 用例 |
| AC-12 | BOM + CRLF + 空行 → `failed==0` | 服务单测 |
| AC-13 | 整段 base64 可解析 | 服务单测 |
| AC-14 | 排队取消 → 不写库、CANCELLED | `TaskQueue` 单测 |
| AC-15 | >16 MiB → FAILED，不 OOM | 服务单测 |
| AC-16 | 写库前取消 → 零写入；写库中取消 → ROLLBACK 零写入 | 服务单测（写前）+ 代码审查/注入测试（写中） |
| AC-17 | `ctx.isCancelled()` 在 `cancelCurrent()` 后为 true，任务及时退出 | 新增 `TaskQueue` 回归测试 |
| AC-18 | 状态栏最终显示导入摘要，不被异步刷新覆盖 | UI 用例/手工 |
| AC-19 | 导入排队/运行时「添加订阅」被拒绝 | UI/手工 + 代码审查 |
| AC-20 | >200000 节点 → FAILED `too-many-nodes` | 服务单测（可注入上限） |
| AC-21 | 目标订阅不存在 → FAILED，零写入 | 服务单测 |

## 7. 测试计划

### 7.1 `TaskQueue` 回归（P0）

- `TaskQueueCancelTest.ContextFlagReflectsCancelCurrent`：
  - 提交一个 `while (!ctx.isCancelled()) sleep(2ms)` 的任务；
  - 等它 RUNNING 后 `cancelCurrent()`；
  - 断言 2 s 内退出、sink 收到 `CANCELLED`。
- 该用例在 v1.0 代码上必须失败（证明能区分修复前后）。

### 7.2 服务/写库单测（Google Test / `TEST_F`）

新增 `tests/test_proxy_file_import.cpp`（临时 SQLite 文件，最小表结构；禁止生产库）：

1. `ImportsPlainVmessLinesIntoExistingSubscription`
2. `ImportsBase64Body`
3. `StripsBomAndNormalisesCrlfBlankLines`（2 节点 + 3 空行 → `failed==0`）
4. `SkipsSameSubscriptionDuplicates`
5. `CountsCrossSubscriptionDuplicatesSeparately`（节点先入 A，再导入 B）
6. `CountsMalformedLinesAsFailedAndKeepsValidOnes`
7. `MissingFileFailsWithOpenError`
8. `EmptyFileFailsWithNoProxies`
9. `JsonFileFailsWithNoProxies`
10. `MissingSubscriptionFailsAndWritesNothing`
11. `OversizeFileFailsWithoutReading`
12. `TooManyNodesFailsBeforeWrite`（构造 `maxProfiles` 可注入的小上限）
13. `CancelledBeforeWriteLeavesNoRows`
14. `CancelledDuringWriteRollsBack`（直接调用 `updateProfileItems`，预置 cancelFlag 使其在首轮检查即回滚；断言 0 行、`stats.cancelled`）
15. `WriteStatsMatchInsertedDuplicateInvalidFailed`
16. `SubIdIsForcedOntoEveryProfile`
17. `InvalidNodesProduceSamples`（私网地址 → `invalid` + 样本）

新增 `tests/test_profile_write_stats.cpp` 或并入上表（覆盖 `nullptr` 统计、事务失败）。

扩展：

- `tests/test_mutex_policy.cpp`：`ImportProxyFileIsWorkerTask`。
- `tests/test_task_type.cpp`：`kAllTypes`/`enumName` 加新枚举。

### 7.3 UI（UITests）

新增 `tests/ui/TestImportProxyFile.cpp`，tag `[importproxyfile]`，注册 `UI_IMPORTPROXYFILE`：

- 自建沙箱，种子 1 个订阅 + 1 个节点于另一订阅（覆盖 E11）。
- 先投递一个长任务使队列忙，再 `WM_COMMAND` 触发导入 → 断言任务列表出现 `QUEUED`（AC-4）。
- 文件对话框：`findPopup(pid, Unknown)`，在对话框内找 `Edit` 用 `UiElement::setText(path)`，点「打开」。
- 断言：任务最终 `COMPLETED`；代理列表新增（或跨订阅场景不新增）；状态栏最终为摘要（AC-18）；报告文件含 `total:`。
- 若 common item dialog 的 UIA 不稳定：用例骨架保留并标记手动；AC-4/AC-11/AC-18 由 §7.4 人工验收覆盖，**不得以空断言代替**。

### 7.4 手工验收

1. 选中订阅 → 文件 → 从文件导入代理 → `docs/test/vmes_list.txt`（21 条）→ 任务完成、代理数增加。
2. 再导入同一文件 → 全部重复跳过。
3. 把其中 1 个节点先放入另一订阅，再导入到目标订阅 → 摘要显示"其中 1 已属于其他订阅"。
4. 用 Notepad 另存一份含空行的 CRLF 文件 → 失败数为 0。
5. 批量测试运行时导入 → QUEUED，UI 不卡；取消排队 → 不新增。
6. 大文件中途取消 → 零写入、CANCELLED。
7. 导入运行时点「添加订阅」→ 提示任务进行中。
8. 导入完成后状态栏保持摘要。

## 8. 风险与未决

| # | 风险 | 影响 | 处置 |
|---|------|------|------|
| R1 | `updateProfileItems` 既有失败分支已 `COMMIT` | 写失败时可能已提交部分行 | 本次加入取消 `ROLLBACK` 与统计；完整 `db::Transaction` RAII 另案 |
| R2 | 跨订阅全局去重 | 目标订阅可能零新增 | 单独计数 + 明确摘要（D10）；不改去重键 |
| R3 | 文件对话框 UIA 自动化不稳 | AC-4/11/18 自动验证受限 | 手工验收兜底；不伪造 AC |
| R4 | 16 MiB/200k 是经验值 | 超大合法订阅被拒 | 错误码 + 文档；可配置化留待后续 |
| R5 | 导入节点与网络更新共用去重键 | 更新可能跳过同键节点 | 既有行为；E15 说明 |
| R6 | `TaskQueue::stop` 的 join 无超时 | 关窗可能等待写库 | R0 + 写库取消 + 双上限使窗口有界；残余风险记录 |
| R7 | `SubitemUpdaterV2` 构造无 I/O（已核验 `:140-150`） | 未来若引入 Xray 启动会有副作用 | 实现时保持构造轻量；变化则改为注入实例 |
| R8 | `ParseStats` 分桶依赖解析器不变量 | 统计偏差 | 用显式失败桶（R7）+ 单测混合样例；不闭合时 WARN |

## 9. 变更记录

| 版本 | 日期 | 变更 |
|------|------|------|
| v1.0 | 2026-12-02 | 初始草案 |
| v1.1 | 2026-12-02 | 评审修订：R0 修复 `TaskContext::cancelFlag` 死通道；R3/R7 区分跨订阅重复并显式展示；R4 CRLF 归一化；R5 节点上限；R6 写库取消 ROLLBACK + 统计样本；R9 修复状态栏摘要被覆盖；R10 去掉 `*.json`；R12 补「添加订阅」`isBusy()` 门禁；AC 扩至 21 条 |
