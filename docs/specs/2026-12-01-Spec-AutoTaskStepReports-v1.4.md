# Spec 2026-12-01 自动任务子任务独立报告 + 父任务汇总悬停 v1.4

- **文档编号**: `2026-12-01-Spec-AutoTaskStepReports`
- **文档类型**: spec
- **版本**: v1.4（第 1 轮两路：v1.0 → v1.1；第 2 轮两路：v1.1 → v1.2；业主裁定 R7 纳入 → v1.3；第 3 轮两路：v1.3 → v1.4，取消机制由"强制标记"改为"保留取消意图 + 收尾锁内判定 + 自动任务取消外溢传播"。v1.0 草案未入库，v1.1 已入库 `b5331e7`）
- **模块**: `AutoTaskManager` / `task::TaskQueue` / `task::TaskReportService` / `TaskMonitorPanel`
- **日期**: 2026-12-01
- **状态**: 🟡 draft（待业主确认）
- **关联**:
  - `docs/specs/2026-11-24-Spec-TaskReportHover-v1.0.md`（报告 + 悬停）
  - `docs/specs/2026-11-25-Spec-TaskReportFormat-v1.0.md`（格式 v2）
  - `docs/specs/2026-11-26-Spec-TaskReportLayout-v1.0.md`（布局 v3 + 浮层尺寸 + `skipped` 既有语义）
  - `docs/specs/2026-11-03-Spec-TaskQueueMonitorAndLogTabs-v1.2.md`（任务队列监控 / 完成账本）
  - `docs/reviews/2026-12-01-Review-AutoTaskStepReports-v1.0.md`（第 1 轮：可行性 + 对抗）
  - `docs/reviews/2026-12-01-Review-AutoTaskStepReports-v1.1.md`（第 2 轮：对抗 + 一致性）
  - `docs/reviews/2026-12-01-Review-AutoTaskStepReports-v1.2.md`（第 3 轮：R7 机制可行性 + 对抗）
- **实现计划**: `docs/plans/2026-12-01-Plan-AutoTaskStepReports-v1.4.md`

---

## 1. 目标

自动任务（AUTO_TASK）今天只产出**一条**步骤级汇总报告，没有任何子任务报告。本 Spec 定义：

1. **每个实际执行的子步骤生成一份独立报告**，文件名/索引互不覆盖；
2. 任务列表**继续展示子任务行**，父任务结束后仍保留（按父分组）；
3. **悬停子任务行** → 显示该子任务自己的报告；
4. **悬停自动任务（父）行** → 显示该次运行**全部子步骤**的汇总（父步骤统计 + 逐步骤分节，**未执行的步骤也列出并标明状态**）。

第 4 条的两个硬约束（均由评审逼出）：

- `runSteps` 遇首个 FAILED 即 `break`（`src/AutoTaskManager.cpp:239-248`），其后步骤停在 `PENDING`。若只列"有报告"的步骤，首步失败时父浮层只剩 1 节，用户观感仍是"只报告了第一个"。→ 分节来自**该父行的子行清单**，不是报告索引。
- 子行状态与报告可用性不是一回事（未执行 / 上次进程遗留 / 报告写盘失败）。分节标题必须带**该行状态**，不能只写 `(no report)`。

---

## 2. 现状核对（As-is）

### 2.1 代码事实（`main`@`0694d52`，2026-12-01 核验）

| # | 事实 | 位置 |
|---|------|------|
| F1 | 报告发布唯一入口 = `TaskQueue` 完成 sink（`taskFinishedSink_(handle, stats, updateMethods)`） | `src/task/TaskQueue.cpp:451-459`；`src/ui/AppController.cpp:81-87` |
| F2 | 自动任务子行是**监控行**：observer 构造 `TaskHandle` → `setChildTasks()`，**从不进 `queue_`**，永远不过 sink | `src/ui/AppController.cpp:4458-4479`；`src/task/TaskQueue.cpp:255-275` |
| F3 | 子行 `taskId = "auto-<i+1>-<stepName>"`，每次运行相同 | `src/ui/AppController.cpp:4465` |
| F4 | 父报告统计 = 步骤终态计数，无条目明细 | `src/AutoTaskManager.cpp:88-101`、`:153-166` |
| F5 | 父结束时 `children_.clear()`；子行只进 `recentChildren_`，面板不渲染它 → 子行消失 | `src/task/TaskQueue.cpp:437-447`；`src/ui/TaskMonitorPanel.cpp:285-301` |
| F6 | 悬停浮层只对 `RowFinished` 开放 | `src/ui/TaskMonitorPanel.cpp:578`、`:327-355` |
| F7 | `find(taskId)` 精确查询；`publish` 全程持锁写盘；文件名 `report_<taskId>.txt` | `include/task/TaskReportService.h:42-70`；`src/task/TaskReportService.cpp:117-157` |
| F8 | `AutoTaskStepInfo` 只有 `type/name/status/error/started_at/completed_at`（墙钟） | `include/AutoTaskManager.h:34-41` |
| F9 | 六个底层操作**已支持** `task::TaskStats*` 出参（见 R3） | `include/SubitemUpdaterV2.h:70-79`；`include/ProxyBatchTester.h:36-38`；`src/RegionBatchResolver.cpp:152-157` |
| F10 | 报告时间字段只接受 steady tick 十进制字符串 | `src/task/TaskReportService.cpp:56-84`；`include/task/TaskFormat.h:28` |
| F11 | `runSteps` 首错即 `break`，后续步骤保持 `PENDING` | `src/AutoTaskManager.cpp:239-248` |
| F12 | 「终止当前」→ `cancelTest()` → `cancelCurrent()` + `forceRelease()`；`forceRelease` 把 `cancelRequested_` 与当前 cancel flag **重置为 false**（`:219-220`），并在 `current_` 非空时立即以 CANCELLED 归档 | `src/ui/AppController.cpp:939-957`；`src/task/TaskQueue.cpp:217-235` |
| F13 | worker 收尾按 `cancelled = localCancel \|\| cancelRequested_` 定终态（`:418`），随后 `entry.handle.status` 赋值（`:431-432`）并 `archiveFinishedLocked` **原地替换**同行（`:345-353`）→ 因为 F12 已把两个标志清零，**取消后父行最终变成 COMPLETED，覆盖掉刚归档的 CANCELLED 行** | `src/task/TaskQueue.cpp:418`、`:431-432`、`:345-353` |
| F14 | `setChildTasks()` 在 `current_.taskId` 为空时**直接返回** → `forceRelease` 之后 observer 再也无法更新子行，在飞步骤停在 `RUNNING` | `src/task/TaskQueue.cpp:255-259` |
| F15 | 面板恢复 `hoveredRow_`、保留浮层均按 `pendingIds_`（taskId）匹配 | `src/ui/TaskMonitorPanel.cpp:334-355` |
| F16 | 空态占位行不经过 `insertRow`，直接 push 三个并行数组 | `src/ui/TaskMonitorPanel.cpp:302-309` |
| F17 | 历史淘汰在 4 处独立实现 | `src/task/TaskQueue.cpp:60-61`、`:174-175`、`:200-201`、`:352-353` |
| F18 | `snapshot.history` 新→旧；`history_` 内部旧→新 | `src/task/TaskQueue.cpp:328` |
| F19 | `Deduplicator::deduplicate` 的 stats 语义是**它自己的**：`total=before, success=after, failed=config-error, skipped=total-success-failed`（`skipped` = 被合并/删除的重复项，属于**成功**） | `include/update/Deduplicator.h:16-20` |
| F20 | `stepSync` 未配置时**不调用** `syncDatabases` 直接 `return true` | `src/AutoTaskManager.cpp:333-340` |

### 2.2 差距

