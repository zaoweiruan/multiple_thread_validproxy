---
title: "Spec: validproxy GUI 全局单例（Global\\ 命名互斥体 + 唤起已有主窗口）"
type: spec
status: accepted
date: 2026-12-31
module: platform/single-instance
version: v1.0
---

# Spec — validproxy GUI 全局单例 v1.0

## 1. 目标

`validproxy.exe`（GUI）在整台机器（`Global\` 命名空间，跨会话/用户）内只允许一个实例运行。
重复启动时，新进程不进入启动流程（不加载配置、不访问网络、不打开数据库、不初始化日志），
而是恢复并前置已有主窗口后退出；`validproxy-cli.exe` 不受影响。

## 2. 输入

- 启动参数 `-c/--config <path>`（与现有 GUI 解析一致，单例判定不依赖配置）。
- 环境变量 `VALIDPROXY_INSTANCE_SCOPE`（仅测试隔离用）：非空时作为互斥体名称后缀；
  生产环境不设置，所有 GUI 共用同一默认名称。

## 3. 输出

- 首个实例：成功获取 `Global\Validproxy_Gui_SingleInstance[_<sanitized scope>]`
  命名互斥体并保持句柄到进程退出，随后按原流程启动。
- 重复实例：检测到 `ERROR_ALREADY_EXISTS`（或跨权限 `ERROR_ACCESS_DENIED`）后，
  在最多 5 秒内轮询查找主窗口（标题 `validproxy - Proxy Manager`）；找到则
  `ShowWindow` 恢复（隐藏/最小化时）并 `BringWindowToTop` + `SetForegroundWindow`，
  新进程退出码 `0`；不弹任何对话框。
- 若轮询期间原实例已退出导致窗口始终不存在，则再尝试获取一次互斥体，成功则按首个实例继续启动；
  否则退出 `0`。
- 互斥体创建发生非“已存在/拒绝访问”的意外失败时，退出码 `1`（拒绝启动，不破坏单例保证）。

## 4. 前置条件与边界

- 仅 Windows（MinGW/GCC 16.2 + MSVCRT），代码置于 `include/platform/`、`src/platform/`，
  不链接 wxWidgets，C++17 且禁用 `auto`。
- 仅约束 GUI 目标 `validproxy`；CLI 目标不接入该互斥体。
- UI 自动化测试框架 `tests/ui/framework/Application.cpp` 为子进程设置
  `VALIDPROXY_INSTANCE_SCOPE=uitest-<UITests PID>`，避免与用户正在运行的生产实例冲突，
  同时保证同一测试运行内派生实例共享同一互斥体，可验证单例行为。
- 不改主窗口标题 `validproxy - Proxy Manager`（现有 UI 测试依赖）。
- 不新增用户可见文案（重复启动静默唤起已有窗口；无弹框）。

## 5. 验收标准

- AC-1：`test_single_instance`（Google Test `TEST_F`）覆盖：首次获取成功、
  同名第二 guard 返回 AlreadyRunning、释放后可重新获取、名称构造函数对 scope 做安全清洗、
  空 scope 使用默认全局名。
- AC-2：`UI_SINGLEINSTANCE`（Catch2 UI 测试）验证：首个 GUI 正常启动后，
  最小化/隐藏主窗口，再启动第二个 `validproxy.exe`；第二进程在超时内以退出码 0 退出，
  首进程仍存活且主窗口恢复可见/非最小化，桌面仍只有一个该应用主窗口。
- AC-3：Debug 全量构建通过、新增测试通过、非 UI 全量 CTest 通过、Debug UI 套件通过（仅一次）。
- AC-4：Release 构建、打包校验、`validproxy-cli.exe -v` 通过；Release 后不跑 UI 自动化。
