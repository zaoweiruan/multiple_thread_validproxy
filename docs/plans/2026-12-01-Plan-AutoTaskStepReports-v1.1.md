# Plan — 自动任务子任务独立报告 + 父任务汇总悬停 v1.1

- **日期**: 2026-12-01
- **类型**: Plan（实现计划）
- **版本**: v1.1（按两轮独立评审修订）
- **模块**: `AutoTaskManager` / `task::TaskQueue` / `task::TaskReportService` / `TaskMonitorPanel`
- **来源 Spec**: `docs/specs/2026-12-01-Spec-AutoTaskStepReports-v1.1.md`
- **评审记录**: `docs/reviews/2026-12-01-Review-AutoTaskStepReports-v1.0.md`
- **基线**: `main`@`0694d52`（工作区含既有未提交修复；本计划的提交**只包含本计划相关文件**）

> 约束：C++17、**禁止 `auto` 类型推导**、中文修改用 `edit`/`write`、行为变更先行 Spec（已完成）、先写失败测试。
> 构建/测试：`cmake --preset debug` → `cmake --build --preset debug --parallel 6` → `ctest --test-dir build-msvcrt-win32-debug -V`。

## 与 v1.0 计划的差异（必读）

| 差异 | 原因 |
|------|------|
| 删除 `collectByPrefix` / `findComposed(前缀)` / `TaskReportInfo::displayId` | 前缀枚举看不见"未执行步骤"，且编号与 `auto-k` 冲突（评审 G/方案否决） |
| 新增 `compose(parentKey, sections, out)`，节清单由面板从**子行**构造 | 未执行步骤显示 `(no report)`；两次运行互不串台；无全表扫描 |
| 父 id 在**提交 lambda 内一次捕获**并传入 `doAutoTaskImpl` | `forceRelease()` 会清空 `current_`，取消是主流程 |
| `TaskQueue` 新增 `archiveChildrenLocked()` + `evictOverflowLocked()` | 取消路径也要归档；淘汰点从 4 处收敛为 1 处 |
| `publish` 锁外写盘、锁内写索引 | 避免 worker 写盘阻塞 UI 刷新 |
| 面板所有浮层比较按 `rowReportKeys_`，新增 `ctxReportKey_`，占位行同步 push | 子行浮层每秒被关 / 点击外重开 / 越界 / 右键取错运行 |
| 统计口径：`failed` 只表示"尝试后失败"，其余进 `skipped` | `sync` 未配置、`export` 空链接的语义诚实性 |
| UI 用例改两步 `["export","sync"]` + 自建沙箱（`AppProcess::start`） | 覆盖多节顺序；避免写入共享沙箱库 |

## 总览

| Task | 内容 | 主要产物 | 依赖 |
|------|------|----------|------|
| T1 | 纯函数层：报告键 + 子行构造 + 步骤映射 | `TaskReportKey`、`AutoStepRow` + 新测试 target | — |
| T2 | 报告服务：键感知发布（锁外写盘）+ `reportKey:` 行 + `compose` | `TaskReportService` + 单测 | T1 |
| T3 | `TaskHandle::reportKey` + 队列按父保留/淘汰子行 | `TaskQueue` + 单测 | T2 |
| T4 | 步骤统计 / steady 时间戳 / `updateMethods` / skip 口径 | `AutoTaskManager` + 单测 | — |
| T5 | 控制器：父 id 捕获、子行构造、终态去重发布、组合查询 | `AppController` | T1–T4 |
| T6 | 面板：报告键契约、子行渲染、悬停门禁、菜单 | `TaskMonitorPanel` | T3/T5 |
| T7 | UI 自动化验收 + CMake + 自建沙箱 | `TestAutoTaskReport`、`UI_AUTOTASKREPORT` | T6 |
| T8 | 文档登记 + 全量门禁 | `docs/INDEX.md`、tracker | T7 |

**原子性**：T2 的键语义、T3 的 `reportKey` 字段、T5 的发布调用必须在同一构建内自洽；T2/T3 各自保持"默认空键 = 现行为"，可分别构建绿。

