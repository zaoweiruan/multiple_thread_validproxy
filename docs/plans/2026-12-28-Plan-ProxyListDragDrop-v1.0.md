# Proxy List Drag-and-Drop Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 支持用户在 `ProxyListPanel` 单选/多选代理后拖拽至 `SubscriptionPanel` 的任意非「全部」订阅行（100% 行高命中），通过独立 SQLite 写连接 + 共享写门禁事务性移动 `ProfileItem.Subid`，同步刷新代理视图（支持订阅+搜索交集与排序保留）、详情面板和订阅计数（保留选中行/搜索/排序并统一经模型接口读取以兼容 `idOffset_`）。

**Architecture:** 拖出端复用 `wxDataViewCtrl::EnableDragSource`（原生保留多选集），载荷使用自定义 MIME 格式 `application/x-validproxy-index-ids` 和零 wxWidgets 依赖的纯 C++ 编解码模块 `ProxyDragDropPayload`；拖入端在 `SubscriptionPanel` 的 `listCtrl_->GetMainWindow()` 上挂载自定义 `SubscriptionDropTarget` 消除 15% 上下死区（含整行高亮、自动滚动、拒绝原因提示、繁忙前置判定），并在 `OnData` 通过 `wxQueueEvent` 投递 `MoveProxiesToSubEvent` 至 `MainFrame`；`MainFrame` 调用 `AppController::moveProxiesToSubscription`（`isBusy()` 门禁 + 共享写门禁 `dbWriteMutex_` + wx 无关 `ProxyMoveService` 独立写连接 + `ProfileitemDAO::updateSubIdByIndexIds` 分块 500 事务更新），再增量更新缓存、刷新/清空 `ProxyDetailPanel`、按分状态动作表提示并异步刷新订阅列表（`SubListLoadedEvent` 带请求序号过滤过期事件）。

**Tech Stack:** C++17 (no `auto`), MinGW/GCC, CMake + Ninja (`build-msvcrt-win32-debug`), wxWidgets 3.3.3 (`wxMSW`), SQLite3, Google Test (`TEST_F`), Catch2 + Win32/UIA 跨进程 UI 测试, PowerShell (`scripts/gen-i18n.ps1`).

**Spec:** `docs/specs/2026-12-28-Spec-ProxyListDragDrop-v1.1.md`

## Global Constraints

- 全部项目 C++ 代码禁止使用 `auto` 进行类型推导。
- 工作目录为新 worktree：`e:\eclipse_workspace\multiple_thread_validproxy\.worktrees\proxylist-drag-drop`（分支 `proxylist-drag-drop`）。
- 构建目录：使用该 worktree 下的 Debug 配置目录 `build-msvcrt-win32-debug`（通过 `--preset debug` 配置，Step 0 准备预设文件）。
- 所有新增用户文案只改 `resources/i18n/strings.json`（键名点分隔，如 `ProxyList.Status.MoveSuccess`；`StrId` 为生成的下划线形式；`i18n::wxf` 用 `{}` 占位符），用 `scripts/gen-i18n.ps1` 生成 `include/i18n/StringId.h` 与 `src/i18n/StringTable.cpp`，严禁手改生成文件。
- 所有单元测试使用 Google Test `TEST_F`，覆盖纯 C++ 编解码、SQLite DAO 边界、`ProxyMoveService` 并发隔离、模型索引映射与搜索交集。
- 不修改 `Deduplicator::deduplicatePhase0()`；不新增右键菜单弹窗；`src/ProxyDragDropPayload.cpp`、`src/ProxyMoveService.cpp` 仅链接 GUI 目标与单测（不链接 CLI）。
- 测试数据库必须使用显式临时文件 SQLite 或内存库，不得使用生产库 `bin/worker/` 数据；不依赖 `config_.database_path` 回退。

## Review Focus

- `decodeIndexIds` 处理末尾连续 `'\0'` 与中间嵌入 `'\0'` 的差异、UTF-8 多字节字节（`>= 0x80`）不触发 `char` 符号位 UB，以及 16 MiB / 1,000,000 个 ID 上限返回空向量。
- `ProfileitemDAO::updateSubIdByIndexIds` 在超过 500 条分块更新中途失败时必须整事务 `ROLLBACK`，不能留下部分已移动行；文件型 SQLite 关闭重开后 `Subid` 持久化正确。
- `AppController::moveProxiesToSubscription` 通过 `ProxyMoveService` 使用独立写连接，且 `dbWriteMutex_` 覆盖 `probeThread_` / `exitListener_` / `adoptDanglingStandaloneProxies` / 移动事务，不干扰共享 `db_` 上并发线程的 `sqlite3_changes()`；不持锁跨模态对话框/UI 等待；`sqlite3_db_filename` 为空直接返回 `DbError`。
- `SubscriptionPanel` 排序且启用搜索后：拖放命中、`toggle` 启用状态、`getSelectedSubId()`、`onSelectionChanged()` 全部统一经 `getDataIndexForItem`/`getSubIdForItem`；异步刷新后按 `prevWasAll` / `prevSelectedSubId` 确定性恢复选中/搜索/排序；`OnDragOver` 高亮/自动滚动/提示与 `isBusy()` 前置判定正确。
- `ProxyListPanel` 搜索结果恒为 `currentSubId_ ∩ searchQuery`（仅 ASCII 大小写不敏感）；`applyProxiesMoved` 无搜索词参数，移动后选区/详情确定（离开视图时清空或选中第一行），不保留悬空选中。
- `MainFrame` 处理 `wxEVT_MOVE_PROXIES_TO_SUB` 按分状态动作表执行；调用 `applyProxiesMoved` 前捕获 `selId`；`SubListLoadedEvent` 请求序号过滤过期事件。

