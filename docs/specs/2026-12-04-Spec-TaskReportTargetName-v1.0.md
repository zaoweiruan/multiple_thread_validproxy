# Spec 2026-12-04 任务报告 target 显示订阅名称 v1.0

- **文档编号**: `2026-12-04-Spec-TaskReportTargetName`
- **类型**: spec
- **模块**: `task::TaskReportService` / `AppController`（TaskFinishedSink）
- **日期**: 2026-12-04
- **状态**: 📝 implemented（验证见 §5）
- **关联**:
  - `docs/specs/2026-11-26-Spec-TaskReportLayout-v1.0.md`
  - `docs/specs/2026-11-25-Spec-TaskReportFormat-v1.0.md`

## 1. 问题

任务报告元数据行原样输出稳定的 `targetId`：

```text
type: 测试订阅 (TEST_SUBSCRIPTION) targetId: 5015965712808616078
```

业主希望这里显示**订阅名称**（`Subitem.Remarks`），而不是一串 ID。

## 2. 需求

- 对带订阅目标的报告（`TEST_SUBSCRIPTION` / `UPDATE_SUBSCRIPTION` 等，`targetId` 能解析到 `Subitem.Id`）：
  - 输出 `type: <类型> target: <订阅名称>`；
  - **不再输出 `targetId:`**。
- 名称解析失败（订阅已删除、`targetId` 是代理 IndexId/步骤名等）时：
  - 回退到原 `targetId: <id>`，保证可追溯；
  - `targetId` 为空时不输出 target 字段。
- 非订阅目标的任务（`TEST_ALL`、`DEDUP`、自动任务步骤）行为不变。
- 报告服务本身**不访问数据库**：由 `AppController` 在 TaskFinishedSink 中解析名称后传入。
- 任务列表、状态栏、悬停浮层无需改变（列表已按名称解析）。

## 3. 接口

```cpp
// TaskReportService
std::string formatReport(const TaskHandle&, const TaskStats&,
                         const std::string& updateMethods,
                         const std::string& targetName = {}) const;
std::string publish(const TaskHandle&, const TaskStats&,
                    const std::string& updateMethods,
                    const std::string& targetName = {});
```

- 默认参数保证既有调用（自动任务步骤发布）零改动。
- `AppController` sink：

```cpp
const std::string targetName = getSubscriptionRemarks(h.targetId);
taskReportService_.publish(h, s, um, targetName);
```

`getSubscriptionRemarks` 内部按 `Subitem.Id` 查 `Remarks`，空/不存在返回空串。

## 4. 边界

| # | 场景 | 期望 |
|---|------|------|
| E1 | 订阅存在且有备注 | `target: 备注` |
| E2 | 订阅存在但备注为空 | `targetId: <id>`（回退） |
| E3 | 订阅已删除 | `targetId: <id>` |
| E4 | `targetId` 是代理 IndexId / 步骤名 | `targetId: <原值>` |
| E5 | `targetId` 为空 | 不输出 target/targetId |
| E6 | 自动任务步骤报告 | 仍按 `targetId` 输出（步骤名） |

## 5. 实现与验证

- `TaskReportService::formatReport/publish` 增加可选 `targetName`；格式化优先 `target: <name>`，否则回退 `targetId`。
- `AppController` sink 用 `getSubscriptionRemarks(h.targetId)` 解析，空值自然回退。
- 测试：
  - `TaskReportServiceTest.FormatReportUsesSubscriptionNameForTarget`（有名称 → `target:`，无 `targetId:`）；
  - `TaskReportServiceTest.FormatReportFallsBackToTargetId`（无名称 → `targetId:`）。
- 验证：`TaskReportServiceTest` **21/21**；非 UI **71/71**（122.01 s）；UI **18/18**；`scripts/build-and-test.bat` **EXIT 0**（229.36 s）；Release `validproxy.exe` 31,511,537 B `66D29CBA…020B`、`validproxy-cli.exe` 10,023,130 B `13434288…9032`（`v1.6.3-21-g7bca7c8-dirty`，未发布）。