---

## T1 纯函数层：`stepReportKey` / `makeAutoStepHandle` / 步骤映射

**Files**
- Add: `include/task/TaskReportKey.h`、`src/task/TaskReportKey.cpp`
- Add: `include/task/AutoStepRow.h`、`src/task/AutoStepRow.cpp`
- Add: `tests/test_task_auto_step_reports.cpp`
- Modify: `CMakeLists.txt`：① `CORE_SOURCES`（`src/task/TaskReportService.cpp` 附近，~598 行）加入两个新 `.cpp`；② 新 target + `add_test(NAME TaskAutoStepReportsTest ...)`，沿用 `VALIDPROXY_TEST_DIR` 三连输出设置（参照 `test_task_report_service`，~1048-1058）

**契约（Spec §6）**
- `stepReportKey(parentTaskId, stepIndex)`：`<parent>-step-<%03zu>`；`stepIndex` 1 基，传 0 按 1 处理。
- `makeAutoStepHandle(stepIndex, stepName, displayName, type, status, steadyStartedAt, steadyCompletedAt, parentTaskId)`：
  - `taskId = "auto-" + (stepIndex+1) + "-" + stepName`（保持列 0 现有格式）；
  - `reportKey = stepReportKey(parentTaskId, stepIndex+1)`；
  - `parentTaskId`、`type`、`status`、`targetId = displayName`；
  - `startedAt / completedAt` = steady 入参；`createdAt` **仅在 steadyStartedAt 非空时填写**（未启动留空，由 `TaskQueue::setChildTasks` 回填父开始时间）。
- 三个映射函数从 `AppController.cpp:4309-4342` 的 `static` 函数**迁移**到 `AutoStepRow`（`autoStepTaskType` / `autoStepDisplayName` / `autoStepTaskStatus`），`AppController` 改为引用，避免两处实现。

**TDD Steps**
1. 先写失败用例：
   - `stepReportKey("task-1-0", 1) == "task-1-0-step-001"`、`(…,12) == "task-1-0-step-012"`、`(…,0) == "task-1-0-step-001"`；不同父 id 不同键；
   - `makeAutoStepHandle`：显示 id / `reportKey` / `parentTaskId` / steady 透传 / `createdAt` 空值 / 三张映射（含 `UPDATE_ALL→"更新全部订阅"` 之类的既有文案）；
   - 未启动（steady 皆空）时 `createdAt/startedAt/completedAt` 全空。
2. `cmake --build --preset debug --parallel 6` → 预期编译失败（未定义）。
3. 实现（无 `auto`；零填充用 `std::snprintf` 或 `std::ostringstream`）。
4. `ctest --test-dir build-msvcrt-win32-debug -R TaskAutoStepReportsTest -V` → PASS。
5. Commit：`feat(autotask-report): 子任务报告键、监控行构造与步骤映射纯函数`

**验收**：AC-1、AC-2。

---

## T2 报告服务：键感知发布 + `reportKey:` 行 + `compose`

**Files**
- Modify: `include/task/TaskReportService.h`、`src/task/TaskReportService.cpp`
- Modify: `tests/test_task_report_service.cpp`（追加用例，不改既有断言）

**契约（Spec §6、§8）**
1. `publish(handle, stats, updateMethods)`：
   - `key = handle.reportKey.empty() ? handle.taskId : handle.reportKey`；
   - **锁外**：`formatReport(...)` → 写 `logDir/report_<key>.txt`；
   - **锁内**：仅 `index_[key] = TaskReportInfo{handle.taskId, filePath, content}`；
   - 写盘失败：WARN、索引不更新、返回空串（现状不变）。