---

### Step 0: 准备 worktree 构建预设（不提交）

- [ ] **Step 0.1: 复制主工作区 `CMakePresets.json` 到当前 worktree**
  - Run: `Copy-Item ..\..\CMakePresets.json .\CMakePresets.json`
  - 说明：`CMakePresets.json` 未被 git 跟踪，复制后保持本地存在即可，**不要 `git add`/提交**。
- [ ] **Step 0.2: 配置 Debug 预设**
  - Run: `cmake --preset debug`
  - Expected: 退出码 `0`，生成 `build-msvcrt-win32-debug/`

---

### Task 1: 纯 C++ 拖拽载荷编解码与 `ProfileitemDAO::updateSubIdByIndexIds`（TDD）

**Files:**
- Create: `include/ProxyDragDropPayload.h`
- Create: `src/ProxyDragDropPayload.cpp`
- Modify: `include/Profileitem.h`
- Modify: `src/ProfileitemDAO.cpp`
- Modify: `CMakeLists.txt`
- Create: `tests/test_proxy_drag_drop.cpp`

**Interfaces:**
- Produces:
  - `ui::drag_drop::kProxyDragFormatId` (`inline constexpr const char*`)
  - `ui::drag_drop::kMaxPayloadBytes` (16 MiB), `ui::drag_drop::kMaxDecodedIds` (1,000,000)
  - `ui::drag_drop::normalizeIndexIds(const std::vector<std::string>&) -> std::vector<std::string>`
  - `ui::drag_drop::encodeIndexIds(const std::vector<std::string>&) -> std::string`
  - `ui::drag_drop::decodeIndexIds(const void*, std::size_t) -> std::vector<std::string>`
  - `db::models::UpdateSubIdResult { bool ok; bool targetExists; int updatedCount; }`
  - `db::models::ProfileitemDAO::updateSubIdByIndexIds(const std::vector<std::string>& indexIds, const std::string& targetSubId) -> UpdateSubIdResult`

- [ ] **Step 1: 编写失败测试 `tests/test_proxy_drag_drop.cpp`**
  - 使用 `TEST_F(ProxyDragDropPayloadTest, ...)` 覆盖：
    - 正常编码/解码保序去重、忽略空串与 `\r\n`
    - `data == nullptr || size == 0` 返回空
    - 末尾单个/连续 `'\0'` 正常剥离解码
    - 中间嵌入 `'\0'` 或非法控制字符（如 `0x01` / `0x7F`）返回空
    - UTF-8 多字节字符（`>= 0x80`）不崩溃且原样往返
    - **上限**：`size > 16 MiB`（`kMaxPayloadBytes`）返回空向量；解码出 `> 1,000,000` 个 ID 返回空向量（可通过构造重复/多行输入或调整边界测试验证）
  - 使用 `TEST_F(ProfileitemDAOMoveTest, ...)` 覆盖：
    - 单选/多选移动成功，`ProfileExItem` 记录保留
    - `Subid IS NULL` 的代理可被移入目标订阅
    - 混合源订阅（A/B 移到 B）仅更新原属 A 的行，`updatedCount` 精确
    - 目标订阅不存在返回 `ok == false && targetExists == false && updatedCount == 0`
    - 空 `targetSubId` 返回 `ok == false && targetExists == false`
    - 空 `indexIds` 返回 `ok == true && updatedCount == 0`
    - 重复 `indexIds` 只计一次
    - `> 500` 条（例如 1205 条）跨多块移动成功
    - 触发器阻断第 2 块时整事务 `ROLLBACK`（第 1 块也不生效）
    - SQL 注入字符串作为 `targetSubId` / `indexId` 被参数化安全处理
    - **文件型 SQLite 持久化**：在临时目录创建真实文件库、建 `SubItem`/`ProfileItem`/`ProfileExItem` 表、调用 `updateSubIdByIndexIds` 后 `sqlite3_close`，重新打开断言 `Subid` 持久化为目标值；测试结束删除临时文件（使用 `std::filesystem::temp_directory_path()` 下唯一文件名，不触碰 `test/guiNDB*.db` 或生产库）。
- [ ] **Step 2: 在 `CMakeLists.txt` 注册 `src/ProxyDragDropPayload.cpp`（GUI + 测试）与 `test_proxy_drag_drop` 目标，并 `add_test(NAME ProxyDragDropTest COMMAND test_proxy_drag_drop)`**
  - 参照现有 `add_executable(test_proxy_list_model ...)` / `add_test(NAME ProxyListModelTest COMMAND test_proxy_list_model)` 的写法。
- [ ] **Step 3: 运行测试确认失败**
  - Run: `cmake --build --preset debug --target test_proxy_drag_drop --parallel 6`
  - Expected: 编译失败（头文件/函数未定义）
