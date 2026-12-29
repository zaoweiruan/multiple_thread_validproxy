---
title: "Spec: 代理列表多选拖拽移动至其它订阅"
type: spec
module: ProxyListPanel / SubscriptionPanel / ProfileitemDAO / AppController
version: v1.1
date: 2026-12-28
status: approved-for-plan
branch: proxylist-drag-drop
---

# Spec: 代理列表多选拖拽移动至其它订阅（v1.1）

> 修订记录：
> - **v1.0（2026-12-28）**：初稿完成并提交独立评审。
> - **v1.1（2026-12-28）**：吸收独立评审 P0–P3 全部发现与用户确认的 5 项决策：
>   1. 改为在 `SubscriptionPanel` 的 `listCtrl_->GetMainWindow()` 上挂载自定义 `wxDropTarget`，消除 wxWidgets 3.3.3 非虚拟列表行顶部/底部各 15% 拖放死区，实现 100% 行高可放置。
>   2. `AppController::moveProxiesToSubscription` 使用**独立 SQLite 写连接**（隔离连接句柄与 `sqlite3_changes()`；SQLite 写锁通过共享写门禁串行化），大批量选择（如 `Ctrl+A` 数万行）**同步执行**。
>   3. `ProxyListPanel::filterBySearch` 改为 **`currentSubId_` + 搜索词交集**并统一为 ASCII 大小写不敏感匹配。
>   4. `SubscriptionPanel` 异步刷新保留**选中行、搜索过滤与排序状态**；统一改用 `getDataIndexForItem`/`getSubIdForItem` 读取以兼容 `idOffset_`（钉住的 wx 3.3.3 上与原 `wxPtrToUInt(sel.GetID()) - 1` 行为等价，非现存排序错位；`SubscriptionPanel.cpp:122, 316, 348`）。
>   5. `Deduplicator::deduplicatePhase0()` 的覆写行为在 v1.0 仅作文档说明，不做额外保护。
> - **v1.1 评审修订（2026-12-28）**：吸收独立评审 27 项发现：移除 `applyProxiesMoved` 的搜索词参数；抽离 wx 无关 `ProxyMoveService` 与共享写门禁；内存/临时库不再回退 `config_.database_path`；payload 上限与拖放交互完善（悬停高亮、自动滚动、繁忙前置判定、拒绝原因提示、文案定稿）；`loadSubscriptionsAsync` 增加请求序号；补全输入/输出契约、确定性选区/详情刷新规则、AC 追踪与测试/UI 验收步骤。

## 1. 目标与背景

- **目标**：支持用户在代理列表窗口（`ProxyListPanel`）中单选或多选代理行后，直接拖拽到订阅列表窗口（`SubscriptionPanel`）中的目标订阅行，将所选代理的归属订阅（`ProfileItem.Subid`）批量**移动**到目标订阅。
- **用户价值**：替代手工导出/导入或 SQL 修改，快速整理、归类测试通过的代理或人工筛选节点。
- **非目标（Non-goals）**：
  - 不支持拖拽**复制**（同一 `IndexId` 在 `ProfileItem` 中为主键，且 `ProfileExItem` / `proxy_runtime_history` 均以 `IndexId` 为键，v1.0 仅做移动语义）。
  - 不支持在 `ProxyListPanel` 或 `SubscriptionPanel` 内部拖拽排序。
  - 不支持跨进程 / 从外部文本或文件拖入 `SubscriptionPanel`。
  - 不新增右键菜单“移动到订阅…”弹窗。
  - 不修改 `Deduplicator::deduplicatePhase0()` 保护机制（已知交互见 §6）。
- **反目标（Anti-goals）**：
  - 不得丢失代理的延迟、消息、失败数、启动次数、运行时长与健康度等历史数据。
  - 不得在 OLE `IDropTarget::Drop` 回调内直接执行模态对话框、同步 DB 写或 `Reset()`。
  - 不得在共享 `AppController::db_` 上开启 `BEGIN IMMEDIATE` 或依赖 `sqlite3_changes(db_)`（后台线程会干扰事务与变更计数）。
  - 不得绕过 `AppController::isBusy()` 并发写门禁。
  - 不得因 `SubscriptionPanel` 排序或搜索过滤而误将合成行「全部」（`Subitem.id == ""`）当成有效目标订阅。

## 2. 约束与前置条件

- **技术栈与编码约束**：
  - C++17，**全部项目 C++ 代码禁止使用 `auto`**。
  - 兼容 Windows + MinGW/GCC + CMake/Ninja + wxWidgets 3.3.3（`wxMSW`）。
  - 所有新增用户可见文案必须写入 `resources/i18n/strings.json`，并运行 `scripts/gen-i18n.ps1` 重新生成 `include/i18n/StringId.h` 与 `src/i18n/StringTable.cpp`（**严禁手改生成文件**），保持 `scripts/gen-i18n.ps1 -Check` 与 `tests/test_i18n.cpp` 全绿。
  - 文案键（JSON `id`）使用点分隔形式 `模块.区域.名称`，生成的 `StrId` 为下划线形式；`i18n::wxf` 使用 `{}` 顺序占位符，zh/en 的 `{}` 数量必须一致，en 不得包含 CJK 字符。
- **前置条件**：
  - 数据库已打开且 `SubItem` / `ProfileItem` 表可用。
  - `ProxyListPanel` 已启用 `wxDV_MULTIPLE`。
  - 至少存在一个非合成的真实订阅作为拖放目标。
