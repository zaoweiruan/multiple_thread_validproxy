# Plan 2026-12-04 任务报告 target 显示订阅名称 v1.0

- **日期**: 2026-12-04
- **类型**: plan
- **来源 Spec**: `docs/specs/2026-12-04-Spec-TaskReportTargetName-v1.0.md`
- **模块**: `TaskReportService`、`AppController`、报告测试

## P1 报告接口

- `include/task/TaskReportService.h`：`formatReport` / `publish` 追加可选 `targetName`（默认空）。
- `src/task/TaskReportService.cpp`：
  - `type:` 行优先 `target: <targetName>`；
  - 空名称回退 `targetId: <handle.targetId>`；
  - 两者都空时不输出。
- 既有调用（自动任务步骤发布）不传名称，保持原行为。

## P2 Sink 接线

- `AppController` 的 `setTaskFinishedSink`：
  - `const std::string targetName = getSubscriptionRemarks(h.targetId);`
  - `publish(h, s, um, targetName)`。
- 名称解析在 worker 线程、任务结束后执行；`getSubscriptionRemarks` 只读 `SubitemDAO`，无事务。

## P3 测试

- `tests/test_task_report_service.cpp`：
  - `FormatReportUsesSubscriptionNameForTarget`：有名称 → `target: 订阅名称`，无 `targetId:`；
  - `FormatReportFallsBackToTargetId`：空名称 → `targetId: <id>`，无 `target:`。
- 既有布局/失败订阅/统计测试保持通过（默认参数）。
- 全量非 UI 回归。

## P4 门禁

```powershell
cmake --build --preset debug --parallel 6
ctest --test-dir build-msvcrt-win32-debug -R "TaskReportServiceTest"
ctest --test-dir build-msvcrt-win32-debug -E "UI_"
scripts\build-and-test.bat
cmake --preset release && cmake --build --preset release --parallel 6
scripts\package-win7-release.ps1
```

- 登记 `docs/INDEX.md` 与 tracker；不发布。

## 风险

| 风险 | 缓解 |
|------|------|
| 删除订阅后名称缺失 | 回退 targetId，保持可追溯 |
| 名称重复 | 报告展示用户可读名称；稳定 id 仍可从任务列表/数据库定位 |
| sink 增加 DB 读 | 仅在任务完成时一次 `SubitemDAO::getAll`，不在 UI 热路径 |
| 自动任务步骤误显示订阅名 | 步骤 `targetId` 非订阅 id，解析为空 → 保持 targetId |
