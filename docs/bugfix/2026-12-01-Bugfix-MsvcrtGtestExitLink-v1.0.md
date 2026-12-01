# Bugfix 2026-12-01 msvcrt-win32 下 gtest 目标链接失败（`__imp__Exit` / `__imp_quick_exit`）

- **文档编号**: `2026-12-01-Bugfix-MsvcrtGtestExitLink`
- **类型**: bugfix
- **模块**: 构建 / `src/platform/pthread_win32_shim.cpp` / `CMakeLists.txt`
- **日期**: 2026-12-01
- **状态**: ✅ 已修复（构建与测试证据见下）

## 1. 症状

默认工具链 `msvcrt-win32`（MinGW-Builds GCC 16.2 / win32 threads / MSVCRT）下，**所有 gtest 目标**链接失败：

```text
libmingw32.a(lib64_libmingw32_a-ucrt_exit_wrappers.o):ucrt_exit_wrappers.c:
  undefined reference to `__imp__Exit'
libmingw32.a(lib64_libmingw32_a-ucrt_exit_wrappers.o):ucrt_exit_wrappers.c:
  undefined reference to `__imp_quick_exit'
```

连既有目标（`test_task_report_service`、`test_autotask` 等）都无法链接，与业务代码无关。

## 2. 根因

- `gtest` 的 death-test 代码调用 `_Exit()`（`nm libgtest.a` → `U _Exit`）。
- 本工具链的 `libmingw32.a` 只在 **`ucrt_exit_wrappers.o`** 里提供 `_Exit`/`quick_exit`，而该对象把两者实现为对 `__imp__Exit` / `__imp_quick_exit` 的调用——这两个符号只存在于 UCRT 导入库。
- MSVCRT 构建没有 `libucrt`，于是该对象一旦被拉入就必然缺符号。
- 另：`test_autotask` 等目标同时链接 `Threads::Threads`（`libpthread.dll.a`）与全局 `libvp_pthread_shim.a`，两边都定义 `pthread_mutex_*` → 多重定义。

## 3. 修复

1. `src/platform/pthread_win32_shim.cpp`（仅 msvcrt-win32 编译）新增 msvcrt 版 `_Exit`：

   ```cpp
   void _Exit(int code) { _exit(code); }   // extern "C"
   ```

   链接器在 shim 对象里已能找到 `_Exit`，不再拉取 `ucrt_exit_wrappers.o`。

2. `CMakeLists.txt`：给所有 `test_*`/`UITests` 目标在 `msvcrt-win32` 下追加
   `-Wl,--allow-multiple-definition`（与 `test_autotask`、`UITests` 既有做法一致），
   使 shim 的惰性初始化实现优先于 `libpthread.dll.a` 的同名桩。

## 4. 验证

- `cmake --build build-msvcrt-win32-debug --parallel 6` → 全目标链接成功（含 GUI/CLI/全部测试）。
- `ctest --test-dir build-msvcrt-win32-debug -E "UI_"` → **70/70 通过**（140.09 s），
  含 `TaskAutoStepReportsTest`、`TaskReportServiceTest`、`TaskQueueFinishedTest`、
  `PendingVisibilityTest`、`AutoTaskRunFixture` 等。
- UI 套件在本机仍以 `0xC0000374` 崩溃（既有 `UI_TASKREPORTHOVER` 同样崩溃），
  属独立环境问题，未归因于本修复。

## 5. 影响与风险

- `_Exit` 只被 gtest death test 使用，业务代码不调用；实现走 `_exit()`，不刷新 stdio，符合 `_Exit` 语义。
- `--allow-multiple-definition` **只对测试目标**启用，且仅限 `msvcrt-win32`；应用目标不受影响，
  不会掩盖生产二进制的重复符号。