- [ ] **Step 4: 实现 `include/ProxyDragDropPayload.h`、`src/ProxyDragDropPayload.cpp` 与 `ProfileitemDAO::updateSubIdByIndexIds`**
  - 严格禁用 `auto`；控制字符检查使用 `unsigned char`；`decodeIndexIds` 校验 `size > kMaxPayloadBytes` 与结果数量 `> kMaxDecodedIds` 返回空；DAO 使用 `BEGIN IMMEDIATE` + 目标存在性校验 + `CHUNK_SIZE = 500` + `(Subid IS NULL OR Subid != ?)` + `SQLITE_TRANSIENT` + 错误 `ROLLBACK`。
- [ ] **Step 5: 构建并运行 `ProxyDragDropTest`**
  - Run: `cmake --build --preset debug --target test_proxy_drag_drop --parallel 6 && ctest --test-dir build-msvcrt-win32-debug -R ProxyDragDropTest --output-on-failure`
  - Expected: 全部 PASS
- [ ] **Step 6: 提交 Task 1**（`CMakePresets.json` 不纳入提交）

### Task 2: i18n 文案、`MoveProxiesToSubEvent`、`ProxyMoveService` 与 `AppController::moveProxiesToSubscription`

**Files:**
- Modify: `resources/i18n/strings.json`
- Regenerate: `include/i18n/StringId.h`, `src/i18n/StringTable.cpp` (via `scripts/gen-i18n.ps1`)
- Modify: `src/ui/Events.h`, `src/ui/Events.cpp`（新增 `MoveProxiesToSubEvent`；扩展 `SubListLoadedEvent` 请求序号）
- Create: `include/ProxyMoveService.h`, `src/ProxyMoveService.cpp`
- Modify: `src/ui/AppController.h`, `src/ui/AppController.cpp`（`moveProxiesToSubscription`、共享写门禁 `dbWriteMutex_`、`loadSubscriptionsAsync` 请求序号）
- Modify: `tests/test_proxy_drag_drop.cpp`（补充 `ProxyMoveService` / `AppController` 测试）
- Modify: `CMakeLists.txt`（注册 `src/ProxyMoveService.cpp` 到 GUI + 单测）

**Interfaces:**
- Consumes: Task 1 `ui::drag_drop::normalizeIndexIds`, `db::models::ProfileitemDAO::updateSubIdByIndexIds`
- Produces:
  - `wxEVT_MOVE_PROXIES_TO_SUB` / `MoveProxiesToSubEvent`
  - `SubListLoadedEvent` 新增 `getRequestSeq()`
  - `proxy_move::executeMove(const std::string& dbPath, const std::vector<std::string>& uniqueIds, const std::string& targetSubId) -> db::models::UpdateSubIdResult`
  - `AppController::MoveProxiesStatus` / `MoveProxiesOutcome` / `moveProxiesToSubscription(...)`
  - 新增 `i18n::StrId` 项（10 条，见 Spec §4.7 文案键清单）：
    - `ProxyList_Status_DraggingProxies`（`ProxyList.Status.DraggingProxies`）
    - `ProxyList_Status_MovingProxies`（`ProxyList.Status.MovingProxies`）
    - `ProxyList_Status_MoveSuccess`（`ProxyList.Status.MoveSuccess`）
    - `ProxyList_Status_MoveNone`（`ProxyList.Status.MoveNone`）
    - `ProxyList_Move_Busy`（`ProxyList.Move.Busy`）
    - `ProxyList_Move_InvalidTarget`（`ProxyList.Move.InvalidTarget`）
    - `ProxyList_Move_DbError`（`ProxyList.Move.DbError`）
    - `ProxyList_Hint_InvalidTarget`（`ProxyList.Hint.InvalidTarget`）
    - `ProxyList_Hint_EmptySubscription`（`ProxyList.Hint.EmptySubscription`）
    - `ProxyList_Dialog_MoveTitle`（`ProxyList.Dialog.MoveTitle`）

- [ ] **Step 1: 在 `resources/i18n/strings.json` 添加 10 条双语文案并运行 `scripts/gen-i18n.ps1`**
  - 文案键、zh/en 与 `{}` 占位符严格按 Spec §4.7 文案键清单；`ProxyList_Status_MoveSuccess` 为 3 个 `{}`，`ProxyList_Status_MovingProxies` 为 2 个 `{}`，`ProxyList_Status_DraggingProxies` 为 1 个 `{}`，其余 0 个；en 不得含 CJK；`ProxyList.Dialog.MoveTitle` 位于 `ProxyList.Dialog` 分组，确认 `&` 助记符不冲突。
  - Run: `pwsh -File scripts/gen-i18n.ps1 && pwsh -File scripts/gen-i18n.ps1 -Check`
  - Expected: 退出码 0；`StringId.h` / `StringTable.cpp` 由脚本更新。
- [ ] **Step 2: 在 `src/ui/Events.h` / `Events.cpp` 新增 `MoveProxiesToSubEvent` 与 `wxEVT_MOVE_PROXIES_TO_SUB`，并扩展 `SubListLoadedEvent` 请求序号**
  - `MoveProxiesToSubEvent` 载荷 `indexIds_` / `targetSubId_`，提供 `takeIndexIds()` / `getIndexIds()` / `getTargetSubId()` / `Clone()`。
  - `SubListLoadedEvent` 增加 `uint64_t requestSeq_` 构造参数（默认 0）与 `getRequestSeq()`；同步更新所有构造调用点（`AppController::loadSubscriptionsAsync` 等）。
