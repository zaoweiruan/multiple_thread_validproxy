# Spec 2026-12-02 从本地文本文件批量导入代理（TaskQueue 队列任务） v1.0

- **文档编号**: `2026-12-02-Spec-ImportProxiesFromFileTask`
- **类型**: spec
- **模块**: `TaskType` / `TaskQueue` / `AppController` / `SubscriptionPanel` / `MainFrame` / 新增 `ProxyFileImportService`
- **日期**: 2026-12-02
- **状态**: 🟡 draft（仅设计，未实现）
- **关联**:
  - `docs/specs/2026-11-06-Spec-TaskQueueAdmissionAndFinishedHistory-v1.2.md`（`isBusy()` 同步 DB 写门禁 G10/G11/G12）
  - `docs/specs/2026-11-24-Spec-TaskReportHover-v1.0.md`（任务完成报告 + 悬停）
  - `docs/specs/2026-08-05-Spec-ImportProxyValidation-v1.0.md`（导入时的代理有效性过滤）

## 1. 背景与目标

### 1.1 现状（已核验）

| 事实 | 证据 |
|------|------|
| GUI 只能导入**订阅 URL**：`AppController::importSubscription` 同步调用 `Importer::importSingleUrl`，要求 `http(s)://` 且域名合法 | `src/ui/AppController.cpp:460-473`、`src/update/Importer.cpp:183-233`、`src/Utils.cpp` `isValidUrlFormat` |
| CLI `-IS <file>` 导入的也是**订阅配置**（每行一个订阅 URL + 可选备注），不是代理分享链接 | `src/main_cli.cpp:592-599`、`src/update/Importer.cpp:64-181` |
| 代理分享链接解析器已存在，支持明文逐行 `vmess://` / `vless://` / `ss://` / `trojan://` / `hy2://`，也支持整段 base64 与 `#` 元数据行 | `src/update/SubscriptionParser.cpp:173-300` |
| 解析结果写入 `ProfileItem` 的唯一批量入口是 `SubitemUpdaterV2::updateProfileItems`（事务、去重、`isValidProxy` 过滤、`ProfileExItem` 初始化） | `src/SubitemUpdaterV2.cpp:874-1039` |
| 该入口**忽略 `subid` 形参**，实际使用每条 `Profileitem::subid`；解析器已把目标 subId 写入每条记录 | `src/SubitemUpdaterV2.cpp:875`、`src/update/SubscriptionParser.cpp:261-263` |
| `TaskQueue` 只有**一个 worker 线程**，任务天然串行；`submit()` 内部**不调用** `MutexPolicy`，生产代码唯一 `MutexPolicy` 调用点是 `findProxyByIndexIdAsync` | `src/task/TaskQueue.cpp:111-160`、`docs/specs/2026-11-06-Spec-TaskQueueAdmissionAndFinishedHistory-v1.2.md:64-65` |
| `isBusy() = isRunning() || queueDepth() > 0`；编辑/删除订阅、删除代理在 `isBusy()` 时拒绝 | `src/ui/AppController.h:127`、`src/ui/SubscriptionPanel.cpp:428/454/515` |

### 1.2 目标

1. 新增入口：选择本地文本文件，把文件中的分享链接批量导入到**已存在的订阅**下。
2. 导入动作作为新的 `TaskType::IMPORT_PROXY_FILE` 进入 `TaskQueue`：
   - UI 线程只做文件选择与入队，**不读取文件、不解析、不写库**；
   - 任务在 worker 线程执行，与更新/测试/去重等任务**串行**，天然避免共享 `db_` 上的写-写竞态；
   - 支持排队可见、排队取消、完成报告（复用 `TaskFinishedSink`）。
3. 导入后代理列表与订阅计数自动刷新，无需用户手动刷新。

### 1.3 非目标

