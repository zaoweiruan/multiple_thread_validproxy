# Review 2026-12-01 自动任务子任务独立报告方案 v1.3 第 3 轮独立评审（R7 机制）

- **文档编号**: `2026-12-01-Review-AutoTaskStepReports`
- **文档类型**: review
- **版本**: v1.2（第 3 轮）
- **日期**: 2026-12-01
- **评审对象**: v1.3（`…-Spec-AutoTaskStepReports-v1.3.md` / `…-Plan-…-v1.3.md`，评审后修订为 v1.4）
- **触发**: 业主裁定 **R7（取消终态修正）纳入本次范围**；本轮只审 R7 的机制与范围后果
- **评审方式**: 两路并行、互不通气、对照 `main`@`0694d52` 代码
  - 可行性视角（机制、锁、测试有效性）：6 条
  - 对抗视角（路径覆盖、语义、验收充分性）：7 条
- **结论**: 机制可实施但**不充分**（v1.3 的"强制取消标记"只覆盖一条路径）；已全部处置 → v1.4

---

## 1. 结论摘要

v1.3 的机制（`forceRelease` 记录 `forcedCancelTaskId_`，worker 收尾同锁消费）本身是安全的：可行性评审构造不出"行 ≠ 报告"的交错，"状态赋值移入锁内"也不影响 `onComplete`/sink。但两路同时指出它**解决不了它被纳入时要解决的问题**：

| # | 硬伤 | 后果 |
|---|------|------|
| B1 | **网络中断路径仍然 COMPLETED**：`requestBatchCancellation` 只写 `externalCancel_`（`ProxyBatchTester.cpp:846-869`），`TaskQueue` 的 `localCancel/cancelRequested_` 都没被置位；`AutoTaskManager` 在 `:181-189` 把步骤标 `CANCELLED` 并 `break`，父任务仍被队列判 `COMPLETED` | 浮层依旧"父 COMPLETED + 子 CANCELLED"，正是 R7 被纳入的理由；Wi-Fi 掉线比用户点停止更常见 |
| B2 | **"子行不得 RUNNING"在卡死场景做不到**：`forceRelease` 存在的理由就是"任务体可能卡在 teardown 不返回"（`AppController.cpp:953-957`）；此时 observer 不再触发，`updateChildTasks` 永远不会被调用，归档的子行永久停在 `RUNNING` | 终态父行下挂着 `RUNNING` 子行，比现状更显眼 |
| B3 | **AC-9 的断言是假绿**：`forceRelease()` 第一行就 `busy_=false`，而测试等的是 `waitUntil(!isBusy())`（`tests/test_task_queue.cpp:302`），修复前后都可能立刻通过；读到的是刚归档的 CANCELLED 行 | 关键回归用例无法区分修复与未修复 |
| B4 | **新引入的误标**：对不响应取消的类型（DEDUP / SYNC_DB / EXPORT / REGION），标记会强制把"已跑完全部工作"的任务记成 `CANCELLED`，而状态栏同时报"完成" | 用一个谎换另一个谎，且每次停止都发生 |

---

## 2. 可行性视角（6 条）与处置

| ID | 发现 | 处置（v1.4） |
|----|------|--------------|
| F1 | AC-9 用 `!isBusy()` 作完成闩锁 → 修复前也通过（HIGH） | 改用 `setTaskFinishedSink` 记录 `handle.status`，等 sink 触发后断言；AC-9 与 T4 测试步骤重写 |
| F2 | 终态判定不在锁内：`forceRelease` 清标志（锁外）→ worker 锁外读（`:418`）→ 可能落 COMPLETED（MEDIUM） | `cancelled` 读取移入收尾临界区；`forceRelease` 不再清标志 ⇒ 两个临界区全序 |
| F3 | 标记不是最小机制；且 §5.6 否决"不清除标志"的理由与 E24 自相矛盾（MEDIUM） | 采纳更小机制：保留取消意图 + 锁内判定；删除矛盾理由；标记整体作废 |
| F4 | "未消费的残留由下一次命中清掉"错误（`taskId` 进程内唯一，永不回收）；不得在任务启动时清理（LOW） | 随标记一起删除；§5.6 说明保留标志由 `workerLoop:372-377` 每任务重置 |
| F5 | 任务出队→`current_` 赋值之间的停止窗口仍会丢请求（既有，LOW） | K13 记录；不在 T4 修（需取消代际计数） |
| F6 | `forceRelease` 归档的父行没有 `completedAt`；卡死时永久缺失（LOW） | `forceRelease` 归档时补 `completedAt`；E25 记录"卡死 → 无父报告" |