2. `formatReport`：`reportKey` 非空且 `!= taskId` 时，在 `taskId:` 行后输出 `reportKey: <key>`。
3. `struct ReportSectionRef { std::string reportKey; std::string label; };`
4. `bool compose(const std::string& parentKey, const std::vector<ReportSectionRef>& sections, TaskReportInfo& out) const`：
   - 加锁**一次**，内部只用 `findLocked()` / `composeLocked()`（非递归互斥，禁止公有方法互调）；
   - 父报告存在时：`"---- auto task summary (step counts) ----\n" + 父正文`；
   - 每节：`"\n---- " + label + " ----\n" + (有报告 ? 正文 : "(no report)\n")`；
   - 段间恰好一个空行（先 `rstrip` 到单个 `\n` 再拼）；
   - 父与全部节都无报告 → 返回 `false` 且**不改** `out`；
   - 成功时 `out.taskId = parentKey`（仅用于标题/调试，不用于显示 id）。
5. 删除 v1.0 草案里的 `collectByPrefix` / `findComposed` / `displayId`（不复存在）。

**TDD Steps**
1. 先写失败用例（沿用文件内 `TempDir` 模式）：
   - 子句柄（`taskId="auto-1-export"`、`reportKey="task-9-0-step-001"`）→ `report_task-9-0-step-001.txt` 存在且正文含 `reportKey: task-9-0-step-001`；`find("auto-1-export")==false`；`find(key)` 命中且 `info.taskId=="auto-1-export"`；
   - 无 `reportKey` 的句柄 → 文件名/正文与 v3 一致、无 `reportKey:` 行；
   - `compose(parentKey, 2 节)`：父块标签在最前、两节顺序与传入一致、节间空行数 == 1；
   - `compose(parentKey, 4 节，仅第 1 节有报告)` → 4 个 label 全在，3 个 `(no report)`（E1/AC-5）；
   - `compose("不存在", {})` → false 且 `out.content` 未变；`compose(childKey, {})` → 子正文。
2. `ctest -R TaskReportServiceTest` → 预期 FAIL。
3. 实现（注意 `publish` 锁外写盘的顺序：写盘成功后才加锁写索引）。
4. `ctest -R "TaskReportServiceTest|TaskReportFormatTest"` → PASS。
5. Commit：`feat(autotask-report): 报告服务支持报告键、锁外写盘与组合报告`

**验收**：AC-3 ~ AC-7。

---

## T3 `TaskHandle::reportKey` + 队列按父保留/淘汰子行

**Files**
- Modify: `include/task/TaskType.h`（`TaskHandle::reportKey`）
- Modify: `include/task/TaskQueue.h`（`TaskQueueSnapshot::historyChildren`、`historyChildren_`、两个私有 helper）
- Modify: `src/task/TaskQueue.cpp`（归档 2 处、淘汰 4 处、`snapshot()`）
- Modify: `tests/test_pending_visibility.cpp`

**契约（Spec §5.3、§5.5、R4）**
- `archiveChildrenLocked(parent)`：`children_` 非空 → `historyChildren_[parent.taskId] = children_`（同 id 覆盖写，幂等）；`children_` 空 → **直接返回，不得 erase**（`forceRelease()` 之后 worker 收尾会以空 `children_` 再调一次，erase 会抹掉取消路径刚归档的子行）。
  - 调用点：`forceRelease()`（`TaskQueue.cpp:217-235`，`children_.clear()` 之前）**和** `workerLoop` 收尾归档前（`:437-447`）。
- `evictOverflowLocked()`：唯一淘汰实现，弹出 `history_.front()` 的 id 并 `historyChildren_.erase(id)`；替换 `stop()`（`:60`）、`cancel()`（`:174`）、`cancelAllPending()`（`:200`）、`archiveFinishedLocked()`（`:352`）四处内联淘汰。
- `clearHistory()` 清两容器；`removeFromHistory(id)` 同时删子行条目。
- `snapshot()`：`history` 仍新→旧；`historyChildren` 按 `history_` 内部顺序（旧→新）展开，且**只输出父行仍在 `history_` 里的条目**。
- `recentChildren_` 行为不变。

