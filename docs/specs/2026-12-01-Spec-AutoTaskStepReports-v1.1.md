# Spec 2026-12-01 自动任务子任务独立报告 + 父任务汇总悬停 v1.1

- **文档编号**: `2026-12-01-Spec-AutoTaskStepReports`
- **文档类型**: spec
- **版本**: v1.1（v1.0 经两轮独立评审后修订，评审处置见 §14）
- **模块**: `AutoTaskManager` / `task::TaskQueue` / `task::TaskReportService` / `TaskMonitorPanel`
- **日期**: 2026-12-01
- **状态**: 🟡 draft（待业主确认）
- **关联**:
  - `docs/specs/2026-11-24-Spec-TaskReportHover-v1.0.md`（报告 + 悬停，R1–R5 / D1–D6）
  - `docs/specs/2026-11-25-Spec-TaskReportFormat-v1.0.md`（报告格式 v2）
  - `docs/specs/2026-11-26-Spec-TaskReportLayout-v1.0.md`（横向布局 v3 + 浮层尺寸）
  - `docs/specs/2026-11-03-Spec-TaskQueueMonitorAndLogTabs-v1.2.md`（任务队列监控）
  - `docs/reviews/2026-12-01-Review-AutoTaskStepReports-v1.0.md`（本轮独立评审与处置）
- **实现计划**: `docs/plans/2026-12-01-Plan-AutoTaskStepReports-v1.1.md`

---

## 1. 目标（Goal）

自动任务（AUTO_TASK）当前只产出**一条**步骤级汇总报告，没有任何子任务报告。本 Spec 定义：

1. **每个实际执行的子步骤（step）生成一份独立报告**，文件名/索引互不覆盖；
2. 任务列表**继续展示子任务行**，父任务结束后仍保留（按父分组）；
3. **悬停子任务行** → 显示该子任务自己的报告；
4. **悬停自动任务（父）行** → 显示该次运行**全部子步骤**的汇总（父步骤统计 + 逐步骤分节，**未执行的步骤也要列出并标注**）。

> 第 4 条中"未执行的步骤也要列出"是本版新增的硬要求：`runSteps` 遇到首个 FAILED 即 `break`，其后步骤永远停在 `PENDING`（`src/AutoTaskManager.cpp:239-248`）。若只在"有报告"时才列分节，则"第 1 步失败"这一常见路径下父浮层仍只有 1 节，用户观感依旧是"只报告了第一个子任务"。见 §2.1 F11、§9 E1。

本 Spec 只定义契约；实现与测试按 `docs/plans/2026-12-01-Plan-AutoTaskStepReports-v1.1.md` 执行。

---

## 2. 现状核对（As-is）与差距

### 2.1 代码事实（核验于 `main`@`0694d52`，2026-12-01）

| # | 事实 | 位置 |
|---|------|------|
| F1 | 报告发布只有一个入口：`TaskQueue` 的完成 sink（`taskFinishedSink_(handle, ctx.stats, ctx.updateMethods)`） | `src/task/TaskQueue.cpp:451-459`；`src/ui/AppController.cpp:81-87` |
| F2 | 自动任务子任务行**只是监控行**：由 step observer 构造 `TaskHandle` 后交给 `TaskQueue::setChildTasks()`，**从不进入 `queue_`**，因此永远不经过 sink | `src/ui/AppController.cpp:4458-4479`；`src/task/TaskQueue.cpp:255-275` |
| F3 | 子任务行 `taskId = "auto-<i+1>-<stepName>"`（如 `auto-1-update_all`），**每次运行相同** | `src/ui/AppController.cpp:4465` |
| F4 | 父任务报告统计 = **步骤终态计数**（COMPLETED→success，FAILED/CANCELLED→failed），不含条目级明细 | `src/AutoTaskManager.cpp:88-101`、`:153-166` |
| F5 | 父任务结束时 `children_.clear()`；子行只被复制到 `recentChildren_`，而面板**不渲染 `recentChildren`** → 父一结束子行消失 | `src/task/TaskQueue.cpp:437-447`；`src/ui/TaskMonitorPanel.cpp:285-301` |
| F6 | 悬停浮层只对 `RowFinished` 开放；`RowChild` / `RowCurrent` 不触发 | `src/ui/TaskMonitorPanel.cpp:578`、`:327-355` |
| F7 | 报告服务只有精确键查询 `find(taskId)`，无组合能力；文件名 `report_<taskId>.txt`；`publish` 在整个写盘期间持锁 | `include/task/TaskReportService.h:42-70`；`src/task/TaskReportService.cpp:120-157` |
| F8 | `AutoTaskStepInfo` 只有 `type/name/status/error/started_at/completed_at`（墙钟字符串），无统计量、无 steady 时间戳 | `include/AutoTaskManager.h:34-41` |
| F9 | 底层操作**已支持** `task::TaskStats*` 出参（见 R3 表） | `include/SubitemUpdaterV2.h:70-79`；`include/ProxyBatchTester.h:36-38`；`src/RegionBatchResolver.cpp:152-157` |
| F10 | `formatReport` 的时间字段只接受 **steady tick 十进制字符串**，墙钟 `yyyy-MM-ddTHH:MM:SS` 不可直接用 | `src/task/TaskReportService.cpp:56-84`；`include/task/TaskFormat.h:28` |
| F11 | `runSteps` 遇 FAILED 直接 `break`，后续步骤**不置终态**、保持 `PENDING`；取消/网络中断同样留下未执行步骤 | `src/AutoTaskManager.cpp:239-248`、`:181-189` |
| F12 | 用户按「终止当前」走 `cancelTest()` → `taskQueue_.forceRelease()`：它在任务体仍在运行时把 `current_` 置空、`children_` 清空，并把父任务以 CANCELLED 归档——**不写 `historyChildren`，也不通知 observer 之后还能取到父 id** | `src/ui/AppController.cpp:939-957`；`src/task/TaskQueue.cpp:217-235` |
| F13 | 面板 `refreshNow` 恢复 `hoveredRow_` 时按 `pendingIds_`（taskId）匹配；浮层保留判断第 2 段同样按 `pendingIds_` 比对 | `src/ui/TaskMonitorPanel.cpp:334-355` |
| F14 | 空列表占位行**不经过 `insertRow`**，直接 push `pendingIds_`/`rowIsChild_`/`rowKinds_` | `src/ui/TaskMonitorPanel.cpp:302-309` |
| F15 | 历史淘汰在 **4 处**独立实现（`stop()`/`cancel()`/`cancelAllPending()`/`archiveFinishedLocked()`），只有 1 处是 `archiveFinishedLocked` | `src/task/TaskQueue.cpp:60-61`、`:174-175`、`:200-201`、`:352-353` |
| F16 | `snapshot.history` 是 `history_.rbegin()..rend()`（**新→旧**），与 `historyChildren_` 的自然顺序不同向 | `src/task/TaskQueue.cpp:328` |

