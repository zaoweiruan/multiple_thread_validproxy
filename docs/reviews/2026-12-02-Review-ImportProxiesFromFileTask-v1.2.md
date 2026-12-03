# Review 2026-12-02 从本地文本文件批量导入代理 v1.2 第三轮独立评审

- **文档编号**: `2026-12-02-Review-ImportProxiesFromFileTask`
- **类型**: review
- **版本**: v1.2（第三轮，窄口径 delta）
- **日期**: 2026-12-02
- **评审对象**:
  - `docs/specs/2026-12-02-Spec-ImportProxiesFromFileTask-v1.2.md`
  - `docs/plans/2026-12-02-Plan-ImportProxiesFromFileTask-v1.2.md`
- **前两轮**:
  - `docs/reviews/2026-12-02-Review-ImportProxiesFromFileTask-v1.0.md`
  - `docs/reviews/2026-12-02-Review-ImportProxiesFromFileTask-v1.1.md`
- **修订结果**: v1.3
- **结论**: **CONDITIONAL PASS**（无架构级阻塞）→ 已处置为 v1.3

---

## 0. 评审范围与方法

- 两路独立子代理均完成：
  - A：状态栏 / 取消终态 / 事务；
  - B：接口可见性 / `TaskStats` / 测试 / CMake / 路径。
- 本轮为 **delta 评审**：只审 v1.2 相对 v1.1 的修订，不重复已关闭问题。
- 只读代码走查；B 额外跑了一次独立编译探针（GCC 16.2 `-std=c++17`）验证 `std::ifstream(std::filesystem::path)` 与中文目录可用。
- 未执行项目构建/CTest。

---

## 1. 结论摘要

v1.2 的三处关键修订**方向正确**：

- R9"接管保护位"正确（与既有 `setStatusNotice` 同构）；
- `TaskContext::committed` 与 `forceRelease`/`archiveFinishedLocked` 的先后关系成立；
- 写库取消的检查点/ROLLBACK 顺序可实现，`ProfileExItem` 确在同一事务。

但仍有 9 项需要落实，其中 v1.2 新引入/新暴露的包括：
- `isRunning_ = true` 漏写（v1.2 只写 ScopeGuard，未写置位）；
- `COMMIT` 返回码未校验却据此置 `committed`；
- 异常路径没有 finalize/ROLLBACK；
- 运行中取消仍会把已回滚的 `inserted` 写进报告；
- 行数上限 `\n` 计数漏末行；
- base64 路径绕过行数前置且"不物化"表述不成立；
- 命令 ID `+407` 与 `ProxyListPanel::ID_CONTEXT_ADD_TO_POOL` 撞号。

均局部可修，已收敛 v1.3。

---

## 2. 视角 A（状态栏/取消/事务）发现与处置

| ID | 严重度 | 发现 | 证据 | 处置（v1.3） |
|----|--------|------|------|--------------|
| A1 | 中-高 | Plan 未要求任务体 `isRunning_ = true;`；`forceRelease` 后 `isBusy()` 为 false，G10/G11/R12 在写库窗口失效 | `AppController.cpp:422-424,941-959,127`；`TaskQueue.cpp:228` | R2/Plan P4 明确守卫后置 `isRunning_ = true;`；手工冒烟补"取消后立刻编辑订阅应被拒绝" |
| A2 | 中 | `COMMIT` 返回码被丢弃，却据此置 `committed`；磁盘满会出现 COMPLETED + 0 行 | `SubitemUpdaterV2.cpp:1034` | R6：校验 `COMMIT` rc；失败尝试 ROLLBACK + `transactionFailed` + 不 committed |
| A3 | 中 | 异常路径无 finalize/ROLLBACK；ROLLBACK 失败只记 ERR，连接留开放事务 | `SubitemUpdaterV2.cpp:874-1039`；`TaskQueue.cpp:538-550` | R6：异常 finalize + ROLLBACK + rethrow；入口检测 `sqlite3_get_autocommit==0` 拒绝 |
| A4 | 中 | 运行中取消仍走 sink；若先映射统计再判取消，报告出现 CANCELLED + success:N 但 0 行 | `TaskQueue.cpp:587-589`；`AppController.cpp:83-89` | R8：先判 Cancelled、不映射计数；报告 `total 0` |
| A5 | 低 | 行数用 `\n` 计数漏末行（`"a\nb\nc"` = 2） | `SubscriptionParser.cpp:220-225` | R5：`count('\n') + 末行修正`；单测两种尾换行 |
| A6 | 低 | 保护位一次性；启动初期双 `ProxyListLoaded` 可能二次覆盖 | `MainFrame.cpp:403-407,428-436,363` | 记为残余 R12；入口要求已选中订阅（首次加载后），UI 路径不可达；AC-18 限定"一次加载、无新操作" |
| A7 | 低 | `Ok` 但 `committed=false` 的合法态（全无效） | `SubitemUpdaterV2.cpp:877-897` | R8：`Ok` 即设 `ctx.committed=true` |
| A8 | 低 | `+407` 与 `ID_CONTEXT_ADD_TO_POOL` 撞号 | `ProxyListPanel.cpp:34` | R10 改 `+410`；D13 命令 ID 全工程唯一 |
| A9 | 低 | `committed` + `forceRelease` 无测试 | `test_task_queue.cpp:295-348` | 新增 `CommittedTaskSurvivesForceRelease` |

