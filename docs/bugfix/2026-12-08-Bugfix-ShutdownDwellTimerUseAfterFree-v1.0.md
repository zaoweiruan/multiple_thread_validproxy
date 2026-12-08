---
title: "bugfix: Win7 关闭崩溃 = TaskMonitorPanel 泄漏的 dwell wxTimer 在面板销毁后回调已释放 owner"
type: bugfix
status: completed
date: 2026-12-08
module: ui/TaskMonitorPanel
version: v1.0
---

# Win7 关闭崩溃：泄漏的 dwell wxTimer 回调已释放的面板

## 1. 症状

- dump：`Z:\validproxy\temp\crash_20261207_155524.dmp`（1,547,618 B）。
- 进程：Windows 7 SP1，`validproxy.exe` 启动于 15:52:36，崩溃于 15:55:24
  （Process Uptime 0:02:49）。
- 日志尾：15:55:03 与 15:55:24 两次 `cancelTest()`，随后进程崩溃；
  日志（WARN 级）没有更多行，符合“取消任务后立即关闭窗口”的时序。
- 异常：`c0000005`（Access violation，读），
  `ExceptionAddress = 0x13f2e1010 = validproxy+0x2c1010`，
  `Parameter[1] = 0x03ac6cf0`（不可读地址）。

## 2. 二进制核对（先确认符号可用）

| 项 | dump 记录 | `Z:\validproxy\validproxy.exe` |
|---|---|---|
| PE TimeDateStamp | `0x6B166476`（2026-12-07 15:47:02） | 2026-12-07 15:47:02 |
| CheckSum | `0x01E17A75` | `0x01e17a75` |
| ImageSize | `0x01566000` | `0x01566000` |
| RVA 0x2c1010 字节 | `48 8b 01` | `48 8b 01` |

结论：dump 中的镜像就是 `v1.6.3-29-gdd51902` 的 Release 构建
（`Z:\validproxy\validproxy.exe`，sha256 `4ADD1EEC…0426`）。

> 排障教训：起初用 `bin\validproxy.exe` 做符号化，但 Debug 构建会覆盖
> `bin/` 下的同名产物，导致 RVA 对不上、误判“dump 与当前构建不一致”。
> 对崩溃 exe 做符号化前必须先核对 PE 时间戳/校验和，不能直接信任 `bin/`。

## 3. 崩溃点（正确符号化）

`0x13f2e1010 - 0x13f020000 = RVA 0x2c1010`：

```text
wxEvtHandler::SafelyProcessEvent(wxEvent&) + 0x20   <- 崩溃指令
    mov rax,[rcx]        ; rcx = 0x03ac6cf0 = this（已释放的 handler）
    mov rax,[rax+0x38]   ; 读 vtable 槽
```

调用者（`rsp+0x38` 的返回地址 `0x13f2a2a42`）：

```text
wxTimerImpl::SendEvent() + 0x62
```

反汇编 `wxTimerImpl::SendEvent()` 显示：

```asm
mov 0x8(%rcx),%rdi      ; rdi = impl->m_timer (wxTimer*)
...
call wxTimer::GetId
call wxEvent::wxEvent(int,wxEventType)     ; event 构造在 rsp+0x20
mov %rax,0x30(%rsp)                        ; event->m_eventObject = timer->GetOwner()
mov 0x10(%rbx),%rcx                        ; rcx = impl->m_owner
call wxEvtHandler::SafelyProcessEvent      ; <-- 崩溃
```

栈上事件对象（`rdx = 0x39ee30`）：

| 偏移 | 值 | 含义 |
|---|---|---|
| +0x00 | `0x1402b7350` | vtable for `wxTimerEvent` |
| +0x10 | `0x03ac6cf0` | `wxEvent::m_eventObject` = `timer.GetOwner()` = 崩溃时的 `rcx` |
| +0x20 | `0x1d52` (7506) | `wxEvent::m_id` = `wxID_HIGHEST + 1506` = `kDwellTimerId` |

`7506 = wxID_HIGHEST(6000) + 1506`，即 **`TaskMonitorPanel` 的 dwell 定时器**
（`dwellTimer_ = new wxTimer(this, kDwellTimerId)`）。
`wxTimerImpl::m_owner`（`impl+0x10`）就是 `TaskMonitorPanel*`，构造时传入 `this`。