## 3. 对抗视角（7 条）与处置

| ID | 发现 | 处置 |
|----|------|------|
| A1 | 网络中断路径父行仍 COMPLETED（HIGH，阻塞级） | R7 增"外溢传播"：`doAutoTaskImpl` 在 `run/resume` 返回后若 `cancelRequested_` → `taskQueue_.cancelCurrent()`。**验证缺口**：无法本机稳定注入网络中断，仅代码走查 + VM 现场，记入 K13 |
| A2 | 卡死 teardown 子行永久 RUNNING（HIGH） | `forceRelease` 归档前 `RUNNING→CANCELLED`（`PENDING` 保持）；`updateChildTasks` 终态优先；AC-9 增"无 RUNNING 子行" |
| A3 | 不响应取消的类型被误标 CANCELLED（HIGH） | K9 列能力边界并定义 `CANCELLED` = "请求过停止"；传播只接自动任务；不改这些类型执行 |
| A4 | 取消后浮层无任何 AC（HIGH） | 新增 AC-24（UI：终止后父块 `status: CANCELLED`、无 `[RUNNING]` 子节、跨刷新仍 CANCELLED） |
| A5 | E22 与 E24 互相矛盾：都描述"停止恰在收尾"，却给出相反承诺（MEDIUM） | E22 改为"全序，先到者决定"；E24 改为"以收尾临界区为分界"，删除绝对承诺 |
| A6 | v1.3 否决"不清除标志"的理由是错的；该替代方案更小（MEDIUM） | 采纳替代方案（与 F3 同一处置），并改写 §5.6 的取舍说明 |
| A7 | §5.6 漏写 `archiveChildrenLocked`；标题/链接/T9 仍写 v1.2；差异表重复一行（MEDIUM） | §5.6 补调用；全部改 v1.4；差异表合并 |

## 4. 被确认正确（无需返工）

- 把 `status/completedAt/error` 赋值移入收尾锁区间**安全**：锁前无人读 `entry.handle`（进度回调读的是 `current_`），`onComplete`/sink 在锁后读到最终值。
- 收尾锁区间内清 `current_`，使"worker 先完成、`forceRelease` 后到"必然 no-op，不产生行/报告撕裂。
- `cancel(taskId)` 路径不设标记、仍置标志 → 终态仍是 CANCELLED；`stop()` 只 `cancelCurrent()`，与 `join()` 在锁外，无死锁。
- 生产代码里没有 `.onComplete` 消费者，面板/报告只做 status→text 映射，`MainFrame` 已显示"已取消"；R7 消除的是既有自相矛盾，而不是制造新矛盾。
- `forceRelease` 只有一个生产入口（`cancelTest`），CLI 不使用 `TaskQueue`；代码爆炸半径确实小，被低估的是**语义**半径（所有类型的账本行/报告文本会变）。

## 5. 评分

| 维度 | v1.3 |
|------|------|
| 技术正确性 | 6.0 / 10（机制安全但不充分） |
| 可实施性 | 7.5 / 10 |
| 文档完整性 | 7.5 / 10 |
| 验收充分性 | 5.0 / 10（AC-9 假绿、取消后浮层无断言） |
| **综合** | **6.5 / 10** |

## 6. v1.4 的取舍

- 机制：**保留取消意图 + 收尾锁内判定 + 自动任务取消外溢传播**，不新增成员。
- 语义：停止请求先于收尾 → `CANCELLED`；任务先结束 → `COMPLETED`（不再承诺"任何时机都 CANCELLED"）。
- 对不响应取消的类型：`CANCELLED` 表示"请求过停止、工作未中断"，K9 如实标注。
- 新增 AC-24 把"取消后的浮层"变成可证伪的验收项。

**剩余未验证**：网络中断 → 父行 CANCELLED 的传播无自动化端到端（K13）；独立 `TEST_ALL`/`UPDATE_ALL` 的整批中止仍是既有缺陷；用户现场报告未复核。
