---
title: "Bugfix: 代理列表排序状态与 wxDataView 树缓存不同步导致 OnlineProbe 刷新时断言崩溃"
type: bugfix
status: implemented
date: 2026-12-30
module: ui/ProxyListPanel
version: v1.0
---

# Bugfix — 代理列表排序状态不同步断言崩溃 v1.0

## 1. 症状与取证

- dump：`Z:\validproxy\temp\crash_20261230_141241.dmp`
- 异常：`0x80000003`（breakpoint / `int3`），Win7 SP1，进程 uptime `3:55:01`，崩溃时刻 `2026-12-30 14:12:41`。
- 日志尾：`Z:\validproxy\log\ui_20261230_101741.log` 最后一行
  `[2026-12-30 14:12:41] [WARN] [OnlineProbe] test failed: 4811176364366440265: curl_easy_perform failed: SSL connect error`
  ——与崩溃时刻一致，说明最后一跳由 OnlineProbe 增量刷新触发。
- 崩溃镜像核对（不能用 `bin/validproxy.exe`，它可能已被 Debug 构建覆盖）：

| 项 | dump / 镜像 |
|---|---|
| 镜像 | `Z:\validproxy\validproxy.exe`（Release，对应提交 `75de59c`） |
| SHA-256 | `D31555B4E71BDA256232E1B2C7BC41D21A3F2A254FF9B14B723DE8E79D5F755B` |
| PE TimeDateStamp | `0x6b345c0e` |
| CheckSum | `0x1e2f8b1` |
| ImageSize | `0x1576000` |
| 实际加载基址 | `0x13fdd0000`（不是 `0x140000000`，符号换算需 `+0x230000`） |

## 2. 崩溃点与调用链

`cdb.exe -z <dump> -c ".ecxr; kb; q"` 与 `nm` 符号映射：

```text
validproxy+0x1f29b0 = wxDefaultAssertHandler+0x2a0   (int3)
```

调用栈：

```text
ProxyListPanel::refreshResultsFor                         (+0xb8d084)
  → ProxyListModel::notifyTestResultChangedAtRow           (+0xb8525a)
  → wxDataViewModel::ItemChanged                           (+0x4aff00)
  → wxDataViewMainWindow::DoItemChanged                    (+0x4db66d)
  → wxDataViewMainWindow::FindNode                         (+0x4cc0c3)
  → wxDataViewTreeNode::PutInSortOrder/PutChildInSortOrder (+0x4c8a35)
  → wxOnAssert                                             (+0x1f4783)
  → wxDefaultAssertHandler
```

断言位于 wxWidgets 3.3.3 `src/generic/datavgen.cpp:1999`：

```cpp
wxASSERT(m_branchData->sortOrder == window->GetSortOrder());
```

## 3. 根因

wxDataView（generic 实现）为每个树节点缓存 `m_branchData->sortOrder`：

- `wxDataViewMainWindow::BuildTree()` / `wxDataViewTreeNode::InsertChild()` 在建树时从
  `GetSortOrder()`（即当前排序列 `wxDataViewCtrl::GetSortingColumn()`）写入分支缓存；
- `Resort()` 仅在存在有效排序时刷新缓存；
- `wxDataViewColumn::UnsetAsSortKey()` 只清除列排序状态与表头指示，**不会更新已建树节点的 `sortOrder` 缓存**；
- 后续 `ItemChanged` / `ValueChanged` 进入 `DoItemChanged → PutInSortOrder → PutChildInSortOrder` 时，
  若缓存非 None 且与当前 `window->GetSortOrder()` 不一致，直接命中上述 `wxASSERT`。

`ProxyListPanel` 的重建路径先 `Reset` 后改列状态，正好制造了这个分叉：

1. `rebuildVisibleProxies`：先 `model_->Reset(0) + Reset(N)` 建树（此时视图列仍处于旧的已排序列，
   分支缓存被写成旧排序列），之后才在 `preserveSort == false` 或 `prevSort.direction == None`
   分支调用 `UnsetAsSortKey()` 清列 → 缓存仍是旧列，`GetSortOrder()` 已变 None。
2. `updateProxyList`：把 `sortState_` 清成 None，但完全没有清除视图列排序状态；
   树按旧列建立缓存，后续重建/清列即形成同样的分叉。
3. `onColumnHeaderClick` 清排序分支顺序本来正确（先 `UnsetAsSortKey()` 再 `Reset`），
   但列无法解析时 `SetSortOrder` 缺失后仍调用 `Resort()` 也存在同类隐患。

典型触发序列：激活列排序 → 切换订阅/搜索/刷新（`rebuildVisibleProxies` 清列）→
OnlineProbe 增量刷新（`refreshResultsFor` → `notifyTestResultChangedAtRow` → `ItemChanged`）→ 断言崩溃。
`applyProxiesMoved`、`filterBySearch`、`applySubscriptionFilter` 均经由 `rebuildVisibleProxies`，
同样受影响；`notifyHistoryChanged`/`notifyRunningChanged` 走 `ValueChanged → DoItemChanged` 亦会触发该断言。

## 4. 修复

新增 `src/ui/ProxyListSortSync.h/.cpp`，把 wxDataView 排序列与模型重建的顺序约束集中为可单测助手：

- `resolveColumnByModel()`：按模型列索引解析实际列（沿用既有视觉/模型列映射修正）；
- `applyViewSortColumn()` / `clearViewSortColumn()`：先更新列排序状态/表头指示；
- `resetListModel()`：**先**应用列排序状态（无排序列时先清除），**再**执行 `Reset(0)+Reset(N)`，
  排序有效时再 `Resort()`，保证建树时分支缓存与 `GetSortOrder()` 一致。