- 不把 `file://...` 或本地路径当作订阅 URL（`SubItem.Url` 的校验与网络更新语义不变）。
- **不创建新订阅**：目标订阅必须已存在（理由见 §5 D1）。
- 不改造现有「添加订阅」同步路径（其缺失 `isBusy()` 门禁是 2026-12-02 核查出的独立问题，另案处理）。
- 不实现拖放文件、不支持 GBK 转码、不做断点续传。
- 不新增报告格式；只填充既有 `TaskStats`。

## 2. 术语

| 术语 | 定义 |
|------|------|
| 导入文件 | UTF-8/ASCII 文本；每行一条分享链接，允许整体 base64，允许空行与 `#` 开头元数据行，允许 CRLF |
| 目标订阅 | 已存在的 `SubItem` 行（`Subitem.Id`），导入的 `ProfileItem.Subid` 取该值 |
| 有效行 | 解析器产出一条 `Profileitem` 的输入行 |
| 未解析行 | 非空、非 `#` 注释，但解析器没有产出任何 `Profileitem` 的行 |
| 重复 | `updateProfileItems` 去重键（`Address + Port + ConfigType + Id + Network`，大小写不敏感）已存在的记录 |

## 3. 需求

### R1 任务类型

- 新增 `task::TaskType::IMPORT_PROXY_FILE`（命名与 `UPDATE_SUBSCRIPTION` 等一致）。
- `taskTypeToString` 必须覆盖该枚举，返回 i18n 标签，例如 `导入代理文件 (IMPORT_PROXY_FILE)`；不得落到 `UNKNOWN`。
- 在 `MutexPolicy.cpp` 的 `isWorkerTask()` 中归入 worker task（与 `UPDATE_ALL` / `DEDUP` 同级）。
  - 当前 `TaskQueue::submit` 不调用 `decide()`，所以该归类**不是**运行时准入条件；
  - 归类的意义是保持静态语义正确，供未来准入改造与 `canRunConcurrently` 使用。
- 任务类型标签通过 `resources/i18n/strings.json` 新增 `TaskType.ImportProxyFile`，再运行 `scripts/gen-i18n.ps1` 生成 `StringId.h` / `StringTable.cpp`；**禁止手改生成文件**。

### R2 入队接口

新增：

```cpp
// src/ui/AppController.h
void importProxiesFromFileAsync(const std::string& filePath,
                                const std::string& subId,
                                wxEvtHandler* wxHandler);
```

实现要点（与 `updateSubscriptionAsync` 的既有范式一致）：

```cpp
taskQueue_.submit(task::TaskType::IMPORT_PROXY_FILE,
    [this, filePath, subId, wxHandler](task::TaskContext& ctx) {
        ScopeGuard<std::atomic<bool>> _guard{isRunning_};
        isRunning_ = true;
        ScopeGuard<std::atomic<int>> _taskGuard{currentTaskType_};
        currentTaskType_.store(static_cast<int>(task::TaskType::IMPORT_PROXY_FILE));
        cancelRequested_ = false;          // 只在 worker 上重置（既有规范）
        // ... 调用 service::ProxyFileImportService::importFile(...)
    }, 1, task::TaskCallbacks{...}, subId);
```

- 优先级 `1`（normal）；不插队到正在运行的批量测试之前。
- `targetId = subId`，供任务列表展示与报告定位。
- 不新增线程；不修改 `TaskQueue` 的调度语义。
- `onQueued`：沿用 `TaskQueue` 的 `TaskQueue: queued ...` 日志；不再弹模态框。
  - UI 侧通过每秒刷新的任务列表看到 `QUEUED` 行即可（`TaskMonitorPanel` 已支持）。

### R3 目标订阅

- 入口必须拿到非空 `subId`：
  - 订阅面板右键入口：取当前选中行；
  - 文件菜单入口：取 `subPanel_->getSelectedSubId()`；
  - 为空 → 弹提示 `请先选择一个订阅。`，**不入队**。
- 入队前用 `SubitemDAO::getAll()`（只读）校验目标存在；不存在 → 提示 `所选订阅不存在，请刷新后重试。`，不入队。
- 任务体开始后再校验一次（防御排队期间的外部变化）；不存在 → `FAILED`，`error = "sub-missing"`。
- 不写 `SubItem` 表。

