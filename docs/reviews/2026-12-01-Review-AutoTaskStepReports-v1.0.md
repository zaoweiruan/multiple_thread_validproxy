# Review 2026-12-01 自动任务子任务独立报告方案 v1.0 独立评审

- **文档编号**: `2026-12-01-Review-AutoTaskStepReports`
- **文档类型**: review
- **版本**: v1.0
- **日期**: 2026-12-01
- **评审对象**:
  - `docs/specs/2026-12-01-Spec-AutoTaskStepReports-v1.0.md`（草案，评审后原地修订为 v1.1）
  - `docs/plans/2026-12-01-Plan-AutoTaskStepReports-v1.0.md`（草案）

> 注：v1.0 草案未入库（未提交、未登记），评审后原地修订为 v1.1，其后又经第 2 轮评审修订为 v1.2。本记录保留评审时的对象描述以便追溯。
- **评审方式**: 两路并行、互不通气，均对照 `main`@`0694d52` 真实代码核验
  - 可行性视角（13 条：接口/生命周期/锁/测试可落地性）
  - 对抗视角（18 条：前提、语义、回归、验收充分性）
- **结论**: **FAIL（需修订）** → 已按处置表全部修订，产出 `Spec v1.1` / `Plan v1.1`

---

## 1. 结论摘要

架构骨架被两路评审同时认可：用 `TaskHandle::reportKey` 承载 run-unique 报告键、报告服务做组合、队列按父保留子行。**但 v1.0 有三类硬伤会导致"实现了却仍不满足需求"**：

| # | 硬伤 | 后果 |
|---|------|------|
| B1 | 组合靠"报告键前缀枚举" | `runSteps` 首个 FAILED 即 `break`（`AutoTaskManager.cpp:239-248`），未执行步骤无报告 → 父浮层只剩 1 节，**复现用户抱怨**；`subtask i/n` 与 `auto-k` 序号冲突 |
| B2 | 父任务 id 每次 observer 现取 | 用户按「终止当前」→ `forceRelease()` 清空 `current_`（`TaskQueue.cpp:222-233`）→ 取消后所有步骤丢失父 id，报告与归属全断 |
| B3 | 面板只把 `popupTaskId_` 换成报告键，其余比较仍按 taskId | 子行浮层每秒被 `refreshNow` 关掉；点击外部关闭后立即重开；空态占位行导致并行数组越界；右键「查看报告」在两次运行后取到新一次的报告 |

另有一类"数字不诚实"问题（`sync` 未配置、`export` 空库/空链接）与一处并发风险（`publish` 持锁写盘阻塞 UI 刷新），均已修订。

## 2. 阻断项（BLOCKER）与处置

| ID | 发现 | 证据 | 处置（v1.1） |
|----|------|------|--------------|
| R-B1 | 未执行步骤无报告 → 父浮层只列 1 节 | `src/AutoTaskManager.cpp:239-248`；Spec v1.0 R1/E1 | **改设计**：删除前缀枚举；`compose(parentKey, sections)` 的节清单由面板从**子行**构造，无报告节输出 `(no report)`；新增 D7/E1/AC-5/AC-17 |
| R-B2 | "只汇总第一个子任务"的最可能成因（首步失败）被 v1.0 §2.3 用"不可能"排除，且无现场证据 | Spec v1.0 §2.3、K6 | §2.3 改为"代码上不可能是取第一条；但首步失败路径观感相同"，并把 D7 纳入范围；保留证据边界声明 |
| R-B3 | 子行浮层被 1s 刷新关闭：恢复循环按 `pendingIds_` 匹配 | `TaskMonitorPanel.cpp:334-343` | §7 规定恢复/保留/抑制/菜单身份**全部**按 `rowReportKeys_`；AC-16 增加"静置 ≥3 个刷新周期" |

## 3. 重要问题（HIGH）与处置

