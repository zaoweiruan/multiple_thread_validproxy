# Review 2026-12-01 自动任务子任务独立报告方案 v1.1 第 2 轮独立评审

- **文档编号**: `2026-12-01-Review-AutoTaskStepReports`
- **文档类型**: review
- **版本**: v1.1（第 2 轮）
- **日期**: 2026-12-01
- **评审对象**: v1.1（`docs/specs/2026-12-01-Spec-AutoTaskStepReports-v1.1.md`、`docs/plans/2026-12-01-Plan-AutoTaskStepReports-v1.1.md`；已入库 `b5331e7`，评审后修订为 v1.2）
- **上一轮**: `docs/reviews/2026-12-01-Review-AutoTaskStepReports-v1.0.md`
- **评审方式**: 两路并行，对照 `main`@`0694d52` 真实代码，互不通气
  - 对抗视角：11 条（前提/语义/回归/验收充分性）
  - 一致性视角：24 条（需求→AC→任务追溯、格式规则、登记行）
  - 可行性视角：**未完成**（会话额度耗尽）；其清单由作者按同项自查（见 §5）
- **结论**: **FAIL（需修订）** → 已全部处置，产出 Spec/Plan v1.2

---

## 1. 结论摘要

第 1 轮修好的东西（报告键、子行清单组合、父 id 捕获、面板报告键契约、锁外写盘、淘汰收敛）被两路评审确认为**真实修复**，未被推翻。

但第 2 轮发现 **2 条 BLOCKER**，都属于"实现了但用户看到的仍然不对"：

| # | 硬伤 | 后果 |
|---|------|------|
| B1 | **取消后父行变成 COMPLETED**：`forceRelease()` 把 `cancelRequested_` 与当前 cancel flag 清零（`TaskQueue.cpp:219-220`）→ worker 收尾 `cancelled==false`（`:418`）→ `status=COMPLETED`（`:431-432`）→ `archiveFinishedLocked` 原地替换（`:345-353`）；且 `setChildTasks` 在 `current_` 为空时直接返回（`:255-259`）→ 在飞子行永远 `RUNNING` | 新浮层会同时显示"父 COMPLETED / success: 1 + 子 CANCELLED + 子行 RUNNING"，比现状更糟 |
| B2 | v1.1 的 T2 引用 `TaskHandle::reportKey`，但该字段由 T3 引入，且 T2 依赖列表只写 T1 | T2 无法编译，"T2/T3 各自可构建绿"不成立 |

另有 9 条 HIGH 集中在：分节 `(no report)` 四义不辨、`dedup` 的 `skipped` 语义被"统一口径"抹平、`buildReportSections` 与 `(no report)` 路径无测试、普通任务浮层会被加上 `auto task summary` 标签、AC-17 可在所有节都空时通过、R5 门禁与 R6 冲突。

---

## 2. 阻断项与 HIGH（逐条处置）