| 差距 | 说明 |
|------|------|
| **D1 子报告不存在** | 子行不进队列 → 不触发 sink → 零子报告 |
| **D2 子任务标识不区分运行** | `auto-1-update_all` 每次相同 |
| **D3 子行不持久** | 父结束后消失（F5）；取消路径更糟（F12/F14） |
| **D4 子行不可悬停** | 门禁只认 `RowFinished`（F6） |
| **D5 父行无汇总** | 浮层只有单条正文（F7） |
| **D6 子任务无统计** | 步骤级 `TaskStats` 未采集（F8/F9） |
| **D7 未执行步骤不可表达** | break/取消后 `PENDING` 步骤既无报告也无占位（F11） |
| **D8 取消终态被覆盖** | 用户终止后父行显示 COMPLETED（F12/F13）、在飞子行永远 RUNNING（F14）——本版新增，因为它会让新浮层自相矛盾 |
| **D9 面板无组合所需数据** | `onListMotion` 只有行号/ID，没有父行子清单（§7） |

### 2.3 关于"只汇总第一个子任务"（证据边界）

代码层面**不可能**是"取了第一条子报告"——一份子报告都不存在（F1/F2）。但有一条**观感完全相同**的路径：第 1 步失败/取消 → `runSteps` break（F11）→ 父报告 `total: 1`、后续步骤无任何内容。故 D7 在范围内。

> **证据边界**：本地 `bin/log` 最新 `report_*.txt` 为 2026-11-27 16:30（DEDUP）；2026-11-27 20:36 那次自动任务的报告落在 `F:\validproxy\...`（VM 侧），VM 共享通道不可用，**未复核**。本设计不依赖该次运行走的是哪条路径：无论哪条，未执行步骤都会带状态列出。

---

## 3. 需求

### R1 每个实际执行的子步骤一份独立报告

- 发布时机：observer 收到终态（COMPLETED/FAILED/CANCELLED）且 `steady_completed_at` 非空时，每键一次（`runSteps` 末尾还会再 `writeState()` 重推终态，必须去重）。
- 写盘失败只 WARN，不改步骤结果。
- **未实际执行的步骤不发布报告**（不伪造）。

### R2 子任务报告标识（run-unique）

- 键 `<parentTaskId>-step-<NNN>`，1 基、3 位零填充。
- `parentTaskId` = 该次 AUTO_TASK 的 `taskId`，**任务体开始时一次性捕获**（§5.4），不得每次现取（F12）。
- 键由 `TaskHandle::reportKey` 承载；空值 = 用 `taskId`。
- **`parentTaskId` 为空时 `reportKey` 必须留空**（退化键 `-step-001` 会跨运行碰撞），该步骤不发布、只更新行。
- 磁盘 `<logDir>/report_<reportKey>.txt`；索引键相同。
- 正文 `taskId:` 仍为短显示 id，另加 `reportKey:` 行（仅二者不同）。
- **唯一性口径**：进程内唯一（`taskId` = steady tick + 进程内计数器，`src/task/TaskQueue.cpp:18-22`）。跨重启理论碰撞被接受并记录（K8）。

### R3 子任务报告内容与统计语义

字段沿用格式 v3；新增/明确：

| 字段 | 取值 |
|------|------|
| `taskId` | `auto-<i+1>-<stepName>` |
| `reportKey` | R2 键（仅不同时输出） |
| `type` / `targetId` | `autoStepTaskType` / `autoStepDisplayName`（**两者当前是同一中文文案**，见 §8.1） |
| `status` | `autoStepTaskStatus` |
| `createdAt` | 步骤启动时间；未启动留空，由 `setChildTasks` 回填父 `startedAt`（单一责任人） |
| `startedAt` / `completedAt` | `steady_started_at` / `steady_completed_at` |
| `parentTaskId` | 捕获的父 id |
| `updateMethods` | 仅 `update_all` |
| 统计/失败/错误节 | 见下 |

**统计沿用各步骤底层既有语义，不做跨步骤统一**（第 2 轮评审否决了 v1.1 的"统一口径"）：

| 步骤 | 调用 | `total / success / failed / skipped` 语义 |
|------|------|------------------------------------------|
| `update_all` | `SubitemUpdaterV2::run(&stats, &updateMethods)` | 订阅条目；`skipped` = 处于更新间隔内被跳过（既有语义） |
| `test_all` | `ProxyBatchTester::run(&stats)` | 代理条目 |
| `dedup` | `SubitemUpdaterV2::deduplicate(&stats)` | **沿用 `Deduplicator.h:16-20`**：`total`=前、`success`=后、`failed`=配置错误数、`skipped`=被合并/删除的重复项（**这是成功**，F19） |
| `sync` | `syncDatabases(src, dst, &stats)`；未配置时不调用 | 条目；未配置 → `total=1, success=0, failed=0, skipped=1`（合成"一次未执行的操作"，与 `runSingle` 跳过路径同惯例） |
| `resolve_region` | `RegionBatchResolver::run("", &stats)` | 代理条目 |
| `export` | 无出参 | `total = profiles.size()`；`success` = 实际写出条数；`skipped = total - success`（不支持的配置/空分享链接算 skipped）；`failed = 0`；空库 `total = 0` |

**步骤状态 ≠ 条目结果**：`status` 只表示"步骤函数是否抛错/返回 false"。`test_all` 200/200 失败、`resolve_region` 全部解析失败都仍是 `COMPLETED`（`ProxyBatchTester.cpp:957-977`；`AutoTaskManager.cpp:430`）。因此 `COMPLETED + failed: 200` 合法；父块必须标注"步骤计数"以免与子节条目数混淆。

### R4 任务列表保留子任务列表

- 运行中：父行（`RowCurrent`）下渲染 `snapshot.children`。
- 结束后（完成/失败/取消）：子行继续显示在父行下，直到「移除记录」/「清理全部完成记录」/历史超限淘汰。
- **取消路径**：`forceRelease()` 归档父行前归档 `children_`；之后 worker 收尾**不得**用空 `children_` 抹掉它（§5.5）。
- **取消后子行状态必须可更新**：`forceRelease` 后 `setChildTasks` 失效（F14），新增 `updateChildTasks(parentId, children)` 让 observer 仍能把终态写回（`historyChildren_[parentId]`），在飞步骤不再停在 `RUNNING`。
- 子行始终是监控行（不参与取消/终止/移除）。
- `createdAt` 回填唯一责任人 = `TaskQueue::setChildTasks`；`makeAutoStepHandle` 未启动时留空。

### R5 悬停子任务行显示其报告

- 门禁（两条规则，互不覆盖）：
  1. **子行 / 普通任务行**：该行报告键存在报告 → 弹；否则不弹。
  2. **AUTO_TASK 父行**：父报告存在**或**任一子行键存在报告 → 弹。
- 子行浮层内容 = 该子报告正文（精确键）；标题 = 该行显示 id。
- **静置悬停必须跨越刷新**：行号恢复/保留/抑制/右键身份一律按报告键（F15）。
- 点击浮层外部关闭后同行不得自动重开（`suppressHoverId_` 存报告键）。
- **行种类变化（`RowCurrent`→`RowFinished`）视为换行**：隐藏浮层，不保留冻结的旧状态（避免"行已 COMPLETED、浮层仍 RUNNING"）。E20。
- 右键「查看报告」在菜单打开瞬间捕获 `ctxReportKey_`，禁止按 taskId 反查（两次运行同 display id）。

### R6 悬停自动任务（父）行显示全部子步骤