### R4 文件读取

- 由任务体在 worker 线程读取，`std::ifstream(path, std::ios::binary)`。
- 大小上限 `kMaxImportFileBytes = 16 MiB`：
  - 先 `seekg(0, end)` / `tellg()` 判断；流状态异常时按「无法打开」处理；
  - 超过上限 → `FAILED`，`error = "too-large"`，不把文件读进内存。
- 读取失败（不存在/无权限/目录）→ `FAILED`，`error = "open-failed"`。
- 去掉文件开头 UTF-8 BOM（`EF BB BF`）；不做其他转码。非 UTF-8 字节按原样交给解析器（可能入库乱码备注，但不崩溃）。
- 空文件（去掉 BOM 后仅空白）→ `FAILED`，`error = "no-proxies"`。

### R5 解析

- 使用 `update::SubscriptionParser::parse(content, subId, stats)`，复用既有能力：
  - 明文逐行分享链接；
  - 整段 base64；
  - `#profile-title:` 等元数据行；
  - CRLF / 空行；
  - 误挂 `vmess://` 的明文 vless 容错。
- 解析结果为空 → `FAILED`，`error = "no-proxies"`。
- 解析后、写库前**强制**把每条 `Profileitem::subid` 设为入口 `subId`（防御解析器未来变更；当前解析器已设置）。不得依赖 `updateProfileItems` 的 `subid` 形参（该形参被忽略）。
- 未解析行不中止导入；按 R7 计入 `failed`。

### R6 写库

- 由 `service::ProxyFileImportService` 调用：

```cpp
update::SubitemUpdaterV2 updater(db_, config_.proxy.xray_executable, config_, nullptr, "");
update::ProfileWriteStats writeStats;
bool ok = updater.updateProfileItems(subId, profiles, &writeStats);
```

- 复用其既有语义（不在本 Spec 重写）：
  - `BEGIN TRANSACTION` / `COMMIT`；
  - `isValidProxy` 预过滤（无效节点不进库）；
  - 去重命中则跳过并保留既有 `IndexId`；
  - 新节点同步写入 `ProfileExItem` 初始行。
- 为拿到统计，`updateProfileItems` 增加**可选出参**（默认 `nullptr`，既有调用点零改动）：

```cpp
namespace update {
struct ProfileWriteStats {
    int inserted = 0;    // 实际插入的 ProfileItem 数
    int duplicates = 0;  // 去重命中数
    int invalid = 0;     // isValidProxy 过滤掉的数量
    int failed = 0;      // sqlite3_step 插入失败数
};
}
bool updateProfileItems(const std::string& subid,
                        const std::vector<db::models::Profileitem>& profiles,
                        ProfileWriteStats* stats = nullptr);
```

- 写库返回 `false`（prepare 失败等）→ 任务 `FAILED`，`error = "write-failed"`。
- `ProfileWriteStats` 只做计数，不改变既有返回值语义（重复跳过仍返回 true）。

### R7 统计口径

设：

- `parsed = profiles.size()`（解析器产出的候选数，写库前）；
- `unparsed = max(0, stats.lineCount - stats.vmessOk - stats.otherOk - stats.metadataCommentLines - stats.droppedEmptyLine)`；
  - `ParseStats` 的等式不变量若在实现时被证伪，退化为「非空且非注释且未产出节点」的显式计数，并在实现中加 WARN；不得出现负数。
- `invalid = writeStats.invalid`，`duplicates = writeStats.duplicates`，`insertFailed = writeStats.failed`。

则：

| 字段 | 计算 |
|------|------|
| `total` | `parsed + unparsed` |
| `success` | `writeStats.inserted` |
| `skipped` | `writeStats.duplicates` |
| `failed` | `unparsed + invalid + insertFailed` |