| ID | 发现 | 证据 | 处置（v1.2） |
|----|------|------|--------------|
| R2-B1 | 取消后父行被覆盖为 COMPLETED；在飞子行永远 RUNNING | `TaskQueue.cpp:219-220`、`:418`、`:431-432`、`:345-353`、`:255-259`；`AppController.cpp:939-957` | 新增 **R7 / §5.6**：`forceRelease` 保留当前任务取消意图（下一任务重置仍由 `workerLoop:372-377`）；新增 `updateChildTasks(parentId, children)` 写回子行终态；**T4 独立提交 + 独立回归**（AC-9 断言父行 CANCELLED、子行不为 RUNNING） |
| R2-B2 | T2 引用 T3 才加的字段 → 无法编译 | `include/task/TaskType.h:71-96` 无 `reportKey`；Plan v1.1 总览/T2/T3 | `TaskHandle::reportKey` 移入 **T2**；删除"T2/T3 可分别构建绿"表述 |
| R2-H1 | `(no report)` 同时表示未执行 / 上次运行遗留 / 未启动即取消 / 写盘失败 | Spec v1.1 R6.3、E1/E4/E8 | 分节标签改为 `---- subtask <k>/<n> [<STATUS>]: <taskId> ----`，状态取自行（R6），`(no report)` 不再承担状态语义 |
| R2-H2 | R3"统一口径"对 `dedup` 为假：`skipped` = 被合并（成功），`failed` = 配置错误数 | `include/update/Deduplicator.h:16-20` | R3 改为**各步骤底层既有语义表**，明确 `dedup` 沿用 `Deduplicator` 语义；删除跨步骤统一口径与换算 |
| R2-H3 | 步骤 `COMPLETED` + 200/200 条目失败会被读成成功 | `ProxyBatchTester.cpp:957-977`；`AutoTaskManager.cpp:430` | R3 增加"状态 ≠ 条目结果"条款；父块标签 `step counts` 保留 |
| R2-H4 | 分节构造无单测，`(no report)` 路径无端到端；AC-17 在所有节都空时也能过 | Plan v1.1 T6.5、AC-17 | 抽出纯函数 `buildAutoTaskReportSections`（T1，AC-3）；AC-17 断言两节正文且无 `(no report)`；新增 AC-20：首步失败沙箱 |
| R2-H5 | R5 门禁（父行无报告不弹）与 R6/E10（运行中父行仍可弹）矛盾 | Spec v1.1 R5 vs R6/E10 | R5 拆两条规则：子行/普通行看自身键；AUTO_TASK 父行看"父报告或任一子报告" |
| R2-H6 | 普通任务浮层会被加 `auto task summary` 标签（`compose` 对所有父键都加） | Plan v1.1 T2 §4、T6.5 | `compose(parentKey, parentLabel, sections, out)`；非 AUTO_TASK 传空标签 → 文本与 v3 逐字一致（E14、AC-22） |
| R2-H7 | 选中只改恢复、捕获仍按 `pendingIds_` → 子行选择每秒丢失、两次运行跳行 | `TaskMonitorPanel.cpp:228-233`、`:312-322` | §7：捕获与恢复都按 `rowReportKeys_`；AC-21 |
| R2-H8 | `showReportPopup(reportKey, displayId, pos)` 拿不到行种类/节清单，无法产出父内容；在 motion 里取 snapshot 会拷整份历史 | Plan v1.1 T6.7；`TaskMonitorPanel.cpp:573-613,679-685` | 签名改 `(reportKey, displayId, content, pos)`；面板缓存 `childRowsByParent_`（每次刷新一次），悬停只查表 |

## 3. 中低优先（24 条一致性发现中的实质项）

| ID | 发现 | 处置 |
|----|------|------|
| R2-M1 | §14 的 L1 处置写"空则删除键"，与 §5.5"不得 erase"相反，照做会重新引入取消丢子行 | 已改 §14 与 §5.5 一致 |
| R2-M2 | `makeAutoStepHandle` 的 `stepIndex` 基未定义，两处约定冲突 | 明确 **0 基**；AC-2 固定入参 0 → `auto-1`/`step-001` |
| R2-M3 | `compose(childKey,{})` 期望自相矛盾（有标签 vs 恰为正文） | `parentLabel=""` 时无标签 → 恰为正文；AC-7 |
| R2-M4 | 父行存在但零子行（任务体在首次 `writeState()` 前抛错）未定义 | E19：父块 + `---- subtask list unavailable ----` |
| R2-M5 | 移除记录后 worker 又把父行写回 | §5.5 记录为既有账本行为；子行不复活 |
| R2-M6 | K6 声称"≲1MB"无代码保证（索引/文件随进程存活期累积） | K6 改为如实陈述；清理策略列入 §13 不在范围 |
| R2-M7 | §8.1 的 `targetId` 文案与实际映射不符（实际 `type` 与 `targetId` 同文案） | 示例改 `全部更新`，并注明两者同源 |
| R2-M8 | "两轮" vs "两路" 用词不一致 | 统一为"第 N 轮两路独立评审" |
| R2-M9 | §14 计数不闭合（13 vs 14、21 行 vs 26 条） | §14 改为按轮次分表，逐条列出 |
| R2-M10 | T6 无验收映射；§7 选中恢复无 AC | AC-21 + 验收映射补 T6 |
| R2-M11 | T4 声称覆盖网络步骤，实际只测 export/sync | K12 如实声明"仅代码走查"；T5 测试范围写明 |
| R2-L1 | `displayId` 作为未定义术语残留 | 统一为 `<taskId>` / "该行显示 id" |
| R2-L2 | 评审记录引用的 v1.0/v1.1 草案未入库 | 两份评审记录均注明"草案未入库，原地修订" |
| R2-L3 | `historyLimit_+2` 写成"101+2" | 统一 102 |
| R2-L4 | AC-19 第二款（PENDING/RUNNING 无浮层）无用例 | T8 增加运行中子行悬停 |
| R2-L5 | 无父块时首行空行未固定 | §6/AC-6 固定 |
| R2-L6 | 父 id 为空产生退化键 `-step-001`，跨运行碰撞 | R2/E21：键留空 |
| R2-L7 | `n` 有两种定义（配置步骤数 vs 节数） | 统一：`n` = 子行条数 = 配置步骤数 |
| R2-L8 | `sync` 合成 `total:1` 与"不伪造"张力 | R3 注明是"合成一次未执行操作"，与 `runSingle` 跳过同惯例 |
| R2-L9 | INDEX §8 的"共 65 个计划文件"计数过时 | T9 去掉硬计数（改为按日期倒序） |
| R2-L10 | 第 1 轮评审 §7 的"新增 AC"清单不完整、AC-19 描述缺款 | 已更新第 1 轮评审记录 |
| R2-L11 | 评审行状态与"已完成评审"不符 | 评审行改 `📝 completed`（被评审对象仍 draft） |

