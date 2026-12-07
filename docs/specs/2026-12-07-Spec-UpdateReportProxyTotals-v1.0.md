# Spec 2026-12-07 订阅更新报告新增代理解析/新增总数 v1.0

- **文档编号**: `2026-12-07-Spec-UpdateReportProxyTotals`
- **类型**: spec
- **模块**: `SubitemUpdaterV2` / `TaskReportService`
- **日期**: 2026-12-07
- **状态**: 📝 implemented（验证见 §5）
- **关联**: `docs/specs/2026-11-25-Spec-TaskReportFormat-v1.0.md`

## 1. 需求

订阅更新报告当前统计的是**订阅数**（total/success/failed/skipped），缺少节点级信息。需要在更新报告中增加：

- **解析代理总数**：本次更新从订阅正文解析出的分享链接条数；
- **新增代理总数**：实际写入 `ProfileItem` 的新行数（去重/过滤后）。

## 2. 口径

- `profilesParsed`：所有成功解析并进入写库的 `profiles.size()` 之和（重试阶段不会重复计数，因为成功订阅不会进入后续阶段）。
- `profilesInserted`：`updateProfileItems` 返回的 `ProfileWriteStats.inserted` 之和。
- 更新失败/跳过/未解析出节点：不增加计数。
- `UPDATE_SUBSCRIPTION`（单订阅）与 `UPDATE_ALL`（批量）都输出该行；数值为 0 时仍输出，便于区分“更新成功但无新增”。
- 其它任务类型不输出；`AUTO_TASK` 父任务若聚合了非零子计数则输出。

## 3. 实现

- `task::TaskStats` 新增 `profilesParsed` / `profilesInserted`（追加在末尾，保持位置化初始化兼容）；`TaskContext::addStats` 累加。
- `update::ProfileWriteStats` 新增 `parsed`，`updateProfileItems` 入口写入 `profiles.size()`。
- `SubitemUpdaterV2::run`：成功分支用 `ProfileWriteStats` 接收计数并累计；最终写入 `TaskStats`。
- `SubitemUpdaterV2::runSingle`：`updateWithMethods` 增加可选 `ProfileWriteStats*` 出参，成功后写入。
- `TaskReportService::formatReport`：更新任务输出
  `parsedProxies: N | insertedProxies: N`。

## 4. 边界

| # | 场景 | 期望 |
|---|------|------|
| E1 | 单订阅更新成功，解析 120 新增 30 | `parsedProxies: 120 \| insertedProxies: 30` |
| E2 | 全部重复 | parsed=N，inserted=0 |
| E3 | 解析失败/网络失败 | 0/0，状态 FAILED |
| E4 | 间隔内跳过 | 0/0，状态 SKIPPED |
| E5 | 批量更新多订阅 | 各订阅计数求和 |
| E6 | 非更新任务 | 不输出该行 |
| E7 | 自动任务父报告聚合了更新子步骤 | 非零时输出 |

## 5. 验证

- `TaskReportServiceTest`：新增更新任务输出、非更新任务省略两例；
- `TaskStatsTest`：`addStats` 累加两字段；
- `ProxyFileImportServiceTest`：`ProfileWriteStats.parsed == 输入条数`；
- 构建 + 非 UI 全量（71/71）+ `build-and-test.bat` **EXIT 0**（255.87 s）。
- Release：`validproxy.exe` 31,508,257 B `0B3D8A89…A6CF`；`validproxy-cli.exe` 10,025,750 B `2BCC1DE1…E9AE`（`v1.6.3-27-g2a64158-dirty`，未发布）。