**TDD Steps**
1. 先写失败用例（沿用阻塞任务手法）：
   - 提交 AUTO_TASK 型任务 → `setChildTasks` 两行 → 结束：`snapshot.history` 含父、`historyChildren.size()==2` 且 `parentTaskId` 正确；`recentChildren.size()==2` 不变；
   - **取消路径**：任务体阻塞时 `forceRelease()`，再放行收尾 → 父行 CANCELLED、`historyChildren` 仍为 2（AC-9）；
   - `removeFromHistory(父)` → 子行消失；`clearHistory()` → 空；
   - **超限淘汰**：连提 `historyLimit_+2` 个空任务（101+2 个 no-op lambda，参照 `test_task_queue.cpp` 的提交方式）→ 最早父的 `historyChildren` 条目消失；同一父的子行顺序 == 步骤顺序（AC-10）。
2. `ctest -R PendingVisibilityTest` → 预期 FAIL。
3. 实现（`#include <map>`；锁内只做容器操作）。
4. `ctest -R "PendingVisibilityTest|TaskQueueReportTest"` → PASS。
5. Commit：`feat(autotask-report): 任务队列按父保留并淘汰已完成任务的子行`

**验收**：AC-8 ~ AC-11。

---

## T4 步骤统计 / steady 时间戳 / `updateMethods` / skip 口径

**Files**
- Modify: `include/AutoTaskManager.h`（`AutoTaskStepInfo` 新增 `steady_started_at`、`steady_completed_at`、`task::TaskStats stats`、`std::string updateMethods`；`executeStep` 去 `const`；`stepUpdateAll(task::TaskStats*, std::string*)`，其余 `stepXxx(task::TaskStats*)`）
- Modify: `src/AutoTaskManager.cpp`（`runSteps` 赋值点；`executeStep` 分派；六个步骤透传；`stepExport` 计数；`stepSync` 未配置口径）
- Modify: `tests/test_autotask.cpp`

**契约（Spec §5.2、R3）**
- `steady_started_at` 与 `step.status = RUNNING` 同点赋值；`steady_completed_at` 与 `step.completed_at = getCurrentTimestamp()` 同点赋值（含取消路径）；网络中断早退路径（`:181-189`）不赋 steady（E2）。
- 六个步骤把 `&step.stats` 交给底层出参；`update_all` 额外取 `updateMethods`。
- `sync` 未配置（`source_db`/`target_db` 为空，`:337-340` 早退）→ `total=1, success=0, failed=0, skipped=1`，不调用 `syncDatabases`。
- `export`：`total = profiles.size()`；`success = 实际写出条数`；`skipped = total - success`；`failed = 0`；空库 `total = 0`。
- `saveStateFile` / `loadStateFile` 不读写新增字段。

**TDD Steps**
1. 先写失败用例：
   - `createStepList` 各步骤 `stats` 全零、`steady_*` 空、`updateMethods` 空（AC-12）；
   - 临时库（`copy_file(TEST_DB_EMPTY_PATH, …)` + `sqlite3_open`，`cfg.auto_task.state_file` 指向 `TempDir`）+ `setStepObserver` 捕获终态 → `run({"export"}, &stats)`：observer 终态步骤 `steady_completed_at >= steady_started_at` 且可解析，`stats.total==0`（AC-13）；
   - `run({"sync"})`（未配置）→ 终态步骤 `total==1 && skipped==1 && success==0`（AC-14）。
2. `ctest -R AutoTaskTest` → 预期 FAIL。
3. 实现（逐文件；`static_cast` 明确，无 `auto`）。
4. `ctest -R AutoTaskTest` → PASS。
5. Commit：`feat(autotask-report): 步骤统计、steady 时间戳与跳过口径`

**验收**：AC-12 ~ AC-14。

---

## T5 控制器：父 id 捕获 + 子行构造 + 终态发布 + 组合查询

**Files**
- Modify: `src/ui/AppController.h`（`doAutoTaskImpl(..., const task::TaskHandle& parent)`；`composeTaskReport(...)`；`doRunAutoTask` / `doResumeAutoTask` 形参）
- Modify: `src/ui/AppController.cpp`（lambda 内捕获父句柄；observer 重写；组合委托）