### A 核对为真、无需改

- `committed` 与 `forceRelease`/`archiveFinishedLocked` 交互成立（`TaskQueue.cpp:452-461`、`:258-260`）。
- `forceRelease` 不清 `cancelRequested_/currentCancelFlag_`，与 `committed` 叠加仍正确。
- 排队取消不调 sink（`:162-220`）→ R8/E17"无报告"成立。
- `MutexPolicy` 漏加新类型会让 P1 负向用例真红。
- `updateProfileItems` 确为 private；fixture/构造/入口门禁均真实。
- `db::Transaction` RAII 当前不存在，§8 R1"另案"表述诚实。

---

## 3. 视角 B（接口/测试/CMake/路径）发现与处置

| ID | 严重度 | 发现 | 处置（v1.3） |
|----|--------|------|--------------|
| B1 | 中 | UI 用例未先选中订阅 → 命中"请先选择一个订阅"消息框，后续找文件对话框失败 | P5 先等初始加载并选中种子行；断言先排除该消息框 |
| B2 | 中 | 摘要"失败"与报告 `failed` 口径冲突（含 invalid 时总和 > total） | R7 拆 `failedOnly`（摘要）与 `failedTotal`（报告）；R9 注明参数 |
| B3 | 中 | 行数 `\n` 漏末行（同 A5） | 同 A5 |
| B4 | 中 | base64 路径绕过行数前置，且无 parser spy 无法断言"未调用" | R5 限定明文前置；base64 仅 `maxProfiles` 兜底；AC-20 只测明文；删除 spy 断言 |
| B5 | 低 | `TaskStats.skippedOtherSub` 插入位置未定，位置化初始化可能错位 | R7 明确**追加在 `failures` 之后**；`addStats` 测试 |
| B6 | 低 | fixture 实为 36 列（含 `Region`），文档写 35 | 改为 36 列；INSERT 只写 35，`Region` 留空 |
| B7 | 低 | 有界循环用 2 ms 睡 1500 次，Windows 粒度不可控 | 改 10 ms × 600；不承诺秒数；`waitUntil` 15 s |
| B8 | 低 | `+407` 撞号（同 A8） | 同 A8 |
| B9 | 低 | `ProfileWriteStats` 命名空间级/嵌套未定，代码块像自由函数 | R6 明确命名空间级 + 类内 public 成员；测试写 `update::ProfileWriteStats` |

### B 核对为真、无需改

- `updateProfileItems` 提 public 是唯一可行缝；默认参数只写头文件；既有内部调用 2 参不破。
- 服务头文件无需包含 `SubitemUpdaterV2.h`；重依赖只在 `.cpp`。
- `TaskReportService` 仅在 `>0` 输出，既有整行断言仍过。
- `TaskCancelResetGuardTest` 新 submit 后 60 行内可满足；`checked>=10` 仍成立。
- P0 用 `TEST_ALL` 在旧代码上干净红，不挂死。
- `std::ifstream(fs::path)` + 中文目录在 GCC 16.2 实测可用。
- `test_proxy_file_import` 链接 `${CORE_SOURCES}` 与既有目标同构；i18n 5 占位符与 `|` 可通过生成器。

---

## 4. 残余风险（v1.3 仍不解决）

| # | 残余 | 说明 |
|---|------|------|
| 1 | 状态栏保护位一次性 | 启动双加载/用户点击可覆盖摘要；入口要求已选中订阅，UI 路径基本不可达；AC-18 限定条件 |
| 2 | base64 不限行数 | 解析后 `maxProfiles` 兜底；不承诺低内存 |
| 3 | `TaskQueue::stop` join 无超时 + 整笔 ROLLBACK | 关窗可能等待数秒；不承诺硬上界 |
| 4 | 静默探活与导入共用 `db_` | 取消回滚会丢一轮探活结果（周期可重算）；选定接受 |
| 5 | `isBusy()` 含排队任务 | 长批量测试期间「添加订阅」也会被拒绝；与 G10/G11 一致 |
| 6 | >MAX_PATH / UNC | 允许 `open-failed`；不承诺 `\\?\` |
| 7 | ROLLBACK 本身失败 | 入口护栏拒绝后续事务；仍可能需要重启恢复 |

---

## 5. 处置汇总

| 类别 | 数量 |
|------|------|
| 中-高/中 | 8（A1–A5、B1–B4 去重后） |
| 低 | 10（A6–A9、B5–B9 去重后） |
| 全部采纳 | 是 |
| v1.3 新增/修订 | `isRunning_`、COMMIT/异常回滚、取消报告归零、行数口径、base64 边界、`failedOnly/failedTotal`、`TaskStats` 字段位置、36 列 fixture、`+410`、forceRelease 用例 |

v1.3 是实现基线；本评审不构成"已验证"。实现后仍需 `cmake --build`、定向 ctest、全量非 UI/UI 与 `build-and-test.bat`。