## 4. 被确认正确、无需返工

- 第 1 轮的全部结构性修复成立：子行清单驱动组合、父 id 在 lambda 内捕获（`current_` 于 `TaskQueue.cpp:383-394` 先于 `:417` 设置）、`archiveChildrenLocked` 两处调用、"为空不删"规则、`evictOverflowLocked` 收敛、面板报告键链路、锁外写盘。
- 重复步骤名安全（`auto-1-export` / `auto-2-export` 键不同）；进程内不会出现两行同报告键（父 id 为 tick+计数器）；`createStepList` 不丢步骤，`n` 稳定；空 `steps` 由 E9 覆盖；首个 `writeState()` 即产出全部子行。
- `StepStatus` → `TaskStatus` 映射、`TaskStats` 零默认、状态文件逐键读写均支持新增字段。
- §8.2 示例的节间空行、父块与 `taskId:` 紧邻关系符合拼接规则。
- 登记行文件名/版本/`updated` 正确，表内无编号冲突。

## 5. 可行性通道（未完成）

可行性评审会话在返回前耗尽额度（`Free usage limit reached`），**没有产出结论**。作者按同一清单自查了其关键项，并把结论写进以下位置，均需在实现阶段用构建/测试证据复核：

| 原定核查项 | 作者自查结论 | 落点 |
|------------|--------------|------|
| `doAutoTaskImpl` 是否还有其他调用方 | 仅 `doRunAutoTask`/`doResumeAutoTask`（`AppController.cpp:4516-4522`），二者仅由两个提交 lambda 调用 | §5.4 / T6 |
| 面板悬停时能否拿到父行子清单 | 不能（`refreshNow` 的 snapshot 是局部量）→ 新增 `childRowsByParent_` 缓存 | §7 / T7 |
| 沙箱 `sync` 是否会被共享配置设值 | 共享配置含 `sync.source_db/target_db` → 两套自建沙箱显式改写 | T8 |
| `compose` 单锁实现 | 用 `findLocked`/`composeLocked`，公有方法各加锁一次 | §6 / T2 |
| 统计出参是否真实可填 | 六个步骤签名已核对（F9）；`export` 无出参按写出计数；`sync` 未配置不调用 | R3 / T5 |

## 6. 评分

| 维度 | v1.1 |
|------|------|
| 技术正确性 | 6.5 / 10（取消路径与统计语义仍错） |
| 可实施性 | 7.0 / 10（T2 无法编译） |
| 文档完整性 | 8.0 / 10 |
| 验收充分性 | 6.0 / 10（关键路径无端到端） |
| **综合** | **6.9 / 10** |

## 7. 修订后状态

Spec/Plan v1.2 已覆盖全部 BLOCKER/HIGH/MEDIUM；AC 从 20 条扩到 23 条，新增：

- AC-3：`buildAutoTaskReportSections` 的分节标签与 `k/n`（含 12 步、重复名、空表）；
- AC-9：取消后父行 CANCELLED、子行终态可更新；
- AC-17：两节都有正文、无 `(no report)`；
- AC-20：首步失败时 `subtask 2/2 [PENDING]` + `(no report)` 端到端；
- AC-21：两次运行后选中不跳行；
- AC-22：普通任务浮层文本与 v3 逐字一致。

**剩余未验证**：取消语义修正（R7）会改变所有任务类型的账本终态，必须由 T4 的单元回归 + 全量非 UI 门禁证明；网络步骤（update/test/resolve_region）仍无端到端覆盖（K12）；用户现场报告未复核（§2.3）。