**契约（Spec §5.4、R1、R6、§6）**
- 两个提交 lambda（`AppController.cpp:4399-4415`、`:4417-4431`）内，进入 `doRunAutoTask`/`doResumeAutoTask` 之前：
  ```cpp
  const task::TaskHandle parent = taskQueue_.currentTask();
  ```
  并向下传递（`current_` 在 `TaskQueue.cpp:383-394` 已设置，`forceRelease` 之后仍用该快照）。
- observer（`AppController.cpp:4458-4479` 重写）：
  1. 用 `makeAutoStepHandle(i, step.name, autoStepDisplayName(...), ...)` 构造全部子行 → `taskQueue_.setChildTasks(std::move(children))`（既有逻辑保留）；
  2. 对"终态 && `steady_completed_at` 非空 && 该 `reportKey` 未发布过"的步骤 → 以同一构造再取一份句柄 → `taskReportService_.publish(handle, step.stats, step.updateMethods)`；
  3. 去重集合 `std::set<std::string> publishedKeys` **声明在 `AutoTaskManager manager` 之前**：C++ 逆序析构 ⇒ `manager` 先销毁、集合后销毁，保证 observer 闭包引用的集合在 `manager` 存活期间及析构期间始终有效；
  4. `resetUpdateProgress()` 逻辑不变。
- `parent.taskId` 为空 → 不发布、只更新子行，并 WARN **一次**（用 `bool warned` 局部标志）。
- `composeTaskReport(parentKey, sections, out)` → `taskReportService_.compose(...)`；`findTaskReport` 保留（子行精确查询）。

**Steps**
1. 先用 T1/T2/T4 的单测覆盖逻辑（本类无纯单测缝）。
2. 实现，随后 `cmake --build --preset debug --parallel 6` 必须 EXIT 0。
3. Commit：`feat(autotask-report): 控制器捕获父任务标识并发布子任务报告`

**验收**：AC-1/2/3/4 的集成前提；T7 端到端。

---

## T6 面板：报告键契约 / 子行渲染 / 悬停 / 菜单

**Files**
- Modify: `src/ui/TaskMonitorPanel.h`（`rowReportKeys_`、`ctxReportKey_`、`popupDisplayId_`、`showReportPopup(reportKey, displayId, pos)`）
- Modify: `src/ui/TaskMonitorPanel.cpp`

**契约（Spec §7、R4/R5/R6）**
1. `rowReportKeys_` 与 `pendingIds_` 等长：
   - `insertRow` 内 push `h.reportKey.empty() ? h.taskId : h.reportKey`；
   - **空态占位分支**（`:302-309`）同样 push 空串；
   - 所有按下标访问处同时校验 `rowReportKeys_.size() == pendingIds_.size()`（`:347-350`、`:367-369` 等）。
2. 选中恢复（`:312-322`）改按 `rowReportKeys_` 匹配（空则回退 taskId）。
3. 浮层恢复/保留（`:334-355`）：
   - 恢复循环扫 `rowReportKeys_`；
   - 保留条件：行种类 ∈ {`RowFinished`, `RowChild`, `RowCurrent`} 且 `rowReportKeys_[row] == popupTaskId_`；**不再重新查询报告服务**（内容冻结）。
4. `onListMotion`（`:573-613`）：`rowId` 取 `rowReportKeys_[hit]`；`suppressHoverId_` 存报告键；去抖比较用键；判定可否弹：
   - 子行 → `findTaskReport(key, info)`（精确）；
   - 父行/普通行 → 组装节清单后 `composeTaskReport`。
5. 节清单构造（新私有 helper `buildReportSections(const task::TaskHandle& row, const task::TaskQueueSnapshot& snap)`）：
   - 行是父 AUTO_TASK（运行中：`snap.current`；已完成：`snap.history` 项）→ 取 `snap.children` 或 `snap.historyChildren` 中 `parentTaskId == row.taskId` 的行，按 `reportKey` 字典序（= 步骤序）生成 `ReportSectionRef{key, "subtask <k>/<n>: <taskId>"}`，`k` 取行号（`auto-<k>-` 里的 k，即 `steps` 顺序 1 基）、`n` 为节数；
   - 非 AUTO_TASK 行 → 空清单（`compose` 退化为父块）。