`ProxyListPanel` 接入：

- `updateProxyList`：`Reset` 前经 `resetProxyModel(-1, true)` 清除视图列排序状态；
- `rebuildVisibleProxies`：先根据 `preserveSort`/`prevSort` 计算目标排序，交给 `resetProxyModel`
  在 `Reset` 前应用；以返回值回写 `sortState_`（列解析失败时归一为 None，避免状态与实际视图分叉）；
- `onColumnHeaderClick`：点击排序经 `applyViewSortColumn` + `Resort`；无法解析列时回退清排序并重建；
  清除排序统一走 `resetProxyModel(-1, true)`（先清列再 `Reset`）；
- 移除 `ProxyListPanel::resolveColumnByModel`（由共享助手替代）。

同文件路径审计：`SubscriptionPanel` 的 `updateSubscriptionList` 在 `rebuildDisplayList` 后才恢复排序，
但重建时旧排序列与 `prevSort` 仍一致，当前状态机不存在「`sortState_ == None` 而视图列仍激活」的入口，
未发现同源分叉，本次保持不动。

## 5. 回归测试（先红后绿）

新增 `tests/test_proxy_list_sort_sync.cpp`（Google Test `TEST_F`，真实 GUI wxApp + `wxDataViewCtrl` +
`ProxyListModel`，通过 `wxSetAssertHandler` 捕获 wx 断言）：

- `ClearSortThenItemChangedDoesNotAssert`：排序 → 清排序重建（订阅切换/刷新路径）→ 触发
  `notifyTestResultChangedAtRow`/`ValueChanged`，断言 0 条 wx 断言；
- `PreserveSortAcrossRebuildDoesNotAssert`：保留排序重建、换向、换列后触发通知，断言 0 条 wx 断言；
- `MissingSortColumnClearsStateBeforeReset`：排序列无法解析时先清列再重建，断言 0 条 wx 断言。

红绿证据：临时把 `resetListModel` 改回「先 `Reset` 后 `applyViewSortColumn`」，
`ClearSortThenItemChangedDoesNotAssert` 失败并精确捕获：

```text
datavgen.cpp:1999 PutChildInSortOrder cond=m_branchData->sortOrder == window->GetSortOrder()
```

还原修复顺序后，`test_proxy_list_sort_sync.exe` 3/3 PASS。

## 6. 验证（Debug）

| 项 | 命令 | 结果 |
|---|---|---|
| Debug 全量构建 | `cmake --build --preset debug --parallel 6` | EXIT 0 |
| 新回归测试 | `.\bin\test_proxy_list_sort_sync.exe` | 3/3 PASS |
| 定向 CTest | `ctest --test-dir build-msvcrt-win32-debug -R "ProxyListSortSyncTest\|ProxyListModelTest\|ProxyDragDropTest\|I18nTest" -V` | 4/4 PASS（27/27、3/3、40/40、20/20） |
| 非 UI 全量 | `ctest --test-dir build-msvcrt-win32-debug -E "^UI_"` | 74/74 PASS（437.85 s） |
| UI 套件（Debug 仅一次） | `ctest --test-dir build-msvcrt-win32-debug -R "^UI_" --repeat until-pass:2` | 19/19 PASS（`UI_FLOATINGWIDGET` Disabled，213.00 s） |

说明：`scripts/build-and-test.bat` 步骤 4 的 `check-ui-literals.ps1 -Mode cjk` 存在仓库既有 24 处基线失败
（`SubitemUpdaterV2.cpp` / `SubscriptionParser.cpp`，与本修复无关），故上述验证直接执行了构建、清单等价检查与
完整 Debug UI 套件；该脚本未整体执行。

## 7. Release 构建与发布校验

修复提交 `5ece26d` 后在 Debug UI 门禁之后执行 `cmake --preset release` → 构建 `validproxy`/`validproxy-cli`
→ `scripts/package-win7-release.ps1` → `bin/validproxy-cli.exe -v`；Release 构建后未再运行 UI 自动化（DEV-PROCESS 规则 7）。

| 项 | 命令 | 结果 |
|---|---|---|
| Release 配置/构建 | `cmake --preset release` + `cmake --build --preset release --target validproxy validproxy-cli --parallel 6` | EXIT 0 |
| 发布打包校验 | `pwsh -NoProfile -File scripts/package-win7-release.ps1` | EXIT 0（仅系统 DLL；`validproxy.exe` 31,599,778 B / sha256 `23F27B4F06A5D127076CFAFB13A85012218D75843E14C506B07FFF16B37FA11B`；`validproxy-cli.exe` 10,075,313 B / sha256 `B4152D1A80B0AF6781AA274D2B80AD0F91705E85B06084F3DA1E27197202B4A9`） |
| 版本信息 | `.\bin\validproxy-cli.exe -v` | EXIT 0，`Git tag: v1.6.4-20-g5ece26d`，`Git commit: 5ece26d`，`Runtime ABI: msvcrt (MSVCRT)` |

## 8. 预防与关联

- 任何对 `wxDataViewCtrl` 配合 `wxDataViewIndexListModel` 的排序/重置操作，必须遵循
  「**先更新列排序状态，再 `Reset`/`Resort`**」；不得在 `Reset` 之后再 `UnsetAsSortKey()`/`SetSortOrder()`。
- 相关文档：`docs/bugfix/2026-08-21-Bugfix-ProxyListPanel-ColumnSortModelVsVisual-v1.0.md`（模型列与视觉列映射）、
  `docs/bugfix/2026-12-08-Bugfix-ShutdownDwellTimerUseAfterFree-v1.0.md`（dump 符号化与二进制核对先例）。