- **wxWidgets 3.3.3 源码核验事实（`D:\vcpkg\buildtrees\wxwidgets\src\v3.3.3-bba7ea9805.clean\`）**：
  1. `datavgen.cpp:5340-5344`：在 `wxDV_MULTIPLE` 模式下，左键按下已选中行且未按 Ctrl/Shift 时，仅设置 `m_lineSelectSingleOnUp = current` 而保留完整多选集，拖拽开始时 `listCtrl_->GetSelections(selItems)` 仍包含全部选中行。
  2. `datavgen.cpp:5126-5141`：`wxEVT_DATAVIEW_ITEM_BEGIN_DRAG` 的 `event.GetItem()` 仅为鼠标按下所在单行；`event.SetDataObject(obj)` 接收的堆对象由 `datavgen.cpp` 在 `DoDragDrop` 返回后 `delete obj`；且 `DoDragDrop` 返回值被忽略。
  3. `datavgen.cpp:2251, 2272` 与 `include/wx/dataview.h:386, 463`：`wxDataViewIndexListModel` 的 `IsVirtualList()` 为 `false`（`m_root != nullptr`），走 `GetDropItemInfo` 的 `else` 分支，每行顶部 15% 与底部 15%（合计 30%）被判定为 `Above`/`Below`，非容器行会返回空 `wxDataViewItem()`；不能改用 `wxDataViewVirtualListModel`（`Resort()` 会跳过虚拟列表，`datavgen.cpp:747`）。
  4. `include/wx/generic/dataview.h:350` 与 `datavgen.cpp:6520-6527`：`wxDataViewCtrl::GetMainWindow()` 为 `public`，返回 `m_clientArea`；`wxDataViewCtrl::HitTest(point, item, col)` 期望 `wxDataViewCtrl` 坐标（内部会做 `m_clientArea->ScreenToClient(ClientToScreen(point))` 转换）。
  5. `datavgen.cpp:5266-5280`：`m_renameTimer` 仅在 `LeftUp` 启动，DnD 吞掉 `LeftUp`，拖拽不会误触发 `COL_REMARKS` 内联编辑。
  6. `datavcmn.cpp:545-552` 与 `datavgen.cpp:747`：`Resort()` 只重排 `m_root` 子节点而非 `m_hash`，因此 `model_->GetRow(item)` 返回的是 data index 而非视觉 view row（在从未调用 `RowInserted`/`RowDeleted`、`m_ordered == true` 的前提下恰好与 `getDataIndex` 一致）。
  7. `wxDataViewIndexListModel::Reset` 生成 1-based ID（`1..N`），`m_ordered == true` 时 `GetRow` 返回 `id - 1`；`wxDataViewMainWindow::Cleared()` 调用 `m_selection.Clear()` 并设 `m_currentRow = -1`；`GetItemByRow(row)` 在虚拟列表返回 `wxDataViewItem(wxUIntToPtr(row + 1))`，`HitTest` 内部用 `GetItemByRow(GetLineAt(y))`。
  8. 本机 wxWidgets 3.3.3 已启用 `wxUSE_DRAG_AND_DROP 1`，自定义格式 `wxDataFormat` 在 wxMSW 下走 `::RegisterClipboardFormat`（`src/msw/ole/dataobj.cpp:380-382`）。

## 3. 方案对比与选型

| 方案 | 概要 | 优点 | 缺点/权衡 | 结论 |
| :--- | :--- | :--- | :--- | :--- |
| **方案 A（采用）** | 拖出端用 `wxDataViewCtrl::EnableDragSource`；拖入端在 `listCtrl_->GetMainWindow()` 挂载自定义 `wxDropTarget`（100% 行高命中）；自定义格式 `application/x-validproxy-index-ids`；`wxQueueEvent` 异步解耦；**独立 SQLite 写连接** + 共享写门禁 + 同步事务批量 DAO | 复用拖出端原生多选保留与 OLE 拖放；彻底消除 30% 行高死区；独立写连接隔离连接句柄与 `sqlite3_changes()`，共享写门禁串行化 SQLite 写锁；无回调重入风险 | 需编写一个小型 `SubscriptionDropTarget` 与悬停行高亮/自动滚动逻辑 | **采用** |
| **方案 B** | 拖入端直接用 `wxDataViewCtrl::EnableDropTarget` | 代码更少 | 每行存在 30% 拒绝放置死区，光标闪烁 | 不采用 |
| **方案 C** | 两端都重写 `wxDropSource` / `wxDropTarget` 并接管鼠标事件 | 全面自定义 | 与 `wxDataViewMainWindow` 内部鼠标捕获冲突 | 不采用 |

## 4. 详细设计

### 4.1 纯 C++ 载荷编解码模块（零 wxWidgets 依赖）

- **新增文件**：`include/ProxyDragDropPayload.h`、`src/ProxyDragDropPayload.cpp`
- **链接范围**：`src/ProxyDragDropPayload.cpp` 仅加入 GUI 目标与单元测试目标（避免增大 CLI）。
- **常量**：
  - `inline constexpr const char* kProxyDragFormatId = "application/x-validproxy-index-ids";`
  - `inline constexpr std::size_t kMaxPayloadBytes = 16u * 1024u * 1024u;`（16 MiB）
  - `inline constexpr std::size_t kMaxDecodedIds = 1000000u;`（1,000,000 个 ID）
- **接口**：
  ```cpp
  namespace ui {
  namespace drag_drop {

  // 编码 indexId 列表为 UTF-8 '\n' 分隔字节流：
  // - 忽略空串
  // - 过滤含非法控制字符（unsigned char c < 0x20 || c == 0x7F）的 ID
  // - 保持首次出现顺序并去重
  std::string encodeIndexIds(const std::vector<std::string>& indexIds);

  // 从原始字节流解码 indexId 列表：
  // - 若 data == nullptr || size == 0，返回空列表
  // - 若 size > kMaxPayloadBytes（16 MiB），直接返回空列表（防御超大 HGLOBAL）
  // - 先剥离末尾连续的 '\0' 字节（兼容 OLE HGLOBAL 终止符）
  // - 对剩余字节逐字节以 unsigned char 检查：若出现 c < 0x20 && c != '\r' && c != '\n' 或 c == 0x7F（含中间嵌入 '\0'），立即返回空列表
  // - 按 '\n' 切分，去除行尾/行内 '\r'，忽略空行，保持首次出现顺序并去重
  // - 解码结果超过 kMaxDecodedIds（1,000,000 个 ID）时返回空列表
  // - 禁止对 char 直接调用 std::iscntrl（防止 UTF-8 多字节负值 UB）
  std::vector<std::string> decodeIndexIds(const void* data, std::size_t size);

  // 对已有 vector 做保序去重并过滤空串与非法控制字符 ID
  std::vector<std::string> normalizeIndexIds(const std::vector<std::string>& indexIds);

  } // namespace drag_drop
  } // namespace ui
  ```

### 4.2 数据访问层：`ProfileitemDAO::updateSubIdByIndexIds`

- **修改文件**：`include/Profileitem.h`、`src/ProfileitemDAO.cpp`
- **数据结构与签名**：
  ```cpp
  struct UpdateSubIdResult {
      bool ok = false;
      bool targetExists = true;
      int updatedCount = 0;
  };

  // 将给定 indexIds 批量移动到 targetSubId（单事务，分块 500）。
  // - db_ == nullptr：返回 {false, false, 0}。
  // - targetSubId 为空：返回 {false, false, 0}。
  // - indexIds 经去重/去空后为空：返回 {true, true, 0}。
  // - BEGIN IMMEDIATE 事务内校验 SubItem 中存在 Id = targetSubId；
  //   不存在则 ROLLBACK 并返回 {false, false, 0}。
  // - 仅更新 (Subid IS NULL OR Subid != targetSubId) 的行，避免无效写入并准确累计 sqlite3_changes(db_)。
  UpdateSubIdResult updateSubIdByIndexIds(const std::vector<std::string>& indexIds,
                                          const std::string& targetSubId);
  ```
- **SQL 与事务边界**：
  - `BEGIN IMMEDIATE;` → 校验 `SELECT 1 FROM SubItem WHERE Id = ? LIMIT 1;` → 按 `CHUNK_SIZE = 500` 执行：
    ```sql
    UPDATE ProfileItem
    SET Subid = ?
    WHERE (Subid IS NULL OR Subid != ?)
      AND IndexId IN (?, ?, ...);
    ```
  - 全部参数使用 `sqlite3_bind_text(..., SQLITE_TRANSIENT)`；每块 `SQLITE_DONE` 后立即累加 `sqlite3_changes(db_)`；任一失败 `ROLLBACK;` 并写 `LogLevel::ERR`，全部成功 `COMMIT;`（失败亦 `ROLLBACK;`）。
- **关联数据**：
  - `ProfileExItem` / `proxy_runtime_history` 仅按 `IndexId` 关联，历史测速、消息、失败数、启动数、时长、健康度自然保留。
  - `ProfileItem.IsSub` 保持不变。

### 4.3 移动服务与控制器层：`ProxyMoveService` + `AppController::moveProxiesToSubscription`

- **新增文件（wx 无关）**：`include/ProxyMoveService.h`、`src/ProxyMoveService.cpp`（仅链接 GUI 目标与单元测试目标，与 `ProxyDragDropPayload` 相同）
- **修改文件**：`src/ui/AppController.h`、`src/ui/AppController.cpp`
- **`ProxyMoveService`（纯 C++ / SQLite，无 wx 依赖，可独立单测）**：
  ```cpp
  namespace proxy_move {

  // 在独立 SQLite 写连接上执行移动事务：
  // - dbPath 为空时返回 {false, true, 0}（映射为 DbError，非 InvalidTarget）
  // - sqlite3_open_v2(dbPath.c_str(), &writerDb,
  //                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr)；
  //   打开失败返回 {false, true, 0}
  // - sqlite3_busy_timeout(writerDb, 5000)
  // - PRAGMA synchronous=NORMAL;
  // - 调用 db::models::ProfileitemDAO(writerDb).updateSubIdByIndexIds(uniqueIds, targetSubId)
  // - RAII 作用域关闭 writerDb（sqlite3_close）
  // - 不调用 DatabaseConnectionService::open()，避免重复 PRAGMA journal_mode=WAL
  //   与 CREATE INDEX 造成额外写锁竞争
  db::models::UpdateSubIdResult executeMove(const std::string& dbPath,
                                            const std::vector<std::string>& uniqueIds,
                                            const std::string& targetSubId);

  } // namespace proxy_move
  ```
- **共享写门禁（`AppController`）**：
  - 新增成员 `std::mutex dbWriteMutex_;`（或等价互斥体）。
  - 以下所有数据库写入点必须在持有 `dbWriteMutex_` 期间执行（`std::lock_guard<std::mutex>`）：
    - `probeThread_` 中的 `doTestOnlineProxies` 写入；
    - `exitListener_` 回调（`FinalizeFn` 中的 `historyDao_.finalizeStop`、`TakeoverFn` 中的 `historyDao_.insertStartWithPort`）；
    - `adoptDanglingStandaloneProxies` 写入；
    - `moveProxiesToSubscription` 的数据库移动事务（即使使用独立写连接，也通过该门禁串行化 SQLite 写锁并避免与上述写入点竞争）。
  - 约束：不得持锁跨模态对话框、UI 等待或异步任务回调；锁仅包住 DB 事务/写入语句块。
- **控制器数据结构与签名**：
  ```cpp
  enum class MoveProxiesStatus {
      Ok,
      Busy,
      InvalidTarget,
      DbError
  };

  struct MoveProxiesOutcome {
      MoveProxiesStatus status = MoveProxiesStatus::Ok;
      int requestedCount = 0;
      int movedCount = 0;
      int skippedCount = 0; // 仅 status == Ok 时等于 requestedCount - movedCount（含已在目标订阅与已不存在的行）；Busy/DbError 为 0，InvalidTarget 为 requestedCount
  };

  // 同步执行批量移动（含 Ctrl+A 大批量）；通过 ProxyMoveService 打开独立 SQLite 写连接，
  // 隔离连接句柄与 sqlite3_changes()，并由共享写门禁 dbWriteMutex_ 串行化写锁。
  MoveProxiesOutcome moveProxiesToSubscription(
      const std::vector<std::string>& indexIds,
      const std::string& targetSubId);
  ```
- **执行步骤**：
  1. `normalizeIndexIds(indexIds)` 得到 `uniqueIds` 与 `requestedCount`；为空则返回 `{Ok, 0, 0, 0}`。
  2. `targetSubId.empty()` 返回 `{InvalidTarget, requestedCount, 0, requestedCount}`。
  3. 若 `!db_` 返回 `{DbError, requestedCount, 0, 0}`。
  4. **并发写门禁**：若 `isBusy()` 为真（`TaskQueue` 中有运行中或排队任务），返回 `{Busy, requestedCount, 0, 0}`，不触碰数据库。
  5. **获取独立写连接路径**：仅取 `sqlite3_db_filename(db_, "main")`；为空直接返回 `{DbError, requestedCount, 0, 0}`（**不再回退 `config_.database_path`**，兼容内存库/临时库语义）。
  6. 持有 `std::lock_guard<std::mutex> lock(dbWriteMutex_)`，调用 `proxy_move::executeMove(dbPath, uniqueIds, targetSubId)`。
  7. 按返回值映射：
     - `!res.targetExists` → `{InvalidTarget, requestedCount, 0, requestedCount}`
     - `!res.ok` → `{DbError, requestedCount, 0, 0}`
     - 成功 → `{Ok, requestedCount, res.updatedCount, requestedCount - res.updatedCount}`，写 `LogLevel::INFO`。
- **注**：同步执行期间由 `MainFrame` 用 `wxBusyCursor` 与状态栏提示（见 §4.7），不阻塞 OLE 回调（`wxQueueEvent` 异步投递到主线程后再执行）。

### 4.4 自定义事件：`MoveProxiesToSubEvent` 与 `SubListLoadedEvent` 请求序号

- **修改文件**：`src/ui/Events.h`、`src/ui/Events.cpp`
- **新增** `wxEVT_MOVE_PROXIES_TO_SUB` 与 `MoveProxiesToSubEvent`（载荷：`indexIds_`、`targetSubId_`，提供 `takeIndexIds()` / `getIndexIds()` / `getTargetSubId()` / `Clone()`）。
- **扩展** `SubListLoadedEvent`（现有构造参数 `subs, proxyCounts, validCounts`）：新增单调请求序号 `uint64_t requestSeq_` 与访问器 `getRequestSeq()`（默认 `0` 保持兼容）。
- **`AppController::loadSubscriptionsAsync`**：每次调用以原子递增序号（如 `std::atomic<std::uint64_t> subListRequestSeq_{0};` → `const std::uint64_t seq = ++subListRequestSeq_;`）随事件携带；失败时投递的空 `SubListLoadedEvent({}, {})` 同样携带该序号。
- **`MainFrame`**：记录已见最大序号 `lastSubListRequestSeq_`；`wxEVT_SUB_LIST_LOADED` handler 中若 `evt.getRequestSeq() < lastSubListRequestSeq_` 则忽略（过期事件不覆盖新数据）；否则更新 `lastSubListRequestSeq_ = evt.getRequestSeq()` 再应用。

### 4.5 订阅模型与面板：`SubscriptionListModel` & `SubscriptionPanel`

- **修改文件**：
  - `src/ui/SubscriptionListModel.h` / `src/ui/SubscriptionListModel.cpp`
  - `src/ui/SubscriptionPanel.h` / `src/ui/SubscriptionPanel.cpp`
- **`SubscriptionListModel` 新增接口**：
  ```cpp
  // 从 wxDataViewItem 解析对应的内部数据索引（兼容 idOffset_）。
  // 注意：依赖 m_ordered == true（本模型从未调用 RowInserted/RowDeleted，仅 Reset/Resort）；
  // 若 item 无效或越界，返回 -1。
  int getDataIndexForItem(const wxDataViewItem& item) const;

  // 返回 item 对应的订阅 ID（空串表示合成行「全部」或无效项）。
  std::string getSubIdForItem(const wxDataViewItem& item) const;
  ```
- **统一经模型接口读取（兼容 `idOffset_`，行为等价）**：
  - `SubscriptionPanel.cpp:122`（`wxEVT_DATAVIEW_ITEM_VALUE_CHANGED` toggle 启用状态）：改用 `model_->getDataIndexForItem(event.GetItem())`，`dataIdx == 0` 视为「全部」并恢复 `true`，`dataIdx > 0` 按 `subs_[dataIdx].id` 更新。
  - `SubscriptionPanel.cpp:316`（`getSelectedSubId()`）：改用 `model_->getSubIdForItem(listCtrl_->GetSelection())`（对「全部」返回空串）。
  - `SubscriptionPanel.cpp:348`（`onSelectionChanged()`）：改用 `model_->getSubIdForItem(sel)`。
  - 说明：钉住的 wx 3.3.3 上 `idOffset_ == 1`，上述读取与旧 `wxPtrToUInt(sel.GetID()) - 1` 行为等价；改造目的为兼容 `idOffset_` 与统一入口，并非修复现存排序错位。
- **异步刷新状态保留（`updateSubscriptionList`）**：
  - 抽取共享私有 helper `rebuildDisplayList(const wxString& query)`：按 `query` 从 `allSubs_` / `allProxyCounts_` / `allValidProxyCounts_` 重建 `subs_` / `proxyCounts_` / `validProxyCounts_`（保留合成行「全部」`id == ""`），设置模型数据并 `Reset(0); Reset(size); detectIdOffset();`；`updateSubscriptionList` 与 `filterBySearch` 共用该 helper，消除重复逻辑。
  - 刷新前记录：
    - `prevHadSelection = listCtrl_->GetSelection().IsOk()`；
    - `prevWasAll`：当前选中为合成行「全部」（`getDataIndexForItem(sel) == 0`，或 `getSubIdForItem(sel).empty() && sel.IsOk()`）；
    - `prevSelectedSubId = getSelectedSubId()`（非「全部」时非空）；
    - `prevSortState = sortState_`；`lastSearchQuery_`（新增成员，仅由 `filterBySearch` 维护）。
  - 保存新 `allSubs_` / `allProxyCounts_` / `allValidProxyCounts_` 后调用 `rebuildDisplayList(lastSearchQuery_)`。
  - 若 `prevSortState.direction != SortDirection::None`：恢复 `sortState_`、设置列排序指示器并调用 `model_->Resort()`；否则清除排序指示器。
  - **确定性选区恢复规则**（`Reset` 会清空 `wxDataViewMainWindow` 选区）：
    - 若 `prevWasAll` 为真：选中「全部」行（`getDataIndexForItem` 为 0 的 item）并 `EnsureVisible`；
    - 否则若 `prevSelectedSubId` 非空且 `selectSubBySubId(prevSelectedSubId)` 找到行：恢复选中并 `EnsureVisible`；
    - 否则（找不到或刷新前无选区）：清空选区（`UnselectAll()`），不保留悬空选中。
- **自定义 100% 行高拖放目标（挂载于 `listCtrl_->GetMainWindow()`）**：
  - 内部类 `SubscriptionDropTarget : public wxDropTarget`，构造时传入 `new wxCustomDataObject(wxDataFormat(wxString::FromUTF8(ui::drag_drop::kProxyDragFormatId)))` 与宿主 `SubscriptionPanel*`。
  - **坐标转换与命中**：
    ```cpp
    wxWindow* mainWin = listCtrl_->GetMainWindow();
    const wxPoint ctrlPt = listCtrl_->ClientToScreen(...); // 见下方说明
    ```
    - 具体：OLE 回调的 `(x, y)` 为 `mainWin` 客户区坐标；先 `mainWin->ClientToScreen(wxPoint(x, y))` 再 `listCtrl_->ScreenToClient(...)` 得到 `ctrlPt`，调用 `listCtrl_->HitTest(ctrlPt, item, col)`。
    - 100% 覆盖整行高度，无顶部/底部 15% 死区。
    - 解析 `targetSubId = model_->getSubIdForItem(item)`；`!item.IsOk() || targetSubId.empty()`（空白区或合成行「全部」）判定为不可放置。
  - **有效性判定（`OnDragOver` / `OnDrop` 共用）**：
    - 无宿主控制器（`controller_ == nullptr`）或 `controller_->isBusy()` 为真 → 不可放置：清除悬停高亮、返回 `wxDragNone`，**不弹框**（实际繁忙提示由 `MainFrame` 收到事件后按分状态动作表处理；前置判定仅避免无效高亮）。
    - 命中空白区或合成行「全部」→ 不可放置，并在该区域绘制提示文案 `ProxyList_Hint_InvalidTarget`（zh “不能放到「全部」行，请拖到具体订阅行” / en “Drop onto a specific subscription, not the All row”）。
    - 命中具体订阅行但该订阅下无代理（空订阅）且鼠标位于该行时 → 仍可放置，但绘制提示文案 `ProxyList_Hint_EmptySubscription`（zh 含“请先添加订阅”，如 “该订阅暂无代理，请先添加订阅” / en “This subscription has no proxies yet; add a subscription first”）。具体：`allProxyCounts_[targetSubId] == 0` 时在悬停行/提示区绘制该文案。
  - **悬停高亮规范**：
    - 使用 `wxSYS_COLOUR_HIGHLIGHT` 颜色，边框/填充宽度 `FromDIP(2)`，覆盖整行（从行顶到底，含所有列宽）。
    - 每次 `OnDragOver` 均重新 `HitTest` 计算当前命中行；当命中行变化时仅对旧行调用 `RefreshRect(oldRect)`；对新行用 `wxClientDC` 直接绘制高亮（不调用 `RefreshRect`，避免擦除重绘抖动）；并确保此前可能残留的旧行已刷新清除。
    - 列表滚动或刷新（`OnDragOver` 重新命中、自动滚动 tick）时清除旧高亮并重绘当前高亮行；`OnLeave`/`OnDrop` 清除高亮并 `RefreshRect` 旧行。
  - **自动滚动（`wxTimer` 成员）**：
    - `SubscriptionDropTarget` 持有 `wxTimer`（间隔约 50–100 ms）。
    - `OnDragOver` 中当鼠标 y 距 `mainWin` 客户区上边缘或下边缘 `< FromDIP(24)` 时启动定时器；否则停止。
    - 定时回调：根据当前鼠标位置调用 `listCtrl_->EnsureVisible(相邻行 item)`（向上/向下滚动一行），随后重新 `HitTest` 当前鼠标坐标并刷新高亮与提示；`OnLeave`/`OnDrop` 停止定时器。
  - **`OnDragOver(x, y, def)`**：
    - 按上述有效性判定：不可放置时清除高亮（并在空白/「全部」区域绘制 `InvalidTarget` 提示）返回 `wxDragNone`；有效则更新高亮/提示、维护自动滚动定时器并返回 `wxDragMove`。
  - **`OnLeave()`**：停止自动滚动定时器，清除悬停高亮与提示并刷新旧行区域。
  - **`OnDrop(x, y)`**：停止定时器，清除悬停高亮；仅当命中有效非「全部」订阅行且 `!controller_->isBusy()` 时返回 `true`，否则 `false`。
  - **`OnData(x, y, def)`**：
    - 再次校验命中的 `targetSubId` 非空且 `controller_` 可用且 `!controller_->isBusy()`。
    - 调用 `GetData()`，从 `wxCustomDataObject` 读取 `GetDataSize()` 与 `GetData()`，经 `ui::drag_drop::decodeIndexIds(...)` 解码；为空则返回 `wxDragNone`。
    - 向 `wxGetTopLevelParent(panel_)` 调用 `wxQueueEvent(topLevel, new MoveProxiesToSubEvent(std::move(indexIds), targetSubId))`（异步解耦，避免 OLE 回调重入）。
    - 返回 `wxDragMove`。
  - **析构清理**：停止定时器；`listCtrl_->GetMainWindow()->SetDropTarget(nullptr);` 防止销毁顺序问题（wxWindow 析构会 delete dropTarget；回调中需检查 `panel_` 有效）。

### 4.6 拖出端与「订阅 + 搜索」交集：`ProxyListPanel`

- **修改文件**：`src/ui/ProxyListPanel.h`、`src/ui/ProxyListPanel.cpp`
- **拖拽源初始化**：
  - `listCtrl_->EnableDragSource(wxDataFormat(wxString::FromUTF8(ui::drag_drop::kProxyDragFormatId)));`
  - `Bind(wxEVT_DATAVIEW_ITEM_BEGIN_DRAG, &ProxyListPanel::onBeginDrag, this);`
- **`onBeginDrag(wxDataViewEvent& event)`**：
  1. 校验 `model_` 与 `event.GetItem().IsOk()`，否则 `event.Veto(); return;`。
  2. `wxDataViewItemArray selItems; listCtrl_->GetSelections(selItems);`
  3. 判断 `draggedItem` 是否在 `selItems` 中：在则收集 `selItems` 全部有效行的 `indexId`；不在则仅收集 `draggedItem` 的 `indexId`。
  4. 调用 `ui::drag_drop::encodeIndexIds(indexIds)`，若为空则 `event.Veto(); return;`。
  5. 经 `normalizeIndexIds`（或编码前去重计数）得到去重后数量；若数量 > 1，通过顶层窗口 `MainFrame::setStatusNotice(i18n::wxf(StrId::ProxyList_Status_DraggingProxies, { wxString::Format("%d", count) }))` 显示拖拽数量提示（zh “将移动 {} 个选中代理” / en “Moving {} selected proxies”）。
  6. 重置双击模拟状态 `lastSelItem_ = wxDataViewItem(); lastSelTime_ = 0;`。
  7. 堆分配 `wxCustomDataObject* dataObj = new wxCustomDataObject(wxDataFormat(wxString::FromUTF8(ui::drag_drop::kProxyDragFormatId)));`，`dataObj->SetData(payload.size(), payload.data());`。
  8. `event.SetDataObject(dataObj);`（所有权移交 `datavgen.cpp`），`event.SetDragFlags(wxDrag_DefaultMove);`。
- **「订阅 + 搜索」交集与 ASCII 大小写不敏感**：
  - 新增成员 `wxString lastSearchQuery_;`（记录最近一次代理搜索词，**仅由 `filterBySearch` 维护**）。
  - 抽取私有 helper `static bool matchesSearchQuery(const db::models::Profileitem& p, const std::string& asciiLowerQuery);`：仅按 **ASCII 大小写不敏感**规则匹配——查询词与字段均以 ASCII 规则小写后比较（只转换 `A-Z` 到 `a-z`，不改变非 ASCII 字节），匹配 `p.address`、`p.remarks`、`p.region`、`p.indexid`。
  - 抽取私有 helper `rebuildVisibleProxies(bool preserveSort);`：
    - 从 `allProxies_` 过滤：先满足 `currentSubId_.empty() || p.subid == currentSubId_`，再满足 `asciiLowerQuery.empty() || matchesSearchQuery(p, asciiLowerQuery)`。
    - 保留 `proxiesFull_` / `proxiesGen_` 快路径优化（仅当 `currentSubId_.empty() && lastSearchQuery_.IsEmpty()` 时 `proxiesFull_ = true`）。
    - 当 `preserveSort` 为 `true` 时，保存并在双 `Reset` 后恢复 `sortState_`、列排序指示器与 `model_->Resort()`；否则清空排序状态。
  - `filterBySearch(const wxString& query)` 更新 `lastSearchQuery_ = query;`，并调用 `rebuildVisibleProxies(true)`。
  - `applySubscriptionFilter(const std::string& subId)` 在 `!cacheReady_` 时走 `reloadFromDatabase()`；否则更新 `currentSubId_ = subId;`，并调用 `rebuildVisibleProxies(false)`（切换订阅沿用既有重置排序体验，且保持当前 `lastSearchQuery_` 生效）。
- **增量移动刷新 `applyProxiesMoved`**（无搜索词参数）：
  ```cpp
  void applyProxiesMoved(const std::vector<std::string>& indexIds,
                         const std::string& targetSubId);
  ```
  1. 构建 `std::unordered_set<std::string>` 命中集。
  2. 原地更新 `allProxies_` 中命中项的 `p.subid = targetSubId`。
  3. `++allProxiesGen_; proxiesFull_ = false; proxiesGen_ = 0;`
  4. 若 `cacheReady_`，调用 `rebuildVisibleProxies(true)`（**在双 Reset 前保存并恢复 `sortState_` 与 `Resort()`**）。
  5. **确定性选区与详情规则**（`Reset` 清空列表选区，因此移动前先记录 `prevSelectedIndexId = getSelectedIndexId()`）：
     - 重建后若 `prevSelectedIndexId` 仍存在于当前视图（`model_->findRowByIndexId(prevSelectedIndexId) >= 0`）：选中该行并 `EnsureVisible`；
     - 否则（原选中代理已移出当前视图，或原无选中）：
       - 若当前视图非空：调用 `selectFirstProxy()` 选中第一行并发送 `ProxySelectionEvent`；
       - 若当前视图为空：清空选区，`MainFrame` 负责将 `ProxyDetailPanel` 清空（`UpdateDetail(..., nullptr)`）；
     - 结果：代理列表选区与详情面板状态确定，不保留悬空选中项。
  - 说明：`applyProxiesMoved` 不读取也不修改 `lastSearchQuery_`；`MainFrame` 不再提取搜索框文本传给代理面板。

### 4.7 协调层：`MainFrame`

- **修改文件**：`src/ui/MainFrame.cpp`、`src/ui/MainFrame.h`
- **绑定 `wxEVT_MOVE_PROXIES_TO_SUB`**：
  1. 若 `!controller_` 返回。
  2. `syncToolbarState();`
  3. `const std::vector<std::string> indexIds = evt.takeIndexIds();`
  4. `const std::string targetSubId = evt.getTargetSubId();`
  5. 计算目标订阅显示名：`targetName = controller_->getSubscriptionRemarks(targetSubId)`（返回 `remarks`，即列表名称列使用的名称）；为空时回退 `targetSubId`。
  6. 执行中提示：`setStatusNotice(i18n::wxf(StrId::ProxyList_Status_MovingProxies, { wxString::Format("%d", static_cast<int>(indexIds.size())), wxString::FromUTF8(targetName.c_str()) }))`，并用 `wxBusyCursor` 包裹同步调用 `controller_->moveProxiesToSubscription(indexIds, targetSubId)`。
  7. **分状态动作表**：
     | 状态 | 动作 |
     | :--- | :--- |
     | `Busy` | 仅弹出警告框：`wxMessageBox(i18n::wx(StrId::ProxyList_Move_Busy), i18n::wx(StrId::ProxyList_Dialog_MoveTitle), wxOK \| wxICON_WARNING)`；不刷新列表、不改状态。 |
     | `InvalidTarget` | 弹出警告框 `ProxyList_Move_InvalidTarget`（标题 `ProxyList_Dialog_MoveTitle`），写 `LogLevel::WARN`，并异步调用 `controller_->loadSubscriptionsAsync(this)` 刷新订阅列表。 |
     | `DbError` | 弹出错误框 `ProxyList_Move_DbError`（标题 `ProxyList_Dialog_MoveTitle`，`wxICON_ERROR`），写 `LogLevel::ERR`。 |
     | `Ok && movedCount == 0` | 仅 `setStatusNotice(i18n::wx(StrId::ProxyList_Status_MoveNone))`；不调用 `applyProxiesMoved`、不刷新订阅列表。 |
     | `Ok && movedCount > 0` | 见下方步骤 8。 |
  8. **`Ok && movedCount > 0` 动作**：
     - 在调用 `applyProxiesMoved` **之前**捕获 `const std::string selIdBefore = proxyPanel_->getSelectedIndexId();`（供详情刷新判断）。
     - 调用 `proxyPanel_->applyProxiesMoved(indexIds, targetSubId)`（无搜索词参数）。
     - **刷新 `ProxyDetailPanel`**：重建后读取 `const std::string postSelId = proxyPanel_->getSelectedIndexId();`；若 `detailPanel_` 存在：
       - `postSelId` 非空：通过 `controller_->getProxyByIndexId(postSelId)` 取最新 `Profileitem`，调用 `detailPanel_->UpdateDetail(postSelId, "", "", "", "", 0, "", proxy)` 刷新全部字段（覆盖原选中仍留在视图与选区切到第一行两种情况）；
       - `postSelId` 为空：调用 `detailPanel_->UpdateDetail("", "", "", "", "", 0, "", nullptr)` 清空详情。
     - 调用 `controller_->loadSubscriptionsAsync(this)` 异步刷新订阅计数（`SubscriptionPanel` 内部按 §4.5 确定性规则恢复选区、搜索过滤与排序状态）。
     - 调用 `setStatusNotice(i18n::wxf(StrId::ProxyList_Status_MoveSuccess, { wxString::Format("%d", outcome.movedCount), wxString::FromUTF8(targetName.c_str()), wxString::Format("%d", outcome.skippedCount) }))` 显示已移动数量、目标订阅名称与跳过数量。
  9. **`wxEVT_SUB_LIST_LOADED` 请求序号**：`MainFrame` 维护 `uint64_t lastSubListRequestSeq_ = 0;`；handler 中若 `evt.getRequestSeq() < lastSubListRequestSeq_` 直接忽略过期事件；否则更新 `lastSubListRequestSeq_` 后应用数据（含 `SubscriptionPanel::loadSubscriptions`）。
- **配套小接口**：在 `ProxyListPanel` 增加 `std::string getSelectedIndexId() const;` 供 `MainFrame` 刷新详情面板使用。
- **文案键清单（zh/en/占位符，全部为新增）**：
  | 文案键（JSON id） | 生成的 `StrId` | zh | en | 占位符 |
  | :--- | :--- | :--- | :--- | :--- |
  | `ProxyList.Status.DraggingProxies` | `ProxyList_Status_DraggingProxies` | 将移动 {} 个选中代理 | Moving {} selected proxies | 1 个 `{}`（数量） |
  | `ProxyList.Status.MovingProxies` | `ProxyList_Status_MovingProxies` | 正在移动 {} 个代理到「{}」… | Moving {} proxies to “{}”… | 2 个 `{}`（数量、目标名称） |
  | `ProxyList.Status.MoveSuccess` | `ProxyList_Status_MoveSuccess` | 已移动 {} 个代理到「{}」，跳过 {} 个 | Moved {} proxies to “{}” ({} skipped) | 3 个 `{}`（移动数、目标名称、跳过数） |
  | `ProxyList.Status.MoveNone` | `ProxyList_Status_MoveNone` | 未移动任何代理（可能已在目标订阅中或已不存在） | No proxies were moved (they may already belong to the target subscription or no longer exist) | 0 |
  | `ProxyList.Move.Busy` | `ProxyList_Move_Busy` | 任务队列有任务（执行中或排队），无法移动代理，请先清理队列 | The task queue is busy (a task is running or queued); clear the queue before moving proxies | 0 |
  | `ProxyList.Move.InvalidTarget` | `ProxyList_Move_InvalidTarget` | 目标订阅不存在，无法移动代理 | The target subscription does not exist; cannot move proxies | 0 |
  | `ProxyList.Move.DbError` | `ProxyList_Move_DbError` | 移动代理时数据库写入失败，请查看日志 | Failed to write to the database while moving proxies; see the log | 0 |
  | `ProxyList.Hint.InvalidTarget` | `ProxyList_Hint_InvalidTarget` | 不能放到「全部」行，请拖到具体订阅行 | Drop onto a specific subscription, not the All row | 0 |
  | `ProxyList.Hint.EmptySubscription` | `ProxyList_Hint_EmptySubscription` | 该订阅暂无代理，请先添加订阅 | This subscription has no proxies yet; add a subscription first | 0 |
  | `ProxyList.Dialog.MoveTitle` | `ProxyList_Dialog_MoveTitle` | 移动代理 | Move Proxies | 0 |

## 5. 输入、输出与验收标准

### 5.1 输入

- **用户手势**：在 `ProxyListPanel` 中单选或多选代理行后拖拽至 `SubscriptionPanel` 的目标订阅行（`wxEVT_DATAVIEW_ITEM_BEGIN_DRAG` 触发载荷编码）。
- **载荷**：自定义格式 `application/x-validproxy-index-ids` 的 UTF-8 `'\n'` 分隔 `indexId` 列表（解码上限 16 MiB / 1,000,000 个 ID；忽略空串、去重、过滤控制字符）。
- **目标**：命中行对应的 `Subitem.Id`（非空；合成行「全部」`id == ""` 非法）。
- **运行状态**：`AppController::db_` 已打开且 `sqlite3_db_filename(db_, "main")` 非空；`controller_->isBusy()` 为假；`SubscriptionPanel` 已挂载 `SubscriptionDropTarget`。

### 5.2 输出

- **数据库**：`ProfileItem.Subid` 批量更新为目标订阅（单事务分块 500，保留 `ProfileExItem` / `proxy_runtime_history` 关联数据）。
- **控制器结果**：`MoveProxiesOutcome { status, requestedCount, movedCount, skippedCount }`。
- **UI 状态**：
  - `ProxyListPanel` 视图按 `currentSubId_ ∩ ASCII 大小写不敏感搜索` 重建，保留排序，选区与详情确定性更新；
  - `SubscriptionPanel` 异步刷新计数并按 `prevWasAll` / `prevSelectedSubId` 确定性恢复选区、搜索词与排序；
  - `ProxyDetailPanel` 刷新或清空；状态栏与对话框按 §4.7 分状态动作表显示；
  - `LogLevel::INFO/WARN/ERR` 日志记录移动结果与异常。

### 5.3 验收标准

  1. **AC-1（单选移动与持久化）**：订阅 A 单选 1 个代理拖到 B，代理从 A 消失、出现在 B，A/B 总数与有效数异步更新，重启后 DB 持久化一致。
  2. **AC-2（多选移动与数量提示）**：Ctrl/Shift 多选多个代理（含不连续行），按住任一已选行拖到 B，全部选中代理均被移动；开始拖拽多选时状态栏显示 `ProxyList_Status_DraggingProxies`（含去重后数量）。
  3. **AC-3（100% 行高命中、高亮、自动滚动与非法目标拒绝）**：悬停/松手在订阅行顶部 5% 与底部 5% 均可正常接受放置并显示整行高亮；拖至合成行「全部」（无论排序后位于第几行）、空白区、列头或窗口外均拒绝放置并显示 `ProxyList_Hint_InvalidTarget`；悬停空订阅行显示 `ProxyList_Hint_EmptySubscription`；拖到列表上下边缘 `FromDIP(24)` 内自动滚动；`isBusy()` 时不高亮且 `OnDrop` 返回拒绝。
  4. **AC-4（混合源与同订阅幂等）**：「全部」视图下多选分属 A/B 的代理拖到 B，仅原属 A 的被移动，原属 B 的被跳过；全部已在目标订阅或不存在时状态栏显示 `ProxyList_Status_MoveNone`，不调用 `applyProxiesMoved`、不刷新订阅列表。
  5. **AC-5（历史数据保留）**：移动已有延迟、失败数、启动数、时长、健康度的代理后，上述列值完整保留。
  6. **AC-6（并发写门禁与独立写连接）**：`TaskQueue` 有运行中或排队任务时拖拽被拒绝并提示 `ProxyList_Move_Busy`；用临时文件 SQLite 打开共享读连接 + 独立写连接，并发读写同时调用 `ProxyMoveService`，断言事务隔离与 `sqlite3_changes()` 准确；验证共享写门禁 `dbWriteMutex_` 覆盖 `probeThread_` / `exitListener_` / `adoptDanglingStandaloneProxies` / 拖拽移动事务且不持锁跨模态或 UI 等待；wx 依赖受限时提供文档化手动验证步骤。
  7. **AC-7（历史 NULL Subid）**：`Subid IS NULL` 的代理可成功移入目标订阅；且因 `countBySubId()` 忽略 `NULL`，移入后「全部」汇总同步 +1。
  8. **AC-8（排序与搜索交集一致）**：
     - `SubscriptionPanel` 排序与搜索后：拖放命中准确、toggle 启用状态与选择行不出错位（统一经 `getDataIndexForItem`/`getSubIdForItem` 兼容 `idOffset_`）、刷新后按 `prevWasAll` / `prevSelectedSubId` 恢复选中行/搜索词/排序状态；
     - `ProxyListPanel` 启用排序与搜索后：搜索结果恒为 `currentSubId_ ∩ searchQuery`（仅 ASCII 大小写不敏感：查询词与字段均以 ASCII 规则小写后比较）；在订阅搜索框输入 `"US"` 时拖拽不会误过滤代理列表；移动后保留代理列表排序状态与当前 `lastSearchQuery_`。
  9. **AC-9（选区与详情面板同步）**：在「全部」视图下移动当前选中代理后，`ProxyDetailPanel` 的 `Subid` 字段立即更新；若原选中代理已移出当前视图，选区清空或切到第一行（非空时），详情面板清空或显示新选中代理；重建后选区确定无悬空项。
  10. **AC-10（外部文本防护）**：从外部拖入普通文本到 `SubscriptionPanel` 被拒绝。
  11. **AC-11（工程门禁）**：新增 C++ 代码无 `auto`；`resources/i18n/strings.json` 经 `scripts/gen-i18n.ps1` 生成且 `-Check` 退出码 `0`；CTest 中 `ProxyDragDropTest`（`test_proxy_drag_drop`）与 `I18nTest`（`test_i18n`）通过；Debug 构建与全量 CTest 通过；UI 验收执行 `scripts/build-and-test.bat` 且 Task 6 用例/人工验收项通过；AC-1..AC-11 追踪表见 Plan Task 6。

## 6. 已知限制与领域交互说明

- **`Deduplicator::deduplicatePhase0()` 交互（v1.0 仅说明）**：当配置了 `dedup_subids` 时，去重或自动任务会将满足 `pe.Delay > 0 AND pe.Delay != '-1'` 的代理统一 `UPDATE ProfileItem SET SubId = dedup_subids[0]`（见 `src/update/Deduplicator.cpp:100-115`），这可能把用户手动拖入其他订阅的有效代理再次移回 `dedup_subids[0]`。v1.0 不增加手工锁定标记，后续如有需求单独设计。
- **`SubitemUpdaterV2::updateProfileItems`**：去重键全局唯一，后续更新源订阅 A 不会将已移到 B 的节点重复插回 A。
- **`countBySubId()` / `countValidBySubId()`**：SQL 按 `GROUP BY SubId` 统计且忽略 `SubId IS NULL`，因此将历史 `NULL` 代理移入某订阅后，「全部」计数同步 +1 属预期行为。
- **独立代理 / 代理池**：均按 `IndexId` 管理，移动归属订阅不影响运行中代理进程。
- **大批量拖拽**：按用户决策同步执行，无硬数量上限；分块 `500`、单事务 + 主键 `IndexId IN (...)` 更新；执行期间显示 `wxBusyCursor` 与 `ProxyList_Status_MovingProxies` 状态提示。
- **内存/临时库**：`sqlite3_db_filename(db_, "main")` 为空时直接返回 `DbError`（不回退 `config_.database_path`）；使用临时文件 SQLite 的测试不受影响。

## 7. 变更文件清单

| 文件 | 变更类型 | 职责 |
| :--- | :--- | :--- |
| `include/ProxyDragDropPayload.h` / `src/ProxyDragDropPayload.cpp` | 新增 | 纯 C++ 载荷编解码与校验（含 16 MiB / 1,000,000 ID 上限） |
| `include/ProxyMoveService.h` / `src/ProxyMoveService.cpp` | 新增 | wx 无关独立写连接移动服务（open/busy_timeout/synchronous=NORMAL/调用 DAO） |
| `include/Profileitem.h` / `src/ProfileitemDAO.cpp` | 修改 | `UpdateSubIdResult` 与 `updateSubIdByIndexIds` |
| `src/ui/AppController.h` / `src/ui/AppController.cpp` | 修改 | `MoveProxiesStatus` / `MoveProxiesOutcome` / `moveProxiesToSubscription`（独立写连接 + 共享写门禁 `dbWriteMutex_`）；`loadSubscriptionsAsync` 请求序号 |
| `src/ui/Events.h` / `src/ui/Events.cpp` | 修改 | `MoveProxiesToSubEvent`；`SubListLoadedEvent` 增加 `requestSeq_` |
| `src/ui/SubscriptionListModel.h` / `src/ui/SubscriptionListModel.cpp` | 修改 | `getDataIndexForItem` / `getSubIdForItem` |
| `src/ui/SubscriptionPanel.h` / `src/ui/SubscriptionPanel.cpp` | 修改 | `SubscriptionDropTarget`（100% 行高 + 高亮/自动滚动/提示）+ 状态保留（`prevWasAll`）+ 统一经模型接口读取 |
| `src/ui/ProxyListPanel.h` / `src/ui/ProxyListPanel.cpp` | 修改 | 拖拽源 + 数量提示 + `applyProxiesMoved`（无搜索参数）+ 「订阅 + 搜索」交集 + `getSelectedIndexId` |
| `src/ui/MainFrame.h` / `src/ui/MainFrame.cpp` | 修改 | 绑定 `wxEVT_MOVE_PROXIES_TO_SUB`、分状态动作表、执行中提示、详情刷新、请求序号过滤 |
| `resources/i18n/strings.json` → `scripts/gen-i18n.ps1` | 修改/生成 | 10 条新增双语文案生成 `StringId.h` 与 `StringTable.cpp` |
| `CMakeLists.txt` | 修改 | 注册 `ProxyDragDropPayload.cpp` / `ProxyMoveService.cpp`（GUI 与单测）与 `test_proxy_drag_drop`、`add_test(NAME ProxyDragDropTest ...)` |
| `tests/test_proxy_drag_drop.cpp` | 新增 | Google Test `TEST_F` 回归测试（payload、DAO、ProxyMoveService 并发、model 映射、搜索交集） |
| `tests/ui/TestProxyDragDrop.cpp` | 新增 | UI 自动化用例（事件绑定/移动后行/订阅计数/状态栏文案；OLE 不可驱动项标人工验收） |
| `docs/INDEX.md` / `docs/plans/project-plans-tracker.md` | 修改 | 交付阶段登记 |