### 2.2 差距（Gap）

| 差距 | 说明 |
|------|------|
| **D1 子任务报告不存在** | 子行不进队列 → 不触发 sink → 零子报告。这是"每个子任务单独报告"缺失的**根本原因**。 |
| **D2 子任务标识不区分运行** | `auto-1-update_all` 每次运行相同；补上发布也会互相覆盖，且两次运行的子行在列表里无法区分。 |
| **D3 子行不持久** | 父结束后子行消失（F5）；取消路径更彻底（F12 连归档都没有）。 |
| **D4 子行不可悬停** | 门禁只允许 `RowFinished`（F6）。 |
| **D5 父行无汇总** | 浮层内容 = 单条报告全文，无组合能力（F7）。 |
| **D6 子任务无统计** | 步骤级 `TaskStats` 未采集（F8/F9）。 |
| **D7 未执行步骤不可表达** | 断/取消后 `PENDING` 步骤既无报告也无占位，父浮层无法体现"本次共 4 步、第 2–4 步未执行"（F11）。 |

### 2.3 关于用户报告的症状（证据边界）

当前代码上，界面里唯一能看到的是**父任务报告**，其统计是**步骤计数**（如 `total: 4 | success: 4`），正文无任何子任务明细；子任务报告一份都不存在（F1/F2）。因此"只汇总报告第一个子任务"在代码层面**不可能**是"取了第一条子报告"。

但存在一条**观感完全相同**的路径：第 1 步失败/取消 → `runSteps` break（F11）→ 父报告 `total: 1`、后续步骤无任何内容 → 用户看到的就是"只有第一个"。本版因此把 D7 纳入范围，而不是把它当边界情况。

> **证据边界**：本地 `bin/log` 最新 `report_*.txt` 为 2026-11-27 16:30（DEDUP）；2026-11-27 20:36 那次自动任务未在本地日志目录留下 `report_*.txt`，其日志路径为 `F:\validproxy\...`（VM 侧）。VM 共享通道当前不可用，故**未能复核该次父报告**。F1/F2/F11 的代码路径足以支撑 D1–D7，但"用户当时究竟走的是哪条路径"仍待现场件（`autotask_state.json` 或截图）确认。

---

## 3. 需求（Requirements）

### R1 每个实际执行的子步骤一份独立报告

- 发布时机：step observer 收到该步骤**终态**（`COMPLETED`/`FAILED`/`CANCELLED`）、且该步骤**本次运行内确实启动过**（`steady_completed_at` 非空）时发布一次；同一报告键只发布一次（observer 在 `runSteps` 末尾还有一次 `writeState()`，会重复推送终态，必须去重）。
- 发布失败（写盘失败）只 WARN，**不得**改变步骤结果、不得中断自动任务（沿用 `publish` 契约）。
- **未实际执行的步骤不发布报告**（不伪造）。它们由 R6 在父浮层里以 `(no report)` 分节体面呈现。

### R2 子任务报告标识（run-unique）

- 键：`<parentTaskId>-step-<NNN>`，`NNN` 为 **1 基、3 位零填充**步骤序号（例：`task-1795783019254175000-0-step-001`）。
- `parentTaskId` = 该次 AUTO_TASK 在 `TaskQueue` 中的 `taskId`。**必须在任务体开始时一次性捕获**（§5.4），不得每次 observer 现取：`forceRelease()` 会在任务仍在运行时把 `current_` 置空（F12），现取会让取消后的步骤全部失去父 id。
- 键通过 `TaskHandle::reportKey` 承载；空值语义 = 用 `taskId`（对既有任务零影响）。
- 磁盘文件 `<logDir>/report_<reportKey>.txt`；内存索引键同为 `reportKey`。
- 报告正文 `taskId:` 仍为**短显示 id**（`auto-1-update_all`），另加一行 `reportKey:`（仅当二者不同）。
- **唯一性口径**：进程内唯一（`taskId` = `generateId()` = steady tick + 进程内自增计数器，`src/task/TaskQueue.cpp:18-22`）。跨重启理论上存在 tick 碰撞可能（计数器归零 + tick 相同），本版**接受**该风险（E12 文件不自动清理，碰撞会覆盖旧文件），并在 §12 记录；不为此引入持久化序列号。

### R3 子任务报告内容

沿用报告格式 v3（横向布局 + 统计行 + 失败明细），字段来源：