- 分节来源 = **该父行的子行清单**（运行中 `snapshot.children`；已完成 `historyChildren` 过滤 `parentTaskId`），不是报告索引。
- 父块：父报告存在时先输出 `---- auto task summary (step counts) ----` + 父正文；**非 AUTO_TASK 行不得输出该标签**（普通任务浮层文本必须与 v3 逐字一致）。
- 每节标题：`---- subtask <k>/<n> [<STATUS>]: <taskId> ----`
  - `k` = 子行显示 id 的 `auto-<k>-` 序号（解析失败回退为行位置 +1）；`n` = 子行条数（= 配置步骤数；`createStepList` 不丢步骤）。
  - `<STATUS>` = 子行 `TaskHandle.status`（PENDING/RUNNING/COMPLETED/FAILED/CANCELLED），用于区分"未执行""上次运行遗留""报告缺失"。
- 节体：有报告 → 正文；无报告 → 单行 `(no report)`。
- 段间**恰好一个空行**；无父块时首行不得以空行开头。
- 父与全部子报告都不存在 → 不弹。
- 组合内容在悬停时刻生成并冻结（E11）；`RowCurrent`→`RowFinished` 按 R5 隐藏而非冻结。

### R7 取消终态必须诚实（**已裁定纳入本次范围**）

- 用户「终止当前」后，父行终态必须为 `CANCELLED`，**不得**被 worker 收尾以 `COMPLETED` 覆盖；父报告 `status` 必须与行一致。
- **网络中断导致的整批中止同样必须让父行/父报告为 `CANCELLED`**：`ProxyBatchTester::requestBatchCancellation` 只写 `externalCancel_`（= `AppController::cancelRequested_`，`ProxyBatchTester.cpp:846-869`），`TaskQueue` 完全不知情；v1.3 的强制标记只覆盖 `forceRelease`，覆盖不了这条路径（第 3 轮评审）。
- 未执行的步骤保持 `PENDING`；已执行步骤为终态；**已结束的父行下不得出现 `RUNNING` 子行**——`forceRelease` 归档子行前把 `RUNNING` 映射为 `CANCELLED`，`updateChildTasks` 遵循"终态优先"。
- **实现机制（v1.4，替代 v1.3 的强制取消标记）**：
  1. `forceRelease()` **不再清除** `cancelRequested_` / `currentCancelFlag_`，只清 `busy_`；两者由 `workerLoop` 的每任务初始化重置（`TaskQueue.cpp:372-377`），不会串到下一任务。
  2. worker 的 `cancelled` 判定从任务体返回处（`:418`）**移入收尾临界区**，与状态赋值、归档、`current_` 清空同锁；`forceRelease` 的归档也在同一互斥量下 ⇒ 两个临界区全序，先到者决定，消除 TOCTOU。
  3. **自动任务取消外溢传播**：`doAutoTaskImpl` 在 `manager.run()/resume()` 返回后，若 `cancelRequested_` 为真（用户停止**或**网络中断整批中止）→ 调用 `taskQueue_.cancelCurrent()`，把任务自身观察到的取消告知队列。
  4. `forceRelease` 归档父行时补 `completedAt`；归档子行前做 `RUNNING → CANCELLED` 映射（`PENDING` 保持，表示未执行）。
- **为什么不采用 v1.3 的强制标记**：`taskId` 进程内唯一 ⇒ 残留标记永不被"下一次命中"回收；标记只覆盖 `forceRelease` 一条路径；而"保留取消意图 + 锁内判定"更小，并同时覆盖用户停止与网络中断两条路径。v1.3 用于否决"不清除标志"的理由（"会把已正常跑完的任务判成 CANCELLED"）与 E24 自相矛盾，已删除。
- **语义取舍（如实记录，不再承诺绝对）**：
  - 停止请求在 worker 进入收尾临界区**之前**到达 → `CANCELLED`（无论任务实际是否已跑完工作）。
  - 收尾临界区**先**完成（即用户在任务结束之后才按停止）→ `COMPLETED`；此时 `forceRelease` 看到 `current_` 已空而 no-op，不构成撕裂。
  - 对**不响应取消**的任务类型（DEDUP / SYNC_DB / EXPORT / REGION 等），`CANCELLED` 的含义是"用户请求停止，但工作未被中断"；统计数字如实反映已完成的工作（K9 列出各类型能力）。
- **任务体结局覆盖（与 R7 同源的既有缺陷）**：`TaskQueue` 只按取消标志推终态，`manager.run()` 返回 false（某步骤失败）时父行/父报告仍为 COMPLETED。新增 `TaskContext::hasOutcome/outcome`：AUTO_TASK 在 `run()/resume()` 返回 false 且未被取消时置 `FAILED`，worker 收尾在未取消时采纳（优先级：CANCELLED > FAILED > outcome/COMPLETED）。
- 该修正影响所有任务类型，故单独成任务（T4）+ T6 的一处传播调用，单独提交与回归。

### R8 无新增 i18n 字符串

报告正文与分节标签沿用英文/既有中文映射；新增的 `reportKey:`、`(no report)`、`---- auto task summary (step counts) ----`、`---- subtask k/n [STATUS]: id ----` 都是报告文本，不进 `resources/i18n/strings.json`。浮层标题继续用 `TaskMonitor_Popup_Title`。

---

## 4. 输入 / 输出 / 前置

### 4.1 输入
- `AutoTaskStepInfo`（含新增 `stats` / `steady_*` / `updateMethods`）。
- 父任务 `TaskHandle`（任务体开始一次性捕获）。
- `TaskQueueSnapshot`（`current` / `children` / `history` / `historyChildren`）。

### 4.2 输出
- `<logDir>/report_<parentTaskId>-step-<NNN>.txt`（每个已执行步骤一份，UTF-8）。
- 任务列表：父行 + 子行（运行中与结束后）。
- 悬停浮层：子任务单报告 / 父任务组合报告。

### 4.3 前置
- `Logger` 已初始化且日志目录可写（否则 WARN 降级）。
- observer 在 worker 线程调用；`TaskQueue` 单 worker。
- `TaskMonitorPanel` 已完成一次 `refreshNow()`；`pendingIds_` / `rowKinds_` / `rowIsChild_` / `rowReportKeys_` 等长。

---

## 5. 数据模型与关键机制

### 5.1 `TaskHandle`（`include/task/TaskType.h`）

```cpp
struct TaskHandle {
    std::string taskId;
    std::string reportKey;   // 空 = 用 taskId；子行 = <父>-step-NNN
    ...
};
```

### 5.2 `AutoTaskStepInfo`（`include/AutoTaskManager.h`）

```cpp
struct AutoTaskStepInfo {
    AutoTaskStepType type;
    std::string name;
    StepStatus status;
    std::string error;
    std::string started_at;           // 墙钟（持久化，保持）
    std::string completed_at;         // 墙钟（保持）
    std::string steady_started_at;    // 新增，不持久化
    std::string steady_completed_at;  // 新增，不持久化
    task::TaskStats stats;            // 新增
    std::string updateMethods;        // 新增，仅 update_all
};
```

steady tick 跨进程无意义 → 不写状态文件；逐键读写保证向后兼容；`TaskStats` 零默认保证 `createStepList` 全 0。

### 5.3 `TaskQueueSnapshot`（`include/task/TaskQueue.h`）

```cpp
// 已完成父任务的子行；顺序 = history_ 内部（旧→新），与 history（新→旧）
// 不同向；唯一契约 = 同一父下子行顺序 = 步骤顺序，消费方按 parentTaskId 分组。
std::vector<TaskHandle> historyChildren;
```

`recentParent` / `recentChildren` 契约不变。

### 5.4 父任务标识捕获

worker 在调用任务体前已设置 `current_`（`TaskQueue.cpp:383-394` → `:417`）。两个提交 lambda（`AppController.cpp:4399-4415`、`:4417-4431`）内、进入 `doAutoTaskImpl` 之前取一次：

```cpp
const task::TaskHandle parent = taskQueue_.currentTask();
doRunAutoTask(wxHandler, &local, parent);   // 或 doResumeAutoTask(..., parent)
```