| ID | 发现 | 证据 | 处置 |
|----|------|------|------|
| R-H1 | `forceRelease()` 清空 `current_`，父 id 现取必失败（取消是主流程） | `AppController.cpp:939-957`；`TaskQueue.cpp:222-233` | 提交 lambda 内一次性捕获 `taskQueue_.currentTask()` 并传入 `doAutoTaskImpl`（Spec §5.4） |
| R-H2 | `forceRelease()` 归档父行但丢弃 `children_`，不写 `historyChildren` | `TaskQueue.cpp:217-235` | `archiveChildrenLocked()` 在 `forceRelease` 与 worker 收尾两处调用（AC-9） |
| R-H3 | 点击外部关闭后子行浮层立即重开（`rowId` 仍取自 `pendingIds_`） | `TaskMonitorPanel.cpp:585,592,636` | `rowId`/`suppressHoverId_` 统一用报告键；AC-19 加子行点击关闭用例 |
| R-H4 | 两次运行后右键「查看报告」按 taskId 反查取到新一次 | `TaskMonitorPanel.cpp:398,489-503`；`AppController.cpp:4465` | 新增 `ctxReportKey_`（菜单打开时捕获）；AC-18 |
| R-H5 | 空态占位行不经过 `insertRow`，新并行数组越界 | `TaskMonitorPanel.cpp:302-309` | 占位分支同步 push + 全处长度校验；AC-19（`clearHistory` 后悬停） |
| R-H6 | `sync` 未配置早退不调用 `syncDatabases`，统计恒 0；`export` 空链接被计 failed | `AutoTaskManager.cpp:337-340,363-366` | R3 统一口径：`failed` 仅"尝试后失败"，其余进 `skipped`；E17/E18；AC-13/AC-14 |
| R-H7 | `subtask i/n` 的 i（已存在报告数）与 displayId 的 `auto-k` 序号冲突 | Spec v1.0 R6.3/§9.2 | 标签改 `subtask <k>/<n>`（k = 步骤序号） |
| R-H8 | 父统计（步数）紧邻子统计（条目数）无单位标注 | Spec v1.0 §9.2 | 父块加 `---- auto task summary (step counts) ----` |
| R-H9 | `publish` 全程持锁写盘，worker 在步骤间写盘会阻塞 UI 刷新 | `TaskReportService.cpp:123-139` | 锁外格式化+写盘，锁内只写索引（K1） |

## 4. 中低优先问题与处置

| ID | 发现 | 处置 |
|----|------|------|
| R-M1 | 历史淘汰有 4 处旁路（`stop`/`cancel`/`cancelAllPending`/`archiveFinishedLocked`），方案只覆盖 1 处 + `stop` | 收敛为唯一 `evictOverflowLocked()`（F15、§5.5） |
| R-M2 | `findComposed` 内部若调 `find()`/`collectByPrefix`（公有、各自加锁）会自死锁 | 规定私有 `findLocked`/`composeLocked`，公有方法各加锁一次（与 `TaskQueue.h:143-145` 同约定） |
| R-M3 | UI 用例若用 `AppFixture` 会启到共享沙箱（无 `auto_task` 配置 + 污染 `ui-test.db`） | 计划 T7 改为 `AppProcess::start(exePath, 自建配置)`（照 `TestLanguageMenu.cpp:226-227`） |
| R-M4 | AC-9 的"超限淘汰"被交给"代码审查确认"（`historyLimit_` 无 setter） | 改为提交 `historyLimit_+2` 个空任务真实淘汰（AC-10） |
| R-M5 | 单步沙箱无法覆盖多节顺序/分隔符/编号 | T7 改两步 `["export","sync"]`，AC-17 断言两节 |
| R-M6 | 父浮层标题未定义，AC-15 用长 id 与"不显示长键"矛盾 | R6：标题 = 该行显示 id（父行本就是 taskId） |
| R-M7 | 报告索引/日志无淘汰未登记 | K6：给出上界（≤100 父 × (1+6) 条，会话内 ≲1MB），明确接受 |
| R-L1 | `historyChildren_` 对无子任务也建空条目 | 空则 `erase` 该键 |
| R-L2 | `historyChildren` 顺序与 `snapshot.history`（新→旧）不同向 | §5.3 显式声明；唯一契约 = 同父内步骤序 |
| R-L3 | `stepXxx(TaskStats*)` 无法传 `updateMethods` | `stepUpdateAll(TaskStats*, std::string*)` |
| R-L4 | observer 去重集合若在 `manager` 之后声明，析构顺序不安全 | 集合声明在 `manager` **之前** |
| R-L5 | `createdAt` 回退逻辑在 `AppController` 与 `setChildTasks` 两处重复 | 唯一责任人 = `setChildTasks`；`makeAutoStepHandle` 未启动时留空 |
| R-L6 | `TaskReportInfo::displayId` 冗余（`taskId` 已是短 id） | 删除 `displayId`，标签由面板传入 |
| R-L7 | "run-unique" 被绝对化（`generateId` = QPC tick + 进程内计数器） | R2 限定为"进程内唯一"，跨重启碰撞风险记录于 K8 |

