# Plan 2026-12-07 订阅更新报告新增代理计数 v1.0

- **日期**: 2026-12-07
- **类型**: plan
- **来源 Spec**: `docs/specs/2026-12-07-Spec-UpdateReportProxyTotals-v1.0.md`
- **模块**: `SubitemUpdaterV2`、`TaskReportService`、`TaskStats`

## P1 数据字段

- `include/task/TaskType.h`：`TaskStats` 追加 `profilesParsed` / `profilesInserted`。
- `include/task/TaskQueue.h`：`addStats` 累加。
- `include/SubitemUpdaterV2.h`：`ProfileWriteStats` 追加 `parsed`；`updateWithMethods` 追加可选 `ProfileWriteStats*`。

## P2 更新路径

- `updateProfileItems`：入口 `stats->parsed = profiles.size()`。
- `run()`：`processSub` 成功分支用 `ProfileWriteStats` 接收并累计 parsed/inserted；最终写入 `TaskStats`。
- `runSingle()`：`updateWithMethods(..., &writeStats)`；成功/跳过/失败分支写入 `TaskStats`。
- 重试阶段成功订阅不重复计数（原流程已保证）。

## P3 报告

- `TaskReportService::formatReport`：更新任务输出
  `parsedProxies: N | insertedProxies: N`；非更新任务且计数为 0 时不输出。

## P4 测试与门禁

- `TaskReportServiceTest`：更新任务输出/非更新任务省略。
- `TaskStatsTest`：`addStats` 累加。
- `ProxyFileImportServiceTest`：`ProfileWriteStats.parsed`。
- 构建、非 UI 全量、UI/`build-and-test.bat`；Release 重建但未发布。

## 风险

| 风险 | 缓解 |
|------|------|
| 重试阶段重复计数 | 成功订阅不进入失败重试列表；计数只在成功分支 |
| 插入失败仍算新增 | 只累计 `inserted`，失败在 `failed` 中 |
| 批量父任务报告无该行 | 父任务聚合子步骤 stats；非零时输出 |