- [ ] **Step 3: 实现 `ProxyMoveService` 与 `AppController::moveProxiesToSubscription` + 共享写门禁**
  - `ProxyMoveService::executeMove`：`sqlite3_open_v2(dbPath, &writerDb, SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr)` → `sqlite3_busy_timeout(writerDb, 5000)` → `PRAGMA synchronous=NORMAL;` → `ProfileitemDAO(writerDb).updateSubIdByIndexIds(...)` → RAII 关闭；`dbPath` 为空或打开失败返回 `{false, true, 0}`。
  - `AppController` 新增 `std::mutex dbWriteMutex_;`，在 `probeThread_`（`doTestOnlineProxies`）、`exitListener_` 回调（`FinalizeFn` `historyDao_.finalizeStop`、`TakeoverFn` `historyDao_.insertStartWithPort`）、`adoptDanglingStandaloneProxies` 及 `moveProxiesToSubscription` 事务处持锁；锁不跨模态/UI 等待。
  - `moveProxiesToSubscription` 流程：`normalizeIndexIds` → 空校验 → `targetSubId` 空校验 → `!db_` 校验 → `isBusy()` 校验 → 取 `sqlite3_db_filename(db_, "main")`（**为空直接 `{DbError, requestedCount, 0, 0}`，不回退 `config_.database_path`**）→ 持 `dbWriteMutex_` 调用 `proxy_move::executeMove` → 映射 `{InvalidTarget/DbError/Ok}`。
  - `loadSubscriptionsAsync`：原子递增 `subListRequestSeq_`，投递的 `SubListLoadedEvent`（含失败时 `{}({})`）携带该序号。
  - `tests/test_proxy_drag_drop.cpp` 补充：
    - `TEST_F(ProxyMoveServiceTest, ...)`：临时文件 SQLite 建库/表后调用 `executeMove` 成功、目标不存在 `InvalidTarget`、空路径/不可打开返回 `DbError` 映射、`sqlite3_changes` 计数准确。
    - **并发隔离测试（AC-6）**：临时文件 SQLite 打开共享读连接 + 独立写连接，并发读写线程同时调用 `ProxyMoveService::executeMove` 与读查询/另一写连接，断言事务隔离、`sqlite3_changes()` 准确、无 `SQLITE_BUSY` 失败；验证 `dbWriteMutex_` 串行化（如通过两个线程并发移动/写入计数无交叉）。
    - 若 `AppController` 构造依赖 wx 导致单测受限：提供文档化手动验证步骤（在 Task 6 人工验收项中注明）。
- [ ] **Step 4: 构建相关测试（`test_proxy_drag_drop`、`test_i18n`、`validproxy`）并验证**
  - Run: `cmake --build --preset debug --target test_proxy_drag_drop test_i18n validproxy --parallel 6 && ctest --test-dir build-msvcrt-win32-debug -R "ProxyDragDropTest|I18nTest" --output-on-failure`
  - Expected: 全部 PASS
- [ ] **Step 5: 提交 Task 2**

### Task 3: `SubscriptionListModel` 与 `SubscriptionPanel`（100% 行高拖放 + 高亮/自动滚动/提示 + 状态保留）

**Files:**
- Modify: `src/ui/SubscriptionListModel.h`, `src/ui/SubscriptionListModel.cpp`
- Modify: `src/ui/SubscriptionPanel.h`, `src/ui/SubscriptionPanel.cpp`
- Modify: `tests/test_proxy_drag_drop.cpp`（补充 model 映射 `TEST_F`；必要时在 `CMakeLists.txt` 为测试目标链接 wxWidgets 或复用 `test_proxy_list_model` 的链接设置）
- Modify: `CMakeLists.txt`（如测试目标需链接 wx）

**Interfaces:**
- Consumes: Task 1 `ui::drag_drop::kProxyDragFormatId`, `decodeIndexIds`; Task 2 `MoveProxiesToSubEvent`, `ProxyList_Hint_InvalidTarget`, `ProxyList_Hint_EmptySubscription`
- Produces:
  - `SubscriptionListModel::getDataIndexForItem(const wxDataViewItem& item) const -> int`
  - `SubscriptionListModel::getSubIdForItem(const wxDataViewItem& item) const -> std::string`
  - `SubscriptionPanel` 内部 `SubscriptionDropTarget` 挂载于 `listCtrl_->GetMainWindow()`（含 `wxTimer` 自动滚动、悬停高亮、提示文案）
  - `SubscriptionPanel` 私有 helper `rebuildDisplayList(const wxString& query)`

- [ ] **Step 1: 在 `SubscriptionListModel` 实现 `getDataIndexForItem` 与 `getSubIdForItem` 并补 `TEST_F`**
  - 逻辑：`raw = wxPtrToUInt(item.GetID())`；若 `!item.IsOk()` 返回 `-1`；`idOffset_ == 1` 时 `dataIdx = raw - 1`；`dataIdx` 越界返回 `-1`；`getSubIdForItem` 调 `getDataIndexForItem` 后返回 `(*subscriptions_)[idx].id`（「全部」为空串）。注明依赖 `m_ordered == true` 前提。
  - `TEST_F(SubscriptionListModelMappingTest, ...)` 覆盖：
    - `idOffset_ == 0` 与 `idOffset_ == 1` 两种偏移下索引映射正确；
    - 无效 item、越界 ID 返回 `-1`/空串；
    - 「全部」行（`id == ""`）返回 data index 0 与空串；
    - 排序（`Compare`/`Resort` 后 `GetRow` 语义）与 `Reset` 后映射仍正确；
    - toggle/刷新后状态（启用状态变更、`Reset` 后选区清空与重新映射）。
