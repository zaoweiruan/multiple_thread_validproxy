# Spec 2026-12-04 任务报告浮层门禁：任务页 + 记录选中 + 窗口停留 2 秒 v1.0

- **文档编号**: `2026-12-04-Spec-TaskReportHoverTabGate`
- **类型**: spec
- **模块**: `TaskMonitorPanel` / `MainFrame`（底部任务页）
- **日期**: 2026-12-04
- **状态**: 📝 implemented（验证见 §5；2026-12-07 追加前台/覆盖门禁，见 §6；2026-12-08 追加跨窗口交互关闭，见 §7）
- **关联**:
  - `docs/specs/2026-12-02-Spec-TaskReportHoverDwell-v1.0.md`（选中 + 2 s 悬停）
  - `docs/specs/2026-11-24-Spec-TaskReportHover-v1.0.md`（报告浮层原始设计）

## 1. 问题

原实现只校验“行选中 + 2 s dwell”，没有校验底部监控页是否为「任务」。观察到：

- 切到「任务进度」/「日志」后，`TaskMonitorPanel` 被 `Show(false)`，但 `setActive()` 只保存 `active_`，dwell 计时器和浮层完全不看它；
- 计时到点仍会创建顶层 `wxPopupTransientWindow`，页面隐藏时也可能弹出；
- 已打开的浮层在切页后不会自动关闭；
- 选中行变化时旧浮层可能残留到 1 s 刷新。

业主口径（2026-12-04）：**「任务」页选定 + 任务列表记录选定 + 在窗口停留 2 秒**，三条件同时满足才弹；任何一项变化或不满足都不能弹。

## 2. 需求

### R1 任务页门禁

- `MainFrame::switchBottomView(index)` 调用 `TaskMonitorPanel::setActive(index == 0)`。
- `active_ == false` 时：
  - 立即 `cancelDwell()`；
  - 立即 `hideReportPopup()`；
  - 后续 motion/leave/click 不得重新 arm；
  - 已排队的 dwell 到时也不得创建浮层。
- `reportPopupAllowed()` 的唯一判据：`active_ && IsShown()`。
  - 不使用 `IsShownOnScreen()`：该 API 在锁定/RDP/无输入桌面下对“可见窗口”也返回 false，会让测试中的合成 motion 自我取消（实测）。

### R2 记录选中门禁

- `selectedRow_` 必须有效（`0 <= selectedRow_ < pendingIds_.size()`），且 `selectedKey_` 非空、`rowKinds_`/`rowReportKeys_` 与 `pendingIds_` 对齐。
- 任何选中变化（`wxEVT_LIST_ITEM_SELECTED` / `DESELECTED`）：
  - 立即 `cancelDwell()` + `hideReportPopup()`；
  - 新选中行若在指针下，重新开始完整 2 s（不继承旧计时）。
- 行类型必须是 `RowFinished` / `RowChild` / `RowCurrent` 之一，且该行有报告。

### R3 窗口停留 2 秒

- dwell 归属**当前选中行**，不要求指针停在该行上；指针在 `TaskMonitorPanel` 窗口内（列表、按钮、空白）持续 2 s 即可。
- 2 s 为连续停留：
  - 指针离开任务面板（`onListLeave` 判定不在面板/浮层矩形内）→ `cancelDwell()` + `hideReportPopup()`；
  - 切页、选中变化、行被重建且选中键消失 → 取消；
  - 1 s 列表刷新若签名不变（既有去重）不得重置计时；重建后按 `selectedKey_` 恢复行索引。
- 到时再次校验：`active_ && IsShown()`、`dwellKey_ == selectedKey_`、选中行有效且可悬停、报告可取；任一失败 → 不弹。
- 浮层锚点仍取选中行的行矩形。

### R4 失效关闭

- 浮层已显示时：
  - 切页 → `setActive(false)` 立即关闭；
  - 选中变化 → 立即关闭；
  - 指针离开窗口/浮层 → 关闭；
  - 点击浮层外 → 既有 `suppressHoverId_` 关闭并抑制同一行立即重开。
- 回到「任务」页不会立即弹出；必须重新满足 2 s。

## 3. 边界