此后 `forceRelease()` 清空 `current_` 也不影响报告键与 `parentTaskId`。

### 5.5 子行保留 / 更新 / 淘汰（`TaskQueue`）

```cpp
void archiveChildrenLocked(const TaskHandle& parent);   // children_ 非空才写，空则 no-op（不得 erase）
void updateChildTasks(const std::string& parentTaskId, std::vector<TaskHandle> children); // 公有
void evictOverflowLocked();                              // 唯一淘汰点
```

- `archiveChildrenLocked`：`children_` 非空 → `historyChildren_[parent.taskId] = children_`（覆盖写、幂等）；为空 → **立即返回，不删已有条目**（取消路径依赖：`forceRelease` 先归档，worker 收尾还会以空 `children_` 再调一次）。
- `updateChildTasks(parentTaskId, children)`：
  - `parentTaskId` 等于 `current_.taskId` → 走现有 `setChildTasks` 语义（绑定 + `createdAt` 回填 + 汇总计数）；
  - 否则若 `historyChildren_` 已有该父 → 用新列表替换（保留 `parentTaskId`/`createdAt`），使取消后的子行拿到终态；
  - 否则 no-op（父行已被移除）。
  - 与 `setChildTasks` 共用一段 `bindChildrenLocked(parent, children)` 实现（避免两份绑定逻辑）。
- `evictOverflowLocked()`：弹出 `history_.front().taskId` 并 `historyChildren_.erase(id)`；替换 `stop()`/`cancel()`/`cancelAllPending()`/`archiveFinishedLocked()` 四处内联淘汰（F17）。
- `clearHistory()` 清两容器；`removeFromHistory(id)` 同时删子行条目。
- `snapshot()`：`historyChildren` 只展开**父行仍在 `history_`** 的条目（防御孤儿）。
- `removeFromHistory` 在父任务 worker 尚未收尾时，行可能被随后的归档重新写回（既有账本行为）；子行不会因此复活（`children_` 已空且归档为 no-op）。

### 5.6 取消终态（R7）机制

**不新增成员**（v1.3 的 `forcedCancelTaskId_` 作废）。

**`forceRelease()`（UI 线程）**
1. `busy_ = false`；**不清除** `cancelRequested_` / `currentCancelFlag_`（保留取消意图；下一个任务由 `workerLoop:372-377` 重置）。
2. 在 `mutex_` 内：若 `current_.taskId` 非空且状态不是 COMPLETED/FAILED →
   - `current_.status = CANCELLED`；补 `completedAt = now`（其余取消路径都补，`:58-59`/`:172-173`/`:198-199`）；
   - **子行状态映射**：把 `children_` 中 `RUNNING` 的行改为 `CANCELLED` 并补 `completedAt`（`PENDING` 保持，表示"未执行"）；
   - `archiveChildrenLocked(current_)`；`archiveFinishedLocked(current_)`；`recentParent_/recentChildren_` 快照；`current_ = {}`；`children_.clear()`。

**worker 收尾（worker 线程，`TaskQueue.cpp:408-459` 重构）**
1. 任务体返回后进入**收尾临界区**（原 `:437-447` 的锁）。
2. 在锁内计算终态：`cancelled = localCancel.load() || cancelRequested_.load()`，再 `cancelled ? CANCELLED : (failed ? FAILED : COMPLETED)`；赋值 `entry.handle.status / completedAt / error`（从 `:431-435` 移入）。
3. 同一锁内：`recentParent_/recentChildren_`、`current_ = {}`、`children_.clear()`、`archiveFinishedLocked(entry.handle)`。
4. 出锁后照旧 `onComplete` + sink（读到的终态已确定，行与报告必然一致）。

**为什么必须同锁**：`forceRelease` 的归档与 worker 的归档共用 `mutex_`，且 `cancelled` 的读取也在锁内 ⇒ 两个临界区全序。若 `cancelled` 在锁外读（现状 `:418`），`forceRelease` 可能落在"读标志"与"归档"之间，出现"行 CANCELLED、报告 COMPLETED"或反之（E22）。

**取消外溢传播（自动任务）**
- `doAutoTaskImpl` 在 `manager.run()/resume()` 返回后：若 `cancelRequested_.load()` 为真 → `taskQueue_.cancelCurrent()`。
- 覆盖两条路径：用户停止（本来已由 `cancelTest()` 设置）与网络中断整批中止（`requestBatchCancellation` 只写 `externalCancel_`，队列原本不知情）。
- 该调用在工作线程、任务体返回前执行，早于收尾临界区，因此必然被看见。

**边界**
- `forceRelease` 时 `current_` 已空（worker 已收尾）→ no-op；该任务在用户按下停止前已结束，`COMPLETED` 合法（E24）。
- 同一任务两次 `forceRelease` → 第二次 no-op（E23）。
- worker 永不返回（卡死 teardown）→ 行/子行停在 `CANCELLED`、无父报告（sink 不触发）；不视为违约（E25）。
- `stop()` 关闭队列仍只 `cancelCurrent()`；R7 不改变关闭路径语义。
- 退出/切库复用的 `cancelRequested_ = true`（`AppController.cpp:120`、`:308`）不在队列任务内，`forceRelease` 有 `current_` 守卫，不会误标。

**回归（必须用 sink 作完成闩锁）**
- `waitUntil(!isBusy())` **不可用**：`forceRelease()` 第一行就 `busy_=false`，等待会立即返回，断言读到的是刚归档的 CANCELLED 行，修复前后都可能"通过"（第 3 轮可行性 F1）。
- 正确手法：`setTaskFinishedSink` 记录 `handle.status`（或 `onComplete`），等 sink 触发后再断言：
  1. 停止路径 → sink 收到 `CANCELLED`（修复前收到 `COMPLETED` → 真红）；
  2. 随后提交的空任务 → `COMPLETED`；
  3. 卡死任务：任务体不返回时 `forceRelease` → `snapshot()` 中该父行下**无 `RUNNING` 子行**；
  4. 行数仍为 1。

---

## 6. 接口变更

| 文件 | 变更 | 语义 |
|------|------|------|
| `include/task/TaskReportKey.h` / `.cpp`（新增） | `std::string stepReportKey(parentTaskId, stepIndex)` | `<parent>-step-<%03zu>`；1 基，0 按 1；父 id 为空返回空串 |
| `include/task/AutoStepRow.h` / `.cpp`（新增） | `makeAutoStepHandle(...)`；`autoStepTaskType/DisplayName/Status`（从 `AppController.cpp:4309-4342` 迁移）；`std::vector<task::ReportSectionRef> buildAutoTaskReportSections(const std::vector<task::TaskHandle>& childRows)` | 纯函数；`buildAutoTaskReportSections` 生成 `{key, "subtask k/n [STATUS]: taskId"}`，按 `reportKey` 升序，`k` 解析失败回退行号 |
| `include/task/TaskReportService.h` / `.cpp` | `publish`：键 = `reportKey` 或 `taskId`；**锁外格式化+写盘，成功后锁内写索引** | 签名不变 |
| 同上 | `formatReport`：`reportKey != taskId` 时在 `taskId:` 后输出 `reportKey:` | v3.1 纯新增行 |
| 同上 | `struct ReportSectionRef { std::string reportKey; std::string label; };` + `bool compose(parentKey, parentLabel, sections, out) const;` | 单锁 + `findLocked`/`composeLocked`；`parentLabel` 为空则不输出父标签（普通任务文本与 v3 一致）；无父块时首行不空行；父与全部节都无报告 → false 且不改 `out`；`out.taskId = parentKey`（仅调试用） |
| `include/task/TaskType.h` | `TaskHandle::reportKey` | 空 = taskId |
| `include/task/TaskQueue.h` / `.cpp` | `historyChildren_`、`archiveChildrenLocked`、`updateChildTasks`、`evictOverflowLocked`、`bindChildrenLocked`、`snapshot()` 填充；`forceRelease` 取消意图保留 | §5.5 / §5.6 |
| `include/AutoTaskManager.h` / `.cpp` | `executeStep(AutoTaskStepInfo&, int)`（去 `const`）；`stepUpdateAll(TaskStats*, std::string*)`；其余 `stepXxx(TaskStats*)`；`runSteps` 同点赋 steady；`stepSync` 未配置填 `{1,0,0,1}`；`stepExport` 按写出计数 | §5.2 / R3 |
| `src/ui/AppController.h` / `.cpp` | `doAutoTaskImpl(..., const TaskHandle& parent)`；lambda 捕获父句柄；observer 用 `makeAutoStepHandle` + `updateChildTasks(parentId, ...)`；终态去重发布；`composeTaskReport(parentKey, parentLabel, sections, out)`；`findTaskReport` 保留 | §5.4、R1、R6 |
| `src/ui/TaskMonitorPanel.h` / `.cpp` | `rowReportKeys_`、`ctxReportKey_`、`popupDisplayId_`、`childRowsByParent_`（每次刷新重建）、`showReportPopup(reportKey, displayId, content, pos)` | §7 |

