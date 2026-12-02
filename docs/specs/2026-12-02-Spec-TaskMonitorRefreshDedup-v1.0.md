# Spec 2026-12-02 任务列表刷新去抖（仅行可见字段变化时重建） v1.0

- **文档编号**: `2026-12-02-Spec-TaskMonitorRefreshDedup`
- **类型**: spec
- **模块**: `TaskMonitorPanel`
- **日期**: 2026-12-02
- **状态**: 🟡 draft（已实现，见 §5）
- **关联**: `docs/specs/2026-12-02-Spec-TaskReportHoverDwell-v1.0.md`（选中 + 2 s 悬停）

## 1. 问题

任务监控面板每秒由 `MainFrame` 的定时器调用 `refreshNow()`，原实现每次都
`DeleteAllItems()` 后重建全部行，再恢复选中与 `keepTop`。带来的用户可见问题：

- 滚到列表底部查看历史任务时，每秒重建会把滚动位置/悬停重置，**2 秒 dwell 很难达成**；
- 即使任务列表内容（行、状态）没有变化，也在做全量销毁/重建，闪动且浪费。

## 2. 需求

### R1 仅当"行可见字段"变化时重建

- 计算快照签名：当前任务、children、pending、history、historyChildren 的
  `taskId / status / reportKey / targetId / priority / createdAt / parentTaskId`
  （含顺序）。
- 签名与上次相同 → **跳过**列表销毁/重建，保留行、滚动位置、选中、悬停与已打开浮层；
  仍更新顶部当前任务标签与按钮可用状态。
- 签名变化（状态转换、任务入队/出队、完成记录增删、子行变化等）→ 正常重建。

### R2 进度不算行字段

- `progressCurrent/progressTotal/progressMessage` 只影响列表上方的当前任务标签，
  不影响任何列；因此**不进入签名**，运行中任务的每秒进度不会触发列表重建。

### R3 重建期间的伪事件

- `refreshNow` 重建期间（`rebuilding_`）收到的 `wxEVT_MOTION` / `wxEVT_LEAVE_WINDOW`
  属于控件内部噪声，直接忽略，不得取消 dwell 或隐藏浮层。
- 选中事件在重建期间也忽略（沿用 `rebuilding_`），避免每秒重启 2 s 计时。

## 3. 边界

| # | 场景 | 期望 |
|---|------|------|
| E1 | 空闲、无新任务/状态变化 | 不重建；滚动位置保持 |
| E2 | 运行中任务进度每秒变化 | 不重建（仅顶部标签更新） |
| E3 | 任务状态 PENDING→RUNNING→终态 | 重建（状态列变化） |
| E4 | 完成任务入账 / 清理 / 移除 | 重建 |
| E5 | 子任务行状态变化 | 重建 |
| E6 | 签名不变但按钮状态需变化 | 跳过重建但调用 `updateButtonStates` |
| E7 | 重建期间收到 motion/leave | 忽略，不取消 dwell |

## 4. 验收

| AC | 内容 | 验证 |
|----|------|------|
| AC-1 | 空闲时连续 2 次 refresh 不触发 `DeleteAllItems`（滚动与选中保持） | `UI_AUTOTASKREPORT`（dwell 用例在底部行稳定通过） |
| AC-2 | 任务状态变化后行照常更新 | `UI_TASKLEDGER` / `UI_AUTOTASKREPORT` |
| AC-3 | 运行中进度变化不重建（顶部标签仍更新） | 既有 UI 套件 + 代码审查 |
| AC-4 | 选中 + 2 s 悬停在下滚列表上可稳定达成 | `UI_AUTOTASKREPORT` 连跑 6 次 + 完整 UI |

## 5. 实现

- `TaskMonitorPanel`：`lastListSignature_`、`listBuilt_`；文件内 `listSignature(snapshot)`。
- `refreshNow`：更新当前任务标签后计算签名；`listBuilt_ && 相同` → `updateButtonStates`
  并提前返回；否则重建，结束时记录签名并置 `listBuilt_ = true`。
- `onListMotion` / `onListLeave`：`rebuilding_` 时直接 `event.Skip()`。
- 测试：`UI_AUTOTASKREPORT` dwell 用例在循环内恢复窗口/选中，验证底部行可达成 2 s。

验证（2026-12-02）：`UI_AUTOTASKREPORT` 连跑 6 次全绿；完整 UI 18/18；非 UI 70/70。