| 字段 | 子任务报告取值 |
|------|----------------|
| `taskId` | 短显示 id：`auto-<i+1>-<stepName>` |
| `reportKey` | R2 的键（仅二者不同时输出） |
| `type` / `targetId` | `autoStepTaskType` / `autoStepDisplayName` 的映射（与列表列一致） |
| `status` | `autoStepTaskStatus` 映射 |
| `createdAt` | 步骤启动时间；未启动则留空，由 `TaskQueue::setChildTasks` 回填父 `startedAt`（**单一责任人**，见 R4 注） |
| `startedAt` / `completedAt` | 步骤 `steady_started_at` / `steady_completed_at` |
| `parentTaskId` | 父 AUTO_TASK 的 `taskId` |
| `updateMethods` | 仅 `update_all` 步骤（`SubitemUpdaterV2::run` 第二出参） |
| `---- statistics ----` | 步骤自身 `TaskStats`（来源见下表） |
| `---- failed subscriptions ----` | `stats.failures` 非空时输出 |
| `error` | 步骤 `error` 非空时输出 |

统计来源（全部已有出参，不新增网络/DB 行为）：

| 步骤 | 调用 | 统计语义 |
|------|------|----------|
| `update_all` | `SubitemUpdaterV2::run(&stats, &updateMethods)` | 订阅条目计数 |
| `test_all` | `ProxyBatchTester::run(&stats)` | 代理条目计数 |
| `dedup` | `SubitemUpdaterV2::deduplicate(&stats)` | 代理条目计数 |
| `sync` | `SubitemUpdaterV2::syncDatabases(src, dst, &stats)` | 条目计数；**未配置 src/dst 时该函数根本不被调用**（`src/AutoTaskManager.cpp:337-340`），此时置 `total=1, success=0, failed=0, skipped=1`，用于区分"没配置"与"配置了但库为空" |
| `resolve_region` | `RegionBatchResolver::run("", &stats)` | 代理条目计数 |
| `export` | 无出参，按写出计数 | `total = profiles.size()`；`success = 实际写出条数`；`skipped = total - success`（配置不支持/分享链接为空**记 skipped，不记 failed**）；`failed = 0`；空库 → `total = 0` |

> 统一口径：`failed` 只表示"尝试了但失败"，"没做/做不了/无需做"一律进 `skipped`。这样 `COMPLETED + total: 1 | skipped: 1`（未配置同步）与 `COMPLETED + total: 0`（空库导出）语义不同、都可解释。

### R4 任务列表保留子任务列表

- **运行中**：父行（`RowCurrent`）下渲染 `snapshot.children`（不变）。
- **父任务结束后**（正常完成 / 失败 / 用户取消）：子行继续显示在父行下方（`└` 缩进），直到：
  - 该父行被「移除记录」（`removeFromHistory`）；
  - 「清理全部完成记录」（`clearHistory`）；
  - 历史超限淘汰（`historyLimit_` = 100），与父行同生共死。
- **取消路径**（F12）必须同样保留：`forceRelease()` 归档父行前也要把 `children_` 存入子行表。
- 子行始终是**监控行**：不参与「取消选中」「终止当前」「移除记录」，`rowIsChild_` 语义不变。
- `createdAt` 回填由 `TaskQueue::setChildTasks` 独占（它已有"空则填父开始时间"逻辑）；`makeAutoStepHandle` 在步骤未启动时**留空**，不重复实现回退。

### R5 悬停子任务行显示其报告

- 可悬停行：`RowChild`、`RowCurrent`、`RowFinished`。是否真正弹浮层仍由"该行键存在报告"决定（无报告的 PENDING/RUNNING 子行、无报告的普通运行中任务行**不弹**）。
- 子行浮层内容 = 该子报告正文（精确键查询）；标题沿用 `TaskMonitor_Popup_Title`，占位符 = **该行显示 id**（`auto-1-update_all`），不显示长键。
- **静置悬停必须跨越刷新**：1 秒 `refreshNow` 重建列表后，浮层行号恢复、抑制标志、上下文菜单身份**一律按报告键**匹配（不得再按 `pendingIds_` 的 taskId 匹配，否则子行浮层每秒被关一次）。
- 点击浮层外部关闭后，同一行不得自动重开（`suppressHoverId_` 存报告键）。
- 右键菜单「查看报告」在**菜单打开瞬间**捕获该行报告键（`ctxReportKey_`），后续命令直接用该键，不得按 taskId 反查（同一步骤在两次运行中 taskId 相同）。

### R6 悬停自动任务（父）行显示全部子步骤

- 内容由三段确定：
  1. 父报告正文（若有），前面加一行标签 `---- auto task summary (step counts) ----`；
  2. 该父行的**全部子步骤**，按步骤序号升序；**列表来源是行本身**（运行中取 `snapshot.children`，已完成取 `historyChildren` 中 `parentTaskId` 匹配者），**不是**报告服务的前缀扫描；
  3. 每个子步骤前插入 `---- subtask <k>/<n>: <displayId> ----`，`k` = 步骤序号（1 基，等于 `auto-<k>-…` 里的数字），`n` = 该次配置的步骤总数。
- 子步骤分节体：
  - 有报告 → 该报告正文；
  - 无报告（未执行/上次进程遗留）→ 单行 `(no report)`。
- 各段之间**恰好一个空行**（拼装前把每段尾部换行归一为单个 `\n`）。
- 只要父报告或任意子报告存在即可弹浮层；父与子报告全都不存在 → 不弹（不弹空壳）。
- 组合内容在悬停时刻生成并冻结；1 秒刷新不重排已打开浮层。
- 标题 = 该行显示 id（父行即父 `taskId`，与列表列 0 一致）。

### R7 无新增 i18n 字符串