6. 右键菜单（`:395-441`）：打开时 `ctxTaskId_ = pendingIds_[hit]`、`ctxReportKey_ = rowReportKeys_[hit]`；`RowFinished`/`RowChild` 且该键有报告时追加「查看报告」；`kCtxViewReport` 直接用 `ctxReportKey_` + 该行显示 id → `showReportPopup`，**禁止按 taskId 反查**。
7. `showReportPopup(reportKey, displayId, pos)`：`popupTaskId_ = reportKey`、`popupDisplayId_ = displayId`；标题占位符 = `displayId`；内容 = `findTaskReport`（子行）或 `composeTaskReport`（父行）的 `content`；尺寸/定位不变。
8. 已完成父行渲染：渲染该父行后，立即渲染 `snap.historyChildren` 中 `parentTaskId == h.taskId` 的行（`RowChild`、缩进），分组用一次 `std::map`。

**Steps**
1. 先补 T7 的 UI 用例（红），再实现 T6。
2. `cmake --build --preset debug --parallel 6` → EXIT 0；`ctest -R "UI_TASKLEDGER|UI_POPUPGUARD|UI_TASKREPORTHOVER"` 回归。
3. Commit：`feat(autotask-report): 任务列表保留子行并支持子任务/父任务汇总悬停`

---

## T7 UI 自动化验收（自建沙箱 + 新套件）

**Files**
- Add: `tests/ui/TestAutoTaskReport.cpp`（tag `[autotaskreport]`）
- Modify: `tests/ui/UIIds.h`（仅在缺定位常量时新增；`MenuAutoTaskRunItem` 已存在，优先复用）
- Modify: `CMakeLists.txt`：`add_test(NAME UI_AUTOTASKREPORT COMMAND UITests "[autotaskreport]")`，沿用既有 UI 用例属性（`WORKING_DIRECTORY` / `ENVIRONMENT` / `TIMEOUT 240`）

**沙箱（必须，防污染）**
- **不得使用 `AppFixture`**：它固定 `Paths::sandboxConfig()`（`tests/ui/framework/Fixtures.h:22`）→ 共享 `test/ui-sandbox/ui-test.db` 会被写入，破坏 `UI_TASKLEDGER` 基线。
- 照 `tests/ui/TestLanguageMenu.cpp:226-227`：自建配置文件，`uitest::AppProcess app; app.start(Paths::exePath(), autotaskSandboxConfig());`
- 用例启动时自建 `test/ui-sandbox-autotask/`：从 `test/guiNDB_empty.db` 复制为 `ui-test.db`，写 `config.json`（以共享沙箱配置为基底，替换/追加）：
  - `database.path` → 沙箱库绝对路径；
  - `auto_task = { "steps": ["export","sync"], "notify_on_complete": false, "state_file": "<沙箱>/autotask_state.json" }`（**必须绝对路径**，否则落到 `<exeDir>/worker/`）；
  - `xray` / `proxy` / `network_monitor` / `notification` 沿用共享沙箱的禁用值。
- 报告文件固定写 `<exeDir>/log`（`Logger::getLogDir()`）；用例结束删除本次产生的 `report_*.txt`（按父 id 前缀）。

**用例（AC-15 ~ AC-19）**
1. 触发「执行自动任务」→ 等父行 `COMPLETED`。
2. 父行保留 + 两行子行（`auto-1-export`、`auto-2-sync`，列 0 含 `└`）。
3. 悬停子行 `auto-1-export` → 标题 `任务报告 auto-1-export`，正文含 `taskId: auto-1-export`、`parentTaskId: <父 id>`；**静置 ≥3 个刷新周期（≥3.2s）**后浮层仍在且文本不变（AC-16）。
4. 移到父行 → 标题 `任务报告 <父 id>`；正文含 `---- auto task summary (step counts) ----`、`---- subtask 1/2: auto-1-export ----`、`---- subtask 2/2: auto-2-sync ----`，且节间恰好一个空行（AC-17）。
5. 移回子行 → 点击空白处关闭 → 600ms 内不重开（复用 `[taskreporthover]` 的 `stayedHidden` 手法，AC-19）。
6. 再执行一次自动任务（第二次运行）→ 右键**较早一次**的 `auto-1-export` 行 →「查看报告」，正文 `parentTaskId` == 较早父 id（AC-18）。
7. 清理：`clearHistory` 入口（若有；否则「清理全部完成记录」菜单）后悬停 → 不崩溃、不弹（AC-19 末句）。

