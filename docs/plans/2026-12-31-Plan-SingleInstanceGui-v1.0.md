# Plan — validproxy GUI 全局单例 v1.0

**Spec:** `docs/specs/2026-12-31-Spec-SingleInstanceGui-v1.0.md`

## Task 1: 平台层单例互斥体助手（TDD）

**Files:**
- Create: `include/platform/SingleInstance.h`
- Create: `src/platform/SingleInstance.cpp`
- Create: `tests/test_single_instance.cpp`
- Modify: `CMakeLists.txt`（`validproxy` 增加 `src/platform/SingleInstance.cpp`；新增 `test_single_instance` 目标与 `SingleInstanceTest` CTest）

- [x] 先写 `tests/test_single_instance.cpp`（`TEST_F`），覆盖同名互斥体首次成功/第二实例 AlreadyRunning/
      析构释放后可重新获取、scope 清洗/默认名称。
- [x] 实现 `platform::SingleInstanceGuard`（`CreateMutexW` + `ERROR_ALREADY_EXISTS`/`ERROR_ACCESS_DENIED` 判定）、
      `makeGuiInstanceMutexName(scope)`（`Global\Validproxy_Gui_SingleInstance` 前缀 + 安全字符清洗）、
      `guiInstanceMutexScopeFromEnvironment()`（读取 `VALIDPROXY_INSTANCE_SCOPE`）、
      `activateExistingGuiMainWindow(timeoutMs)`（FindWindow 轮询 + 恢复/前置窗口）。
- [x] 构建并运行 `SingleInstanceTest`。

## Task 2: GUI 入口接入与主窗口标题常量

**Files:**
- Modify: `src/main_gui.cpp`
- Modify: `src/ui/MainFrame.cpp`

- [x] `main_gui.cpp` 在解析参数后、任何日志/网络/数据库初始化之前获取互斥体；已存在则唤起已有主窗口并退出 0；
      创建失败退出 1。
- [x] 主窗口标题复用 `platform::kGuiMainWindowTitle`，避免与窗口查找漂移。

## Task 3: UI 自动化测试与 Test Isolation

**Files:**
- Modify: `tests/ui/framework/Application.h/.cpp`（scope 环境变量 + `waitForExit`/`exitCode`）
- Create: `tests/ui/TestSingleInstance.cpp`
- Modify: `CMakeLists.txt`（`UI_TEST_SOURCES` + `UI_SINGLEINSTANCE` CTest）

- [x] `Application.cpp` 在启动子进程前设置 `VALIDPROXY_INSTANCE_SCOPE=uitest-<当前测试进程 PID>`。
- [x] 编写 `[singleinstance]` 用例：首个 GUI 启动 → 最小化主窗（隐藏到托盘）→ 启动第二个 GUI →
      断言首实例存活、第二实例退出码 0 且无新主窗口、首实例主窗口恢复可见。
- [x] 构建并运行 `ctest -R "SingleInstanceTest|UI_SINGLEINSTANCE"`。

## Task 4: 验证、文档与提交

- [x] Debug 全量构建 `cmake --build --preset debug --parallel 6`。
- [x] 非 UI 全量 `ctest --test-dir build-msvcrt-win32-debug -E "^UI_"`（75/75 PASS）；Debug UI 套件一次（20/20 PASS，`UI_FLOATINGWIDGET` Disabled）。
- [x] 更新 `docs/INDEX.md` 与 `docs/plans/project-plans-tracker.md`（Spec/Plan 本身承载设计记录）。
- [x] 提交；Release 构建、`scripts/package-win7-release.ps1`、`bin/validproxy-cli.exe -v`（不跑 Release UI）。
