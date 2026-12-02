# Plan 2026-12-02 任务报告浮层：选中 + 悬停 2 秒 实现计划 v1.0

- **日期**: 2026-12-02
- **类型**: plan
- **来源 Spec**: `docs/specs/2026-12-02-Spec-TaskReportHoverDwell-v1.0.md`
- **模块**: `TaskMonitorPanel`、`tests/ui/TestAutoTaskReport.cpp`、`tests/ui/TestTaskReportHover.cpp`

## P1 面板状态（`TaskMonitorPanel.h`）

- 新增：`wxTimer* dwellTimer_`、`std::string dwellKey_`、`long dwellRow_`、`wxPoint dwellPos_`、
  `long lastHitRow_`、`std::string selectedKey_`、`bool rebuilding_`。
- 新增方法：`onDwellTimer`、`armDwell`、`cancelDwell`、`onRowMouseDown`、`preparePopupContent`。

## P2 触发逻辑（`TaskMonitorPanel.cpp`）

1. 构造：`new wxTimer(this, kDwellTimerId)` + `Bind(wxEVT_TIMER, ...)`；
   `pendingList_->Bind(wxEVT_LEFT_DOWN, onRowMouseDown)`。
2. `onListMotion`：命中可悬停行 → 若与上次行/键不同，取消旧计时、隐藏旧浮层、
   记录 `lastHitRow_`；仅当 `selectedRow_ == hit` 时 `armDwell`。同键继续悬停只刷新锚点。
3. `onRowMouseDown`：命中可悬停行 → 立即置 `selectedRow_/selectedKey_/lastHitRow_` 并
   `armDwell`（避免选择事件与 1 s 重建竞争）；`event.Skip()` 保留 wx 选择行为。
4. `onItemSelected`：`rebuilding_` 时忽略；DESELECT 清空选中键并取消计时；SELECT 记录
   `selectedKey_`，若指针已在该行则 `armDwell`。
5. `refreshNow`：`rebuilding_ = true` 包住删除/恢复；按 `selectedKey_` 恢复选中；
   按 `dwellKey_` 重新定位 `dwellRow_/lastHitRow_`，行消失则 `cancelDwell`；结束时复位
   `rebuilding_`。
6. `onDwellTimer`（2 s 一次性）：按报告键定位行，校验 `selectedRow_ == row`、
   `lastHitRow_ == row`、未抑制、报告可取；通过则 `showReportPopup`，否则 `cancelDwell`。
7. `preparePopupContent`：子行 `findTaskReport`；父行 `composePopupContent`（沿用组合规则）。

## P3 测试

- `tests/ui/TestAutoTaskReport.cpp`
  - 新增 `clickRow`（确保选中：`listRowCenterScreen` + 点击 + `LVM_GETITEMSTATE` 轮询重试）。
  - `hoverRowForPopup` 先点击选中再悬停，等待 ≥2 s（轮询 10 s）。
  - 新增用例 “Report popup needs a selected row and a 2 s dwell”：
    未选中悬停 3.5 s 不弹 → 选中后 <2 s 不弹 → 继续悬停弹。
- `tests/ui/TestTaskReportHover.cpp`：悬停前点击选中该已完成行。

## P4 门禁与文档

- `cmake --build --preset debug --parallel 6`；`ctest -R "^UI_"`；`ctest -E "UI_"`。
- 登记本 Spec/Plan 到 `docs/INDEX.md` 与 `docs/plans/project-plans-tracker.md`。

## 风险

| 风险 | 缓解 |
|------|------|
| 1 s 重建与点击竞争导致选中丢失 | `selectedKey_` 按报告键恢复 + `rebuilding_` 屏蔽重建事件 |
| 重建导致计时被反复重启 | 计时键为报告键；重建只重新定位行，不取消 |
| 跨进程点击不可靠（UI 测试） | 点击后轮询 `LVM_GETITEMSTATE`，最多重试 4 次；产品侧点击即计时 |
| 点击浮层外关闭后重开 | 沿用 `suppressHoverId_`，计时在抑制时取消 |
