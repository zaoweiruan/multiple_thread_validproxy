# Review 2026-12-02 从本地文本文件批量导入代理 v1.1 第二轮独立评审

- **文档编号**: `2026-12-02-Review-ImportProxiesFromFileTask`
- **类型**: review
- **版本**: v1.1（第二轮）
- **日期**: 2026-12-02
- **评审对象**:
  - `docs/specs/2026-12-02-Spec-ImportProxiesFromFileTask-v1.1.md`
  - `docs/plans/2026-12-02-Plan-ImportProxiesFromFileTask-v1.1.md`
- **上一轮**: `docs/reviews/2026-12-02-Review-ImportProxiesFromFileTask-v1.0.md`
- **修订结果**: v1.2（Spec/Plan）
- **结论**: **FAIL（方向成立，但按 v1.1 文本实现必违反 AC-16/AC-18 并使既有守护测试变红）** → 已全部处置为 v1.2

---

## 0. 评审过程

| 视角 | 执行方式 | 结果 |
|------|----------|------|
| 可行性（编译/可见性/取消接线/回滚/CMake/测试） | 独立子代理 | ✅ 完成，输出 N1–N11 |
| 对抗（失败场景/数据一致性/验收/产品语义） | 独立子代理 | ✅ 完成，输出 A1–A11 |

与第一轮不同，本轮两路均完成。所有发现由本会话逐条对照代码复核后才采纳；未执行构建/测试，结论均为代码走查。

---

## 1. 结论摘要

v1.1 的方向正确，但有 **3 个阻塞**：

1. **状态栏修法反向失败**：v1.1 让未知文本分支清空 `statusTextPending_/statusTextProtected_`，这会使异步 `ProxyListLoadedEvent` 走 else 分支写回 `"Loaded subscription: ..."`，摘要必被覆盖（AC-18 100% 不成立）。
2. **`updateProfileItems` 是 private**：v1.1 新增的服务与单测直接调用它，按文本实现会编译失败。
3. **`cancelRequested_` 混淆**：v1.1 要求任务体不再重置，但该变量是 `AppController` 的原子量（不是 `TaskQueue` 的），且 `TaskCancelResetGuardTest` 用源码扫描强制要求每个 submit 后 60 行内重置；按 v1.1 实现必红。

另有"已 COMMIT 仍标 CANCELLED"的窗口、`Subid` NULL 解引用、解析前未限流、路径接口与正文矛盾、`ParseStats` 无行号却要求行号样本等。均可局部修复。

---

## 2. 可行性评审（N1–N11）与处置

| ID | 严重度 | 发现 | 代码证据 | 处置（v1.2） |
|----|--------|------|----------|--------------|
| N1 | **高** | 清空保护位后，异步加载走 else 写 `"Loaded subscription"`，摘要必被覆盖 | `MainFrame.cpp:403-407,1893-1901,1931-1937`；`ProxyListPanel.cpp:337-346` | 改为 **`statusTextPending_ = text; statusTextProtected_ = true;`**（接管保护位）；删除 `:371-381` 重复 if/else |
| N2 | **高（编译）** | `updateProfileItems` 位于 `private:`，服务/单测无法调用 | `SubitemUpdaterV2.h:88,133` | P2 明确移到 `public:`；文件清单标注可见性变更 |
| N3 | **高** | R2"不重置 `cancelRequested_`"与 `TaskCancelResetGuardTest` 冲突；且混淆 `AppController`/`TaskQueue` 两个同名变量 | `tests/test_task_cancel_reset.cpp:41-75`；`AppController.h:371`；`TaskQueue.cpp:496` | 恢复任务体重置；取消语义只走 `ctx.cancelFlag`；Spec 写清两个变量 |
| N4 | 中 | R7 要求"line N"未解析样本，但 `ParseStats` 无逐行标识 | `SubscriptionParser.h:15-59,65-68` | 删除行号样本要求；`TaskStats.failures` 只放 invalid 样本 |
| N5 | 中 | ROLLBACK 未校验 rc；静默探活用同一 `db_` 写 `ProfileExItem`，取消回滚会丢一轮结果 | `SubitemUpdaterV2.cpp:899,1034`；`AppController.h:431`；`AppController.cpp:3738`；`isBusy()` 不含探活 | 校验 ROLLBACK rc + `transactionFailed`；探活丢失记为残余 R9 |
| N6 | 中 | 服务签名 `const std::string&` 与正文"必须 `fs::path`"矛盾；`path(std::string)` 在 Windows 按 ANSI | Plan P3 头文件 vs 正文/P4 | 签名改 `const std::filesystem::path&`；UI 用 `ToStdWstring()` |
| N7 | 中 | P0 用例用 `IMPORT_PROXY_FILE`，但该枚举 P1 才加，P0 无法编译 | `TaskType.h:9-30`；Plan P0 | P0 改用 `TEST_ALL` |
| N8 | 中 | 去重读 `Subid` 未规定 NULL 处理；`bindTextOrNull` 保证 NULL 存在 | `SubitemUpdaterV2.cpp:31-37,964,990` | 明确 `raw ? ... : ""`；NULL 算跨订阅；单测覆盖 |
| N9 | 低 | 负向对照（旧代码）会因 `join` 无超时而挂死，不是干净红灯 | `TaskQueue.cpp:90` | 任务体改有界循环 + 断言 `observed` |
| N10 | 低 | `currentCancelFlag_` 跨线程读写为普通指针，存在数据竞争 | `TaskQueue.cpp:500,592,172,224` | 改 `std::atomic<std::atomic<bool>*>` 或统一加锁 |
| N11 | 低 | 200k 上限未核算 `validProfiles` 整对象副本，峰值数百 MB | `SubitemUpdaterV2.cpp:883-889`；`Profileitem.h:22-57` | 去掉副本改索引；上限降为 100k 行/节点并明确"不承诺低内存" |