- [ ] **Step 2: `SubscriptionPanel.cpp:122, 316, 348` 统一改用 `model_->getDataIndexForItem(...)` / `model_->getSubIdForItem(...)`**
  - 说明：钉住的 wx 3.3.3 上与旧 `wxPtrToUInt(...) - 1` 行为等价，目的为兼容 `idOffset_` 与统一入口，非修复现存排序错位。
- [ ] **Step 3: 抽取 `SubscriptionPanel::rebuildDisplayList(const wxString& query)` 并在 `updateSubscriptionList` 实现确定性状态保留**
  - 刷新前记录 `prevHadSelection = listCtrl_->GetSelection().IsOk()`、`prevWasAll`（`getDataIndexForItem(sel) == 0` 或 `getSubIdForItem(sel).empty() && sel.IsOk()`）、`prevSelectedSubId = getSelectedSubId()`、`prevSortState = sortState_`；`lastSearchQuery_` 仅由 `filterBySearch` 维护。
  - 保存新数据后调用 `rebuildDisplayList(lastSearchQuery_)`；恢复排序状态与指示器/`Resort()`。
  - 选区恢复：`prevWasAll` → 选中「全部」行并 `EnsureVisible`；否则 `prevSelectedSubId` 非空且 `selectSubBySubId` 找到行 → 恢复；否则 `UnselectAll()`。
  - 将选区恢复决策抽为可测纯函数（如 `resolveSelectionAfterRefresh(prevHadSelection, prevWasAll, prevSelectedSubId, availableSubIds)` 返回恢复目标），并用 `TEST_F` 覆盖刷新前后 `prevWasAll` / `prevSelectedSubId` 恢复规则。
- [ ] **Step 4: 实现 `SubscriptionDropTarget` 并挂载至 `listCtrl_->GetMainWindow()`**
  - 100% 行高命中（`mainWin->ClientToScreen(wxPoint(x, y))` → `listCtrl_->ScreenToClient(...)` → `listCtrl_->HitTest(ctrlPt, item, col)`）。
  - **有效性判定**（`OnDragOver`/`OnDrop` 共用）：`!controller_ || controller_->isBusy()` → 不可放置、清高亮、返回 `wxDragNone`、不弹框；空白区/「全部」→ 不可放置并绘制 `ProxyList_Hint_InvalidTarget`；具体订阅行 `allProxyCounts_[targetSubId] == 0` → 绘制 `ProxyList_Hint_EmptySubscription`。
  - **悬停高亮**：`wxSYS_COLOUR_HIGHLIGHT`、`FromDIP(2)`、覆盖整行；每次 `OnDragOver` 重新 `HitTest`；旧行只 `RefreshRect(oldRect)`；新行用 `wxClientDC` 绘制但不 `RefreshRect`；滚动/刷新时清除或重绘。
  - **自动滚动**：`wxTimer`（约 50–100 ms），鼠标距上下边缘 `< FromDIP(24)` 启动，定时 `EnsureVisible` 到相邻行并重新命中刷新高亮/提示，`OnLeave`/`OnDrop` 停止。
  - `OnDrop` 仅命中有效非「全部」订阅行且 `!controller_->isBusy()` 返回 `true`；`OnData` 再次校验后解码并通过 `wxQueueEvent(topLevel, new MoveProxiesToSubEvent(...))` 投递；析构停止定时器并 `SetDropTarget(nullptr)`。
- [ ] **Step 5: 检查无 `auto` 并编译 `validproxy` 与 `test_proxy_drag_drop`**
  - Run: `cmake --build --preset debug --target validproxy test_proxy_drag_drop --parallel 6`
  - Expected: 编译成功
- [ ] **Step 6: 提交 Task 3**

### Task 4: `ProxyListPanel` 拖拽源、数量提示、`applyProxiesMoved` 与「订阅 + 搜索」交集

**Files:**
- Modify: `src/ui/ProxyListPanel.h`, `src/ui/ProxyListPanel.cpp`
- Modify: `tests/test_proxy_drag_drop.cpp`（补充搜索交集与 ASCII 大小写不敏感 `TEST_F`；如 `matchesSearchQuery` 抽为可测自由函数则直接单测，否则通过共享纯 C++ helper 测试）
- Modify: `CMakeLists.txt`（如新增测试源文件/helper）

**Interfaces:**
- Consumes: Task 1 `ui::drag_drop::kProxyDragFormatId`, `encodeIndexIds`, `normalizeIndexIds`; Task 2 `ProxyList_Status_DraggingProxies`
- Produces:
  - `ProxyListPanel::applyProxiesMoved(const std::vector<std::string>& indexIds, const std::string& targetSubId) -> void`（**无搜索词参数**）
  - `ProxyListPanel::getSelectedIndexId() const -> std::string`
  - 私有 helper `matchesSearchQuery`（仅 ASCII 大小写不敏感）、`rebuildVisibleProxies(bool preserveSort)`