---

## 7. 面板实现契约

| 点 | 契约 |
|----|------|
| `rowReportKeys_` | `insertRow` **与**占位分支都 push；所有下标访问处校验 `rowReportKeys_.size() == pendingIds_.size()` |
| `pendingIds_` | 语义不变（taskId），用于取消/移除/`ctxTaskId_` |
| 选中恢复 | **捕获**与**恢复**都按 `rowReportKeys_`（空回退 taskId）；否则子行选择每秒丢失、两次运行跳到旧行 |
| `childRowsByParent_` | `refreshNow` 里一次构建：运行中父 → `snap.children`；`snap.historyChildren` 按 `parentTaskId` 分组。悬停时直接查表，**不在 `onListMotion` 里拷整份 snapshot** |
| 浮层键 | `popupTaskId_` = 报告键；恢复循环扫 `rowReportKeys_`；保留条件 = 行存在 + 键相同 + 种类 ∈ {Finished, Child, Current}；**种类变化即隐藏** |
| `onListMotion` | `rowId` 取 `rowReportKeys_[hit]`；`suppressHoverId_` 存报告键；判定可否弹按 R5 两条规则；父行用 `buildAutoTaskReportSections(childRowsByParent_[key])` + `composeTaskReport` |
| 右键菜单 | 打开时记 `ctxTaskId_` + `ctxReportKey_`；`kCtxViewReport` 直接用 `ctxReportKey_` + 显示 id，**禁止按 taskId 反查** |
| `showReportPopup` | 接收 **已准备好的 content**（子行 = `findTaskReport`；父行 = `composeTaskReport`）；尺寸/定位不变 |
| 子行渲染 | 运行中 `snap.children`；已完成父行后紧跟 `historyChildren` 中同父的行（一次 `std::map` 分组） |
| 子行菜单 | 有报告才给「查看报告」；无移除/取消 |
| 行找不到 | 悬停时若 `childRowsByParent_` 无该父键 → 视为无节，父块仍可弹；行已不在表内 → 不弹 |

---

## 8. 报告文本格式

### 8.1 子任务报告（`update_all` 示例）

```text
taskId: auto-1-update_all
reportKey: task-1795783019254175000-0-step-001
type: 全部更新 (UPDATE_ALL) targetId: 全部更新
status: COMPLETED durationMinutes: 1
createdAt: 2026-12-01 10:00:03 startedAt: 2026-12-01 10:00:03 completedAt: 2026-12-01 10:01:12
parentTaskId: task-1795783019254175000-0
updateMethods: accelerator, proxy
---- statistics ----
total: 12 | success: 12 | failed: 0 | skipped: 0
```

> `type` 与 `targetId` 当前取同一映射（`autoStepTaskType` 显示文案 + `autoStepDisplayName` 中文），**不是**两个不同字符串。

### 8.2 父任务组合浮层（4 步，第 1 步失败，其余未执行）

```text
---- auto task summary (step counts) ----
taskId: task-1795783019254175000-0
type: 自动任务 (AUTO_TASK)
status: FAILED durationMinutes: 1
createdAt: 2026-12-01 10:00:00 startedAt: 2026-12-01 10:00:00 completedAt: 2026-12-01 10:01:12
---- statistics ----
total: 1 | success: 0 | failed: 1 | skipped: 0

---- subtask 1/4 [FAILED]: auto-1-update_all ----
taskId: auto-1-update_all
...
---- statistics ----
total: 12 | success: 10 | failed: 2 | skipped: 0

---- subtask 2/4 [PENDING]: auto-2-test_all ----
(no report)

---- subtask 3/4 [PENDING]: auto-3-dedup ----
(no report)

---- subtask 4/4 [PENDING]: auto-4-export ----
(no report)
```

规则：
- 标签 `[STATUS]` 来自子行状态，不是猜测；`(no report)` 因此不再有歧义。
- 段间恰好一个空行；父块缺省时首行直接是 `---- subtask ...`。
- 标题/字段名保持英文；不新增 i18n。
- 父块标签只对 AUTO_TASK 父行输出。
- `dedup` 节的 `skipped` 表示"被合并掉的重复项"（成功），与其他步骤的 `skipped` 不同义——报告不做换算，靠父块标签与各步骤语义表解释（R3）。

---

## 9. 边界条件

| # | 场景 | 期望 |
|---|------|------|
| E1 | 首步 FAILED / 取消 / 网络中断，后续停 `PENDING` | 后续无报告，但父浮层列出 `subtask k/n [PENDING]` + `(no report)` |
| E2 | 未 `RUNNING` 即被标 `CANCELLED` | 无 steady 时间戳 → 不发布；行显示 CANCELLED + `(no report)` |
| E3 | 用户「终止当前」 | 父行与父报告 CANCELLED（R7）；已启动步骤照常发布 CANCELLED 报告；子行状态更新到终态 |
| E4 | 断点续跑 | 上次已完成步骤无本次报告 → `[COMPLETED]` + `(no report)`（与"未执行"区分） |
| E5 | 同一配置多次运行 | 父 id 不同 → 键不同；两组子行按各自父保留 |
| E6 | 父 id 前缀歧义 | 不使用前缀扫描，风险消失 |
| E7 | 步骤数 > 999 | `%03zu` 扩位；实际 ≤6 步；超限不保证跨 999 字典序 |
| E8 | 报告目录不可写 | WARN、索引不更新 → 该行按"报告缺失"处理；任务结果不变 |
| E9 | `auto_task.steps` 为空 | 无子行、无子报告；父浮层只有父块 |
| E10 | 运行中悬停父行 | 父块（若已发布）+ 已产生报告的子节 + 其余 `[状态] (no report)`；全无报告则不弹 |
| E11 | 浮层打开期间新增子报告 | 不重排（冻结）；重悬停可见 |
| E12 | 父行移除 / 清理全部 / 超限淘汰 | 子行同步消失；报告文件保留（K6） |
| E13 | 空列表 / `clearHistory` 后 | 占位行也写 `rowReportKeys_`；悬停不越界 |
| E14 | 非自动任务行 | 浮层文本与 v3 **逐字一致**（无父标签、无子节） |
| E15 | 子行被选中 | 监控行：取消/终止/移除不可用 |
| E16 | 子行存在但均无报告 | 父块 + 每子行 `[状态] (no report)` 节 |
| E17 | `sync` 未配置 | 报告 `COMPLETED` + `total: 1 \| skipped: 1`，不调用 `syncDatabases` |
| E18 | `export` 空库 / 部分空链接 | 空库 `total: 0`；部分为空 `skipped = total - success`、`failed = 0` |
| E19 | 父行存在但**无任何子行**（任务体在首次 `writeState()` 前抛错） | 父浮层只显示父块 + 一行 `---- subtask list unavailable ----`，不假装"没有子任务" |
| E20 | 悬停期间 `RowCurrent`→`RowFinished` | 隐藏浮层（不保留冻结的 RUNNING 文本） |
| E21 | 父 id 捕获失败（为空） | `reportKey` 留空、不发布、WARN 一次；子行仍以 taskId 为键显示，悬停走"无报告不弹" |
| E22 | `forceRelease` 与 worker 收尾几乎同时 | 两个临界区全序：停止请求先到（或 worker 在收尾区读到已置位的取消标志）→ 行/报告都 `CANCELLED`；worker 收尾先完成 → 行/报告都 `COMPLETED`，`forceRelease` 见 `current_` 为空而 no-op。**不得出现行/报告不一致** |
| E23 | 同一任务 `forceRelease` 被调用两次 | 第二次 `current_` 已空 → no-op，不产生额外行 |
| E24 | 停止请求的时机 | 以 worker **收尾临界区**为分界：进入前按下 → `CANCELLED`（即使工作已跑完，`stats` 如实）；收尾已完成后才按下 → `COMPLETED`（任务确已结束，合法），不再承诺"任何时机都 CANCELLED" |
| E25 | worker 永不返回（卡死 teardown） | 行/子行停在 `CANCELLED`、无父报告（sink 不触发）、无 `completedAt` 之外的矛盾；不视为违约 |

