# Plan — 自动任务子任务独立报告 + 父任务汇总悬停 v1.4

- **日期**: 2026-12-01
- **类型**: Plan（实现计划）
- **版本**: v1.4（第 3 轮两路评审后改定：R7 取消修正由"强制标记"改为"保留取消意图 + 收尾锁内判定 + 自动任务取消传播"）
- **模块**: `AutoTaskManager` / `task::TaskQueue` / `task::TaskReportService` / `TaskMonitorPanel`
- **来源 Spec**: `docs/specs/2026-12-01-Spec-AutoTaskStepReports-v1.4.md`
- **评审记录**: `docs/reviews/2026-12-01-Review-AutoTaskStepReports-v1.0.md`（第 1 轮）、`…-v1.1.md`（第 2 轮）、`…-v1.2.md`（第 3 轮）
- **基线**: 代码事实核验于 `0694d52`；文档入库 `b5331e7`；当前 HEAD `8d6bd2d`（仅版本号/README，`src/`、`include/` 未动）。工作区含无关未提交修复；本计划提交只含相关文件

> 约束：C++17、**禁止 `auto`**、中文修改用 `edit`/`write`、行为变更先行 Spec（已完成）、先写失败测试。
> 构建/测试：`cmake --preset debug` → `cmake --build --preset debug --parallel 6` → `ctest --test-dir build-msvcrt-win32-debug -V`。

## 与 v1.1 的差异（必读）

| 差异 | 原因 |
|------|------|
| **T4 取消修正 = 保留取消意图 + 收尾锁内判定**（不新增成员） | 第 3 轮：强制标记只覆盖 `forceRelease`、残留不可回收；"保留意图 + 锁内判定"更小且覆盖网络中断路径（Spec §5.6、§14.4） |
| **T6 增加取消外溢传播**（`cancelRequested_` → `taskQueue_.cancelCurrent()`） | 网络中断只写 `externalCancel_`，队列原本不知情 |
| `forceRelease` 归档子行前 `RUNNING→CANCELLED`；`updateChildTasks` 终态优先 | 卡死 teardown 时子行永远 RUNNING |
| AC-9 改用 **sink 闩锁** 断言状态（不用 `!isBusy()`） | `forceRelease` 第一行就清 `busy_`，旧断言修复前后都可能通过 |
| 新增 **AC-24**（取消后浮层） | R7 的验证链之前没有任何 UI 断言 |
| `TaskHandle::reportKey` 移到 **T2**（原 T3） | v1.1 的 T2 引用该字段但字段由 T3 引入 → T2 无法编译 |
| 新增 `TaskQueue::updateChildTasks(parentId, children)` | `forceRelease` 后 `setChildTasks` 失效，在飞子行永远 RUNNING |
| 新增纯函数 `buildAutoTaskReportSections(childRows)` | 分节构造原本在面板内、无单测，`(no report)` 路径无端到端 |
| `compose(parentKey, parentLabel, sections, out)` | 普通任务浮层不得出现 `auto task summary` 标签 |
| 分节标签加 `[STATUS]` | 区分未执行 / 上次运行遗留 / 报告缺失 |
| R3 改为各步骤既有语义表（不做"统一口径"） | `dedup` 的 `skipped` = 已合并（成功），不能与其他步骤同义 |
| 面板缓存 `childRowsByParent_`，`showReportPopup` 接收 content | 悬停时不能拷整份 snapshot；原签名也拿不到父行内容 |
| 选中**捕获**与恢复都按报告键 | v1.1 只改恢复，子行选择仍每秒丢失 |
| UI 用例增加"首步失败"沙箱 | AC-17 原本在所有节都 `(no report)` 时也能通过 |

## 总览

| Task | 内容 | 依赖 |
|------|------|------|
| T1 | 纯函数：报告键、子行构造、步骤映射、分节构造 | — |
| T2 | `TaskHandle::reportKey` + 报告服务（键感知发布、`compose`） | T1 |
| T3 | 队列：`historyChildren`、`updateChildTasks`、单一淘汰点 | T2 |
| T4 | 取消终态修正（强制取消标记；父行/报告保持 CANCELLED） | — |
| T5 | 步骤统计 / steady / `updateMethods` / skip 口径 | — |
| T6 | 控制器：父 id 捕获、子行更新、终态去重发布、组合委托 | T1,T2,T3,T5 |
| T7 | 面板：报告键契约、子行缓存与渲染、悬停、菜单 | T3,T6 |
| T8 | UI 自动化（自建沙箱、两步、首步失败、两次运行） | T7 |
| T9 | 文档登记 + 全量门禁 | T8 |