报告正文与分节标签沿用既有英文约定（`taskId:` / `---- statistics ----` / `---- failed subscriptions ----`），新增的 `reportKey:`、`(no report)`、`---- auto task summary (step counts) ----`、`---- subtask k/n: … ----` 全部是报告文本，不进 `resources/i18n/strings.json`。浮层标题继续用既有 `TaskMonitor_Popup_Title`。

---

## 4. 输入 / 输出 / 前置条件

### 4.1 输入
- `AutoTaskStepInfo` 快照（含新增 `stats` / `steady_*` / `updateMethods`）。
- 父任务 `TaskHandle`（任务体开始时捕获，见 §5.4）。
- `TaskQueueSnapshot`（`current` / `children` / `history` / 新增 `historyChildren`）。
- 报告索引与日志目录（`Logger::getLogDir()`，`src/main_gui.cpp:466`）。

### 4.2 输出
- `<logDir>/report_<parentTaskId>-step-<NNN>.txt`：每个已执行步骤一份（UTF-8）。
- 任务列表：父行 + 子行（运行中与结束后）。
- 悬停浮层：子任务单报告 / 父任务组合报告。

### 4.3 前置条件
- `Logger` 已初始化且日志目录可写（否则 R1 降级为 WARN，功能其余部分不受影响）。
- AUTO_TASK 经 `TaskQueue` 执行；observer 在 worker 线程被调用。
- `TaskMonitorPanel` 已完成至少一次 `refreshNow()`；`pendingIds_` / `rowKinds_` / `rowIsChild_` / 新增 `rowReportKeys_` **等长**。

---

## 5. 数据模型与关键机制

### 5.1 `task::TaskHandle`（`include/task/TaskType.h`）

```cpp
struct TaskHandle {
    std::string taskId;
    // 报告标识（run-unique）：仅监控型子任务行使用；空 = 用 taskId。
    std::string reportKey;
    ...
};
```

默认空串 → 所有既有任务（含父 AUTO_TASK）报告键 = `taskId`，行为不变。

### 5.2 `AutoTaskStepInfo`（`include/AutoTaskManager.h`）

```cpp
struct AutoTaskStepInfo {
    AutoTaskStepType type;
    std::string name;
    StepStatus status;
    std::string error;
    std::string started_at;           // 墙钟（状态文件持久化，保持）
    std::string completed_at;         // 墙钟（保持）
    // 新增，不持久化：
    std::string steady_started_at;    // steady_clock tick 十进制
    std::string steady_completed_at;  // steady_clock tick 十进制
    task::TaskStats stats;            // 步骤统计出参
    std::string updateMethods;        // 仅 update_all
};
```

- `steady_*` **不写状态文件**：steady tick 跨进程无意义（Windows 上为 QPC），续跑时的旧步骤不得产出伪时长。
- 既有字段序列化不变；新增成员不参与 `saveStateFile`/`loadStateFile`（逐键读写，缺键取默认，向后兼容）。
- `TaskStats` 全零默认，`createStepList()` 产出的步骤保持 0/空。

### 5.3 `task::TaskQueueSnapshot`（`include/task/TaskQueue.h`）

```cpp
// 已完成父任务的子行（扁平存放；每行 parentTaskId 指向其父 taskId）。
// 顺序 = history_ 内部顺序（旧→新），与 snapshot.history（新→旧）**不同向**；
// 唯一契约是"同一父下的子行顺序 = 步骤顺序"，消费方必须按 parentTaskId 分组。
std::vector<TaskHandle> historyChildren;
```

`recentParent` / `recentChildren` 契约**保持不变**（既有单测依赖）。

### 5.4 父任务标识的捕获点（新增，修正取消路径）

`TaskQueue::workerLoop` 在调用任务体前已设置 `current_`（`src/task/TaskQueue.cpp:383-394` → `:417`）。因此在**提交的 lambda 内、进入 `doAutoTaskImpl` 之前**取一次：

```cpp
const task::TaskHandle parent = taskQueue_.currentTask();   // 一次性快照
doRunAutoTask(wxHandler, &local, parent);
```

`doAutoTaskImpl(wxHandler, resume, stats, parent)` 把 `parent` 传给 step observer。此后即使 `forceRelease()` 清空 `current_`，本次运行的全部报告键、`parentTaskId`、组合查询仍使用同一个父 id。

`currentTask()` 与 `setChildTasks()` 在 observer 内是**两次独立加锁**（各自作用域），`setChildTasks` 只做容器操作、不回调，不存在自死锁（`TaskQueue.h:143-145` 的非递归互斥约定仍成立）。

### 5.5 子行保留与淘汰（`TaskQueue`）

- 新增私有：
  - `void archiveChildrenLocked(const TaskHandle& parent)`：`children_` 非空时写入 `historyChildren_[parent.taskId]`；**为空时不做任何事**（不建空条目，也**不得删除已有条目** —— `forceRelease()` 归档后 worker 收尾还会以空 `children_` 再调用一次，删除会抹掉取消路径刚归档的子行）。
  - `void evictOverflowLocked()`：**唯一**淘汰点 —— `while (history_.size() > historyLimit_) { const std::string id = history_.front().taskId; history_.erase(history_.begin()); historyChildren_.erase(id); }`。
- 调用点：
  - `archiveChildrenLocked`：`workerLoop` 收尾归档前、`forceRelease()` 归档前（F12）；
  - `evictOverflowLocked`：`stop()`、`cancel()`、`cancelAllPending()`、`archiveFinishedLocked()`（F15 的 4 处全部收敛）。
- `clearHistory()` → 清 `history_` 与 `historyChildren_`；`removeFromHistory(id)` → 同时删 `historyChildren_[id]`。
- `snapshot()` 只展开**父行仍在 `history_` 中**的子行（防御性丢孤儿）。

---

## 6. 接口变更