---

## 10. 验收标准

| AC | 内容 | 验证 |
|----|------|------|
| AC-1 | `stepReportKey("task-1-0",1)=="task-1-0-step-001"`、`(…,12)=="…-step-012"`、`(…,0)==step-001`；父 id 空 → 空串 | `TaskAutoStepReportsTest` |
| AC-2 | `makeAutoStepHandle(0,"export",…)`（**0 基入参**）→ `taskId=auto-1-export`、`reportKey=…-step-001`、`createdAt` 空（无 steady 启动）、`startedAt/completedAt` 透传；三映射返回既有中文文案 | `TaskAutoStepReportsTest` |
| AC-3 | `buildAutoTaskReportSections`：4 行仅 1 份报告 → 4 个 ref，标签含 `[STATUS]` 与 `k/n`；12 行 → `…/12`；重复步骤名与空列表不崩 | `TaskAutoStepReportsTest` |
| AC-4 | `publish` 用 `reportKey` 作文件名与索引键；正文 `taskId:` 为短 id 且含 `reportKey:`；`find(短 id)==false`、`find(键)==true` | `TaskReportServiceTest` |
| AC-5 | `compose(parentKey, "---- auto task summary (step counts) ----", 2 节)`：父块在最前、节序与传入一致、节间恰好一个空行；`parentLabel=""` 时无标签且首行不空 | `TaskReportServiceTest` |
| AC-6 | 4 节仅第 1 节有报告 → 4 个标签 + 3 个 `(no report)`；无父块时首行是 `---- subtask …` | `TaskReportServiceTest` |
| AC-7 | `compose("不存在","",{})` → false 且 `out` 未改；`compose(childKey,"",{})` → 恰为子报告正文；既有报告（空 `reportKey`）文件/正文与 v3 一致且无 `reportKey:` 行 | `TaskReportServiceTest` |
| AC-8 | 自动任务结束后 `snapshot.history` 含父、`historyChildren` 含子且 `parentTaskId` 正确；`recentChildren` 契约不变 | `PendingVisibilityTest` |
| AC-9 | **停止路径**：`cancelCurrent()+forceRelease()` 中断 → **sink 收到的父状态为 `CANCELLED`**（用 sink 闩锁，不用 `!isBusy()`——它在 `forceRelease` 第一行就为 false）；父行恰好 1 条且 CANCELLED；随后提交的空任务 `COMPLETED`；父行下不出现 `RUNNING` 子行 | `TaskQueueFinishedTest` + `PendingVisibilityTest` |
| AC-10 | `removeFromHistory(parent)` 移除子行；`clearHistory()` 全清；提交 `historyLimit_+2`（=102）个空任务后，被淘汰父的子行消失 | `PendingVisibilityTest` |
| AC-11 | 运行中 `snapshot.children` 与 `childTotal/childCompleted/childFailed` 行为不变 | 既有 `PendingVisibilityTest` |
| AC-12 | `AutoTaskStepInfo` 暴露 `stats`/`steady_*`/`updateMethods`；`createStepList` 全 0/空 | `AutoTaskTest` |
| AC-13 | 真实 `steps={"export"}`（空库）：observer 收到终态、`steady_completed_at >= steady_started_at` 且可解析、`total==0` | `AutoTaskTest` |
| AC-14 | `steps={"sync"}`（未配置）：`total==1 && skipped==1 && success==0`，且 `syncDatabases` 未被调用 | `AutoTaskTest` |
| AC-15 | 沙箱 `steps=["export","dedup"]`：父行保留、两行子行缩进显示；子行列 5（提交于）非空 | `UI_AUTOTASKREPORT` |
| AC-16 | 悬停子行：标题 `任务报告 auto-1-export`、正文含 `taskId:`/`parentTaskId:`；静置 ≥3 个刷新周期浮层仍在且内容不变 | `UI_AUTOTASKREPORT` |
| AC-17 | 悬停父行：父块标签 + `1/2 [COMPLETED]` 与 `2/2 [COMPLETED]` 两节；两节**都有正文**（`taskId: auto-1-export`；`taskId: auto-2-dedup`）；无 `(no report)`；节间恰好一个空行 | `UI_AUTOTASKREPORT` |
| AC-18 | 两次运行后右键**较早**子行 →「查看报告」，正文 `parentTaskId` 为较早父 id | `UI_AUTOTASKREPORT` |
| AC-19 | 子行点击外部关闭后 600ms 不重开；`PENDING/RUNNING` 子行悬停无浮层；`clearHistory` 后悬停不崩 | `UI_AUTOTASKREPORT` |
| AC-20 | 未执行步骤端到端：`steps=["sync","export"]` 且 `sync.source_db` 指向不存在文件 → 第 1 步 FAILED，父浮层含 `subtask 2/2 [PENDING]: auto-2-export` + `(no report)` | `UI_AUTOTASKREPORT` |
| AC-21 | 两次运行后，用户选中的子行在 1 秒刷新后仍是同一行（选择不跳到另一运行的同行） | `UI_AUTOTASKREPORT` |
| AC-22 | 非自动任务行浮层文本与 v3 逐字一致（无 `auto task summary` 行） | 既有 `UI_TASKREPORTHOVER` + `TaskReportServiceTest` |
| AC-23 | 非 UI 全量回归全绿；既有 UI 套件（`UI_TASKREPORTHOVER`/`UI_TASKLEDGER`/`UI_POPUPGUARD`）全绿；无新增 i18n；测试只写沙箱/临时目录 | 构建门禁 |
| AC-24 | **取消后浮层**：沙箱自动任务第 2 步运行时按「终止当前」→ 父行 CANCELLED；悬停父行 → 父块含 `status: CANCELLED`；跨 ≥2 个刷新周期后重开浮层仍为 CANCELLED；正文中不出现 `[RUNNING]` 子节 | `UI_AUTOTASKREPORT` |
| AC-25 | **父任务失败传播**：任务体置 `ctx.hasOutcome=true; outcome=FAILED` → sink/账本行 FAILED；AUTO_TASK 首步失败 → 父行与父报告 `FAILED`（不再被推成 COMPLETED） | `TaskQueueFinishedTest` + `UI_AUTOTASKREPORT` |

---

## 11. 备选方案（已否决）