| # | 场景 | 期望 |
|---|------|------|
| E1 | 未选中行，悬停 3.5 s | 不弹 |
| E2 | 选中后 <2 s | 不弹 |
| E3 | 选中 + 窗口内 2 s | 弹出 |
| E4 | 计时中切到「任务进度」/「日志」 | 不弹；浮层（若已开）关闭 |
| E5 | 切回「任务」后立即查看 | 不弹；需重新 2 s |
| E6 | 浮层打开时切换选中行 | 旧浮层立即关闭 |
| E7 | 指针从列表移到面板空白/按钮 | 仍视为窗口内，计时继续 |
| E8 | 指针离开任务面板 | 取消计时/关闭 |
| E9 | 1 s 刷新但行签名不变 | 不重置计时 |
| E10 | 选中行离开历史列表 | 取消计时/关闭 |
| E11 | 无报告/占位行/待执行行 | 不弹 |
| E12 | 任务列表被其他应用窗口覆盖（本应用失去前台） | 不弹；已打开浮层在 1 s 刷新内关闭 |
| E13 | 前台仍是本应用，但列表被 always-on-top 窗口覆盖 | 不弹 |
| E14 | 配置编辑器（同进程 `wxDialog`）在前台并覆盖任务列表 | 不弹；已打开浮层在 1 s 刷新内关闭（2026-12-07 业主截图） |
| E15 | 浮层打开时点击订阅列表/代理列表的任一行 | 浮层立即关闭（`wxEVT_LIST_ITEM_SELECTED` 等） |
| E16 | 浮层打开时打开菜单或执行菜单命令 | 浮层立即关闭（`wxEVT_MENU_OPEN` / `wxEVT_MENU`） |
| E17 | 浮层打开时点击工具栏/按钮、输入搜索框、激活其它窗口 | 浮层立即关闭（`wxEVT_TOOL`/`wxEVT_BUTTON`/`wxEVT_TEXT`/`wxEVT_ACTIVATE`） |
| E18 | 在浮层内部滚动/选择文本 | 浮层保持打开（白名单 popup 及其子控件） |
| E19 | 浮层打开时选中记录在列表中部 | 浮层底边在记录上边之上（间隙 6 px），不遮挡记录 |
| E20 | 记录靠近屏幕顶部、上方放不下 | 浮层改放到记录下方；仍不得与记录矩形相交 |

## 4. 实现

- `TaskMonitorPanel::setActive(bool)`：从内联 setter 改为实现；失活时取消 dwell、清 `lastHitRow_`、隐藏浮层。
- 新增 `reportPopupAllowed()`：`active_ && IsShown()`。
- `onListMotion`/`onPanelMotion`：不再要求悬停命中该行；按 `selectedRow_`/`selectedKey_` arm dwell；面板 motion 覆盖窗口空白区。
- `onDwellTimer`：到时重新解析 `selectedKey_`，要求 `dwellKey_ == selectedKey_`、选中行有效、类型可悬停、报告存在；不满足则取消。
- `onListLeave`：按**任务面板矩形**（而非仅列表矩形）判断是否仍在窗口内；仍在则保留计时/浮层。
- 选中事件：任何选中变化先取消计时并关闭旧浮层，再按新选中行重新开始。
- `showReportPopup`：创建前再次校验 `reportPopupAllowed()`。

## 5. 验证

| 项目 | 结果 |
|------|------|
| `UI_TASKREPORTHOVER` | 前台门禁后连续 3 次通过（含切页/选中变化窗口） |
| `UI_AUTOTASKREPORT`（dwell 用例） | 连续 3 次通过；新增切页断言 |
| 完整 UI | **18/18 passed** |
| `scripts/build-and-test.bat` | **EXIT 0 / ALL TESTS PASSED**（246.20 s） |
| 非 UI | **71/71 passed**（122.01 s，最终代码） |
| Release | `validproxy.exe` 31,508,769 B `4ADD1EEC…0426`；`validproxy-cli.exe` 10,025,750 B `094CA4FB…E5EF`；`package-win7-release.ps1` EXIT 0 |
| Release 冒烟 | 悬停/自动任务报告 2/2；服务/解析/菜单 3/3（均通过） |

版本：`v1.6.3-29-gdd51902-dirty`（`Git commit: dd51902`；`-dirty` 仅因既有的未提交 `bin/config.json`）。前台门禁为后续提交，Release 将在最终提交后重建。

## 6. 2026-12-07 追加：前台 / 覆盖门禁

- `taskPanelIsTopmost()`：
  - `active_ && IsShown()`；
  - 顶层窗口未最小化/隐藏；
  - `GetForegroundWindow()` 的根窗口必须是本应用主窗口。