| 文件 | 变更 | 语义 |
|------|------|------|
| `include/task/TaskReportKey.h` / `src/task/TaskReportKey.cpp`（新增） | `std::string stepReportKey(const std::string& parentTaskId, std::size_t stepIndex)` | 纯函数：`<parent>-step-<%03zu>`；`stepIndex` 1 基，传 0 按 1 处理并在测试固定 |
| `include/task/AutoStepRow.h` / `src/task/AutoStepRow.cpp`（新增） | `task::TaskHandle makeAutoStepHandle(std::size_t stepIndex, const std::string& stepName, const char* displayName, task::TaskType type, task::TaskStatus status, const std::string& steadyStartedAt, const std::string& steadyCompletedAt, const std::string& parentTaskId)`；另提供 `task::TaskType autoStepTaskType(AutoTaskStepType)`、`const char* autoStepDisplayName(AutoTaskStepType)`、`task::TaskStatus autoStepTaskStatus(StepStatus)` | 纯函数：把 UI 里三张映射表 + 子行构造抽成可单测代码；`createdAt` 只在 `steadyStartedAt` 非空时填，否则留空交给 `setChildTasks` |
| `include/task/TaskReportService.h` / `.cpp` | `publish`：键 = `handle.reportKey.empty() ? handle.taskId : handle.reportKey`；**先在锁外格式化并写盘，成功后再加锁写索引** | 不改签名，既有调用方零改动 |
| 同上 | `formatReport`：`reportKey != taskId` 时在 `taskId:` 行后输出 `reportKey: <key>` | 报告 v3.1，纯新增行 |
| 同上 | `struct ReportSectionRef { std::string reportKey; std::string label; };` + `bool compose(const std::string& parentKey, const std::vector<ReportSectionRef>& sections, TaskReportInfo& out) const;` | 组合：父正文（有则加标签块）+ 每节；节有报告则附正文，否则附 `(no report)`；节间恰好一空行；父与全部节都无报告 → 返回 false 且不改 `out` |
| 同上 | 私有 `findLocked()` / `composeLocked()`；公有方法各加锁一次 | 非递归互斥，禁止公有方法互调（与 `TaskQueue.h:143-145` 同约定） |
| `include/task/TaskQueue.h` / `.cpp` | `historyChildren_`、`archiveChildrenLocked()`、`evictOverflowLocked()`、`snapshot()` 填充 | §5.5 |
| `include/AutoTaskManager.h` / `.cpp` | `executeStep(AutoTaskStepInfo&, int)`（去 `const`）；`stepUpdateAll(TaskStats*, std::string*)`；其余 `stepXxx(TaskStats*)`；`runSteps` 在同一处赋 `steady_started_at` / `steady_completed_at` | R1/R3 的采集点 |
| `src/ui/AppController.h` / `.cpp` | `doAutoTaskImpl(..., const task::TaskHandle& parent)`；提交 lambda 内取一次父句柄；observer 用 `makeAutoStepHandle`、终态去重发布；新增 `bool composeTaskReport(const std::string& parentKey, const std::vector<task::ReportSectionRef>&, task::TaskReportInfo&) const;`；`findTaskReport` 保留 | §5.4、R1、R6 |
| `src/ui/TaskMonitorPanel.h` / `.cpp` | 新增 `std::vector<std::string> rowReportKeys_`（与 `pendingIds_` 等长）、`std::string ctxReportKey_`、`std::string popupDisplayId_`；`showReportPopup(reportKey, displayId, pos)` | 见 R4/R5/R6 与 §7 |

---

## 7. 面板实现契约（避免已知陷阱）

| 点 | 契约 |
|----|------|
| `rowReportKeys_` 写入 | `insertRow` **与**空态占位分支（`TaskMonitorPanel.cpp:302-309`）都必须 push；所有按下标访问处同时校验 `rowReportKeys_.size() == pendingIds_.size()` |
| `pendingIds_` | 语义**不变**（taskId），仍用于取消/移除/`ctxTaskId_` |
| 选中恢复 | 改按 `rowReportKeys_` 匹配（空则回退 taskId）——两次运行的子行 taskId 相同，按 taskId 恢复会跳到旧行 |
| 浮层键 | `popupTaskId_` 改存**报告键**；恢复 `hoveredRow_` 的循环（`:334-343`）改扫 `rowReportKeys_`；保留判断（`:345-355`）同样按 `rowReportKeys_` + 行种类 ∈ {Finished, Child, Current}，**不再重新查询报告服务**（内容已冻结） |
| `onListMotion` | `rowId` 取 `rowReportKeys_[hit]`；`suppressHoverId_` 存报告键；去抖比较用键 |
| 右键菜单 | 打开时同时记 `ctxTaskId_` 与 `ctxReportKey_`；`kCtxViewReport` 直接用 `ctxReportKey_` + 该行显示 id，**禁止按 taskId 反查** |
| 子行渲染 | 运行中：`snap.children`；已完成：先渲染父行，再渲染 `snap.historyChildren` 中 `parentTaskId == h.taskId` 的行（一次 `std::map` 分组，避免 O(n²)） |
| 子行菜单 | 仅在有报告时提供「查看报告」；不提供移除/取消 |

---

## 8. 报告文本格式（v3.1 + 组合）

### 8.1 子任务报告（`update_all` 示例）

```text
taskId: auto-1-update_all
reportKey: task-1795783019254175000-0-step-001
type: 更新全部订阅 (UPDATE_ALL) targetId: 更新所有订阅
status: COMPLETED durationMinutes: 1
createdAt: 2026-12-01 10:00:03 startedAt: 2026-12-01 10:00:03 completedAt: 2026-12-01 10:01:12
parentTaskId: task-1795783019254175000-0
updateMethods: accelerator, proxy
---- statistics ----
total: 12 | success: 12 | failed: 0 | skipped: 0
```