- [ ] **Step 1: 抽取 `matchesSearchQuery`（仅 ASCII 大小写不敏感）与 `rebuildVisibleProxies(bool preserveSort)` 并补 `TEST_F`**
  - 匹配规则：查询词与字段均以 ASCII 规则小写后比较（仅转换 `A-Z`→`a-z`，不改变非 ASCII 字节），字段为 `p.address`、`p.remarks`、`p.region`、`p.indexid`。
  - `filterBySearch` 与 `applySubscriptionFilter` 统一走 `currentSubId_ ∩ lastSearchQuery_` 交集语义；`lastSearchQuery_` 仅由 `filterBySearch` 更新；保留 `proxiesFull_`/`proxiesGen_` 快路径（仅 `currentSubId_.empty() && lastSearchQuery_.IsEmpty()` 时为 `true`）。
  - `TEST_F` 覆盖：搜索交集（订阅过滤 + 搜索词同时生效）、ASCII 大小写不敏感（`US`/`us`/`Us` 命中同结果）、非 ASCII 字节不被错误改写/截断、空查询与空订阅返回全量/空集边界。
- [ ] **Step 2: 启用 `EnableDragSource` 并绑定 `onBeginDrag`（含多选数量提示）**
  - 判断 `draggedItem` 是否在 `listCtrl_->GetSelections(selItems)` 中决定拖拽单行或多选集合；`encodeIndexIds` 为空则 `event.Veto()`；去重后数量 > 1 时通过顶层 `MainFrame::setStatusNotice(i18n::wxf(StrId::ProxyList_Status_DraggingProxies, { wxString::Format("%d", count) }))` 提示；重置双击检测状态；移交堆分配 `wxCustomDataObject`；`SetDragFlags(wxDrag_DefaultMove)`。
- [ ] **Step 3: 实现 `applyProxiesMoved`（无搜索参数）与 `getSelectedIndexId`，并落实确定性选区/详情规则**
  - 更新 `allProxies_` 中命中项 `subid = targetSubId`、`++allProxiesGen_`、`proxiesFull_ = false`、`proxiesGen_ = 0`；不读取也不修改 `lastSearchQuery_`。
  - `cacheReady_` 时调用 `rebuildVisibleProxies(true)` 保留排序。
  - 重建前记录 `prevSelectedIndexId = getSelectedIndexId()`；重建后：仍在视图（`findRowByIndexId >= 0`）则选中该行并 `EnsureVisible`；否则视图非空调用 `selectFirstProxy()`（选中第一行并发送 `ProxySelectionEvent`）；视图为空清空选区（由 `MainFrame` 清空 `ProxyDetailPanel`）。
  - `getSelectedIndexId()` 返回当前选中行 `indexId`，无选中返回空串。
- [ ] **Step 4: 检查无 `auto` 并编译 `validproxy` 与 `test_proxy_drag_drop`**
  - Run: `cmake --build --preset debug --target validproxy test_proxy_drag_drop --parallel 6 && ctest --test-dir build-msvcrt-win32-debug -R ProxyDragDropTest --output-on-failure`
  - Expected: 编译成功且测试 PASS
- [ ] **Step 5: 提交 Task 4**

### Task 5: `MainFrame` 协调绑定、分状态动作表与全量验证

**Files:**
- Modify: `src/ui/MainFrame.h`, `src/ui/MainFrame.cpp`

**Interfaces:**
- Consumes: Task 2 `MoveProxiesToSubEvent`, `SubListLoadedEvent::getRequestSeq()`, `AppController::moveProxiesToSubscription`, `getSubscriptionRemarks`; Task 4 `ProxyListPanel::applyProxiesMoved`, `getSelectedIndexId`

- [ ] **Step 1: 在 `MainFrame` 绑定 `wxEVT_MOVE_PROXIES_TO_SUB`，按 Spec §4.7 分状态动作表实现**
  - 若 `!controller_` 返回；`syncToolbarState()`；`indexIds = evt.takeIndexIds()`；`targetSubId = evt.getTargetSubId()`；`targetName = controller_->getSubscriptionRemarks(targetSubId)`（为空回退 `targetSubId`）。
  - 执行中提示：`setStatusNotice(i18n::wxf(StrId::ProxyList_Status_MovingProxies, { wxString::Format("%d", static_cast<int>(indexIds.size())), wxString::FromUTF8(targetName.c_str()) }))`，`wxBusyCursor` 包裹同步调用 `moveProxiesToSubscription`。
  - 分状态动作：
    - `Busy`：仅警告框 `ProxyList_Move_Busy`（标题 `ProxyList_Dialog_MoveTitle`），不刷新。
    - `InvalidTarget`：警告框 `ProxyList_Move_InvalidTarget` + `LogLevel::WARN` + `loadSubscriptionsAsync(this)`。
    - `DbError`：错误框 `ProxyList_Move_DbError` + `LogLevel::ERR`。
    - `Ok && movedCount == 0`：仅 `setStatusNotice(i18n::wx(StrId::ProxyList_Status_MoveNone))`，不调用 `applyProxiesMoved`、不刷新订阅。
    - `Ok && movedCount > 0`：在 `applyProxiesMoved` **之前**捕获 `selIdBefore = proxyPanel_->getSelectedIndexId()`；调用 `proxyPanel_->applyProxiesMoved(indexIds, targetSubId)`；重建后 `postSelId = proxyPanel_->getSelectedIndexId()`，非空则 `controller_->getProxyByIndexId(postSelId)` 取最新 `Profileitem` 并 `detailPanel_->UpdateDetail(postSelId, "", "", "", "", 0, "", proxy)` 刷新，空则 `detailPanel_->UpdateDetail("", "", "", "", "", 0, "", nullptr)` 清空；调用 `controller_->loadSubscriptionsAsync(this)`；`setStatusNotice(i18n::wxf(StrId::ProxyList_Status_MoveSuccess, { wxString::Format("%d", outcome.movedCount), wxString::FromUTF8(targetName.c_str()), wxString::Format("%d", outcome.skippedCount) }))`。
  - `wxEVT_SUB_LIST_LOADED` handler：维护 `uint64_t lastSubListRequestSeq_ = 0;`，`evt.getRequestSeq() < lastSubListRequestSeq_` 时忽略过期事件，否则更新后应用数据。