- `onDwellTimer`：到时再用 `WindowFromPoint(dwellPos_)` 检查列表探测点；若被其他顶层窗口覆盖（包括 always-on-top）→ 取消。
- `refreshNow()`：浮层已显示但 `probePointCovered(dwellPos_)` 为真（列表被其他顶层窗口覆盖）→ 隐藏；重新满足条件后仍需完整 2 s。
  - 浮层自身、独立代理悬浮窗均属于本进程，不得被当作“其他应用覆盖”（2026-12-07 修复：此前 1 s 刷新会关闭刚弹出的浮层，见 `docs/bugfix/2026-12-07-Bugfix-ReportPopupRefreshClose-v1.0.md`）。
  - `GetForegroundWindow()==nullptr` 的 headless/锁定桌面不直接拒绝，改由 `WindowFromPoint` 覆盖探测判定。
- UI 测试：`TestMain` 最小化测试控制台；`restoreFrame` / 悬停轮询用 `AttachThreadInput + SetForegroundWindow + BringWindowToTop` 确保被测应用前台，避免测试环境把“被覆盖”误判为产品缺陷。

新增/修改的 UI 断言：

- 弹出后切到「日志」→ 1.2 s 内浮层消失；隐藏 2.5 s 内不重弹；
- 切回「任务」→ 700 ms 内不弹；重新满 2 s 后弹出；
- 浮层打开时点击另一行 → 浮层立即消失；
- 浮层打开后等待 2.5 s（跨 2 次 1 s 刷新）→ 浮层仍可见（2026-12-07 回归）。

## 7. 2026-12-08 追加：跨窗口交互立即关闭

问题：浮层打开后，用户点击订阅列表、代理列表、菜单、工具栏、按钮或搜索框时，浮层不立即关闭，要等鼠标离开/1 s 刷新/换页。

实现：`TaskMonitorPanel` 继承 `wxEventFilter`，构造时 `wxEvtHandler::AddFilter(this)`、析构时 `RemoveFilter`。`FilterEvent()` 只在浮层可见时生效：

- 关闭事件：`wxEVT_LEFT/RIGHT/MIDDLE_DOWN`、`wxEVT_MENU`、`wxEVT_MENU_OPEN`、`wxEVT_TOOL`、`wxEVT_BUTTON`、`wxEVT_CHECKBOX`、`wxEVT_RADIOBUTTON`、`wxEVT_CHOICE`、`wxEVT_COMBOBOX`、`wxEVT_TEXT`、`wxEVT_LISTBOX(_DCLICK)`、`wxEVT_TREE_SEL_CHANGED`、`wxEVT_TREE_ITEM_ACTIVATED`、其它列表的 `wxEVT_LIST_ITEM_SELECTED/ACTIVATED`、其它顶层窗口的 `wxEVT_ACTIVATE`。
- 白名单：事件对象是浮层本身或其子控件（滚动/选择报告文本）时不关闭；任务列表自身的选中事件由既有 `selectedKey_` 逻辑处理（1 s 重建的程序化 `SetItemState` 不得误关）。
- `filterDismissing_` 防止 `hideReportPopup()` 内产生的重入事件再次触发。

UI 断言：在 `Click-away closes the popup...` 用例中，浮层打开时执行一次真实菜单命令（清洗），断言 2 s 内浮层与同名顶层窗口都消失；随后按显示 id 重新定位行并重新满 2 s 打开，继续原有 click-away/sticky 断言。

验证：

| 项目 | 结果 |
|---|---|
| `Click-away...` 新断言 | 单用例 3/3 通过 |
| `[taskreporthover]` | 2/2 通过 |
| `[autotaskreport]` | 套件 2/3；其中 1 次在“未选中悬停不弹”处 flaky，单用例 5/5 通过（按 DEV-PROCESS 分诊判 D 环境，不作为回归） |
| 非 UI | 71/71（114.52 s） |
| `scripts/build-and-test.bat` | EXIT 0 / ALL TESTS PASSED（316.14 s） |
| Release（未发布，按规则 7 不跑 Release UI） | `v1.6.3-36-g16d0202-dirty`；`validproxy.exe` 31,513,043 B `0C69C5B9…AEAF0`；`validproxy-cli.exe` 10,026,898 B `EF5B9B21…6618F` |

### 7.1 2026-12-09：位置改为记录上方

- 浮层底边 = 选定记录上边 - 6 px（`kPopupRowGap`）；水平左对齐记录并 clamp 到工作区。
- 工作区上方放不下时（记录靠顶 / 浮层较高），改放到记录下边 + 6 px；两种位置都不得与记录矩形相交。
- 位置使用 `pendingList_->GetItemRect(hoveredRow_, LVIR_BOUNDS)` → `ClientToScreen` 的真实记录矩形，不再用“光标 + 8 px”锚点。
- UI 断言：`UI_TASKREPORTHOVER` 读取 popup 与记录矩形的屏幕坐标，要求 `popup.bottom <= row.top`（连跑 3/3）。
