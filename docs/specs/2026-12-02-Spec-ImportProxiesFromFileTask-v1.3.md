# Spec 2026-12-02 从本地文本文件批量导入代理（TaskQueue 队列任务） v1.3

- **文档编号**: `2026-12-02-Spec-ImportProxiesFromFileTask`
- **类型**: spec
- **模块**: `TaskType` / `TaskQueue` / `AppController` / `SubscriptionPanel` / `MainFrame` / 新增 `ProxyFileImportService`
- **日期**: 2026-12-02
- **状态**: 📝 implemented（2026-12-04；验证见 §9）
- **取代**: `…-v1.0.md`、`…-v1.1.md`、`…-v1.2.md`（保留作审计）
- **评审**:
  - 第一轮：`docs/reviews/2026-12-02-Review-ImportProxiesFromFileTask-v1.0.md`
  - 第二轮：`docs/reviews/2026-12-02-Review-ImportProxiesFromFileTask-v1.1.md`
  - 第三轮：`docs/reviews/2026-12-02-Review-ImportProxiesFromFileTask-v1.2.md`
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

### R0 前置修复：让 `TaskContext::cancelFlag` 真实可用；新增 `TaskContext::committed`

**问题**：`submit()` 在包装 lambda 中执行 `ctx.cancelFlag = flag.get()`（`TaskQueue.cpp:152-155`），覆盖了 `workerLoop` 刚设置的 `&localCancel`（`:520`）。`cancel()/cancelCurrent()` 置位的是 `localCancel`（`:170-173`、`:222-225`），因此任务体通过 `ctx.isCancelled()` 永远读不到取消。

**修复**：

- 删除 `submit()` 中 `std::make_shared<std::atomic<bool>>` 与包装 lambda（`TaskQueue.cpp:126-131`、`:147-155`），直接把原 `TaskFunc` 入队。
- 保留 `workerLoop` 的 `ctx.cancelFlag = &localCancel`。
- `TaskQueue::cancel(taskId)` 对当前任务继续置 `TaskQueue::cancelRequested_ + currentCancelFlag_`；`TaskQueue::cancelCurrent()` 同理。注意与 `AppController::cancelRequested_` 是两个变量（R2）。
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
void importProxiesFromFileAsync(const std::filesystem::path& filePath,
                                const std::string& subId,
                                wxEvtHandler* wxHandler);