- 必须满足 `total == success + skipped + failed`；实现时用 `max(0, ...)` 与最终 clamp 兜底，并在不闭合时写 `WARN`（不抛异常）。
- 填入 `ctx.stats`，由既有 `TaskFinishedSink` 生成 `report_<taskId>.txt`；本功能不新增报告代码。
- `ctx.updateMethods` 保持空（非网络更新任务）。
- `TaskStats.failures` 不强制填充（既有约定允许「有计数无身份」）；若实现方便，最多记录前 10 条未解析行/无效节点的 `name = "line <N>"`、`id` 为空。

### R8 终态与取消

| 情况 | 终态 | 说明 |
|------|------|------|
| 文件打开失败 / 超限 / 无有效节点 / 目标不存在 / 写库失败 | `FAILED` | 任务体设 `ctx.hasOutcome = true; ctx.outcome = TaskStatus::FAILED;` |
| 部分行未解析 / 部分节点无效 / 部分重复 | `COMPLETED` | 统计里体现 `failed/skipped`，不把整任务判失败 |
| 排队中被取消（`TaskQueue::cancel`） | `CANCELLED` | 任务体从未执行，不写库 |
| 运行中取消（`ctx.isCancelled()`） | `CANCELLED` | 只在阶段检查点响应：读取前、解析后、写库前；**写库事务开始后不打断** |

- 取消是尽力而为：写库前收到取消 → 不写库；写库已提交后收到取消 → 数据保留，任务仍可能按取消意图归档为 `CANCELLED`（与队列既有终态判定一致），报告统计如实反映已写入数量。
- 本功能不改变 `TaskQueue` 的取消语义，也不调用 `forceRelease`。

### R9 UI 反馈与刷新

- 任务体结束时（成功或失败）向 `wxHandler` 投递：
  1. `StatusUpdateEvent(0, ui::refresh_cmd::kRowsChanged)` —— 让 `MainFrame` 重载代理列表与订阅计数；
  2. `StatusUpdateEvent(0, i18n::u8f(ImportProxy_Status_Imported, {...}))` 或失败文案 —— 覆盖状态栏摘要。
- 两个事件按上述顺序 `wxQueueEvent`；`kRowsChanged` 的映射文案会被后一条摘要覆盖。
- 成功摘要示例（中/英由 i18n 决定）：`代理导入完成：成功 {}，重复跳过 {}，失败 {}`。
- 失败摘要示例：`代理导入失败：{}`，`{}` 为稳定错误码（`open-failed` / `too-large` / `no-proxies` / `sub-missing` / `write-failed`）。
- 不弹成功模态框；失败也不弹模态框（任务列表的 `FAILED` 行 + 状态栏 + 日志/报告足够）。若业主希望失败弹框，另立决策。

### R10 入口

| 入口 | 改动 | 可用性 |
|------|------|--------|
| 主菜单「文件」 | 新增 `ID_MENU_IMPORT_PROXY_FILE = wxID_HIGHEST + 115`，文案「从文件导入代理…」 | 始终可点；无选中订阅时提示后返回 |
| 订阅面板右键 | 新增 `ID_SUB_IMPORT_PROXY_FILE = wxID_HIGHEST + 407`，文案同上 | 仅当有选中订阅时可用（与更新/测试一致） |

- 文件对话框：`wxFileDialog(this, 标题, 默认目录, "", wildcard, wxFD_OPEN | wxFD_FILE_MUST_EXIST)`
  - wildcard：`文本/订阅文件 (*.txt;*.list;*.json)|*.txt;*.list;*.json|所有文件 (*.*)|*.*`
  - 默认目录：进程内静态「上次成功导入目录」，首次为当前工作目录；不写入配置文件。
- 选择文件并确认后立即入队并返回；对话框关闭前不执行任何 DB 操作。
- 任务运行时入口保持可用（这就是队列化的目的）；若已有任务在跑/排队，导入排在其后。

### R11 i18n

新增 `resources/i18n/strings.json` 条目（zh/en 成对，占位符数量一致）：