**原子性**：T2 保持"空键 = 现行为"，可独立构建绿；T4 独立提交（影响所有任务类型）；T6 才把发布接上。

---

## T1 纯函数层

**Files**
- Add: `include/task/AutoStepKind.h`（步骤类型/状态枚举，从 `AutoTaskManager.h` 迁出 + 别名）
- Add: `include/task/ReportSection.h`（`ReportSectionRef`）
- Add: `include/task/TaskReportKey.h`、`src/task/TaskReportKey.cpp`
- Add: `include/task/AutoStepRow.h`、`src/task/AutoStepRow.cpp`
- Add: `tests/test_task_auto_step_reports.cpp`
- Modify: `include/task/TaskType.h`（`TaskHandle::reportKey` —— T1 的构造器需要它）
- Modify: `include/AutoTaskManager.h`（改用枚举别名，源码名字不变）
- Modify: `CMakeLists.txt`：`CORE_SOURCES`（`src/task/TaskFormat.cpp` 附近）加两个新 `.cpp`；新 target + `add_test(NAME TaskAutoStepReportsTest ...)`（链接 `StringTable/I18n/Language/Logger/LoggerInstance`，因为 display-name 映射走 `i18n::u8`）

**契约（Spec §6）**
- `stepReportKey(parent, i)`：`<parent>-step-<%03zu>`；1 基，0 按 1；**`parent` 为空返回空串**。
- `makeAutoStepHandle(stepIndex, ...)`：`stepIndex` 为 **0 基**（`steps` 循环下标）；`taskId="auto-"+(i+1)+"-"+name`；`reportKey=stepReportKey(parent, i+1)`；`createdAt` 仅当 `steadyStartedAt` 非空时填，否则留空（回填归 `setChildTasks`）。
- 三个映射函数从 `AppController.cpp:4309-4342` **迁移**；`AppController` 改为引用（不留两份）。
- `buildAutoTaskReportSections(const std::vector<task::TaskHandle>& childRows)`：返回 `std::vector<ReportSectionRef>`，每项 `{reportKey, "subtask <k>/<n> [<STATUS>]: <taskId>"}`，按 `reportKey` 升序；`k` 解析 `auto-<k>-` 前缀，失败回退 `位置+1`；`n` = `childRows.size()`；空列表返回空。

**TDD Steps**
1. 先写失败用例（AC-1/2/3）：
   - 键格式、0 归一、父 id 空 → 空串、不同父 id 不同键；
   - `makeAutoStepHandle(0,"export",…)` → `auto-1-export` / `…-step-001`；未启动时 `createdAt` 空；
   - 三映射取值（`ConfigDialog_UpdateAll` 等既有文案）；
   - `buildAutoTaskReportSections`：4 行仅 1 份报告 → 4 个 ref、标签含 `[COMPLETED]`/`[PENDING]` 与 `1/4..4/4`；12 行 → `/12`；重复步骤名、空列表、`auto-` 不规范 id 不崩。
2. 构建 → 预期失败（未定义）。
3. 实现（无 `auto`；零填充用 `std::snprintf`）。
4. `ctest -R TaskAutoStepReportsTest -V` → PASS。
5. Commit：`feat(autotask-report): 报告键、监控行与分节构造纯函数`

---

## T2 `TaskHandle::reportKey` + 报告服务

**Files**
- Modify: `include/task/TaskReportService.h` / `.cpp`
- Modify: `tests/test_task_report_service.cpp`（追加，不改既有断言）
- 注：`test_task_report_service` 目标已只编译 `TaskReportService.cpp` + `TaskFormat.cpp` + `TaskType.cpp`，字段加入后无需改 target

