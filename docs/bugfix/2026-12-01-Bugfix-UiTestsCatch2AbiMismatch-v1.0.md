# Bugfix 2026-12-01 UITests 退出时崩溃 0xC0000374（vcpkg Catch2 与 GCC 16.2 ABI 混用）

- **文档编号**: `2026-12-01-Bugfix-UiTestsCatch2AbiMismatch`
- **类型**: bugfix
- **模块**: 构建 / `tests/ui/TestMain.cpp`（无代码改动）/ `CMakeLists.txt`
- **日期**: 2026-12-01
- **状态**: ✅ 已修复（UI 套件恢复）

## 1. 症状

`UITests.exe` 在本机稳定以 `0xC0000374`（HEAP_CORRUPTION）退出，**连 `--list-tests` 也崩**；
既有 `UI_TASKREPORTHOVER` 与新 `UI_AUTOTASKREPORT` 全部失败。

## 2. 根因

gdb 栈（`gdb --batch -ex run -ex bt --args UITests.exe --list-tests`）：

```text
msvcrt!free
Catch::Detail::FileStream::~FileStream        catch_istream.cpp:73
Catch::JunitReporter::~JunitReporter
Catch::MultiReporter::~MultiReporter
Catch::Session::runInternal                   catch_session.cpp:405
main                                          tests/ui/TestMain.cpp:38
warning: HEAP[UITests.exe]: Heap block at ...C50 modified at ...E38 past requested size of 1d8
```

- 触发条件：**同时启用两个 reporter**（`TestMain` 默认 console + JUnit）。
  `--list-tests -r console` / `-r junit::out=…` 单 reporter 都 exit 0；两个一起必崩。
- 根因：`UITests` 链接的 Catch2 是 **vcpkg 预编译静态库**
  `D:/vcpkg/installed/x64-mingw-static/debug/lib/libCatch2d.a`，
  由 **GCC 14.2 / w64devkit** 构建（库内 212 处 `14.2.0` 路径、106 处 `w64devkit`）；
  而 `UITests` 由 **msvcrt-win32 GCC 16.2** 编译并链接自己的 libstdc++。
  `std::ofstream`/`std::filebuf` 布局跨 libstdc++ 版本不一致 → JUnit FileStream
  按 14.2 的大小分配、析构走 16.2 的实现 → 越界写 → 堆损坏。
- 只有双 reporter 才走 `MultiReporter` 销毁链，所以单 reporter 看似正常。

### 对照实验（决定性）

同一探针源码（一个 `TEST_CASE` + 双 reporter）：

| 链接对象 | 结果 |
|---|---|
| vcpkg `libCatch2.a`（GCC14.2） | `0xC0000005` 崩溃 |
| 用 GCC16.2 从源码重建的 Catch2 v3.15.3 | `All tests passed`，exit 0 |

=> 与本功能代码、`TestMain` 写法、应用本身均无关。

## 3. 修复

`CMakeLists.txt`：**优先用本地源码构建 Catch2**（与 `add_subdirectory(GTEST_ROOT)` 一致），
失败再回退 vcpkg 包：

```cmake
CATCH2_SOURCE_DIR = ../Catch2   # 单一源码树（默认）
add_subdirectory(${CATCH2_SOURCE_DIR} ${CMAKE_BINARY_DIR}/catch2-build)
```

- 版本 **v3.15.3**（与 vcpkg 一致），源码统一在 `E:/eclipse_workspace/Catch2`
  （Windows 大小写不敏感，`Catch2` 与 `catch2` 是同一路径）。
- 源码树缺失时才回退 vcpkg 预编译包（会重新引入本 ABI 风险）。
- 历史上该仓库的 v3.16.1 检出缺少 `rejectSuperfluousConfigKeys` 定义、无法编译，
  因此当前固定 v3.15.3；升级前需先确认目标 tag 可独立构建。
- 注意：`E:/eclipse_workspace/catch2` 当前检出为 **v3.16.1**，其树缺少
  `rejectSuperfluousConfigKeys` 的定义（只有调用点），**不可编译**；因此默认优先 3.15.3 worktree。
  升级 Catch2 前需先确认该 tag 可独立构建。

## 4. 验证

- `UITests.exe --list-tests`（默认双 reporter）→ **exit 0**。
- `ctest -R UI_AUTOTASKREPORT` → **2/2 通过**（11.05 s）。
- `ctest -R "UI_TASKREPORTHOVER|UI_TASKLEDGER|UI_POPUPGUARD"` → **4/4 通过**（26.67 s）。
- `ctest -E "UI_"` → **70/70**（123.07 s）。

## 5. 影响

- Catch2 现在与项目同编译器、同 libstdc++；UI 套件可正常作为门禁。
- 回退分支保留，源码树不存在时仍按 vcpkg 包构建（但会重新引入该 ABI 风险）。
