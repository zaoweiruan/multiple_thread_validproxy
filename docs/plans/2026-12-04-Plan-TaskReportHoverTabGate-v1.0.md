# Plan 2026-12-04 任务报告浮层门禁（任务页 + 选中 + 窗口 2 秒） v1.0

- **日期**: 2026-12-04
- **类型**: plan
- **来源 Spec**: `docs/specs/2026-12-04-Spec-TaskReportHoverTabGate-v1.0.md`
- **模块**: `TaskMonitorPanel`、`tests/ui/TestAutoTaskReport.cpp`、`tests/ui/TestTaskReportHover.cpp`

## P1 任务页门禁

- `TaskMonitorPanel.h`：`setActive` 改为声明；新增 `bool reportPopupAllowed() const;`。
- `TaskMonitorPanel.cpp`：
  - `setActive(false)` → `cancelDwell()`、`lastHitRow_=-1`、`hideReportPopup()`；
  - `reportPopupAllowed() = active_ && IsShown()`（不用 `IsShownOnScreen`）；
  - `onDwellTimer` / `showReportPopup` 首行校验 `reportPopupAllowed()`。

## P2 窗口级 2 秒计时

- `onListMotion` / 新增 `onPanelMotion`：
  - 只看选中行（`selectedRow_` + `selectedKey_`），不要求命中该行；
  - 面板空白/按钮上的 motion 也 arm；
  - 选中无效/不可悬停 → 取消并隐藏。
- `onDwellTimer`：
  - 重新按 `selectedKey_` 解析行；
  - 要求 `dwellKey_ == selectedKey_`、`selectedRow_` 有效；
  - 去掉 `lastHitRow_ == row` 限制（窗口内移动不重置）。
- `onListLeave`：窗口矩形改为 `TaskMonitorPanel` 面板矩形；仍在面板/浮层内则保留。
- 选中事件：先 `cancelDwell()+hideReportPopup()`，新行重新开始 2 s。

## P3 UI 用例

- `TestAutoTaskReport` dwell 用例新增：
  1. 弹出后切「日志」→ 1.2 s 内关闭；隐藏 2.5 s 不重弹；
  2. 切回「任务」→ 700 ms 不弹；重新 2 s 后弹出；
  3. 点击另一行 → 旧浮层立即消失。
- `TestTaskReportHover`：
  - 恢复窗口后重新点「任务」页；
  - 轮询确认 `isRowSelected` 后再 hover；
  - 等待期间保持选中并重复 motion（防刷新取消计时）；
  - 使用 `pickListRowPoint` 避开浮窗遮挡。
- `tests/ui/framework/ListView.h`：`pickListRowPoint` 只在 `WindowFromPoint` 命中列表本身/子窗口时取点。

## P3b 前台 / 覆盖门禁（2026-12-07）

- `taskPanelIsTopmost()`：`active_ && IsShown()` + 顶层未最小化 + `GetForegroundWindow` 根窗口为本应用。
- `onDwellTimer`：`WindowFromPoint(dwellPos_)` 若落在其他顶层窗口 → 取消（覆盖 always-on-top）。
- `refreshNow`：浮层显示中失去前台 → 隐藏。
- 测试：`TestMain` 最小化控制台；`restoreFrame` / 轮询用 `AttachThreadInput` 抢前台；悬停连跑 3 次。

## P4 门禁

```powershell
cmake --build --preset debug --parallel 6
ctest --test-dir build-msvcrt-win32-debug -R "UI_TASKREPORTHOVER|UI_AUTOTASKREPORT"   # 连跑
ctest --test-dir build-msvcrt-win32-debug -R "^UI_"
scripts\build-and-test.bat
cmake --preset release && cmake --build --preset release --parallel 6
scripts\package-win7-release.ps1
```

- 登记 `docs/INDEX.md` 与 tracker。
- 不发布 Release。

## 风险

| 风险 | 缓解 |
|------|------|
| 使用 `IsShownOnScreen` 在锁定/无输入桌面误判隐藏 | 统一用 `active_ && IsShown()`；UI 测试实测 |
| 1 s 刷新重建导致选中键丢失 | 既有签名去重 + `selectedKey_` 恢复；测试重复点击/motion |
| 窗口内移动导致计时被误取消 | `onListLeave` 改为面板矩形；面板 motion 重新 arm |
| 切页后旧浮层残留 | `setActive(false)` 立即隐藏 |
| 测试依赖鼠标合成事件 | `pickListRowPoint` + 有界轮询；连续 5 次回归 |