**契约（Spec §6、§8）**
- `publish`：`key = reportKey.empty() ? taskId : reportKey`；**锁外** `formatReport` + 写 `report_<key>.txt`；成功后才加锁 `index_[key] = {handle.taskId, filePath, content}`。
- `formatReport`：`reportKey` 非空且 `!= taskId` 时，在 `taskId:` 行后输出 `reportKey: <key>`。
- `ReportSectionRef { reportKey, label }`；`compose(parentKey, parentLabel, sections, out)`：
  - 一次加锁，内部只用 `findLocked`/`composeLocked`（非递归互斥，禁止公有互调）；
  - `parentLabel` 非空且父报告存在 → `<parentLabel>\n<父正文>`；`parentLabel` 为空 → 只放父正文（无标签）；
  - 每节：`\n---- <label> ----\n` + (有报告 ? 正文 : `(no report)\n`)；
  - 段尾换行归一为单个 `\n`，节间恰好一空行；**无父块时首行不空行**；
  - 父与全部节都无报告 → false 且不改 `out`；成功 `out.taskId = parentKey`。
- 不引入 `collectByPrefix` / `findComposed` / `displayId`（grep 应为 0 命中）。

**TDD Steps**
1. 失败用例（AC-4..7）：
   - 子句柄（`taskId=auto-1-export`、`reportKey=task-9-0-step-001`）→ 文件/索引按键；正文含 `reportKey:`；`find(短 id)==false`；
   - 无 `reportKey` → 与 v3 一致、无 `reportKey:` 行；
   - `compose(parent, "---- auto task summary (step counts) ----", 2 节)` → 父块在最前、节序一致、节间一空行；
   - `parentLabel=""` + 1 节 → 无标签、首行是 `---- subtask …`；
   - 4 节仅 1 份报告 → 3 个 `(no report)`；
   - `compose("不存在","",{})` → false 且 `out` 未改；`compose(childKey,"",{})` → 恰为子正文。
2. `ctest -R TaskReportServiceTest` → 预期 FAIL。
3. 实现（写盘在锁外；`findLocked`/`composeLocked`）。
4. PASS，且既有 `TaskReportFormatTest`/`TaskQueueReportTest` 仍 PASS。
5. Commit：`feat(autotask-report): 报告键发布与组合报告`

---

## T3 队列：子行保留 / 更新 / 单一淘汰点

**Files**
- Modify: `include/task/TaskQueue.h`（`TaskQueueSnapshot::historyChildren`、`historyChildren_`、三个私有 helper、`updateChildTasks`）
- Modify: `src/task/TaskQueue.cpp`
- Modify: `tests/test_pending_visibility.cpp`

**契约（Spec §5.3、§5.5）**
- `archiveChildrenLocked(parent)`：`children_` 非空 → 覆盖写 `historyChildren_[parent.taskId]`；**为空 → 直接返回，不得 erase**。
  - 调用点：`workerLoop` 收尾（`:437-447`）与 `forceRelease()`（`:217-235`，`children_.clear()` 前）。
- `updateChildTasks(parentTaskId, children)`（公有）：
  - == `current_.taskId` → 复用现有绑定+回填+计数逻辑；
  - 否则 `historyChildren_` 有该父 → 替换（补 `parentTaskId`/`createdAt`）；
  - 否则 no-op。
  - 与 `setChildTasks` 共用 `bindChildrenLocked(parent, children)`，避免两份绑定。
- `evictOverflowLocked()`：唯一淘汰点，弹出 `history_.front()` 的 id 并 `historyChildren_.erase(id)`；替换 `stop()`（`:60`）、`cancel()`（`:174`）、`cancelAllPending()`（`:200`）、`archiveFinishedLocked()`（`:352`）。
- `clearHistory()` 清两容器；`removeFromHistory(id)` 同删子行。
- `snapshot()`：`history` 仍新→旧；`historyChildren` 按 `history_` 内部顺序展开，且只含父行仍在 `history_` 的条目。
- `recentChildren_` 不变。

**TDD Steps**
1. 失败用例（AC-8/10/11）：
   - AUTO_TASK 提交 → `setChildTasks` 两行 → 结束：`historyChildren.size()==2`、`parentTaskId` 正确、`recentChildren` 仍 2；
   - 任务体阻塞时 `forceRelease()` → 子行已在 `historyChildren`；随后放行收尾 → 仍在（验证"空不 erase"）；
   - `updateChildTasks(父, 两行终态)` → 已归档子行状态变为 COMPLETED/CANCELLED；
   - `removeFromHistory(父)` → 子行消失；`clearHistory()` → 空；
   - 连提 102 个空任务 → 最早父的子行消失；同父子行顺序 = 步骤顺序（AC-10）；
   - 运行中 `children`/计数断言不变（AC-11）。