| id | zh | en |
|----|----|----|
| `MainFrame.Menu.ImportProxyFile` | `从文件导入代理…` | `Import Proxies from File…` |
| `Subscription.Menu.ImportProxyFile` | `从文件导入代理…` | `Import Proxies from File…` |
| `TaskType.ImportProxyFile` | `导入代理文件 (IMPORT_PROXY_FILE)` | `Import proxies from file (IMPORT_PROXY_FILE)` |
| `ImportProxy.Dialog.Title` | `从文件导入代理` | `Import Proxies from File` |
| `ImportProxy.Message.NoSubscription` | `请先选择一个订阅。` | `Select a subscription first.` |
| `ImportProxy.Message.SubscriptionMissing` | `所选订阅不存在，请刷新后重试。` | `The selected subscription no longer exists. Refresh and try again.` |
| `ImportProxy.Status.Imported` | `代理导入完成：成功 {}，重复跳过 {}，失败 {}` | `Proxy import finished: {} added, {} duplicates skipped, {} failed` |
| `ImportProxy.Status.Failed` | `代理导入失败：{}` | `Proxy import failed: {}` |
| `ImportProxy.FileDialog.Wildcard` | `文本/订阅文件 (*.txt;*.list;*.json)\|*.txt;*.list;*.json\|所有文件 (*.*)\|*.*` | `Text/subscription files (*.txt;*.list;*.json)\|*.txt;*.list;*.json\|All files (*.*)\|*.*` |

- 运行 `powershell -File scripts/gen-i18n.ps1`；再运行 `-Check` 确认一致。
- 任务日志/报告中的类型名与错误码用英文稳定标识，不随 UI 语言变化。

## 4. 边界与场景

| # | 场景 | 期望 |
|---|------|------|
| E1 | 没有选中订阅点入口 | 提示 `请先选择一个订阅`，不入队，DB 不变 |
| E2 | 已有批量测试在跑，点导入 | 任务 `QUEUED`；UI 不阻塞；批量测试结束后导入才开始 |
| E3 | 导入排队期间编辑/删除订阅、删除代理 | 既有 `isBusy()` 门禁拒绝（`queueDepth > 0`），不会与导入抢写 |
| E4 | 文件不存在/无权限 | `FAILED`，`error=open-failed`，报告 total=0 |
| E5 | 文件 >16 MiB | `FAILED`，`error=too-large`，不读入内存 |
| E6 | UTF-8 BOM + CRLF | 正常解析，BOM 不产生一条未解析行 |
| E7 | 整段 base64 订阅正文 | 正常解析 |
| E8 | 只有空行/`#` 注释 | `FAILED`，`error=no-proxies` |
| E9 | 全部节点已存在 | `COMPLETED`，`success=0, skipped=N, failed=0` |
| E10 | 有效行 + 畸形行混合 | `COMPLETED`，`success>0, failed>0`，有效节点照常入库 |
| E11 | 目标订阅在入队后被删除 | 删除被 `isBusy()` 拒绝；任务体二次校验仍失败时 `FAILED`，不写库 |
| E12 | 导入完成前退出应用 | `TaskQueue::stop` 取消排队任务；运行中任务按取消语义收尾；事务原子，不产生半写 |
| E13 | 同一文件连续导入两次 | 第二次全部去重，不新增行 |
| E14 | 导入后对同一订阅执行网络更新 | 网络更新只增补自身节点，不删除导入节点（现有去重不按 SubId 删除）；文档记录该语义 |
| E15 | 文件含非 UTF-8（如 GBK）备注 | 行为与既有订阅一致：链接仍按 ASCII 解析；备注可能乱码；不崩溃 |
| E16 | 取消排队中的导入 | 任务从队列移除，`CANCELLED`，不写库 |
| E17 | 写库事务进行中取消 | 不打断；事务提交后任务可按取消意图归档，报告如实统计 |

## 5. 设计决策

