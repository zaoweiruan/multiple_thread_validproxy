# Bugfix 2026-12-07 主界面定时刷新关闭任务报告浮层 v1.0

- **文档编号**: `2026-12-07-Bugfix-ReportPopupRefreshClose`
- **类型**: bugfix
- **模块**: `TaskMonitorPanel`
- **日期**: 2026-12-07
- **状态**: 📝 fixed（验证见 §4）
- **关联**: `docs/specs/2026-12-04-Spec-TaskReportHoverTabGate-v1.0.md`

## 1. 现象

任务报告浮层弹出后，主界面每秒一次的任务列表刷新会把它关掉；用户必须一直保持鼠标不动也只能看到约 1 秒。

## 2. 根因

上一轮新增的前台看门狗在 `refreshNow()` 中执行：

```cpp
if (reportPopup_ && reportPopup_->IsShown() && !reportPopupAllowed())
    hideReportPopup();
```

而 `taskPanelIsTopmost()` 要求 `GetForegroundWindow()` 的根窗口**必须等于主窗口 HWND**。但：

- 报告浮层 `wxPopupTransientWindow`（`wxPU_CONTAINS_CONTROLS`）本身是独立顶层窗口，且可获得焦点 → 前台根窗口是浮层，不是主窗口；
- 独立代理悬浮窗 `StandaloneFloatingWidget` 也是同进程的独立顶层窗口，获得前台时同样不等于主窗口。

于是 1 秒刷新把“浮层/悬浮窗在前台”误判为“其他应用覆盖”，关闭了自己刚弹出的浮层。无前台窗口的 headless/锁定桌面（`GetForegroundWindow()==nullptr`）也会被一律判 false。

## 3. 修复

- `taskPanelIsTopmost()`：
  - 前台窗口属于**本进程任意顶层窗口**（主窗口、报告浮层、独立代理悬浮窗）均视为本应用在前台；
  - `GetForegroundWindow()==nullptr` 时不直接拒绝，改为依赖 `probePointCovered()` 做覆盖判断。
- `probePointCovered()`：按 `dwellPos_` 的屏幕坐标 `WindowFromPoint`；**排除报告浮层自身**；若命中其他顶层窗口则视为被覆盖。
- `refreshNow()`：仅在 `probePointCovered(dwellPos_)` 为真时隐藏浮层；浮层自身在前台/覆盖列表时不再误关。
- `onDwellTimer()`：同样用 `probePointCovered()`，拦截 always-on-top 覆盖。

## 3.1 后续：配置对话框被报告浮层遮挡

同一根因的另一表现（业主截图 2026-12-07）：配置编辑器是**本进程的另一个顶层窗口**（`wxDialog`），打开后任务列表被它覆盖，但门禁把“同进程任意顶层窗口在前台”都视为本应用在前台，于是报告浮层仍弹在配置窗口上。

修复：前台判定只接受两类根窗口——**主窗口**，或**报告浮层自身**（用户正在阅读时）。配置对话框、独立代理悬浮窗等其它本应用顶层窗口在前台时一律视为“任务窗口不在顶层”，不弹并关闭已打开的浮层。UI 测试通过 `VALIDPROXY_UI_TEST=1` 仅跳过前台条件，其余门禁不变。

## 4. 验证

| 项目 | 结果 |
|------|------|
| `UI_TASKREPORTHOVER`（新增“浮层跨 2.5 s 刷新仍可见”） | 连续 3 次通过 |
| `UI_AUTOTASKREPORT` | 连续 3 次通过 |
| 完整 UI | **18/18 passed** |
| `scripts/build-and-test.bat` | **EXIT 0 / ALL TESTS PASSED**（246.20 s） |

新增断言：浮层弹出后 `Sleep(2500)`，`findReportPopup` 仍非空且 `IsWindowVisible` 为真——直接覆盖“定时刷新关闭浮层”的回归。