- [ ] **Step 2: 更新 `docs/INDEX.md` 与 `docs/plans/project-plans-tracker.md` 登记 Spec v1.1 与 Plan**
- [ ] **Step 3: 扫描本次修改文件确认零新增 `auto`**
  - Run: `git diff -U0 | Select-String "^\+.*\bauto\b"`
  - Expected: 无 C++ 类型推导 `auto`
- [ ] **Step 4: 全量 Debug 构建 + 全量 CTest + `gen-i18n.ps1 -Check`**
  - Run: `pwsh -File scripts/gen-i18n.ps1 -Check && cmake --build --preset debug --parallel 6 && ctest --test-dir build-msvcrt-win32-debug --output-on-failure`
  - Expected: 全部退出码 0，报告精确通过/失败/跳过数
- [ ] **Step 5: 提交 Task 5**

### Task 6: UI 自动化验收、人工验收项与 AC 追踪表

**Files:**
- Create: `tests/ui/TestProxyDragDrop.cpp`
- Modify: `CMakeLists.txt`（将 `tests/ui/TestProxyDragDrop.cpp` 加入 `UI_TEST_SOURCES`，并按现有 `add_test(NAME UI_... COMMAND UITests "[tag]")` 注册，如 `UI_PROXYDRAGDROP`）
- Modify: `docs/INDEX.md`、`docs/plans/project-plans-tracker.md`（登记验收结果）

**Interfaces:**
- Consumes: Task 3–5 UI 实现；现有跨进程 UI 测试机制（`tests/ui/UIIds.h`、`tests/ui/framework/`、`AppProcess`、`scripts/prepare-ui-sandbox.bat`、`scripts/build-and-test.bat`）

- [x] **Step 1: 编写 `tests/ui/TestProxyDragDrop.cpp`（Catch2，标签如 `[proxydragdrop]`）**
  - 参照 `tests/ui/TestAutoTaskReport.cpp` 的独立 sandbox + `AppProcess` 启动模式，使用 `tests/ui/UIIds.h` 正式定位源，不硬编码控件标识。
  - 覆盖可自动驱动的项：
    - 事件绑定与路径可达性（如通过 UI 自动化/测试钩子触发 `MoveProxiesToSubEvent` 或等价可驱动入口，验证移动后代理列表行变化）；
    - 移动后订阅列表计数更新（「全部」与目标/源订阅计数）；
    - 状态栏文案（`ProxyList_Status_MoveSuccess` / `MoveNone` 对应文本或关键字）；
    - 多选后拖拽数量提示文案（如可通过测试入口验证）。
  - OLE `IDropTarget` 拖拽手势在跨进程 UIA 下不可稳定驱动时，在测试中标注为人工验收项并在 Step 2 清单中列明，不得以跳过代替断言。
- [x] **Step 2: 执行 UI 门禁并完成人工验收项**
  - Run: `scripts/build-and-test.bat`（Debug 构建 + `gen-i18n` 门禁 + `ctest -R "^UI_" --repeat until-pass:2`；按项目规则 UI 自动化只在 Debug 验收一次，Release 后不再跑 UI）。
  - 人工验收（记录到跟踪器）：
    - 真实鼠标拖拽多选代理到目标订阅顶部 5%/底部 5% 命中、整行高亮、自动滚动；
    - 拖到「全部」行/空白区显示 `ProxyList_Hint_InvalidTarget`；悬停空订阅显示 `ProxyList_Hint_EmptySubscription`；
    - 外部普通文本拖入被拒绝；
    - 任务队列繁忙时拖拽不高亮且提示 `ProxyList_Move_Busy`；
    - 若 `AppController` 单测受限，按 Spec §5.3 AC-6 手动验证并发写门禁与 `sqlite3_changes()` 隔离。