| # | 决策 | 理由 |
|---|------|------|
| D1 | **目标订阅必须已存在**，不自动创建新订阅容器 | 创建容器需要伪造/留空 `SubItem.Url`，会让后续「更新」对空 URL/file:// 发请求，并破坏编辑对话框的 URL 校验语义；归属关系也应由用户显式选择。若业主需要「零订阅也能导入」，另立 Spec 定义本地订阅源 |
| D2 | 优先级 normal（1），不插队 | 导入是短任务但不应打断长批量测试；排队语义对用户可见 |
| D3 | 不调用 `MutexPolicy::decide` 做准入拒绝 | `TaskQueue` 只有单 worker，串行即安全；拒绝会让用户在忙时丢失导入动作。归类为 worker 仅保持静态语义 |
| D4 | 失败不弹模态框 | 任务列表已有 `FAILED` 行 + 报告 + 状态栏；避免在批量任务运行时叠加模态 |
| D5 | 16 MiB 上限 | 正常订阅文本远小于此；防止误选大文件造成内存峰值 |
| D6 | 只支持 UTF-8/ASCII | 与 `SubscriptionParser` 及既有订阅链路一致；GBK 转码需要引入编码库，超出本次范围 |
| D7 | 写库前强制覆盖 `subid` | `updateProfileItems` 忽略形参，可靠性只能落在每条记录上；这是防御性约束 |

## 6. 验收标准

| AC | 内容 | 验证方式 |
|----|------|----------|
| AC-1 | `IMPORT_PROXY_FILE` 有本地化标签，`taskTypeToString` 不返回 UNKNOWN | `TaskTypeTest` + i18n `-Check` |
| AC-2 | `MutexPolicy` 将其视为 worker task | `MutexPolicyTest` |
| AC-3 | 无选中订阅时入口拒绝且不入队 | UI 用例 + 代码审查 |
| AC-4 | 选择文件后任务以 `QUEUED` 出现在任务列表，UI 线程不阻塞 | UI 用例（断言队列行出现） |
| AC-5 | N 条有效链接 → 目标订阅下新增 N 条 `ProfileItem` | `ProxyFileImportServiceTest`（临时 DB） |
| AC-6 | 重复导入 → 0 新增、`skipped=N` | 同上 |
| AC-7 | 畸形行 → `failed>0`，有效行照常入库 | 同上 |
| AC-8 | 缺失/空文件/无链接 → `FAILED` 且有稳定 `error` | 同上 |
| AC-9 | 完成报告包含 `total/success/failed/skipped`，悬停可看 | UI 用例或 `TaskReportService` 集成断言 |
| AC-10 | 完成后代理列表与订阅计数自动刷新 | UI 用例 |
| AC-11 | 取消排队中的导入 → 不写库、`CANCELLED` | `TaskQueue`/服务单测 |
| AC-12 | BOM + CRLF、整段 base64 均能解析 | 服务单测 |
| AC-13 | 导入与其它任务不并发（单 worker 串行） | 代码审查 + `TaskQueueTest` 既有串行断言 |
| AC-14 | 目标订阅不存在 → `FAILED`，零写入 | 服务单测 |
| AC-15 | >16 MiB → `FAILED`，不 OOM | 服务单测（创建超限临时文件） |
| AC-16 | 运行中取消 → 终态 `CANCELLED`；已提交事务不回滚 | 服务单测 + 文档化语义 |

## 7. 测试计划

### 7.1 非 UI（Google Test / `TEST_F`）

新增 `tests/test_proxy_file_import.cpp`（临时 SQLite 文件；不用生产库）：

1. `ImportsPlainVmessLinesIntoExistingSubscription`
2. `ImportsBase64Body`
3. `StripsUtf8BomAndHandlesCrlf`
4. `SkipsDuplicatesOnSecondImport`
5. `CountsMalformedLinesAsFailedAndKeepsValidOnes`
6. `MissingFileFailsWithOpenError`
7. `EmptyFileFailsWithNoProxies`
8. `MissingSubscriptionFailsAndWritesNothing`
9. `OversizeFileFailsWithoutReading`
10. `CancelledBeforeWriteLeavesNoRows`
11. `WriteStatsMatchInsertedDuplicateInvalidFailed`
12. `SubIdIsForcedOntoEveryProfile`