| 方案 | 否决理由 |
|------|----------|
| A. 子 `taskId` 改 run-unique 长键 | 列宽截断；显示标识与报告标识强绑 |
| B. 父结束时批量发布子报告 | 运行中悬停无内容；与"终态即有报告"冲突 |
| C. 父报告发布时拼入子报告单文件 | 仍需独立子报告；运行中父行无内容 |
| D. 子行塞进 `TaskQueue` 队列 | 子步骤不可独立调度，会被二次执行 |
| E. 子行持久化到磁盘 | 超出需求；账本已按上限保留 |
| F. 为组合报告新增 i18n | 正文英文约定；中英混排 + 维护成本 |
| G. 按报告键前缀枚举子报告 | 看不见未执行步骤（首步失败即复现抱怨）；编号冲突；全表扫描 |
| H. 分节不标状态，只写 `(no report)` | 无法区分未执行 / 上次运行遗留 / 报告写盘失败（第 2 轮评审） |
| I. 取消终态留待另案（不改 `forceRelease`） | 新浮层会同时显示"父 COMPLETED/success + 子 CANCELLED + 行 RUNNING"，自相矛盾（F13） |

---

## 12. 风险与未验证项

| # | 风险 | 缓解 |
|---|------|------|
| K1 | observer 内写盘（步骤切换间） | `publish` 锁外格式化+写盘，锁内只插索引 |
| K2 | 父 id 捕获依赖 `current_` 已设置 | lambda 开头取一次；为空 → 不发布 + WARN 一次（E21） |
| K3 | 子行 `createdAt` 语义变化（父开始→步骤开始） | 有意改进；回填唯一责任人 `setChildTasks`；AC-2/AC-15 覆盖 |
| K4 | 组合浮层过长 | 既有自适应 + 工作区 80% 高度 + 滚动 |
| K5 | 续跑旧步骤无报告 | E4，以 `[COMPLETED] (no report)` 呈现 |
| K6 | 报告索引/文件无淘汰 | **改为如实陈述**：索引与文件随进程存活期累积，每小时 N 次运行 × (1+步数) 条/文件；本版不淘汰（文件沿用既有不自动删策略）。长期挂机需要单独的清理策略（§13） |
| K7 | `export` 无天然出参 | 按写出计数；空链接进 skipped |
| K8 | 跨重启 `taskId` 理论碰撞 | 进程内唯一；碰撞覆盖旧文件，已记录 |
| K9 | 取消语义修正影响所有任务类型 | 单独任务 T4 + 传播调用在 T6，独立提交；`cancelled` 判定与归档同锁（§5.6）；AC-9 用 sink 闩锁 + 全量非 UI 门禁。**能力边界**：`AUTO_TASK`/`TEST_ALL`/`UPDATE_ALL` 会观察取消并中止；`DEDUP`/`SYNC_DB`/`EXPORT`/`REGION` 不响应取消，其 `CANCELLED` 只表示"用户请求停止、工作未中断"，统计如实。另：任务体抛异常且同时被取消时，`CANCELLED` 优先于 `FAILED`（沿用现有优先级），`error` 文本保留 |
| K10 | 历史淘汰分散 4 处 | 收敛 `evictOverflowLocked`；AC-10 真实覆盖 |
| K11 | 未在真实 VM 复核既有父报告 | §2.3；实现后 UI 用例新建可复核证据 |
| K12 | 网络步骤（update/test/resolve_region）无自动化覆盖 | 明确声明为"仅代码走查 + 单测透传"（T4 只覆盖 export/sync/dedup 空库） |
| K13 | 取消传播的验证缺口 | ①"网络中断 → 父行 CANCELLED"由 T6 的传播调用保证，但无法在本机稳定注入网络中断，**仅代码走查 + VM 现场**（如实声明未自动化）；②独立 `TEST_ALL`/`UPDATE_ALL`（非自动任务）的整批中止仍可能落 `COMPLETED`，属既有缺陷，本版不改；③任务在"worker 出队后、设置 `current_` 前"收到停止的窗口（`TaskQueue.cpp:363-394`）仍会丢一次停止请求，未被 R7 覆盖 |

---

## 13. 不在范围

- 报告入库、列表页、导出、清理策略（K6）。
- `dedup` 统计字段重新设计（沿用 `Deduplicator` 既有语义）。
- 断点续跑语义变更。
- 子行的取消/重跑交互。
- 非自动任务的条目级报告扩展。
- 发布产物 / 安装包 / CI。

---

## 14. 评审处置

### 14.1 第 1 轮（v1.0 → v1.1，两路并行：可行性 13 条 + 对抗 18 条）

| 发现 | 级别 | 处置 |
|------|------|------|
| 前缀枚举看不见未执行步骤 | BLOCKER | 改为子行清单 + 状态标签 |
| 父 id 每次现取，`forceRelease` 后丢失 | HIGH | §5.4 一次性捕获 |
| `forceRelease` 丢弃 `children_` | HIGH | `archiveChildrenLocked`（两处调用） |
| 淘汰 4 处旁路 | MEDIUM | `evictOverflowLocked` |
| 恢复 `hoveredRow_` 按 taskId → 浮层每秒被关 | BLOCKER | §7 全链路按报告键 |
| 半转换键导致点击外重开 | HIGH | `onListMotion` 用报告键 |
| 占位行不 push 并行数组 → 越界 | HIGH | §7 占位分支同步 push |
| 右键按 taskId 反查取错运行 | HIGH | `ctxReportKey_` |
| `sync`/`export` 统计不诚实 | HIGH | R3 各步骤语义表 |
| `subtask i/n` 与 `auto-k` 冲突 | HIGH | `subtask k/n` |
| 父步数/子条目数无单位 | HIGH | 父块 `step counts` 标签 |
| 父标题未定义 | MEDIUM | 标题 = 该行显示 id |
| `publish` 持锁写盘 | HIGH | 锁外写盘 |
| 索引/文件增长未登记 | MEDIUM | K6 如实陈述 |
| `historyChildren_` 空也建条目 | LOW | 非空才写；**为空也不得 erase**（取消路径依赖，§5.5） |
| `historyChildren` 顺序 vs `history` | LOW | §5.3 声明 |
| `stepXxx(TaskStats*)` 传不了 `updateMethods` | LOW | `stepUpdateAll(stats, updateMethods)` |
| 去重集合析构顺序 | LOW | 集合声明在 `manager` 之前 |
| 单步 UI 无法覆盖顺序/多节；沙箱走错 fixture | MEDIUM | 自建沙箱 + 两步 |
| 超限淘汰交给代码审查 | MEDIUM | 102 个空任务真实覆盖 |
| 前缀枚举方案本身 | — | 方案 G 否决 |

### 14.2 第 2 轮（v1.1 → v1.2，对抗 11 条 + 一致性 24 条；可行性通道因额度中断，其覆盖面由作者按同清单自查）