### 核对为真、无需改的点

- 去重性能有索引（`schema_init.sql:146`）。
- 临时库可直接复用 `test_task_stats_exposure.cpp:36-63` 的完整 fixture；`SubitemDAO::getAll` 是 `SELECT *` + 下标读取。
- R12 门禁位置与 StrId 正确。
- CRLF 归一化 + R7 桶口径可闭合。
- `TaskQueue` 无其它隐藏消费者（仅 `AppController` 持有）。

---

## 3. 对抗评审（A1–A11）与处置

| ID | 严重度 | 发现 | 处置（v1.2） |
|----|--------|------|--------------|
| A1 | **高** | 写库取消每 256 条检查，<256 条或 COMMIT 后取消 → 已提交仍归档 CANCELLED | 检查改 16 条 + COMMIT 前再查；新增 `ProfileWriteStats.committed` → `TaskContext::committed`；队列 `cancelled = cancelIntent && !ctx.committed`；测 N=1/N=300/COMMIT 后取消 |
| A2 | **高** | 与 N1 同一状态栏覆盖；且 `SubscriptionRefreshEvent` 重复块会二次覆盖 | 同 N1；删除重复块；AC-18 等异步完成后 3 s 复查 |
| A3 | **高** | 与 N3 同一守护测试冲突 | 同 N3 |
| A4 | 中 | `Subid` NULL → `std::string(nullptr)` UB；NULL 行归属提示错误 | 同 N8；文案区分"其他订阅/无归属"（NULL 仍按跨订阅计数） |
| A5 | 中 | 节点上限在 parse 后检查，峰值已发生；16 MiB 只靠 tellg | 分块读取；行数在 parse 前拒绝；100k 行/节点；去掉 validProfiles 副本 |
| A6 | 中 | 路径/编码未落到接口与验收 | 同 N6；新增中文目录单测 + >MAX_PATH/UNC 边界 |
| A7 | 中 | "入队前只读校验"在 UI 线程用共享 `db_`，与 worker 并发 | R3 改"UI 线程零 DB 访问"；存在性校验只在任务体 |
| A8 | 中 | `stop` join 无超时 + 整笔 ROLLBACK，关窗可能数十秒 | 不承诺硬上界；R6 降级为残余风险；取消检查缩到 16 条 |
| A9 | 低 | `isBusy()` 含排队，长测试期间无法添加订阅 | 保持与 G10/G11 一致；文档注明体感与文案 |
| A10 | 低 | AC 假绿点（AC-14/16/18/4） | AC-14 改 service 0 行；AC-16 N=1/N=300；AC-18 等加载后 3 s；AC-4 不可自动化则标"未验证" |
| A11 | 低 | `TaskStats` 无 otherSub 维度，报告看不到跨订阅重复 | 新增 `TaskStats.skippedOtherSub`；报告 `>0` 时加一行；`addStats` 累加 |

---

## 4. 生产现场最可能出问题的 3 个场景

1. **21 行小文件在 COMMIT 后取消**：任务行 CANCELLED，数据却已写入（A1）；或关窗等整笔 ROLLBACK 卡住（A8）。
2. **导入到空目标订阅，节点已在别的订阅**：任务 COMPLETED、目标零新增；唯一提示被 `"Loaded subscription"` 覆盖（A2+A11）。
3. **NULL Subid 历史库 / 中文长路径**：同键节点触发 NULL 解引用崩溃；或中文目录直接 open-failed，而测试全是 ASCII（A4+A6）。

---

## 5. 处置汇总

| 类别 | 数量 |
|------|------|
| 阻塞级（N1/N2/N3 = A2/A3） | 3 |
| 中级（N4–N8、A4–A8） | 10（含重叠） |
| 低级（N9–N11、A9–A11） | 6 |
| 采纳并修订 | 全部 |
| 明确残余 | A8 join/ROLLBACK 时长、N5 探活写入回滚、A9 门禁体感、>MAX_PATH |

v1.2 修订要点：状态栏改为"接管保护位"、`updateProfileItems` 提 public、恢复 `cancelRequested_` 重置、`ctx.committed` 三态、NULL 安全、分块读取 + 行数前置、100k 双上限、索引替代副本、`std::filesystem::path`、UI 零 DB、`TaskStats.skippedOtherSub`、AC 22 条。

本评审不构成"已验证"；实现后仍需按 Plan P0–P5 执行构建、单测、UI 与 `build-and-test.bat` 门禁。