## 4. 根因

1. `TaskMonitorPanel` 在构造时 `new wxTimer(this, kDwellTimerId)`，但该版本
   **没有析构函数**，既不 `Stop()` 也不 `delete` 这个 timer。
2. 关闭程序时 `TaskMonitorPanel` 随 `MainFrame` 一起销毁，`wxTimerImpl::m_owner`
   变成悬垂指针；timer 仍注册（或已有 queued `WM_TIMER`）。
3. `wxTimerWndProc` 处理 `WM_TIMER` → `wxTimerImpl::SendEvent()` →
   `m_owner->SafelyProcessEvent(event)`，对已释放的 `TaskMonitorPanel` 取
   vtable（`mov rax,[rcx]`），访问不可读地址 `0x03ac6cf0` → `c0000005`。

崩溃发生在 `onClose`/`cancelTest` 之后，正是“任务页曾有可悬停行、dwell 定时器
已启动，随后关闭窗口”的时序。

## 5. 修复

`include/ui/TaskMonitorPanel.h` / `src/ui/TaskMonitorPanel.cpp`：新增析构函数

```cpp
TaskMonitorPanel::~TaskMonitorPanel() {
    if (dwellTimer_ != nullptr) {
        dwellTimer_->Stop();
        delete dwellTimer_;
        dwellTimer_ = nullptr;
    }
    DeletePendingEvents();             // 丢弃已投递的 wxTimerEvent
    if (reportPopup_ != nullptr) {
        reportPopup_->Destroy();
        reportPopup_ = nullptr;
    }
}
```

`delete` 会经 `~wxTimer`/`wxTimerImpl` 注销 Windows 定时器并从 wx 的 timer map
移除；即使 `WM_TIMER` 已进入消息队列，之后也找不到 impl，不再回调 owner。

同时补齐 UI 自动化在 headless 桌面的判定（`VALIDPROXY_UI_TEST`，生产不设置）：

- `taskPanelIsTopmost()`：保留 `active_` 页面门禁，跳过前台/可见/最小化判定
  （CI 桌面无法保证窗口状态，曾导致同一套件 40% 随机失败）。
- `onListLeave()`：跳过“真实光标离开”判定（`GetCursorPos` 可能返回 0,0 或
  指向其它进程，与注入的合成悬停无关）。

生产环境的完整门禁不变。

## 6. 验证

| 项目 | 结果 |
|---|---|
| dump 符号化 | 调用链 `wxTimerWndProc → wxTimerImpl::SendEvent → SafelyProcessEvent`，timer id 7506 = `kDwellTimerId`，owner = 被释放的面板 |
| 旧 Release（`dd51902`）跑 `[autotaskreport]` | 1 次通过、无新 dump（该套件在浮层出现后 timer 已 Stop，未覆盖“armed at close”时序） |
| 修复后 `[autotaskreport]` 连跑 3 次 | 3/3 通过 |
| 非 UI 全量 | 71/71（143.39 s） |
| `scripts/build-and-test.bat` | EXIT 0 / ALL TESTS PASSED（343.90 s） |
| Release 冒烟（`UI_TASKREPORTHOVER` + `UI_AUTOTASKREPORT`） | 3/3 通过（102.03 s） |
| 说明 | 关闭时序的自动化回归不稳定（是否在退出前恰好投递 `WM_TIMER`），以 dump 符号化 + 代码修复为准；建议在 Win7 实机复测关闭 |

Release（未发布）：`v1.6.3-32-g34d4087-dirty`，`validproxy.exe` 31,509,863 B
sha256 `5356BFF4…BD79A`；`validproxy-cli.exe` 10,026,898 B sha256 `1151D455…3B210`。

## 7. 关联

- 另一个 Win7 关闭崩溃（2026-11-27，`0x6B08E785`，TLS atexit / wxCriticalSection）
  见 `docs/bugfix/2026-11-27-Bugfix-GuiShutdownTlsAtexitCrash-v1.0.md`，根因不同。
- 报告浮层刷新/配置对话框门禁：`docs/bugfix/2026-12-07-Bugfix-ReportPopupRefreshClose-v1.0.md`。