### 8.2 父任务组合浮层（4 步，第 2–4 步未执行）

```text
---- auto task summary (step counts) ----
taskId: task-1795783019254175000-0
type: 自动任务 (AUTO_TASK)
status: FAILED durationMinutes: 1
createdAt: 2026-12-01 10:00:00 startedAt: 2026-12-01 10:00:00 completedAt: 2026-12-01 10:01:12
---- statistics ----
total: 1 | success: 0 | failed: 1 | skipped: 0

---- subtask 1/4: auto-1-update_all ----
taskId: auto-1-update_all
...
---- statistics ----
total: 12 | success: 10 | failed: 2 | skipped: 0

---- subtask 2/4: auto-2-test_all ----
(no report)

---- subtask 3/4: auto-3-dedup ----
(no report)

---- subtask 4/4: auto-4-export ----
(no report)
```

规则：
- 分节之间**恰好一个空行**；段尾换行归一为单个 `\n`。
- 标题/字段名保持英文；**不新增 i18n 字符串**。
- `k` = 步骤序号（与 `auto-<k>-…` 一致），`n` = 配置步骤总数；`(no report)` 仅用于无报告步骤。
- 父块标签 `auto task summary (step counts)` 明确父统计口径为**步骤数**，避免与子节的**条目数**（`total: 12`）混淆。

---

## 9. 边界条件

| # | 场景 | 期望行为 |
|---|------|----------|
| E1 | 第 1 步 FAILED / 取消 / 网络中断，后续步骤停在 `PENDING` | 后续步骤无报告，但父浮层仍列出 `subtask k/n` 并标 `(no report)`；步骤总行数不变 |
| E2 | 网络中断时当前步骤未 `RUNNING` 就被标 `CANCELLED` | 无 steady 时间戳 → 不发布；行仍显示 `CANCELLED` |
| E3 | 用户按「终止当前」（`forceRelease`） | 已启动步骤（`steady_completed_at` 非空）照常发布；父 id 用 §5.4 捕获值；父行与已产生的子行都保留 |
| E4 | 断点续跑 | 上次进程已完成步骤不迁移报告（其报告留在被取消的父行下）；本次父浮层对这些步骤显示 `(no report)` |
| E5 | 同一配置多次运行 | 父 `taskId` 不同 → 键不同 → 文件不覆盖；两次运行的子行按各自父行分别保留、互不串台 |
| E6 | 父 id 前缀歧义 | 本版**不使用前缀扫描**，该风险消失（键只做精确查询） |
| E7 | 步骤数 > 999 | `%03zu` 自然扩位；自动任务实际 ≤6 步，超限不保证跨 999 字典序，文档记录 |
| E8 | 报告目录不可写 | `publish` WARN、索引不更新 → 该行不弹浮层；任务结果不受影响 |
| E9 | `auto_task.steps` 为空 | 无子行、无子报告；父报告统计 0（现行为不变） |
| E10 | 运行中悬停父行 | 组合内容 = 已产生的子报告 + 未执行步骤 `(no report)`；父报告尚未发布时无父块，仍可弹 |
| E11 | 浮层打开期间新增子报告 | 不自动重排（冻结）；离开后重悬停可见新内容 |
| E12 | 父行「移除记录」/「清理全部」/超限淘汰 | 子行同步消失；磁盘报告文件**保留**（沿用既有策略，§12 K6 记录增长） |
| E13 | 空列表（含 `clearHistory` 后） | 占位行也写 `rowReportKeys_`；悬停不越界、不弹 |
| E14 | 非自动任务行 | 悬停行为不变（仍仅 `RowFinished` 且有报告；`compose` 退化为"父块 + 0 节"） |
| E15 | 子行被选中 | 监控行：取消/终止/移除不可用 |
| E16 | 同一父下子报告数量为 0 且父报告存在 | 只显示父块 + `(no report)` 节；不视为错误 |
| E17 | `sync` 未配置 | 报告 `COMPLETED` + `total: 1 | skipped: 1`（不调用 `syncDatabases`） |
| E18 | `export` 空库 / 部分链接为空 | 空库 `total: 0`；部分为空时 `skipped = total - success`、`failed = 0` |

---

## 10. 验收标准（Acceptance Criteria）