## 5. 被确认正确、无需返工的部分

- Spec v1.0 §2.1 F1–F10 的代码引用全部核对无误（sink 唯一发布入口、子行不进队列、父统计为步骤计数、`recentChildren` 未渲染、门禁只认 `RowFinished`、六个步骤的 stats 出参签名、时间字段只吃 steady tick）。
- observer 与 `TaskQueue` 不存在自死锁：`currentTask()` / `setChildTasks()` 各自独立作用域，worker 从不持锁回调。
- 首次 `notifyStepObserver()` 之前 `current_` 已就绪（`TaskQueue.cpp:383-394` → `:417`），故"正常路径"父 id 可取；只有 `forceRelease` 破坏（已由 R-H1 修复）。
- `executeStep` 去 `const` 足够（唯一调用点 `AutoTaskManager.cpp:226`）；steady 赋值点选在 `writeState()` 之前是正确的。
- 给 `AutoTaskStepInfo` 加成员安全：无聚合初始化、`TaskStats` 零默认、状态文件逐键读写。
- `TaskHandle::reportKey` 空默认对既有调用方零影响（文件名/索引键各只有一处构造）。
- `history_` 上限 100 → `snapshot()` 的拷贝成本有界。
- 组合浮层过长风险真实但已被既有 `measureReportText` + 80% 高度裁剪 + 滚动覆盖。
- T7 的 UI 机制（跨进程 `LVM_GETITEMTEXTW` 读列、`listRowCenterScreen` + `SetCursorPos` 悬停、按标题找浮层、`MenuAutoTaskRunItem` 无模态）全部可用。

## 6. 评分

| 维度 | v1.0 |
|------|------|
| 技术正确性 | 6.0 / 10（骨架对，关键路径错） |
| 可实施性 | 6.5 / 10 |
| 文档完整性 | 7.5 / 10 |
| 验收充分性 | 5.5 / 10（单步用例、单报告节、静置刷新未覆盖） |
| **综合** | **6.4 / 10** |

## 7. 修订后状态

Spec v1.1 / Plan v1.1 已覆盖上表全部 BLOCKER/HIGH/MEDIUM 与 L 级条目（L1 的落点见 §5.5"空不得 erase"），新增/加严验收：

- AC-5：4 节仅 1 份报告 → 4 个标签 + 3 个 `(no report)`（直接锁住 B1）；
- AC-9：取消路径仍保留子行；
- AC-10：`historyLimit_+2` 真实淘汰（由 v1.0 的 AC-9 改号并加严）；
- AC-13 / AC-14：`export` 空库与 `sync` 未配置的统计口径；
- AC-16：静置悬停跨 ≥3 个刷新周期；
- AC-17：两步组合的顺序与分隔符；
- AC-18：两次运行的右键报告归属；
- AC-19：子行点击关闭不重开 / PENDING、RUNNING 子行无浮层 / `clearHistory` 后悬停安全。

> 第 2 轮评审（`…-Review-AutoTaskStepReports-v1.1.md`）指出本轮 AC-17 可在所有节都 `(no report)` 时通过、取消终态被覆盖等问题，已在 v1.2（AC-1…AC-23）修正。

**剩余未验证**：用户现场那次运行（`F:\validproxy`）的实际报告与状态文件仍无法取得（VM 通道不可用），故"首步失败"是否即用户当时路径仍属推断；本设计不再依赖该判断成立（无论哪条路径，未执行步骤都会以 `(no report)` 列出）。