2. `ctest -R PendingVisibilityTest` → 预期 FAIL。
3. 实现（`#include <map>`；锁内只做容器操作）。
4. PASS，既有 4 个契约用例不变。
5. Commit：`feat(autotask-report): 队列按父保留并更新已完成任务的子行`

---

## T4 取消终态修正（独立提交，影响所有任务类型）

**Files**
- Modify: `include/task/TaskQueue.h`（`TaskContext::hasOutcome/outcome`）
- Modify: `src/task/TaskQueue.cpp`（`forceRelease` 不再清取消标志并补 `completedAt`/子行映射；worker 收尾把终态判定移入锁内并采纳 body outcome）
- Modify: `tests/test_task_queue.cpp`
- 不新增成员（不引入 `forcedCancelTaskId_`）

**契约（Spec R7、§5.6）**
- `forceRelease()`：`busy_=false`；**保留** `cancelRequested_`/`currentCancelFlag_`（`workerLoop:372-377` 每任务重置）；`mutex_` 内若 `current_` 非空且非终态 → 置 `CANCELLED` + `completedAt`，把 `children_` 中 `RUNNING` 改为 `CANCELLED`（`PENDING` 不动），`archiveChildrenLocked`，归档、快照、清 `current_`/`children_`。
- worker 收尾：把 `cancelled = localCancel || cancelRequested_` 的读取与 `status/completedAt/error` 赋值**移入** `:437-447` 的锁区间（优先级 `CANCELLED > FAILED(throw 或 body outcome) > outcome > COMPLETED`），再归档、清 `current_`。
- **结局覆盖**：任务体可置 `ctx.hasOutcome=true; ctx.outcome=FAILED`（AUTO_TASK 在 `manager.run()` 返回 false 且未取消时这样做）；worker 在未取消时采纳。否则 `run()` 的 false 永远不会体现在账本/报告上（既有缺陷）。
- 出锁后 `onComplete`/sink 读到的终态与行一致。
- `stop()` 仍只 `cancelCurrent()`；不新增语义。

**TDD Steps**
1. 先改写/扩展 `TaskQueueFinishedTest`（**必须用 sink 或 `onComplete` 作完成闩锁**，不得用 `!isBusy()`）：
   ```cpp
   std::atomic<int> sinkFired{0};
   task::TaskStatus sinkStatus[2]{};
   q.setTaskFinishedSink([&](const task::TaskHandle& h, const task::TaskStats&, const std::string&) {
       const int i = sinkFired.fetch_add(1);
       if (i < 2) sinkStatus[i] = h.status;
   });
   ```
   - 任务 1 阻塞 → `cancelCurrent()` + `forceRelease()` → 放行 → 等 `sinkFired>=1`：`sinkStatus[0]==CANCELLED`（修复前为 COMPLETED → 真红）；该栅格行数 == 1。
   - 任务 2 空任务 → 等 `sinkFired>=2`：`COMPLETED`（标志未串）。
   - **卡死用例**：任务体不返回 → `forceRelease()` → 立刻读 `snapshot()`：该父行下无 `RUNNING` 子行（`updateChildTasks` 之前就必须成立）。
   - 重复 `forceRelease()` → 不产生额外行、不崩。
   - **结局覆盖**：任务体置 `ctx.hasOutcome/outcome=FAILED` → sink 与账本行 FAILED（`BodyOutcomeOverrideReportsFailed`）。
2. `ctest -R "TaskQueue"` → 预期 FAIL。
3. 实现（锁内不做回调/日志写盘；无 `auto`）。
4. PASS；`ctest -R "TaskQueue|PendingVisibility"` 回归。
5. Commit：`fix(task-queue): 终止后父任务终态保持 CANCELLED`

**验收**：AC-9（队列部分）。取消外溢传播由 T6 完成、AC-24 在 T8 验证。

---

## T5 步骤统计 / steady / `updateMethods` / skip 口径