| AC | 内容 | 验证 |
|----|------|------|
| AC-1 | `stepReportKey("task-1-0", 1) == "task-1-0-step-001"`、`(…,12) == "…-step-012"`、`(…,0)` 归一为 `…-step-001`；不同父 id 键不同 | `TaskAutoStepReportsTest` |
| AC-2 | `makeAutoStepHandle` 产出 `taskId=auto-<k>-<name>`、`reportKey` 如 AC-1、`parentTaskId` 正确、`startedAt/completedAt` = steady 入参、`createdAt` 在无 steady 启动时**为空**（回退由 `setChildTasks` 负责）；三张映射函数返回预期值（`type`/中文 `targetId`/`status`） | `TaskAutoStepReportsTest` |
| AC-3 | `publish` 用 `reportKey` 作文件名与索引键；正文 `taskId:` 仍为短 id 且含 `reportKey:` 行；`find(短 id)==false`、`find(键)==true` | `TaskReportServiceTest` |
| AC-4 | `compose(parentKey, sections)`：父块在最前并带 `---- auto task summary (step counts) ----`；各节按传入顺序；有报告的节附正文、无报告的节为 `(no report)`；节间恰好一个空行 | `TaskReportServiceTest` |
| AC-5 | `compose` 传入 4 节、仅第 1 节有报告 → 输出含 `subtask` 1..4 四个标签 + 3 个 `(no report)`（对应 E1） | `TaskReportServiceTest` |
| AC-6 | `compose(parentKey, {})` 且父报告不存在 → 返回 false 且 `out.content` 未变；`compose(childKey, {})` 返回子报告正文 | `TaskReportServiceTest` |
| AC-7 | 既有报告（`reportKey` 为空）文件/索引/正文与 v3 一致（无 `reportKey:` 行）；`formatReport` 在 `reportKey == taskId` 时不输出该行 | 既有 `TaskReportServiceTest` 全绿 |
| AC-8 | 自动任务结束后 `snapshot.history` 含父行、`snapshot.historyChildren` 含其子行且 `parentTaskId` 绑定正确；`recentChildren` 契约不变 | `PendingVisibilityTest` |
| AC-9 | **取消路径**（`forceRelease` 后任务体才收尾）同样保留子行 | `PendingVisibilityTest` |
| AC-10 | `removeFromHistory(parent)` 移除其子行；`clearHistory()` 清空全部；提交 `historyLimit_ + 2` 个空任务后，被淘汰父的 `historyChildren` 条目消失（不靠人工审查） | `PendingVisibilityTest` |
| AC-11 | 运行中 `snapshot.children` 行为不变（`setChildTasks` 的 `childTotal/childCompleted/childFailed` 断言不变） | 既有 `PendingVisibilityTest` |
| AC-12 | `AutoTaskStepInfo` 暴露 `stats` / `steady_*` / `updateMethods`；`createStepList` 全为 0/空 | `AutoTaskTest` |
| AC-13 | 真实单步运行（临时库 + `steps={"export"}`）：observer 收到终态且 `steady_completed_at >= steady_started_at`、均为可解析十进制；空库 `stats.total == 0`、`success == 0` | `AutoTaskTest` |
| AC-14 | `sync` 未配置时：`stats.total == 1`、`skipped == 1`、`success == 0`、且 `syncDatabases` 未被执行（以报告/统计断言） | `AutoTaskTest` |
| AC-15 | 沙箱执行 `steps=["export","sync"]` 后：父行保留、`auto-1-export` 与 `auto-2-sync` 两行缩进显示在父行下 | `UI_AUTOTASKREPORT` |
| AC-16 | 悬停子行：标题 `任务报告 auto-1-export`，正文含 `taskId: auto-1-export` 与 `parentTaskId: <父 id>`；**继续静置 ≥3 个 1 秒刷新周期后浮层仍在且内容不变** | `UI_AUTOTASKREPORT` |
| AC-17 | 悬停父行：标题 `任务报告 <父 id>`；正文含 `---- auto task summary (step counts) ----`、`---- subtask 1/2: auto-1-export ----`、`---- subtask 2/2: auto-2-sync ----`，节间恰好一个空行 | `UI_AUTOTASKREPORT` |
| AC-18 | 连续两次运行后，右键**较早一次**的子行 →「查看报告」，正文 `parentTaskId` 等于较早父 id（不得取到最新一次） | `UI_AUTOTASKREPORT` |
| AC-19 | 子行点击外部关闭后 600ms 内不自动重开；PENDING/RUNNING 子行无浮层；`clearHistory` 后悬停不越界、不崩溃 | `UI_AUTOTASKREPORT` |
| AC-20 | 非 UI 全量回归全绿；既有 UI 套件（`UI_TASKREPORTHOVER`、`UI_TASKLEDGER`、`UI_POPUPGUARD`）全绿；无新增 i18n 字符串；测试只写沙箱/临时目录 | 构建门禁 |

---

## 11. 备选方案（已否决）

| 方案 | 否决理由 |
|------|----------|
| A. 子任务 `taskId` 直接改 run-unique 长键（不引入 `reportKey`） | 列 0 宽 150px（`TaskMonitorPanel.cpp:127`）截断；显示标识与报告标识强绑 |
| B. 只在父任务结束时批量发布子报告 | 长任务运行中悬停子行无内容；与"步骤终态即有报告"语义冲突 |
| C. 父报告发布时把子报告拼进单一文件 | 子行仍需独立报告；父报告在结束时才生成，运行中父行无内容；重复存储 |
| D. 子任务行塞进 `TaskQueue` 队列 | 子步骤不是独立可调度任务，会被 worker 二次执行 |
| E. 子行持久化到磁盘（重启后仍显示） | 超出需求；历史账本已按上限保留 |
| F. 为组合报告新增 i18n 文案 | 报告正文是英文（v3 既有约定），中英混排 + 字符串表维护成本 |
| **G. 父行按报告键前缀枚举子报告**（v1.0 方案，**本版否决**） | ① 前缀扫描**看不见未执行步骤** → 第 1 步失败时只剩 1 节，复现用户抱怨；② 编号 `i/n` 与 `auto-k` 序号天然冲突；③ 每次悬停全表扫描；④ 两次运行的父子归属只能靠字符串前缀推断。改为"面板把该父行的子行清单（键+标签）传给组合函数" |

---

## 12. 风险与未验证项

