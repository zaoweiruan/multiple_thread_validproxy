# 独立评审（第二轮）：大库首次加载提速方案 v1.1

- **评审对象**: `docs/specs/2026-12-09-Spec-DbFirstLoadSpeedup-v1.1.md`
- **评审日期**: 2026-12-09
- **方式**: 全新两路子代理（可行性 / 对抗性），不参考第一轮结论；只读代码与 `test/guiNDB.db`
- **结论**: 两路均 **PASS WITH CHANGES**（核心 7 列投影方向成立；必须修订预算/验收/P2 增量/备注前提）
- **修订结果**: v1.2

## 1. 两路一致的阻塞项

| # | 结论 | 证据 |
|---|---|---|
| R1 | `refreshResultsFor(proxies_ ids)` 是逐 id prepare/step；146k/320k 会变成 14–32 万次查询，远慢于全量读 | `AppController.cpp:704-711`；UI 线程调用 `ProxyListPanel.cpp:234/912/915/924` |
| R2 | `exPos_` / `rowPos_` 在 UI 线程构建但从未读取 | `ProxyListPanel.cpp:149-156,216-220,400-405`；grep 无读取点 |
| R3 | “备注编辑按 IndexId 持久化”不成立；当前只改内存，且下次过滤丢失 | `ProxyListModel.cpp:440-453`；无 `ITEM_VALUE_CHANGED`/`UPDATE ProfileItem SET Remarks` |
| R4 | 7 列投影只减少读取/解析；`Profileitem` 仍是 36 个 string，`sizeof≈1.2 kB/row`，内存收益说法错误 | `Profileitem.h:21-71` |
| R5 | P1 预算算不到 p50；订阅/代理串行启动且未计入 init | `AppController.cpp:585-587`、`MainFrame.cpp:429-435,1061` |
| R6 | 验收不可测：冷启动库其实是 `journal_mode=delete` 非 WAL；t0/t_end 未定义；UI SQL“0 次”与 `refreshResults`/export 冲突；RSS 无阈值 | 实测 PRAGMA；`ProxyListPanel.cpp:234`、`AppController.cpp:1152-1160` |
| R7 | `refreshResultsFor` 把更新前 `before` 传给 `syncHistoryFor`，会把旧历史写回 UI（既有 bug，若推广增量路径必须先修） | `ProxyListPanel.cpp:307-314` |
| R8 | 计数漏了 `SubscriptionPanel.cpp:288` 的 UI 线程回退；需两条查询都进后台并更新 `MainFrame` 事件 | `SubscriptionPanel.cpp:275-288` |

## 2. 其它高价值结论

- **并行启动是免费收益**：`loadProxiesAsync("")` 本来就加载全表、忽略 `subId`，可与 `loadSubscriptionsAsync` 同时启动；订阅到达后直接 `applySubscriptionFilter(subs[0])`。
- `filterBySearch` 每次按键 `setData()` → 全量 6 map 重建，应改 `setDataWithoutRebuild`。
- `journal_size_LIMIT` 大小写不敏感，不是 bug；“修正拼写”应删除。
- `applyPragmas` 本来就有 `CREATE INDEX IF NOT EXISTS`，不能说“把索引放这里会引入启动写操作”是新增行为。
- `getAllLite` 显式 `Region` 是安全的（`DatabaseBootstrap` 拒绝缺列库），但仍建议 prepare 失败回退 `getAll()`。
- 测试库 valid 仅 386 行且都在 409 行首订阅内；涉及分布假设的测试需自建 fixture。
- 7 列对列表/模型/搜索/排序/选择完全足够；详情/启动/测试/加池/导出均按 `IndexId` 查询，无未投影字段泄漏。
- `fromLiteStmt` 必须清零所有字段（`int muxEnabled` 无初始化）。
- 冷启动需缓存驱逐（RAMMap/重启），N≥20，记录 `journal_mode/page_count`；`priority_subids` 强制 409/146k 首订阅。

## 3. v1.2 的响应

- P1 增加**并行启动**、删除死 map、`fromLiteStmt` 全字段清零；备注编辑明确 out of scope。
- P2 将单 map/`setMaps` move 定为 p50 **硬前置**；`filterBySearch` 去重建；索引视图从可选改为 P0 后必需候选。
- P3 明确删除/守卫 `SubscriptionPanel.cpp:288`，两条计数查询进后台，`MainFrame` 传 counts。
- P4 删除 `journal_size_LIMIT` “修复”；记录 reader 的 journal_mode；`cache_size` 需解释 RSS。
- P4.5 新增分块 `getByIndexIds`、修复 `syncHistoryFor(before)`；未知变更集保持后台全量，不接逐 id API。
- 验收重写：t0/t_end、分段预算、冷启动 `journal_mode=delete`、UI SQL 计数/线程 id、409/146k 双样本；RSS 仅记录。

## 4. 结论

v1.1 的核心（7 列投影 + 懒加载完整 profile）经两路复核成立，未发现未投影字段泄漏。但 v1.1 的 p50 预算、验收方法、增量刷新与备注前提必须按上述修订；v1.2 已全部纳入，可进入 P0/P1 实施。