**Files**
- Modify: `include/AutoTaskManager.h`、`src/AutoTaskManager.cpp`、`tests/test_autotask.cpp`

**契约（Spec §5.2、R3）**
- `steady_started_at` 与 `status=RUNNING` 同点；`steady_completed_at` 与 `completed_at` 同点；网络中断早退（`:181-189`）不赋 steady。
- `executeStep(AutoTaskStepInfo&, int)` 去 `const`；`stepUpdateAll(TaskStats*, std::string*)`；其余 `stepXxx(TaskStats*)`。
- `sync` 未配置 → `total=1, success=0, failed=0, skipped=1`，不调用 `syncDatabases`。
- `export`：`total=profiles.size()`；`success`=实际写出条数；`skipped=total-success`；`failed=0`；空库 `total=0`。
- `saveStateFile`/`loadStateFile` 不读写新增字段。

**TDD Steps**
1. 失败用例（AC-12/13/14）：`createStepList` 全 0/空；临时库（`TEST_DB_EMPTY_PATH` 拷贝 + `sqlite3_open`，`state_file` 指向 `TempDir`）`run({"export"}, &stats)` → 终态 steady 可解析且 `completed>=started`、`total==0`；`run({"sync"})` → `total==1 && skipped==1 && success==0`。
2. `ctest -R AutoTaskTest` → 预期 FAIL。
3. 实现（`static_cast` 明确，无 `auto`）。
4. PASS。
5. Commit：`feat(autotask-report): 步骤统计、steady 时间戳与跳过口径`

---

## T6 控制器：父 id 捕获 + 子行更新 + 终态发布 + 组合委托

**Files**
- Modify: `src/ui/AppController.h`（`doAutoTaskImpl(..., const task::TaskHandle& parent)`；`composeTaskReport(parentKey, parentLabel, sections, out)`）
- Modify: `src/ui/AppController.cpp`

**契约（Spec §5.4、R1、R6、§6）**
- 两个提交 lambda（`AppController.cpp:4399-4415`、`:4417-4431`）内：
  ```cpp
  const task::TaskHandle parent = taskQueue_.currentTask();
  doRunAutoTask(wxHandler, &local, parent);   // 或 doResumeAutoTask
  ```
- observer（重写 `:4458-4479`）：
  1. 用 `makeAutoStepHandle` 构造全部子行 → `taskQueue_.updateChildTasks(parent.taskId, children)`（父 id 为空则退回 `setChildTasks` 语义或用空 id no-op，并 WARN 一次）；
  2. 终态 && `steady_completed_at` 非空 && 键未发布 → 构造子句柄 → `taskReportService_.publish(handle, step.stats, step.updateMethods)`；
  3. 去重集合声明在 `AutoTaskManager manager` **之前**（逆序析构保证集合后销毁）；
  4. `resetUpdateProgress()` 保持现有逻辑（`updateRunning` 判定沿用）。
- **取消外溢传播（R7）**：`manager.run()/resume()` 返回后，若 `cancelRequested_.load()` → `taskQueue_.cancelCurrent()`；覆盖"网络中断整批中止只写 `externalCancel_`"的路径。该调用在工作线程、任务体返回前执行。
- **失败传播**：`run()` 返回 false 且未取消 → `ctx.hasOutcome=true; ctx.outcome=FAILED`（否则父行/报告仍 COMPLETED）。
- `composeTaskReport` 直接转调服务；`findTaskReport` 保留。

**Steps**
1. 无纯单测缝（逻辑由 T1/T2/T5 覆盖，端到端由 T8 覆盖）。
2. 实现 → `cmake --build --preset debug --parallel 6` EXIT 0。
3. Commit：`feat(autotask-report): 控制器捕获父标识并发布子任务报告`

---

## T7 面板

**Files**
- Modify: `src/ui/TaskMonitorPanel.h` / `.cpp`