扩展：

- `tests/test_mutex_policy.cpp`：`ImportProxyFileIsWorkerTask`（与 `UPDATE_ALL` 不可并发）。
- `tests/test_task_type.cpp`：新类型标签非 UNKNOWN（若该文件按枚举表断言，加入新项）。
- `tests/test_task_queue.cpp`：可选，提交一个导入任务验证 `targetId`/排队可见；不重复测串行。

### 7.2 UI（UITests）

新增 `tests/ui/TestImportProxyFile.cpp`，tag `[importproxyfile]`，注册 `UI_IMPORTPROXYFILE`：

- 自建沙箱（参考 `TestAutoTaskReport.cpp` 的 `ui-sandbox-autotask` 模式），种子一个订阅；
- 用 `WM_COMMAND` 触发新菜单 id；
- 等待文件对话框，使用 `framework/UIElement.h` 的 `setText`（UIA ValuePattern）把临时文件路径写入文件名编辑框，点击「打开」；
- 断言：任务列表出现 `IMPORT_PROXY_FILE` 行并最终 `COMPLETED`；代理列表新增 N 行；状态栏包含成功摘要；报告文件存在且统计匹配。
- 若文件对话框自动化在 CI/本机不稳定：保留该用例为 `MANUAL` 记录（写入 Spec §7.3），但 AC-4/AC-10 必须由人工验收覆盖，并在实现阶段说明缺口。

### 7.3 手工验收（若 UI 自动化受限）

1. 选中一个订阅 → 文件 → 从文件导入代理 → 选择 `docs/test/vmes_list.txt`（21 条 vmess）。
2. 任务列表应出现导入行并完成；代理数增加（已存在的按去重跳过）。
3. 立即再导入同一文件 → 全部跳过。
4. 在批量测试运行时导入 → 导入行先 `QUEUED`，测试结束后执行；主窗口不卡。
5. 取消排队中的导入 → 不新增代理。

## 8. 风险与未决

| # | 风险/未决 | 影响 | 处置 |
|---|-----------|------|------|
| R1 | `updateProfileItems` 的 `COMMIT` 在失败分支也已执行（既有实现），事务失败语义不完全干净 | 写失败时可能已提交部分行 | 本 Spec 不重写该函数；`ProfileWriteStats.failed` 如实计数；后续可单独以 `db::Transaction` RAII 改造 |
| R2 | `ParseStats` 等式不变量若与文档不符，`unparsed` 可能偏差 | 报告 total 不准 | 实现时加断言/WARN 与 clamp；单测覆盖混合样例 |
| R3 | 文件对话框 UIA 自动化可能不稳定 | AC-4/AC-10 自动验证受限 | 保留手工验收；不把 UI 自动化缺失当成功能缺失 |
| R4 | 16 MiB 上限是经验值 | 超大合法订阅被拒 | 写进错误码与文档；需要时可配置化 |
| R5 | 导入节点与后续网络更新共用去重键 | 网络更新可能跳过同名同地址节点 | 与既有订阅更新行为一致；文档 E14 说明 |
| R6 | 现有「添加订阅」仍无 `isBusy()` 门禁 | 与本功能无关的既有竞态 | 明确非目标；另案修复 |
| R7 | `SubitemUpdaterV2` 构造函数在 worker 上创建，若未来引入 Xray 启动会产生副作用 | 当前实现只保存参数 | 实现时确认构造无 I/O；若变化，改为注入已构造实例 |

## 9. 变更记录

| 版本 | 日期 | 变更 |
|------|------|------|
| v1.0 | 2026-12-02 | 初始草案：队列化导入、目标订阅约束、解析/写库复用、统计口径、入口与 i18n、16 项 AC |