```

- `taskQueue_.submit(TaskType::IMPORT_PROXY_FILE, lambda, 1, callbacks, subId)`。
- 优先级 `1`（normal），不插队。
- 任务体：`ScopeGuard` 复位 `isRunning_`/`currentTaskType_`；**守卫构造后必须 `isRunning_ = true;`**（与所有既有任务体一致；否则 `forceRelease()` 把 `busy_` 置 false 后，`isBusy()` 在写库窗口内为 false，G10/G11/R12 门禁失效）。**保留 `cancelRequested_ = false;`**。
  - 这是 `AppController::cancelRequested_`（防止"取消投毒"，2026-11-03 bugfix），与 `TaskQueue::cancelRequested_` 不是同一变量；
  - `tests/test_task_cancel_reset.cpp` 的源码级守卫要求每个 `taskQueue_.submit(` 后 60 行内有该重置；删除会让既有测试必红；
  - 本任务的取消语义走 `ctx.cancelFlag`（R0 修复后指向 worker `localCancel`），与该重置互不冲突。
- 调用服务时传 `ctx.cancelFlag`（R0 修复后真实有效）。
- 不新增线程；不阻塞 UI。
- `onQueued` 只写日志（`TaskQueue` 已自动记录 `TaskQueue: queued ...`），不发模态消息。

### R3 目标订阅与跨订阅重复

- 入口必须提供非空 `subId`；为空 → 提示、**不入队**。
- **UI 线程零 DB 访问**：入队前不再查库校验目标是否存在（`isBusy()` 期间 UI 线程与 worker 共用 `db_` 的同步读会撞 SQL misuse；现注释见 `AppController.cpp:620-625`）。存在性校验全部放到任务体。
- 任务体开始后校验；不存在 → `FAILED{error="sub-missing"}`（状态栏摘要可见；不弹模态）。
- **不写 `SubItem` 表**。
- 全局去重是既有设计，**本功能不改变**。因此：
  - 命中同订阅重复 → 计入 `skippedSameSub`；
  - 命中跨订阅重复 → 计入 `skippedOtherSub`（属于 `skipped` 的子集，但单独展示）；
  - 若 `success == 0 && skippedOtherSub > 0`，摘要必须明确写"目标订阅未新增：N 个节点已属于其他订阅"，不得只显示"完成"。
- 文档明确：**一个节点全局只保留一份，归属首次入库的订阅**；导入不会把节点从其它订阅移动过来。

### R4 文件读取与规范化

- worker 线程 `std::ifstream(const std::filesystem::path&, std::ios::binary)` 读取。
- **接口契约**：service 形参是 `const std::filesystem::path&`；UI 侧用 `std::filesystem::path(dialog.GetPath().ToStdWstring())` 构造，禁止 `ToStdString()`/`ToUTF8()` 中转（Windows 下 `path(std::string)` 按本地 ANSI 解释，中文目录仍会打不开）。
- **有界读取**：按 64 KiB 块累计读取，累计超过 `kMaxImportFileBytes = 16 MiB` 立即 `FAILED{too-large}`；**不依赖 `seekg/tellg`**（不可 seek 的文件/UNC 上 `tellg()` 可能为 -1，且校验后文件仍可能被追加）。
- 打不开 → `FAILED{open-failed}`。
- 去开头 UTF-8 BOM（`EF BB BF`）。
- **换行归一化**：`\r\n` → `\n`，孤立 `\r` → `\n`。目的：避免解析器把 `"\r\n"` 空行计入 `unrecognizedLines`（现状见 §1.1）。
- 空内容（仅空白）→ `FAILED{no-proxies}`。
- 不做其他转码；非 UTF-8 字节按原样交给解析器（链接仍为 ASCII，备注可能乱码）。
- `> MAX_PATH`（260）与 UNC 不可达：允许 `open-failed`；不得崩溃/卡死。不承诺 `\\?\` 长路径支持（记入边界 E22）。

### R5 解析与节点上限

- **行数口径**（归一化后）：`lineCount = count('\n') + (content 非空且不以 '\n' 结尾 ? 1 : 0)`。不能只数 `\n`：`"a\nb\nc"` 只有 2 个 `\n`，会漏掉末行。
- **明文解析前限流**：仅当内容含 `"://"`（与解析器的明文判定一致）时，`lineCount > kMaxImportLines = 100000` → `FAILED{too-many-nodes}`，不调用 parse。
- **base64 边界**：整段 base64 没有逐行结构，行数门禁无法在 parse 前生效；此时只能依赖解析后的 `maxProfiles_` 兜底。**不声称** base64 路径"不物化对象"。
- `update::SubscriptionParser::parse(content, subId, stats)`。
- 结果为空 → `FAILED{no-proxies}`。
- **节点上限** `kMaxImportProfiles = 100000`：解析后 `profiles.size() > 上限` → `FAILED{too-many-nodes}`，不进入写库（明文行数上限与它互为兜底）。
  - 100k 不是"低内存"承诺：`Profileitem` 含 36 个 `std::string`（36 列；INSERT 只写 35 列，`Region` 留空）；只保证不无限增长。超过上限时建议用户拆分文件。
- 解析后、写库前逐条强制 `profile.subid = subId`（防御解析器未来变更；不得依赖 `updateProfileItems` 的 `subid` 形参）。
- 未解析行不中止；按 R7 计数（不要求逐行样本，见 R7）。

### R6 写库

调用扩展后的入口：

```cpp
namespace update {

// 命名空间级结构（不是类内嵌套）；测试写 update::ProfileWriteStats。
struct ProfileWriteStats {
    int inserted = 0;
    int duplicates = 0;        // 全部去重命中
    int duplicatesOtherSub = 0;// 其中 Subid != 目标
    int invalid = 0;           // isValidProxy 过滤
    int failed = 0;            // sqlite3_step 失败
    bool cancelled = false;    // 写库中检测到取消并已 ROLLBACK
    bool committed = false;    // COMMIT 返回 SQLITE_OK
    bool transactionFailed = false;
    std::vector<std::string> invalidSamples; // 最多 10 条 "address:port"
};

class SubitemUpdaterV2 {
public:
    // ... 既有 public 成员 ...
    bool updateProfileItems(const std::string& subid,
                            const std::vector<db::models::Profileitem>& profiles,
                            ProfileWriteStats* stats = nullptr,
                            const std::atomic<bool>* cancelFlag = nullptr);
    // ... private 成员保持不变 ...
};

} // namespace update
```

- **可见性**：`updateProfileItems` 目前在 `SubitemUpdaterV2.h:133` 的 `private:` 区（`:88` 起）。本 Spec 要求把它移到 **类内 `public:`**；`ProfileWriteStats` 保持**命名空间级**（不是嵌套类型）。否则新增的 service 与单测直接编译失败。
- 既有调用点传默认参数，行为不变。
- **事务入口护栏**：函数开始时若 `sqlite3_get_autocommit(db_) == 0`（上一个任务遗留开放事务），记 `ERR`、`stats->transactionFailed = true`、返回 `false`，不得在遗留事务上再 `BEGIN`/`COMMIT`。
- `BEGIN TRANSACTION` 返回码必须校验；失败 → `transactionFailed`、返回 `false`，不进入循环。
- 去重查询增加 `Subid` 列（`SELECT IndexId, Subid ...`）；**NULL 安全读取**：

```cpp
const unsigned char* raw = sqlite3_column_text(checkStmt, 1);
const std::string owner = raw ? reinterpret_cast<const char*>(raw) : std::string();
```

  `Subid` 为空串时 `bindTextOrNull` 会写 NULL（`SubitemUpdaterV2.cpp:31-37`），`std::string(nullptr)` 是 UB；NULL/空串一律算跨订阅。
- **去掉 `validProfiles` 整对象副本**：改用 `std::vector<std::size_t> validIndices`（8 B/条），按索引访问 `profiles[idx]`，避免 100k 条 × 36 string 的二次复制。
- 取消：每处理 **16** 条检查一次 `cancelFlag`，并在 **COMMIT 前**做最后一次检查；命中则：
  1. finalize 所有 statement；
  2. `sqlite3_exec(db_, "ROLLBACK;")`，**校验返回码**；失败则记 `ERR` + `stats->transactionFailed = true`；
  3. `stats->cancelled = true`、返回 `false`。
- **`COMMIT` 返回码必须校验**：`int rc = sqlite3_exec(db_, "COMMIT;", ...)`；
  - `rc == SQLITE_OK` → `stats->committed = true`；
  - `rc != SQLITE_OK` → 记 `ERR`、尝试 `ROLLBACK`、`transactionFailed = true`、`committed = false`、返回 `false`。**禁止**沿用既有 `:1034` 的丢弃返回值写法。
- **异常路径**：写循环包在 `try/catch (...)` 中；捕获后 finalize 全部 statement、若 `sqlite3_get_autocommit(db_) == 0` 则 `ROLLBACK`、置 `transactionFailed`，再 `throw`。不得把开放事务留给下一个任务。
- **"已提交"三态**：`stats->committed` 只表示 `COMMIT` 成功；service 对 `Ok`（含全无效/空输入这类"无未决事务"）置 `result.committed = true`；任务体只要 `result.ok()` 就设 `TaskContext::committed = true`（R8）。队列收尾对"已提交"的任务**不得**再把终态降级为 `CANCELLED`。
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

total      = parsed + unparsed
success    = inserted
skipped    = duplicates
failedOnly = unparsed + insertFail            // 摘要用：不含 invalid
failedTotal= unparsed + invalid + insertFail  // 报告用
```

- 必须满足 `total == success + skipped + failedTotal`；实现时断言并在不闭合时写 `WARN`（clamp 兜底，不抛异常）。
- **摘要与报告口径必须分开**：状态栏 5 参数中的"失败"取 `failedOnly`（因为摘要另有"无效 {}"一栏）；`TaskStats.failed` 与报告 `failed:` 取 `failedTotal`。否则用户会看到"新增+重复+无效+失败 > total"。
- `TaskStats.failures` 只填前 10 条 `invalidSamples`（`name = sample`，`id` 空）。**不要求未解析行号样本**：`ParseStats` 只有聚合计数，没有逐行标识（`include/update/SubscriptionParser.h:15-59`）；要产出必须复刻解析逻辑，易漂移。
- **`TaskStats` 扩展**：新增 `int skippedOtherSub = 0;`，**追加在 `failures` 之后**（保持既有 4 个位置化初始化 `{total, success, failed, skipped}` 不被错位）；`TaskContext::addStats` 一并累加。`TaskReportService` 在 `>0` 时追加一行 `skipped (other subscription): N`，主统计行保持原格式。
- `ctx.stats` 填 `total/success/skipped/skippedOtherSub/failed=failedTotal/failures`；`ctx.updateMethods` 留空。
- 报告由既有 `TaskFinishedSink` 生成；本功能只扩一个可选计数行。

### R8 终态与取消

| 情况 | 终态 | 数据 |
|------|------|------|
| 打开失败 / 超限 / 节点超限 / 无节点 / 目标不存在 / 写库失败 | `FAILED` | 不写或事务回滚 |
| 部分行未解析 / 部分节点无效 / 部分重复 | `COMPLETED` | 有效节点入库；统计体现 failed/skipped |
| 排队中取消 | `CANCELLED` | 未执行，不写库；**不生成报告**（`TaskQueue::cancel` 不调用 sink，既有行为） |
| 运行中取消（读取/解析/写库前） | `CANCELLED` | 不写库 |
| 运行中取消（写库中、未 COMMIT） | `CANCELLED` | `updateProfileItems` 检测到后 `ROLLBACK`，零写入 |
| 取消发生在 COMMIT 成功后 | **`COMPLETED`** | 任务体设置 `TaskContext::committed = true`；队列收尾 `cancelled = cancelIntent && !ctx.committed`，不得把已完成写入降级为 CANCELLED |
| `cancelTest()` 的 `forceRelease` 先归档为 CANCELLED | 最终以 worker 收尾为准 | `forceRelease` 先写 CANCELLED；worker 收尾若 `ctx.committed` 为 true 则用 COMPLETED 覆盖（`archiveFinishedLocked` 原地替换） |

- **队列终态修改**：`TaskContext` 增 `bool committed = false;`；`workerLoop` 的判定改为
  `const bool cancelled = (localCancel.load() || cancelRequested_.load()) && !ctx.committed;`。
  仅本任务设置 `committed`；其它任务默认 false，行为不变。
- 任务体在收到 `ProxyFileImportResult::Cancelled` 时**先判取消、不要映射写库计数**，再直接 `return`；不设 `ctx.outcome`（避免与取消判定竞争）。
  - 运行中取消仍会走 `TaskFinishedSink`（worker 对所有终态调用）生成报告；此时 `ctx.stats` 保持默认 0，报告显示 `CANCELLED + total 0`，**不得**出现"CANCELLED + success:N 但库里 0 行"。
- 排队取消没有 sink/report 是既有队列行为；本功能不补造报告。UI 仍显示 CANCELLED 行。
- `Ok`（包括全无效/空输入这类无未决事务）→ service 置 `result.committed = true`，任务体只要 `result.ok()` 就设 `ctx.committed = true`（`ProfileWriteStats.committed` 只表示真的执行过 COMMIT，二者不混用）。

### R9 UI 反馈与刷新

- 任务体结束后（成功/失败）投递：
  1. `StatusUpdateEvent(0, ui::refresh_cmd::kRowsChanged)`；
  2. `StatusUpdateEvent(0, summary)`，summary 由 `i18n::u8f` 生成。
- **修复状态栏覆盖（v1.1 的"清空保护位"是反向错误，现改正）**：
  - `kRowsChanged` 会先设 `statusTextPending_ = "数据已更新"`、`statusTextProtected_ = true`；随后 `reloadFromDatabase()` 异步读库，完成时 `ProxyListLoadedEvent` 执行 `if (statusTextProtected_.exchange(false)) rewriteRefreshStatusText(); else setStatusText("Loaded subscription: ...")`（`MainFrame.cpp:403-407`）。
  - 因此摘要必须**接管**保护位，而不是清掉：
    ```cpp
    statusTextPending_ = text;
    statusTextProtected_ = true;
    setStatusText(0, wxString::FromUTF8(text));
    ```
    这样异步加载完成时走 `rewriteRefreshStatusText()`，把摘要写回，不会被 "Loaded subscription"/"数据已更新" 覆盖。
  - 同时删除 `MainFrame.cpp:371-381` 中 `SubscriptionRefreshEvent` 的**重复 if/else 块**：第二段 `exchange(false)` 必为 false，会用 "Refresh: loaded all proxies" 覆盖任何受保护文案。
  - 若异步加载在摘要事件之前已完成，则摘要直接留在状态栏（无后续写入），同样正确。
  - **已知残余**：保护位是一次性的。启动初期若在首次订阅加载完成前发生两次 `ProxyListLoadedEvent`，第二次可能写回 `"Loaded subscription"`；但导入入口要求 `getSelectedSubId()` 非空，而该选中在首次 `SubListLoadedEvent` 后才建立，UI 路径实际不可达。用户随后点击订阅/刷新时覆盖摘要是预期行为；AC-18 只承诺"无用户新操作、一次加载"下的可见性。
- 成功摘要（5 个参数）：
  `导入完成：新增 {}，重复跳过 {}（其中 {} 已属于其他订阅），无效 {}，失败 {}`
  - 参数依次为 `success / skipped / skippedOtherSub / invalid / failedOnly`；`failedOnly = unparsed + insertFail`，与报告的 `failed`（含 invalid）不同，见 R7。
- 失败摘要：`导入失败：{}`（稳定错误码）。
- 取消：不发摘要（任务列表已有 CANCELLED 行）。
- 不弹成功/失败模态框（D4）。

### R10 入口

| 入口 | 改动 | 可用性 |
|------|------|--------|
| 主菜单「文件」 | `ID_MENU_IMPORT_PROXY_FILE = wxID_HIGHEST + 115`，文案「从文件导入代理…」 | 始终可点；无选中订阅时提示后返回 |
| 订阅面板右键 | `ID_SUB_IMPORT_PROXY_FILE = wxID_HIGHEST + 410`，文案同上 | 仅有选中订阅时可用 |

- 文件对话框 wildcard：`文本/订阅文件 (*.txt;*.list)|*.txt;*.list|所有文件 (*.*)|*.*`。**不支持 `*.json`**（解析器无 JSON 分支，避免误导）。
- 默认目录：进程内静态「上次成功导入目录」，不落盘。
- 选择并确认后立即入队并返回；对话框期间不做 DB 操作。
- 任务运行/排队时入口保持可用；导入排在队尾。
- **命令 ID**：`+410` 已核对未被 `ProxyListPanel`（400–409）/`MainFrame`（400–401 timer）占用；新增命令 ID 必须在全工程唯一（`+407` 已被 `ID_CONTEXT_ADD_TO_POOL` 使用，v1.2 的取值作废）。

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
| E13 | 导入完成前退出应用 | 排队任务取消；运行中任务在检查点/写库回滚后退出；不产生半写。**已知残余**：`TaskQueue::stop` 的 join 无超时，ROLLBACK 大事务可能让关窗等待数秒；记入 §8 R6 |
| E14 | 同一文件连续导入两次 | 第二次全部重复，不新增 |
| E15 | 导入后对同一订阅执行网络更新 | 网络更新只增补自身节点，不删除导入节点 |
| E16 | 文件含 GBK 备注 | 链接仍解析；备注可能乱码；不崩溃 |
| E17 | 排队中取消 | 从队列移除，`CANCELLED`，不写库；无报告（既有队列行为） |
| E18 | 写库事务中取消 | `ROLLBACK`，零写入，终态 `CANCELLED` |
| E19 | **明文**文件 >100000 行/节点 | `FAILED{too-many-nodes}`；明文行数在 **parse 前**拒绝；base64 仅由解析后 `maxProfiles` 兜底 |
| E20 | 选择 `.json` 文件 | 解析 0 条 → `FAILED{no-proxies}`（UI 不主动提供 json 过滤器） |
| E21 | 导入完成后状态栏 | 异步加载完成后仍显示导入摘要；**无用户新操作、一次加载**下 3 s 不被覆盖。启动初期双加载/用户点击订阅会覆盖，见 R9 残余 |
| E22 | 中文用户名/中文目录路径 | 正常打开（service 收 `std::filesystem::path`；UI 用 `ToStdWstring()`）；不得走 ANSI `ToStdString()` |
| E23 | 路径 > MAX_PATH 或 UNC 不可达 | `FAILED{open-failed}`，不崩溃/不卡死；不承诺 `\\?\` 长路径支持 |
| E24 | COMMIT 成功后立即取消 | 终态 `COMPLETED`（`ctx.committed`），数据与终态一致；不得显示 CANCELLED + 已写入 |
| E25 | 整段 base64 展开后 >100000 节点 | 解析后 `maxProfiles` → `FAILED{too-many-nodes}`；不声称"parse 前不物化" |
| E26 | 全部节点被 `isValidProxy` 过滤 | `COMPLETED`（`Ok` → `ctx.committed=true`），0 行；报告 `invalid=N` |
| E27 | 运行中取消（已回滚） | `CANCELLED` + 报告 `total 0`；不得 `CANCELLED + success:N` 而库里 0 行 |
| E28 | 写库循环抛异常（含 `bad_alloc`） | finalize + ROLLBACK、`FAILED`、无半写；连接无遗留事务 |

## 5. 设计决策

| # | 决策 | 理由 |
|---|------|------|
| D1 | 目标订阅必须已存在，不自动创建 | 伪造/留空 `SubItem.Url` 会让后续更新请求空 URL/file://，并破坏编辑校验；归属应由用户显式选择 |
| D2 | 优先级 normal，不插队 | 不打断长任务；排队语义可见 |
| D3 | 不做 `MutexPolicy` 准入拒绝 | 单 worker 串行即安全；拒绝会丢失用户动作 |
| D4 | 不弹成功/失败模态框 | 任务行 + 状态栏 + 报告已足够；避免批量任务期间叠加模态 |
| D5 | 16 MiB + 100000 行 + 100000 节点上限 | 明言行数在 parse 前检查（`\n` 数 + 末行修正），base64 只能解析后兜底；只承诺"不无限增长"，不承诺低内存 |
| D6 | 只支持 UTF-8/ASCII | 与解析器和既有订阅链路一致 |
| D7 | 写库前强制覆盖 `subid` | `updateProfileItems` 忽略形参，可靠性落在每条记录上 |
| D8 | 修复 `TaskContext::cancelFlag` 接线 | 不修则 R8/AC-16 无法实现；当前无消费者，改动风险低且有回归测试 |
| D9 | 写库中取消执行 `ROLLBACK`；COMMIT 后取消保持 `COMPLETED`；异常也回滚 | 数据与终态一致：未提交/异常→回滚+CANCELLED/FAILED；已提交→COMPLETED，不用"取消"谎报 |
| D10 | 保留全局去重 | 一个节点全局一份是既有设计；本功能只把"跨订阅重复"显式展示，不改变归属 |
| D11 | UI 线程零 DB 访问 | 目标存在性校验移到任务体；避免 `isBusy()` 期间 UI 同步读与 worker 共用 `db_` 的 SQL misuse |
| D12 | `TaskReportService` 增可选 `skipped (other subscription)` 行 | 状态栏可能被后续用户操作覆盖；报告是持久证据 |
| D13 | 命令 ID 全工程唯一 | `+407` 与 `ProxyListPanel::ID_CONTEXT_ADD_TO_POOL` 撞号；改用 `+410` 并登记核对口径 |

## 6. 验收标准

| AC | 内容 | 验证 |
|----|------|------|
| AC-1 | `IMPORT_PROXY_FILE` 有 i18n 标签，不返回 UNKNOWN | `TaskTypeLabelTest` + `gen-i18n -Check` |
| AC-2 | `MutexPolicy` 将其视为 worker | `MutexPolicyTest` |
| AC-3 | 无选中订阅时拒绝且不入队 | UI/手工 + 代码审查 |
| AC-4 | 已有长任务时导入行为 `QUEUED`，UI 不阻塞；空闲时断言行出现即可 | UI 用例（先压长任务）；若文件对话框 UIA 不可用，此项标"未验证"而非通过 |
| AC-5 | N 条有效链接 → 目标订阅新增 N 条 | 服务单测 |
| AC-6 | 同订阅重复 → 0 新增、`skipped` 计数 | 服务单测 |
| AC-7 | 节点已存在于其他订阅 → `skippedOtherSub` 计数，目标订阅不新增，摘要与报告均可见 | 服务单测 + 报告断言 |
| AC-8 | 畸形行 → `failed>0`，有效行入库 | 服务单测 |
| AC-9 | 缺失/空文件/无链接/JSON → `FAILED` + 稳定 error | 服务单测 |
| AC-10 | 报告含 total/success/failed/skipped（`failed`=failedTotal）；摘要"失败"=failedOnly；`skippedOtherSub>0` 时含独立行；前 10 条无效样本可悬停查看 | 服务单测 + `TaskReportService` 测试 |
| AC-11 | 完成后代理列表与订阅计数自动刷新 | UI 用例 |
| AC-12 | BOM + CRLF + 空行 → `failed==0` | 服务单测 |
| AC-13 | 整段 base64 可解析 | 服务单测 |
| AC-14 | 排队取消 → 不写库、CANCELLED、无报告 | service 层断言 0 行 + `TaskQueue` 单测（不是纯队列测试） |
| AC-15 | >16 MiB → FAILED，不 OOM（分块读取时即拒绝） | 服务单测 |
| AC-16 | 写前取消 → 零写入；写中取消（N=1 与 N=300 两档）→ ROLLBACK 零写入；COMMIT 后取消 → COMPLETED | 服务/队列单测 + 真实线程取消；禁止"预置 flag 首轮检查"充当全部 |
| AC-17 | `ctx.isCancelled()` 在 `cancelCurrent()` 后为 true，任务有界退出 | 新增 `TaskQueue` 回归；有界循环（不承诺秒数），旧代码 `observed==false` 必失败 |
| AC-18 | 无用户新操作、一次异步加载完成后状态栏仍为摘要；再等 3 s 不被覆盖 | UI 用例/手工，断言晚于加载完成；启动双加载/用户点击覆盖为已知残余 |
| AC-19 | 导入排队/运行时「添加订阅」被拒绝 | UI/手工 + 代码审查；文案与 G10/G11 一致 |
| AC-20 | **明文** >100000 行 → FAILED `too-many-nodes`；**parse 前**拒绝 | 服务单测（可注入 `maxLines`；文件含/不含尾换行两种） |
| AC-21 | 目标订阅不存在 → FAILED，零写入；UI 线程不查库 | 服务单测 + 代码审查 |
| AC-22 | 中文用户名/中文目录路径可导入；>MAX_PATH/UNC 不可达时 FAILED 不崩 | 服务单测（中文临时目录）+ 手工长路径 |
| AC-23 | 运行中取消（已回滚）报告 `total 0`，不得 CANCELLED+success:N | service + 报告断言 |
| AC-24 | `forceRelease` 先归档 CANCELLED 后，`ctx.committed` 任务最终 COMPLETED，history 单行 | 在既有 forceRelease 用例上加 committed 变体 |
| AC-25 | 全部无效节点 → COMPLETED（`Ok` → committed）、0 行、报告 invalid=N | 服务单测 |
| AC-26 | 新命令 ID 全工程唯一（`+410`；`+407` 不复用） | 代码审查 + UI 命令投递 |
| AC-27 | 写库异常 → finalize+ROLLBACK+FAILED，连接无开放事务 | 注入异常/代码审查 |

## 7. 测试计划

### 7.1 `TaskQueue` 回归（P0）

- `TaskQueueCancelTest.ContextFlagReflectsCancelCurrent`：
  - **P0 阶段使用既有 `TaskType::TEST_ALL`**（`IMPORT_PROXY_FILE` 在 P1 才加入，避免编译顺序倒置）；
  - 任务体用**有界循环**并记录观察值（不承诺墙钟秒数；Windows 睡眠粒度不可控）：
    ```cpp
    bool observed = false;
    for (int i = 0; i < 600 && !observed; ++i) {
        observed = ctx.isCancelled();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ```
  - 等 RUNNING 后 `cancelCurrent()`；
  - 断言 `observed == true`，`waitUntil(sink, 15000)` 收到 `CANCELLED`。
- 旧代码：循环约 6 s 后 `observed` 仍为 false → 断言失败，**不会因 join 无超时而挂死**（N9）。
- 另加 `TaskQueueCancelTest.CommittedTaskIsNotDowngradedToCancelled`：任务体设 `ctx.committed = true` 后 sleep，调用 `cancelCurrent()`，断言终态 `COMPLETED`。
- **再加 `CommittedTaskSurvivesForceRelease`**：在既有 `forceRelease` 用例（`test_task_queue.cpp:295-348`）上加 `ctx.committed=true` 变体；断言 `history` 中该 taskId 只有 1 行、最终 COMPLETED、sink 为 COMPLETED（覆盖 AC-24）。

### 7.2 服务/写库单测（Google Test / `TEST_F`）

新增 `tests/test_proxy_file_import.cpp`（临时 SQLite 文件；**复用 `tests/test_task_stats_exposure.cpp:36-63` 的 **36 列** ProfileItem（含 `Region`；INSERT 只写 35 列）/ 15 列 SubItem / 6 列 ProfileExItem fixture**，不要真去"最小化"列；禁止生产库）：

1. `ImportsPlainVmessLinesIntoExistingSubscription`
2. `ImportsBase64Body`
3. `StripsBomAndNormalisesCrlfBlankLines`（2 节点 + 3 空行 → `failed==0`）
4. `SkipsSameSubscriptionDuplicates`
5. `CountsCrossSubscriptionDuplicatesSeparately`（节点先入 A，再导入 B）
6. `CountsNullSubIdAsOtherSubscription`（NULL/空 Subid 行，断言不崩、计入 otherSub）
7. `CountsMalformedLinesAsFailedAndKeepsValidOnes`
8. `MissingFileFailsWithOpenError`
9. `EmptyFileFailsWithNoProxies`
10. `JsonFileFailsWithNoProxies`
11. `MissingSubscriptionFailsAndWritesNothing`
12. `OversizeFileFailsWhileReading`（分块读取中即拒绝）
13. `TooManyLinesFailsBeforeParse`（可注入 `maxLines=2`；**带尾换行与不带尾换行两种** 3 行文件均拒；不要求 spy "解析器未被调用"）
14. `CancelledBeforeWriteLeavesNoRows`
15. `CancelledDuringWriteRollsBack`（直接调用 `updateProfileItems`，N=1 与 N=300 两档；断言 0 行、`stats.cancelled`）
16. `CommittedWriteSurvivesLateCancel`（`stats.committed == true`；任务体映射 `ctx.committed`）
17. `WriteStatsMatchInsertedDuplicateInvalidFailed`
18. `SubIdIsForcedOntoEveryProfile`
19. `InvalidNodesProduceSamples`（私网地址 → `invalid` + 样本）
20. `ChineseDirectoryPathImports`（`fs::temp_directory_path() / L"导入测试"`）
21. `Base64OverNodeLimitFailsAfterParse`（base64 展开 >maxProfiles → too-many-nodes；承认只有解析后兜底）
22. `AllInvalidProfilesStillCommit`（`Ok` → `result.committed=true`，0 行）
23. `WriteExceptionRollsBackAndRethrows`（注入可抛异常的 helper 或模拟 `bad_alloc` 路径；断言无开放事务）

新增 `tests/test_profile_write_stats.cpp` 或并入上表（覆盖 `nullptr` 统计、事务失败、ROLLBACK 返回码）。

扩展：

- `tests/test_mutex_policy.cpp`：`ImportProxyFileIsWorkerTask`。
- `tests/test_task_type.cpp`：`kAllTypes`/`enumName` 加新枚举。

### 7.3 UI（UITests）

新增 `tests/ui/TestImportProxyFile.cpp`，tag `[importproxyfile]`，注册 `UI_IMPORTPROXYFILE`：

- 自建沙箱，种子 1 个订阅 + 1 个节点于另一订阅（覆盖 E11）。
- **先等待初始订阅列表加载完成并选中种子订阅行**（`getSelectedSubId()` 非空），否则入口会弹"请先选择一个订阅"而不是文件对话框（V1）。
- 先投递一个长任务使队列忙，再 `WM_COMMAND` 触发导入 → 断言任务列表出现 `QUEUED`（AC-4）。
- 文件对话框：`findPopup(pid, Unknown)`，在对话框内找 `Edit` 用 `UiElement::setText(path)`，点「打开」。
- 断言：任务最终 `COMPLETED`；代理列表新增（或跨订阅场景不新增）；**等异步加载完成后**状态栏为摘要（AC-18）；报告文件含 `total:`；跨订阅场景报告含 `skipped (other subscription):`。
- 若 common item dialog 的 UIA 不稳定：用例骨架保留并**不注册为通过**（注释 `[.]` 或明确的未验证标记），AC-4/AC-11/AC-18 由 §7.4 人工验收覆盖，**不得以空断言/`GTEST_SKIP` 冒充验证通过**。

### 7.4 手工验收

1. 选中订阅 → 文件 → 从文件导入代理 → `docs/test/vmes_list.txt`（21 条）→ 任务完成、代理数增加。
2. 再导入同一文件 → 全部重复跳过。
3. 把其中 1 个节点先放入另一订阅，再导入到目标订阅 → 摘要显示"其中 1 已属于其他订阅"。
4. 用 Notepad 另存一份含空行的 CRLF 文件 → 失败数为 0。
5. 批量测试运行时导入 → QUEUED，UI 不卡；取消排队 → 不新增。
6. 大文件中途取消 → 零写入、CANCELLED。
7. 导入运行时点「添加订阅」→ 提示任务进行中。
8. 导入完成后状态栏保持摘要；等待列表加载完成后再观察 3 s。
9. 把文件放进中文用户名/中文目录 → 能导入。
10. 21 条文件在写库瞬间取消（可用大文件放大窗口）→ 要么零写入且 CANCELLED，要么已写入且 COMPLETED，不得出现 CANCELLED + 新增。

## 8. 风险与未决

| # | 风险 | 影响 | 处置 |
|---|------|------|------|
| R1 | `updateProfileItems` 既有失败分支已 `COMMIT` | 写失败时可能已提交部分行 | 本次加入取消 `ROLLBACK` 与统计；完整 `db::Transaction` RAII 另案 |
| R2 | 跨订阅全局去重 | 目标订阅可能零新增 | 单独计数 + 明确摘要（D10）；不改去重键 |
| R3 | 文件对话框 UIA 自动化不稳 | AC-4/11/18 自动验证受限 | 手工验收兜底；不伪造 AC |
| R4 | 16 MiB/100k 行/100k 节点是经验值 | 超大合法订阅被拒；100k 仍可能占用百 MB 级内存 | 错误码 + 文档；**不承诺低内存**；可配置化留待后续 |
| R5 | 导入节点与网络更新共用去重键 | 更新可能跳过同键节点 | 既有行为；E15 说明 |
| R6 | `TaskQueue::stop` 的 join 无超时；取消后仍要整笔 ROLLBACK | 关窗可能等待数秒（大事务/慢盘更久） | 取消检查缩到 16 条 + COMMIT 前再查；仍**不承诺**硬上界；残余风险记录，不在本次改 `stop` |
| R7 | `SubitemUpdaterV2` 构造无 I/O（已核验 `:140-150`） | 未来若引入 Xray 启动会有副作用 | 实现时保持构造轻量；变化则改为注入实例 |
| R8 | `ParseStats` 分桶依赖解析器不变量 | 统计偏差 | 用显式失败桶（R7）+ 单测混合样例；不闭合时 WARN |
| R9 | 静默在线探活线程用同一 `db_` 写 `ProfileExItem`，且 `isBusy()` 不覆盖探活 | 导入事务期间探活写入被并入；取消 ROLLBACK 会丢掉一轮探活结果 | 周期性可重算，接受；若不可接受，后续让探活写走独立连接/在导入期间暂停 |
| R10 | `cancelRequested_` 是 AppController 的原子量，与 `TaskQueue::cancelRequested_` 不同 | 误删任务体重置会让既有 `TaskCancelResetGuardTest` 红，并可能让排队任务继承取消 | R2 明确保留重置；取消语义只走 `ctx.cancelFlag` |
| R11 | >MAX_PATH / UNC 路径 | 可能 `open-failed`；不承诺 `\\?\` | E23 + 手工验收；不崩溃 |
| R12 | 状态栏保护位是一次性；启动初期可能双 `ProxyListLoaded` | 摘要可能被第二次 "Loaded subscription" 覆盖 | UI 路径要求已选中订阅（首次加载完成后才可能），实际不可达；AC-18 限定"无用户新操作、一次加载"；用户点击覆盖属预期 |
| R13 | 若 `ROLLBACK` 本身失败（磁盘/IO 错误） | 连接可能仍带开放事务 | 入口检测 `sqlite3_get_autocommit==0` 拒绝；失败记 ERR；仍记为残余，需重启恢复 |
| R14 | 整段 base64 无法在 parse 前做行数门禁 | 解析期仍可能物化大量对象 | 解析后 `maxProfiles` 兜底；文档明确不承诺 base64 低内存 |
| R15 | UI 文件对话框 UIA 可能找不到 Edit/按钮 | AC-4/11/18 自动化受限 | 用例不注册为通过；手工验收；不伪造 |

## 9. 实现与验证（2026-12-04）

### 9.1 实现落点

| 模块 | 落点 |
|------|------|
| 任务类型 | `include/task/TaskType.h` / `src/task/TaskType.cpp` / `src/task/MutexPolicy.cpp` |
| 队列取消/终态 | `include/task/TaskQueue.h`（`TaskContext::committed`、atomic `currentCancelFlag_`）/ `src/task/TaskQueue.cpp` |
| 写库 | `include/SubitemUpdaterV2.h`（`updateProfileItems` 提 public、`ProfileWriteStats`）/ `src/SubitemUpdaterV2.cpp` |
| 导入服务 | `include/service/ProxyFileImportService.h` / `src/service/ProxyFileImportService.cpp` |
| UI | `src/ui/AppController.*`、`src/ui/MainFrame.*`、`src/ui/SubscriptionPanel.*`、`src/ui/TaskMonitorPanel.cpp` |
| 报告 | `src/task/TaskReportService.cpp`（可选 `skipped (other subscription)` 行） |
| i18n | `resources/i18n/strings.json` + 生成的 `StringId.h` / `StringTable.cpp` |
| 测试 | `tests/test_proxy_file_import.cpp`（20 例）、`tests/test_task_queue.cpp`（取消/committed）、`tests/test_task_report_service.cpp`、`tests/test_task_stats.cpp`、`tests/test_mutex_policy.cpp`、`tests/test_task_type.cpp`、`tests/ui/TestMenuAction.cpp`、`tests/ui/framework/ListView.h` |
| 构建 | `CMakeLists.txt`（CORE_SOURCES + `ProxyFileImportServiceTest`） |

实现期偏差：

- `TaskReportService` 只在 `skippedOtherSub > 0` 时追加一行，既有报告格式不变。
- UI 文件对话框的**实际导入**未自动化：`UI_MENUACTION` 覆盖菜单项存在与"无选中订阅"提示；文件选择/导入链路由服务单测与手工验收覆盖（见 §9.3 未验证项）。
- UI 门禁期间发现：锁定/RDP 断开等场景 `GetCursorPos()` 失败时，`TaskMonitorPanel::onListLeave` 原先把"未知"当"离开"并取消 dwell；现改为无法取得光标时保留 dwell/浮层。该修复与导入功能同批交付。

### 9.2 验证结果（2026-12-04）

| 项目 | 命令 | 结果 |
|------|------|------|
| Debug 构建 | `cmake --preset debug` + `cmake --build --preset debug --parallel 6` | EXIT 0 |
| 定向单测 | `ctest -R "TaskQueueTest|MutexPolicyTest|TaskTypeLabelTest|TaskStatsTest|TaskReportServiceTest|TaskCancelResetGuard|ProxyFileImportServiceTest"` | 7/7 passed |
| 非 UI 全量 | `ctest -E "UI_"` | **71/71 passed**（109.53 s，最终 `86d6df4`） |
| UI 全量 | `ctest -R "^UI_"` | **18/18 passed**（`UI_FLOATINGWIDGET` 既有 Disabled） |
| UI 门禁脚本 | `scripts/build-and-test.bat` | **EXIT 0 / ALL TESTS PASSED**（221.09 s） |
| Release 构建 | `cmake --preset release` + `cmake --build --preset release --parallel 6` | EXIT 0 |
| Release 打包校验 | `scripts/package-win7-release.ps1` | EXIT 0；两个全静态 EXE，无 MinGW/wx 运行时 DLL，无需 zip |
| Release 冒烟 | `ctest --test-dir build-msvcrt-win32-release -R "ProxyFileImportServiceTest|SubscriptionParserTest|UI_MENUACTION"` | 3/3 passed（14.41 s；最终 `86d6df4` 构建） |

Release 产物（`bin/`，未发布）：

| 文件 | 大小 | sha256 |
|------|------|--------|
| `validproxy.exe` | 31,508,141 B | `68F8E952AB92663E9EFAFC9ED6B63D748293DCC3C4F2B33440A1C1DECB06D42E` |
| `validproxy-cli.exe` | 10,023,106 B | `30C964935ABA56F232E52E0C411BD6F5B4DE003D3392AC988F9E089E8EC555BC` |

版本自报：`v1.6.3-15-g86d6df4-dirty`，`Git commit: 86d6df4`，`Runtime ABI: msvcrt`。`-dirty` 仅因工作区存在**既有的** `bin/config.json` 运行时改动（未纳入提交）。

> 说明：上表为 2026-12-04 最终 Release；此前 `581d58e` 构建已被 `86d6df4`（`//` 元数据/base64 解析修复，见 `docs/bugfix/2026-12-04-Bugfix-SubscriptionParser-MetadataComments-v1.0.md`）取代。

### 9.3 未验证项

- 在真实 GUI 中通过**文件对话框**选择文件并完成导入：未做 UI 自动化（native common item dialog），也未做人工点击验收。服务层 20 例覆盖解析/写库/取消/统计；菜单命令与无选中订阅提示由 `UI_MENUACTION` 覆盖。
- >MAX_PATH / UNC 路径、真实 GBK 备注文本：仅边界设计，未现场验证。
- 静默探活与导入并发时，取消回滚会丢一轮探活结果（设计已接受，未做注入测试）。

## 10. 变更记录

| 版本 | 日期 | 变更 |
|------|------|------|
| v1.0 | 2026-12-02 | 初始草案 |
| v1.1 | 2026-12-02 | 第一轮评审修订：R0 修复 `TaskContext::cancelFlag` 死通道；R3/R7 区分跨订阅重复并显式展示；R4 CRLF 归一化；R5 节点上限；R6 写库取消 ROLLBACK + 统计样本；R9 修复状态栏摘要被覆盖；R10 去掉 `*.json`；R12 补「添加订阅」`isBusy()` 门禁；AC 扩至 21 条 |
| v1.2 | 2026-12-02 | 第二轮评审修订：R2 恢复 `AppController::cancelRequested_` 重置（区分两个同名变量）+ 路径改 `std::filesystem::path`；R3 UI 线程零 DB；R4 分块读取、行数上限前置；R5 100k 行/节点；R6 `updateProfileItems` 提 public、NULL 安全取 `Subid`、取消检查 16 条 + COMMIT 前置 + 已提交三态；R7 去掉无数据源的行号样本、`TaskStats.skippedOtherSub` + 报告行；R9 改为"摘要接管保护位"而非清空，并删除重复 if/else；AC 扩至 22 条 |
| v1.3 | 2026-12-02 | 第三轮评审修订：R2 补 `isRunning_ = true`；R4/R5 行数改为 `\n`+末行修正、base64 只做解析后兜底；R6 `BEGIN/COMMIT` 返回码校验、异常路径 finalize+ROLLBACK+rethrow、入口拒绝遗留事务、`ProfileWriteStats` 明确命名空间级；R7 拆分 `failedOnly`/`failedTotal`，`TaskStats.skippedOtherSub` 追加到末尾；R8 运行中取消报告计数归零、`Ok` 即 committed；R9 摘要参数口径 + 保护位残余；R10 命令 ID 改 `+410`；AC 扩至 27 条 |