**契约（Spec §7、R5、R6）**
1. `rowReportKeys_` 与 `pendingIds_` 等长：`insertRow` + **空态占位分支**（`:302-309`）都 push；所有下标访问处校验长度。
2. 选中**捕获**（`:228-233`）与恢复（`:312-322`）都按 `rowReportKeys_`（空回退 taskId）。
3. `childRowsByParent_`：`refreshNow` 一次构建（`snap.current.taskId → snap.children`；`snap.historyChildren` 按 `parentTaskId` 分组）。
4. 浮层恢复/保留：扫 `rowReportKeys_`；保留 = 行存在 + 键相同 + 种类 ∈ {Finished, Child, Current}；**种类变化即隐藏**（E20）。
5. `onListMotion`：`rowId = rowReportKeys_[hit]`；`suppressHoverId_` 存报告键；门禁按 R5 两条规则；父行 → `buildAutoTaskReportSections(childRowsByParent_[key])` + `composeTaskReport`。
6. 右键：打开时记 `ctxTaskId_` + `ctxReportKey_`；`kCtxViewReport` 直接用 `ctxReportKey_` + 显示 id。
7. `showReportPopup(reportKey, displayId, const std::string& content, pos)`；尺寸/定位不变。
8. `refreshNow` 渲染：运行中 `snap.children`；已完成父行后紧跟同父 `historyChildren`（一次 `std::map` 分组）。

**Steps**
1. 先写 T8 用例（红：子行不保留、无浮层）。
2. 实现 → 构建 EXIT 0 → `ctest -R "UI_TASKLEDGER|UI_POPUPGUARD|UI_TASKREPORTHOVER"`。
3. Commit：`feat(autotask-report): 任务列表保留子行并支持子任务/父任务汇总悬停`

**验收**：AC-16/17/18/19/21（实现）；AC-22 由既有套件守。

---

## T8 UI 自动化

**Files**
- Add: `tests/ui/TestAutoTaskReport.cpp`（tag `[autotaskreport]`）
- Modify: `tests/ui/UIIds.h`（仅缺常量时）
- Modify: `CMakeLists.txt`：`add_test(NAME UI_AUTOTASKREPORT COMMAND UITests "[autotaskreport]")` + 既有 UI 属性（`TIMEOUT 300`）

**沙箱（必须）**
- **不用 `AppFixture`**（它固定 `Paths::sandboxConfig()`，会写共享 `test/ui-sandbox/ui-test.db`）。照 `TestLanguageMenu.cpp:226-227`：`uitest::AppProcess app; app.start(Paths::exePath(), cfgPath);`
- 用例自建两套沙箱目录（各自 `config.json` + `ui-test.db` 从共享沙箱种子库复制，每次覆盖）：
  - `test/ui-sandbox-autotask/`：`auto_task={steps:["export","dedup"], notify_on_complete:false, state_file:"<绝对>/autotask_state.json"}`。**不用 sync**：`ConfigReader` 会把空的 `sync.source_db` 归一成数据库路径，"未配置 sync"在文件配置下不可达（该分支由 `AutoTaskRunFixture.SyncWithoutConfiguration...` 直接构造 `AppConfig` 覆盖）。
  - `test/ui-sandbox-autotask-fail/`：`steps:["sync","export"]`，`sync.source_db` 指向**不存在的目录**（`no-such-dir/source.db`；若只指向不存在文件，sqlite 会新建空库导致 sync 成功），首步 FAILED 用于 AC-20/AC-25。
- 注入 JSON 的路径必须转义（反斜杠→`/`），否则 `\t`/`\v` 会让 boost.json 报 "Failed to parse configuration file"。
- 报告写 `<exeDir>/log`；用例结束按父 id 前缀删除本次 `report_*.txt`。

**用例（已实现 = ✅；待补 = ⏳）**
1. ✅ 触发自动任务 → 父行 COMPLETED。
2. ✅ 父行 + 两行子行（列 0 含 `└`；列 5 非空）→ AC-15。
3. ✅ 悬停子行 `auto-1-export` → 标题/正文含 `parentTaskId` → AC-16。
4. ✅ 悬停父行 → 父块标签 + `1/2 [COMPLETED]` + `2/2 [COMPLETED]`，两节都有正文，无 `(no report)` → AC-17。
5. ✅ 移回子行 → 点空白关闭 → 600ms 不重开；「清理全部完成记录」后悬停不崩 → AC-19（点击外部用 `WM_LBUTTONDOWN` 发到 panel；清理用 `WM_COMMAND` 7500）。
6. ✅ 再执行一次 → 悬停**较早**子行 → 较早 `parentTaskId` → AC-18（hover 路径；原生菜单路径由 `UI_TASKLEDGER` 的菜单驱动覆盖）。⏳ 选中子行后等 1 周期不跳行 → AC-21。
7. ✅（并入第 5 条）「清理全部完成记录」后悬停 → 不崩、不弹。
8. ✅ 第二套沙箱（首步失败）→ 父行 `FAILED`，浮层含 `subtask 2/2 [PENDING]: auto-2-export` + `(no report)` → AC-20/AC-25。
9. ⏳ **取消浮层（AC-24）**：第一套沙箱再跑一次，在第 2 步 `RUNNING` 时按「终止当前」→ 父行 `CANCELLED`；悬停父行 → 父块含 `status: CANCELLED`，正文无 `[RUNNING]` 子节；等 ≥2 个刷新周期后重开仍为 CANCELLED。
10. ✅ 清理本次报告文件。