| 发现 | 级别 | 处置 |
|------|------|------|
| **取消后父行被覆盖为 COMPLETED、在飞子行永远 RUNNING**（`forceRelease` 清 cancel 标志 → worker 判 COMPLETED → 原地替换） | BLOCKER | v1.3 曾用强制标记；v1.4 改为"保留取消意图 + 收尾锁内判定 + 自动任务取消传播"（§14.3、§5.6），并补子行状态映射；AC-9 |
| `(no report)` 四义不辨 | HIGH | 分节标签带 `[STATUS]`（R6/E1/E4/E8） |
| R3"统一口径"对 `dedup` 为假（`skipped` = 已合并，属成功） | HIGH | R3 改为各步骤既有语义表 + `Deduplicator.h` 引用；不做换算 |
| 步骤 `COMPLETED` + 全部条目失败会被误读为成功 | HIGH | R3 增加"状态 ≠ 条目结果"条款 + 父块标签 |
| `buildReportSections` 无单测、`(no report)` 路径无端到端 | HIGH | 抽 `buildAutoTaskReportSections` 纯函数 + AC-3/AC-20（`sync` 指向不存在库 → 首步失败） |
| T2 引用 `TaskHandle::reportKey` 但该字段由 T3 引入 → T2 无法编译 | BLOCKER | `TaskType.h` 改列入 T2；删除"T2/T3 各自可构建绿"表述 |
| R5 门禁与 R6/E10 冲突（运行中父行） | HIGH | R5 拆成两条规则 |
| AC-17 可能在所有节都 `(no report)` 时通过 | HIGH | AC-17 断言两节正文 + 无 `(no report)` |
| 普通任务浮层会被加上 `auto task summary` 标签 | HIGH | `compose` 增加 `parentLabel` 参数，非 AUTO_TASK 传空；E14/AC-22 |
| §14 L1 处置写"空则删除键"，与 §5.5 相反 | MEDIUM | 已改为"不删（取消路径依赖）" |
| `makeAutoStepHandle` 的 `stepIndex` 基未定义 | MEDIUM | 明确 0 基；AC-2 固定 |
| `compose(childKey,{})` 期望自相矛盾 | MEDIUM | `parentLabel=""` 时无标签 → 恰为正文；AC-7 |
| 选中捕获仍按 `pendingIds_`（只改了恢复） | MEDIUM | 捕获与恢复都按报告键；AC-21 |
| `showReportPopup(reportKey, displayId, pos)` 无法产出父内容（无行种类、无节清单） | MEDIUM | 改传已备好的 content；面板缓存 `childRowsByParent_`，不在 motion 里拷 snapshot |
| 父行存在但零子行（任务体首报前抛错）未定义 | MEDIUM | E19 + `---- subtask list unavailable ----` |
| 移除记录后 worker 又把父行写回 | MEDIUM | §5.5 记录为既有账本行为；子行不复活 |
| K6 声称 ≲1MB 无代码保证 | MEDIUM | K6 改为"随进程存活期累积"，清理策略列为 §13 不在范围 |
| `n` 两种定义 | LOW | 统一：`n` = 子行条数 = 配置步骤数 |
| `sync` 合成 `total:1` 与"不伪造"张力 | LOW | R3 明确"合成一次未执行操作"，与 `runSingle` 跳过同惯例 |
| `displayId` 残留未定义术语 | LOW | 统一为 `<taskId>` / "该行显示 id" |
| §8.1 `targetId` 文案与实际不符（实际 `type` 与 `targetId` 同文案） | MEDIUM | 示例改为 `全部更新`，并注明两者同源 |
| "两轮" vs "两路" 用词混乱 | MEDIUM | 统一为"第 N 轮两路独立评审" |
| §14 计数不闭合（13 vs 14、21 vs 26） | MEDIUM | 本节按轮次分表，逐条列出 |
| T6 无验收映射、§7 选中恢复无 AC | MEDIUM | AC-21 + 验收映射补 T6 |
| T4 声称覆盖网络步骤，实际只测 export/sync | MEDIUM | K12 如实声明 |
| Review §7 新增 AC 清单不完整 | LOW | 已更新第 1 轮评审记录 |
| 评审记录引用的 v1.0 草案未入库（v1.1 已入库 `b5331e7`） | LOW | 第 1 轮评审记录已注明"v1.0 草案未入库、原地修订"；第 2 轮评审对象 v1.1 已入库，可追溯 |
| `historyLimit_+2` 写成"101+2" | LOW | 统一为 102 |
| AC-19 第二款无用例 | LOW | T7 增加运行中子行悬停 |
| 无父块时首行空行 | LOW | §6/AC-6 固定 |
| 父 id 为空时退化键 `-step-001` | LOW | R2/E21：键留空 |

### 14.3 第 3 轮（v1.3 → v1.4，两路：R7 机制可行性 + 对抗）

| 发现 | 级别 | 处置 |
|------|------|------|
| 网络中断整批中止只写 `externalCancel_`，队列判 `COMPLETED` → 与子步骤 `CANCELLED` 矛盾；R7 原机制覆盖不到 | HIGH | R7 增"外溢传播"：`doAutoTaskImpl` 在 `run/resume` 返回后若 `cancelRequested_` 为真 → `taskQueue_.cancelCurrent()`；K13 记录验证缺口 |
| 卡死 teardown 时 `forceRelease` 归档的子行仍是 `RUNNING`（"子行不得 RUNNING"做不到） | HIGH | `forceRelease` 归档前把 `RUNNING→CANCELLED`（`PENDING` 保持）；`updateChildTasks` 终态优先；AC-9 增"无 RUNNING 子行" |
| 不响应取消的类型（DEDUP/SYNC/EXPORT/REGION）被标 `CANCELLED` 但工作已跑完 | HIGH | K9 列能力边界并定义 `CANCELLED` 含义；传播只接自动任务；不改这些类型的执行 |
| 取消后浮层无任何 AC（R7 的验证链不可证伪） | HIGH | 新增 AC-24（UI：终止后父块 `status: CANCELLED`、无 `[RUNNING]` 子节、跨刷新仍 CANCELLED） |
| AC-9 用 `waitUntil(!isBusy())`：`forceRelease` 第一行就清 `busy_`，修复前后都可能"通过" | HIGH（可行性） | 改用 sink 作完成闩锁并断言 sink 收到的状态（`TaskQueueReportTest` 现成模式）；AC-9 重写 |
| E22 与 E24 对"停止恰在收尾"给出相反承诺（实为锁竞争） | MEDIUM | E22 改为"全序，先到者决定"；E24 改为"以收尾临界区为分界"，删除绝对承诺 |
| 强制标记残留永不回收（`taskId` 进程内唯一，"下一次命中"不存在） | LOW | 删除 `forcedCancelTaskId_`，回到"保留取消意图"；§5.6 说明不得在任务启动处清理 |
| §5.6 漏写 `archiveChildrenLocked`（照做会丢取消路径子行） | MEDIUM | §5.6 步骤补上该调用，与 §5.5/T3 一致 |
| v1.3 否决"不清除标志"的理由与 E24 自相矛盾 | MEDIUM | 删除该理由；改为"锁内判定消除 TOCTOU + 覆盖网络中断路径" |
| 标题/关联/T9 仍写 v1.2，登记会写错文件名 | MEDIUM | 本轮统一为 v1.4，T9 登记项同步 |
| `forceRelease` 归档的父行没有 `completedAt`（卡死时永久缺失） | LOW | `forceRelease` 归档时补 `completedAt` |
| 任务出队→`current_` 赋值之间的停止窗口（既有） | LOW | K13 记录，不在 T4 修（需取消代际计数，超出最小修复） |
| 差异表把"新增 T4"和"T4 改标记"写成两行 | LOW | 合并 |

### 14.4 v1.4 采用 R7 机制的理由

v1.3 的"强制标记"可以工作，但：①只覆盖 `forceRelease` 一条路径，无法覆盖网络中断；②`taskId` 唯一导致残留标记不可回收；③需要新增成员 + 消费逻辑。v1.4 的"保留取消意图 + 收尾锁内判定"用更小的改动同时覆盖两条路径，并让"行/报告一致"由锁顺序天然保证。代价是：对不响应取消的任务类型，`CANCELLED` 表示"请求过停止"而非"工作中断"——这一点在 K9 与 R7 里如实写明，不再宣称"绝对 CANCELLED"。

---

## 15. 结论

架构（`TaskHandle::reportKey` + 子行清单驱动的 `compose` + 队列按父保留/更新子行）经三轮、六路评审后未被推翻；所有 BLOCKER/HIGH 均已写入契约与验收。R7 的机制在 v1.4 改为更小且覆盖两条取消路径的写法。剩余未验证项见 K6/K11/K12/K13 与 §2.3。
