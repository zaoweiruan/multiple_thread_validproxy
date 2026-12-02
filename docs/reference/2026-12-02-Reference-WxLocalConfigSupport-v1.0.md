# Reference 2026-12-02 本地 wxWidgets（源码构建）接入方式 v1.0

- **文档编号**: `2026-12-02-Reference-WxLocalConfigSupport`
- **类型**: reference
- **模块**: 构建（CMake / wxWidgets）
- **日期**: 2026-12-02
- **状态**: ✅ 能力已实现（wx 3.3.4 未切换为默认，见 §5）

## 1. 背景

项目默认从 vcpkg 静态树取 wx（`D:/vcpkg/installed/x64-mingw-static`）。
该树由 **GCC 15.2** 构建，而当前工具链是 **GCC 16.2**（msvcrt-win32）。
Catch2 已因同类 ABI 混用导致 `0xC0000374`（见
`docs/bugfix/2026-12-01-Bugfix-UiTestsCatch2AbiMismatch-v1.0.md`），wx 是剩余最大风险面
（`wxString`/事件虚表/`wxCriticalSection`，历史上已用
`suppressMainThreadTlsDtorsAtProcessExit()` 绕过关闭崩溃）。

## 2. 新增的 CMake 参数（显式、不伪造 vcpkg 布局）

| 变量 | 含义 |
|---|---|
| `WX_CONFIG_DIR` | 含 `wxWidgetsConfig.cmake` 的目录（如 `<prefix>/lib/cmake/wxWidgets-3.3`）。为空 → 仍按 vcpkg 查找 |
| `WX_CONFIG_LIB_DIR` | 源码安装的库子目录名（如 `gcc_x64_lib`）。设置后在 `<build>/wx-config-shim/` 生成 shim，**预置 `wxPLATFORM_LIB_DIR`** 再 include 真实 config |
| `WX_INCLUDE_DIR` | wx 头根（含 `wx/wx.h`）；默认 `${WX_VCPKG_DIR}/include` |
| `WX_SETUP_INCLUDE_DIR` | 含 `wx/setup.h` 的目录；默认同 `WX_INCLUDE_DIR`；源码安装为 `lib/gcc_x64_lib/mswud` |

### 为什么需要 shim

wx 3.3.4 的 `wxWidgetsConfig.cmake` 用
`${CMAKE_CURRENT_LIST_DIR}/${wxCOMPILER_PREFIX}${wxARCH_SUFFIX}_lib/wxWidgetsTargets.cmake`
探测库目录；在 Ninja/非 VS 生成器下该探测可能落空，直接 include 根目录下不存在的
`wxWidgetsTargets.cmake`。shim 只做两件事：`set(wxWidgets_USE_STATIC ON)`、
`set(wxPLATFORM_LIB_DIR "/${WX_CONFIG_LIB_DIR}")`，然后 include 真实 config；同时复制
`wxWidgetsConfigVersion.cmake`，让 `find_package` 能读到 3.3.4 版本号。

### 头文件优先级（必须）

项目在 `CMakeLists.txt:478` 有全局
`include_directories(${VCPKG_ROOT}/installed/x64-mingw-static/include)`，其中也带一套
wx 头（3.3.3）。若本地 wx 头不置前，会出现**用 3.3.3 头编译、链 3.3.4 库**，
链接期报 `wxWindow::GetEventTable()` / `MSWSetDarkOrLightMode` 等未定义。
现 `validproxy` 的 wx 头以 `SYSTEM BEFORE PRIVATE` 加入，已修正。

## 3. 使用方式

```powershell
cmake -S . -B build-wx343-check -G Ninja -DCMAKE_BUILD_TYPE=Debug `
  -DVALIDPROXY_TOOLCHAIN=msvcrt-win32 `
  -DWX_CONFIG_DIR=E:/eclipse_workspace/wxwidgets/build-gcc16-msvcrt-debug/install/lib/cmake/wxWidgets-3.3 `
  -DWX_CONFIG_LIB_DIR=gcc_x64_lib `
  -DWX_INCLUDE_DIR=E:/eclipse_workspace/wxwidgets/build-gcc16-msvcrt-debug/install/include `
  -DWX_SETUP_INCLUDE_DIR=E:/eclipse_workspace/wxwidgets/build-gcc16-msvcrt-debug/install/lib/gcc_x64_lib/mswud
```

## 4. 源码构建 wx 的已知坑

- 源码树为 **wx 3.3.4**（vcpkg 为 3.3.3）。`wxrc` 工具在链接 `wxexpat` 时缺 `xcslen`
  （上游 expat 快照与 CMake 源列表不一致）→ 项目不使用 XRC，配置时加
  `-DwxUSE_XRC=OFF` 即可跳该工具，库本身可正常构建/安装。
- 安装布局与 vcpkg 不同：库在 `lib/gcc_x64_lib/`、`setup.h` 在
  `lib/gcc_x64_lib/mswud/wx/`、config 在 `lib/cmake/wxWidgets-3.3/`。

## 5. 验证与结论（2026-12-02）

- wx 3.3.4（GCC 16.2 / MSVC 静态 Debug）构建、安装成功；
  `validproxy` 链接通过并可运行，`wxWidgets found: 3.3.4`。
- UI 冒烟 `UI_AUTOTASKREPORT`：出现**间歇性**问题——父行组合浮层偶尔只有父块、
  缺 `subtask 1/2` 分节（同一用例一次失败、一次通过）；该现象在 3.3.3 下未复现。
- 因此 **wx 3.3.4 暂不提升为默认**；默认仍是 vcpkg 3.3.3。源码树与 install 保留，
  供后续定位（先确认是面板缓存为空还是 E20 冻结时机）。