**Steps**
1. 先写用例（红）。
2. 构建 → `ctest -R UI_AUTOTASKREPORT -V`。
3. 修至 PASS → `ctest -R "UI_TASKREPORTHOVER|UI_TASKLEDGER|UI_POPUPGUARD|UI_AUTOTASKREPORT"`。
4. Commit：`test(autotask-report): 子任务报告与父任务汇总悬停 UI 验收`

---

## T9 文档登记 + 全量门禁

**Files**
- Modify: `docs/INDEX.md`（specs/plans/reviews 三段各加/改一行；去掉 §8 的硬计数或更正）
- Modify: `docs/plans/project-plans-tracker.md`

**Steps**
1. 登记 v1.4 + 第 3 轮评审；更新第 1/2 轮评审行状态。
2. `cmake --preset debug` → `cmake --build --preset debug --parallel 6`（EXIT 0）。
3. `ctest --test-dir build-msvcrt-win32-debug -E "UI_" -V`（记录 passed/failed/skipped/耗时）。
4. UI：`scripts/build-and-test.bat` 或 `ctest -R "^UI_" -V`；本机 `UITests.exe` 若仍 `0xC0000005`，按 AGENTS.md §6.3 标记**未验证**并附证据。
5. `git status` 核对：无运行产物/报告文件；不连带提交无关修复。
6. Commit：`docs: 登记自动任务子任务报告 v1.4 与第 3 轮评审`

---

## 验收映射

| AC | Task |
|----|------|
| AC-1 / AC-2 / AC-3 | T1 |
| AC-4 ~ AC-7 | T2 |
| AC-8 / AC-10 / AC-11 | T3 |
| AC-9 | T3 + T4 + T6 |
| AC-12 / AC-13 / AC-14 | T5 |
| AC-16 / AC-17 / AC-18 / AC-19 / AC-21 | T7（实现）+ T8（验证） |
| AC-15 / AC-20 / AC-24 | T8 |
| AC-25 | T4 + T8 |
| AC-22 | T2 + 既有 `UI_TASKREPORTHOVER` |
| AC-23 | T9 |

## 回归风险

| 风险 | 检查点 |
|------|--------|
| `pendingIds_` 语义被误改 | `PendingVisibilityTest` + `UI_TASKLEDGER` |
| 普通任务浮层被加标签 | AC-22 + `UI_TASKREPORTHOVER`（浮层高度/正文） |
| 取消修正影响其他任务 | T4 单独回归：`TaskQueueFinishedTest` 两断言 + 非 UI 全量 |
| 取消后子行仍 RUNNING | AC-9（`updateChildTasks`） |
| 4 处淘汰漏改 | AC-10（102 任务） |
| 并行数组越界 | 占位分支 push + 长度校验 + AC-19 |
| 子行行数增加致选择/滚动错位 | AC-21 + `UI_TASKLEDGER` |
| 测试污染共享沙箱 | 两套自建沙箱 + 绝对 `state_file` + `git status` |

## 未验证项（交付时如实声明）

- 网络步骤（`update_all` / `test_all` / `resolve_region`）无自动化端到端：仅代码走查 + 统计透传单测（K12）。
- 本机 `UITests.exe` 既有 `0xC0000005` 若复现，UI 门禁标记"未验证"。
- 用户现场（`F:\validproxy`）那次运行的实际报告仍未复核（VM 通道不可用）。
