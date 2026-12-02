# Plan 2026-12-02 任务列表刷新去抖 实现计划 v1.0

- **日期**: 2026-12-02
- **类型**: plan
- **来源 Spec**: `docs/specs/2026-12-02-Spec-TaskMonitorRefreshDedup-v1.0.md`
- **模块**: `TaskMonitorPanel`、`tests/ui/TestAutoTaskReport.cpp`

## P1 签名与跳过重建

- `TaskMonitorPanel.h`：新增 `std::string lastListSignature_; bool listBuilt_{false};`。
- `TaskMonitorPanel.cpp`：匿名命名空间新增 `appendRowSignature()` / `listSignature()`，
  覆盖 `current/children/pending/history/historyChildren` 的
  `taskId|status|reportKey|targetId|priority|createdAt|parentTaskId`（含顺序），
  **不含进度计数器**。
- `refreshNow()`：更新顶部标签后计算签名；若 `listBuilt_ && sig == lastListSignature_`
  → `updateButtonStates(snap)` 后提前返回；否则执行原重建，末尾保存签名并置 `listBuilt_`。

## P2 重建期间伪事件

- `onListMotion` / `onListLeave` 首行：`if (rebuilding_) { event.Skip(); return; }`。

## P3 测试

- `UI_AUTOTASKREPORT` dwell 用例的等待循环中：窗口最小化则 `restoreFrame`；
  选中丢失则 `clickRow` 重新选中，再悬停；覆盖底部行 2 s 可达性。
- 既有 `UI_TASKLEDGER`（状态变化必须重建）与完整 UI 套件回归。

## P4 门禁

- `cmake --build --preset debug --parallel 6`
- `ctest -R "^UI_"`（18/18）与 `ctest -E "UI_"`（70/70）
- 登记 Spec/Plan 到 `docs/INDEX.md` 与 tracker。

## 风险

| 风险 | 缓解 |
|------|------|
| 签名漏字段导致行不更新 | 只纳入实际渲染字段；状态/ID/顺序均覆盖；`UI_TASKLEDGER` 校验完成行出现 |
| 跳过重建后浮层悬停失效 | 跳过时行索引不变，dwell/浮层无需重定位 |
| 运行中进度不重建导致看不到进度 | 顶部 `currentInfo_` 每秒仍更新（进度不在行内） |