| # | 风险 | 缓解 |
|---|------|------|
| K1 | observer 内发布 = worker 线程写盘，且发生在步骤切换间（不再是 `busy_` 释放后的 sink） | `publish` 改为**锁外**格式化+写盘，只在写索引时持锁；UI 线程 `compose` 持锁时间为纯内存复制 |
| K2 | 父 id 捕获点依赖 `current_` 已设置 | 在提交的 lambda 开头取一次（`TaskQueue.cpp:383-394` 先于 `:417`）；为空时跳过发布并 WARN 一次 |
| K3 | 子行 `createdAt` 由"父开始时间"变为"步骤开始时间" | 有意改进；回填责任收敛到 `setChildTasks`；AC-2 固定"未启动留空"、UI 用例断言列 5 非空 |
| K4 | 组合浮层可能很长（100 父 × 6 子不相关，单父 ≤6 节） | 浮层按测量结果自适应 + 工作区 80% 高度 + 内部滚动（v3 layout） |
| K5 | 续跑旧步骤无报告 | 明确为 E4；父浮层以 `(no report)` 呈现，不伪造 |
| K6 | 报告索引与日志文件无淘汰：每次运行新增 `1+N` 条 | 索引条目≈数百字节～1KB；`historyLimit_`=100 → 会话内 ≲1MB；磁盘文件沿用既有"不自动删"策略。**接受并记录**，不在本版引入清理 |
| K7 | `export` 无天然统计出参 | 按"待导出/实际写出"计数，`skipped` 明确（R3/E18） |
| K8 | 跨重启 `taskId` 理论碰撞 | 进程内唯一；碰撞会覆盖旧文件，已记录（R2），不引入持久序列号 |
| K9 | 未在真实 VM 复核既有 AUTO_TASK 父报告 | 见 §2.3；实现后 `UI_AUTOTASKREPORT` 在沙箱内新建可复核证据 |
| K10 | 历史淘汰逻辑现分散 4 处 | 本版收敛为 `evictOverflowLocked()`；AC-10 用 `historyLimit_+2` 真实覆盖 |

---

## 13. 不在范围

- 报告结构化入库、报告列表页、报告导出、报告清理策略。
- 断点续跑语义变更（本版只定义报告归属）。
- 子行的取消/重跑交互（仍为监控行）。
- 非自动任务（批量测试/更新）的条目级报告扩展。
- 发布产物、安装包与 CI 流程变更。

---

## 14. 评审处置（v1.0 → v1.1）

两轮独立评审（可行性 13 条、对抗 18 条）对真实代码核验后，本版处置如下：

| 评审发现 | 级别 | 处置 |
|----------|------|------|
| 未执行步骤无报告 → 第 1 步失败时父浮层仍只有 1 节，复现用户抱怨 | BLOCKER | **改设计**：R6 改为"按父行子行清单列出全部步骤"，无报告显示 `(no report)`；新增 D7 / E1 / AC-5 / AC-17 |
| `forceRelease()` 清空 `current_`，observer 现取父 id 会失败（取消是主流程） | HIGH | **改设计**：§5.4 提交 lambda 内一次性捕获父句柄；E3 / AC-9 |
| `forceRelease()` 不归档 `children_` → 取消后子行丢失 | HIGH | `archiveChildrenLocked()` 在 `forceRelease` 与 worker 收尾都调用（§5.5、AC-9） |
| 历史淘汰有 4 处旁路（`cancel`/`cancelAllPending`/`stop`/`archiveFinishedLocked`） | MEDIUM | 收敛为唯一 `evictOverflowLocked()`（F15、§5.5） |
| `refreshNow` 恢复 `hoveredRow_` 仍按 `pendingIds_` → 子行浮层每秒被关 | BLOCKER | §7 明确恢复/保留/抑制全链路按 `rowReportKeys_`；AC-16 增加"静置 ≥3 周期" |
| `onListMotion` 的半转换键会让点击关闭后立即重开 | HIGH | §7：`rowId` 与 `suppressHoverId_` 统一用报告键；AC-19 |
| 空态占位行不经过 `insertRow` → 并行数组越界 | HIGH | §7 要求占位分支同样 push + 全处校验长度；AC-19 |
| 右键「查看报告」按 taskId 反查会取到新一次运行的报告 | HIGH | 新增 `ctxReportKey_`（菜单打开时捕获）；AC-18 |
| `sync` 未配置 / `export` 空库与部分空链接的统计不诚实 | HIGH | R3 统一口径（`failed` 仅"尝试后失败"，其余进 `skipped`）；E17/E18；AC-13/AC-14 |
| `subtask i/n` 与 `auto-k` 序号冲突 | HIGH | 分节标签改为 `subtask <k>/<n>`（k = 步骤序号）；R6 |
| 父统计（步数）与子统计（条目数）紧邻无单位 | HIGH | 父块加 `---- auto task summary (step counts) ----`；§8.2 |
| 父浮层标题未定义，与"不显示长键"矛盾 | MEDIUM | R6：标题 = 该行显示 id（父行本就是 taskId）；AC-17 |
| `publish` 持锁写盘，UI 刷新可能被阻塞 | HIGH | 锁外格式化+写盘，锁内只写索引；K1 |
| 索引/日志无限增长未登记 | MEDIUM | K6：给出上界并明确接受 |
| `historyChildren_` 为空也建条目 | LOW | §5.5：空则删除键 |
| `historyChildren` 顺序与 `snapshot.history` 不同向 | LOW | §5.3 显式声明，唯一契约是"同父内步骤序" |
| `stepXxx(TaskStats*)` 无法传递 `updateMethods` | LOW | §6：`stepUpdateAll(TaskStats*, std::string*)` |
| observer 去重集合析构顺序 | LOW | 计划要求集合声明在 `manager` **之前** |
| UI 测试单步无法覆盖顺序/多节；沙箱走错 fixture 会写到共享库 | MEDIUM | 计划 T7：`["export","sync"]` 两步 + `AppProcess::start(exePath, 自建沙箱配置)`（照 `TestLanguageMenu.cpp:226-227`） |
| 超限淘汰用例被"交给代码审查" | MEDIUM | AC-10 用 `historyLimit_+2` 空任务真实验证 |
| 前缀枚举方案本身（v1.0 §8） | — | 方案 G 否决，改显式清单 |

**结论**：v1.0 的架构骨架（`TaskHandle::reportKey` 承载 run-unique 键、报告服务组合、队列按父保留子行）保留；组合方式、父 id 来源、取消归档、面板键契约、统计口径全部按上表修订。