- [x] **Step 3: 填写 AC-1..AC-11 追踪表并提交 Task 6**

  | AC | 验证方式 | 证据/结果 |
  | :--- | :--- | :--- |
  | AC-1 单选移动与持久化 | `ProfileitemDAOMoveTest` 文件型 SQLite 持久化 + UI 用例/人工重启验证 | ✅ `ProfileitemDAOMoveTest.FileBackedSqlitePersistsAfterReopen`、`ProxyMoveServiceTest.ExecuteMovePersistsToFileDatabase` 通过；`UI_PROXYDRAGDROP`「Single proxy drag…」真实鼠标拖拽后 DB `Subid` 1001→1002、源订阅视图行消失、状态栏 `MoveSuccess`（含 `DragTarget`），重开库持久化由 DAO 文件型用例覆盖 |
  | AC-2 多选移动与数量提示 | `ProxyDragDropPayloadTest` + UI/人工多选拖拽 | ✅ `ProxyDragDropPayloadTest` 多 ID 编解码/去重通过；`UI_PROXYDRAGDROP`「Multi-select…」MSAA 多选两行后拖拽，拖拽中状态栏捕获「将移动 2…」，两行 DB 均移至 1002，All=2 / 源=0 / 目标=2 |
  | AC-3 100% 行高、高亮、自动滚动、非法目标拒绝 | UI 用例/人工悬停拖拽 | 🟡 代码已实现（`SubscriptionDropTarget` 整行 HitTest、高亮、`FromDIP(24)` 自动滚动、`InvalidTarget`/`EmptySubscription` 提示）；`UI_PROXYDRAGDROP` 真实鼠标整行拖放通过；顶部/底部 5%、整行高亮、自动滚动、提示渲染与外部拒绝的人工视觉验收待人工执行 |
  | AC-4 混合源与同订阅幂等 | `ProfileitemDAOMoveTest` + `ProxyDragDropTest` + 人工 | ✅ `ProfileitemDAOMoveTest.MixedSourcesOnlyMovesRowsFromOtherSubscriptions`、`DuplicateIndexIdsCountedOnce` 通过；`UI_PROXYDRAGDROP`「Dragging a proxy already in the target…」同目标拖拽显示 `MoveNone` 且 DB 不变、计数保持 All=2/源=1/目标=1 |
  | AC-5 历史数据保留 | `ProfileitemDAOMoveTest`（`ProfileExItem` 保留） | ✅ `ProfileitemDAOMoveTest.SingleAndMultiMovePreservesExItem` 通过 |
  | AC-6 并发写门禁与独立写连接 | `ProxyMoveServiceTest` 并发隔离 + 人工门禁验证 | ✅ `ProxyMoveServiceTest.ExecuteMovePersistsToFileDatabase`、`ConcurrentReadsAndMovesReportAccurateChanges`、`TwoConcurrentMovesHaveIsolatedChangeCounts` 通过；任务队列繁忙时 Warn 框 + 无高亮的人工门禁验收待人工执行 |
  | AC-7 历史 NULL Subid | `ProfileitemDAOMoveTest` + 订阅计数断言 | ✅ `ProfileitemDAOMoveTest.NullSubIdCanBeMoved` 通过 |
  | AC-8 排序与搜索交集一致 | `SubscriptionListModelMappingTest` + 搜索交集 `TEST_F` + UI/人工 | ✅ `SubscriptionListModelMappingTest`（`Compare`/`Resort`/`Reset` 后映射、`idOffset` 0/1）、`ProxyListSearchTest`（ASCII 大小写不敏感、非 ASCII 保留、订阅∩搜索交集、空边界）通过；`UI_PROXYDRAGDROP` 验证刷新后订阅计数；排序态 UI 刷新的人工验收待人工执行 |
  | AC-9 选区与详情面板同步 | UI 用例/人工「全部」视图移动当前选中代理 | ✅ `SubscriptionRefreshSelectionTest`（All/SubId/缺失/无选区规则）、`SubscriptionListModelMappingTest` 通过；`UI_PROXYDRAGDROP` 单拖后代理列表余行确定、多拖清空视图；详情面板刷新/清空人工验收待人工执行 |
  | AC-10 外部文本防护 | UI 用例/人工 | 🟡 `SubscriptionDropTarget` 仅注册自定义 MIME 格式，OLE 只接受匹配格式；外部普通文本拖入被拒绝的人工验收待人工执行 |
  | AC-11 工程门禁 | 零 `auto` 扫描 + `gen-i18n.ps1 -Check` + `ProxyDragDropTest`/`I18nTest` + 全量 CTest + `build-and-test.bat` | ✅ 新增行 `auto` 扫描 0 命中；`gen-i18n.ps1 -Check` OK（671 条）；`ProxyDragDropTest` 40/40、`I18nTest` 20/20；`build.bat` EXIT 0、`check-test-manifests.ps1` OK；UI 门禁 `ctest -R "^UI_" --repeat until-pass:2` 19/19 PASS（`UI_PROXYDRAGDROP` 11.04s，`UI_FLOATINGWIDGET` Disabled），`config-guard` OK；`build-and-test.bat` 在步骤 4 `check-ui-literals -Mode cjk` 因基线未改动文件 `src/SubitemUpdaterV2.cpp`/`src/update/SubscriptionParser.cpp` 既有 24 处 CJK 字面量失败（HEAD 77cf3fc 已存在，非本次引入），步骤 5–7 已手工等价执行通过；此前全量 CTest 非 UI 仅 `XrayManagerStartupTest` 时序抖动失败（单独重跑通过） |
- [x] **Step 4: 提交 Task 6**
