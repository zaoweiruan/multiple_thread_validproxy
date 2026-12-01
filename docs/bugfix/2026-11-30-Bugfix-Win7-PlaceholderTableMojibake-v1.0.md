---
title: "bugfix: Win7「组件包配置 → 占位符速查表」说明列整列乱码（i18n::wx() 临时量存入 const wchar_t*）"
type: bugfix
status: completed
date: 2026-11-30
module: ui
version: v1.0
---

# Win7 占位符速查表说明列乱码

## 1. 症状

在 `win10-lstc`（同一构建）上无异常，在 **win7 虚机** 上打开
「应用配置 → 模板编辑器 → 组件包配置」页时，右下「占位符（运行时由
ConfigBuilder 替换）」速查表的 **「说明」列整列乱码**（如
`愯鐣嗛噷鍜岃€冭檻...`），而：

- 同一表格的 **「占位符」列**（`${socksPort}` 等纯 ASCII）显示正常；
- 表格上方的 **标签**「占位符（运行时由 ConfigBuilder 替换）:」显示正常；
- 上方「组件类型（ComponentType）」表全部正常；
- 左侧组件包列表、中间 JSON 编辑框全部正常。

（现场截图：win7 RDP，2026-11-30）

## 2. 根因

`src/ui/ConfigDialog.cpp` 的 `populateBundleVarTable()` 用下表初始化
`const wchar_t*` 成员：

```cpp
struct VarRow { const wchar_t* name; const wchar_t* desc; };
static const VarRow kVars[] = {
    { L"${socksPort}", i18n::wx(i18n::StrId::ConfigDialog_SOCKSInboundPortInt) },  // ← 问题所在
    ...
};
```

`i18n::wx()`（`include/i18n/I18nWx.h:15`）**按值返回 `wxString` 临时对象**：

```cpp
inline wxString wx(StrId id) { return wxString(i18n::w(id)); }
```

隐式转换为 `const wchar_t*` 后，**临时 `wxString` 在初始化语句结束时即销毁**，
`desc` 成为**悬垂指针**。

- `name` 用的是 `L"${...}"` 静态字面量 → **不受影响**（这也是「占位符」列正常的
  原因）；
- `desc` 全部悬垂 → 「说明」列整列读到已释放/被复用的堆内存 → 乱码。

**为何 Win10 上看似正常**：悬垂指针指向的堆块尚未被重新分配，内容仍是原来的
宽字符串，属于**未定义行为的巧合**。Win7 上堆布局与分配策略不同（且该对话框
打开前有更多分配/释放），块被复用后内容即成为垃圾数据。这也是该 bug 只在
Win7 暴露、且难以在 Win10 复现的原因。

## 3. 修复

`desc` 改用 `i18n::w(...)`——`include/i18n/I18n.h:23` 明确约定：

> `const wchar_t* w(StrId id);`  // 返回静态存储的指针，永不解引用悬垂

```cpp
struct VarRow { const wchar_t* name; const wchar_t* desc; };
static const VarRow kVars[] = {
    { L"${socksPort}", i18n::w(i18n::StrId::ConfigDialog_SOCKSInboundPortInt) },
    ...
};
```

改动仅限 8 行初始化 + 一段注释说明（`src/ui/ConfigDialog.cpp:1367-1382`）。

> 同类历史问题：同文件 `refreshAutoTaskChainDisplay()`（`:752-758`）已有一条
> 2026-11-20 的注释记录同一类悬垂坑，本次是其在另一处的复发。

## 4. 回归测试（TDD 红绿闭环）

新增到 `tests/test_ui_string_encoding.cpp`（同一编译单元，沿用既有
`VALIDPROXY_SOURCE_DIR` 源码扫描基础设施）：

| 用例 | 作用 | 结果 |
|---|---|---|
| `UiI18nWxTemporarySelfCheck.DetectsTemporaryStoredAsWcharPointer` | 扫描器自检：能识别「`{ L"...", i18n::wx(...) }`」与「`const wchar_t* p = i18n::wx(...)`」，且注释行不误报 | PASSED |
| `UiI18nWxTemporaryScanTest.NoTemporaryWxStringStoredAsWcharPointerInUi` | 全量扫描 `src/ui/**`，禁止把 `i18n::wx()` 临时量存入 `const wchar_t*` | PASSED |

扫描规则（行级，跳过注释）：
- A：行内同时出现 `const wchar_t` 与 `i18n::wx(` → 违规；
- B：以 `{` 开头的聚合初始化行同时含 `L"` 与 `i18n::wx(` → 违规。

**红绿验证**：临时把 3 处 `i18n::w(` 改回 `i18n::wx(` → 测试
`1 FAILED`，并精确报出 `ConfigDialog.cpp:1374/1375/1376`；还原后
`5/5 PASSED`。

## 5. 验证证据

| 项 | 命令 | 结果 |
|---|---|---|
| 构建（release 全静态） | `cmake --build --preset release --parallel 6` | **EXIT 0**（159/159） |
| 新增+既有编码回归 | `tests\test_ui_string_encoding.exe` | **5/5 PASSED** |
| 红绿复现 | 临时改回 `i18n::wx` 后重跑 | **1 FAILED**（定位到 1374–1376 行）；还原后 PASSED |
| 导入表（全静态确认） | `objdump -p bin\validproxy.exe` | 仅系统 DLL；`libstdc++/libgcc/libwinpthread/wx/api-ms-win-crt/ucrtbase` = **NONE** |
| 部署 | `Copy-Item bin\validproxy.exe Z:\validproxy\`（win7 的 C:\validproxy） | 31,401,043 B @ 2026-11-30 16:07:38 |

**待用户侧确认**：win7 上重新打开该页，确认「说明」列显示正常
（`SOCKS 入站端口（int）` / `API 端口（int，仅 Xray）` / `探测 URL（string）` ...）。
原因是该虚机**无法远程执行命令**（详见 §6），只能由用户经 RDP 启动 GUI。

## 6. 边界与已知限制

- **Win7 无脚本化执行通道**：Hyper-V 集成服务版本过旧，`wmic` / `New-CimSession`
  (DCOM) / `schtasks /s` 统一返回「句柄无效 / 请求不受支持」；WinRM(5985)、SSH(22)
  关闭；PowerShell Direct 不支持 Win7 客户机；`PsExec` 服务方式被阻断
  (exit 6/2250)。**仅 SMB(445) 文件通道可用**（主机已映射 `Z: → \\192.168.10.22\win7_C`，
  凭据与 `win10-lstc` 共用同一 `dsm` 账号）。
- 因此本 bug 的**运行时验证依赖用户 RDP 操作**；源码扫描回归测试是自动化防线。
- 同一反模式若再次出现（任何 `i18n::wx()` 结果被存进 `const wchar_t*`），新增扫描
  测试会立即失败，不依赖人工在 Win7 上复现。

## 7. 关联文档

- `docs/bugfix/2026-11-17-Bugfix-Win7-UIEncoding-MenuAssertCrash-v1.0.md`（Win7 编码类问题 #1：窄字节 UTF-8 字面量）
- `docs/bugfix/2026-11-17-Bugfix-Win7-UCRT-libwinpthread-v1.0.md`（Win7 加载期问题）
- `docs/specs/2026-11-18-Spec-VMDebuggingSetup-v1.0.md`（win7/win10 虚机调试环境）
- `include/i18n/I18n.h` / `include/i18n/I18nWx.h`（`w()` 静态 vs `wx()` 临时的契约）
- `tests/test_ui_string_encoding.cpp`（本次新增两个守卫用例）