**Steps**
1. 先写用例（红：子行不保留 / 悬停不弹 / 多节缺失）。
2. `cmake --build --preset debug --parallel 6`；`ctest -R UI_AUTOTASKREPORT -V`。
3. 修至 PASS；`ctest -R "UI_TASKREPORTHOVER|UI_TASKLEDGER|UI_POPUPGUARD|UI_AUTOTASKREPORT"` 回归。
4. Commit：`test(autotask-report): 子任务报告与父任务汇总悬停 UI 验收`

---

## T8 文档登记 + 全量门禁

**Files**
- Modify: `docs/INDEX.md`（specs / plans / reviews 三段各加一行；`updated` 改 `2026-12-01`）
- Modify: `docs/plans/project-plans-tracker.md`（新增行 + `updated`）

**Steps**
1. 登记 Spec / Plan / Review 三份文档（只加行，不动既有条目）。
2. `cmake --preset debug` → `cmake --build --preset debug --parallel 6`（EXIT 0）。
3. `ctest --test-dir build-msvcrt-win32-debug -E "UI_" -V`（记录 passed/failed/skipped 与耗时）。
4. UI：`scripts/build-and-test.bat` 或 `ctest -R "^UI_" -V`。若本机 `UITests.exe` 仍复现既有 `0xC0000005`，按 AGENTS.md §6.3 **标记未验证**并附 crash 证据，不得声称 UI 全绿。
5. `git status` 核对：无运行产物/报告文件入库；不得连带提交工作区既有未提交修复。
6. Commit：`docs: 登记自动任务子任务报告 Spec/Plan/评审`

---

## 验收映射

| AC | Task |
|----|------|
| AC-1 / AC-2 | T1 |
| AC-3 ~ AC-7 | T2 |
| AC-8 / AC-9 / AC-10 / AC-11 | T3 |
| AC-12 / AC-13 / AC-14 | T4 |
| AC-15 ~ AC-19 | T7 |
| AC-20 | T8 |

## 回归风险清单

| 风险 | 检查点 |
|------|--------|
| `pendingIds_` 语义被误改 | `test_pending_visibility` + `UI_TASKLEDGER`（取消选中/移除依赖 taskId） |
| 报告文件名变化影响既有用例 | 仅"有 `reportKey`"的句柄改文件名；既有任务键为空 → 不变；`UI_TASKREPORTHOVER` |
| 取消路径漏归档子行 | AC-9（`forceRelease` 后仍保留） |
| 4 处淘汰点漏改一处 → 孤儿子行 | AC-10（`historyLimit_+2` 真实淘汰）+ 全部收敛到 `evictOverflowLocked` |
| 并行数组长度不一致 | 占位分支同步 push + 全处长度校验；AC-19（`clearHistory` 后悬停） |
| 子行渲染增加行数导致选择/滚动错位 | `UI_TASKLEDGER` 断言 + 手动目视 |
| 父 id 捕获失败 | 空 id 跳过发布并 WARN 一次；T7 端到端 |
| 组合文本过长 | 浮层尺寸上限 + 滚动（v3 layout） |
| 测试写共享沙箱/生产目录 | T7 自建沙箱 + 绝对 `state_file`；提交前 `git status` |

## 未验证项（交付时须如实声明）

- 真机/VM 上全步骤（update/test）子报告的规模与时延：本机 UI 验收只跑 `export`+`sync`；网络步骤行为依赖 T4 单测 + 代码路径核对。
- 本机 `UITests.exe` 既有 `0xC0000005` 若复现，UI 门禁标记"未验证"并附证据。
- 用户现场（`F:\validproxy`）那次运行的实际报告内容仍未复核（VM 通道不可用）。
