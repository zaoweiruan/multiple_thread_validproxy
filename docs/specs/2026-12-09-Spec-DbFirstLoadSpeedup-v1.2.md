# Spec 2026-12-09 大库首次加载提速方案 v1.2

- **文档编号**: `2026-12-09-Spec-DbFirstLoadSpeedup`
- **类型**: spec / 性能方案
- **模块**: `AppController`、`ProxyListPanel`、`ProxyListModel`、`SubscriptionPanel`、`ProfileitemDAO`、`ProfileExItemDAO`、`utils::buildProxyListMaps`
- **日期**: 2026-12-09
- **状态**: 🚧 部分实施（`db_read_speed` 分支；P0 埋点 + P1 投影/并行启动 + P2 部分已落地，见 §9）
- **目标库**: `test/guiNDB.db`（160 MB；320,621 ProfileItem / 320,626 ProfileExItem / 53 SubItem；`journal_mode=delete`）

## 0. 评审结论与修订

### 第一轮（v1.0 → FAIL）

- GUI 启动实际是 `dao.getAll()` 全表 **320,621 行**，不是配置 SQL 的 11,694 行；
- `TEMP` 与 `query_only` 互斥；scoped Ex 在大订阅反而更慢；
- 配置 SQL 会隐藏代理/丢 Region/计数不一致，不采用；
- `setMaps` 深拷贝、`computeBatch` 空转、计数仍在 UI 线程。

### 第二轮（v1.1 → PASS WITH CHANGES）

| 发现 | 本版处理 |
|---|---|
| `refreshResultsFor(proxies_ ids)` 是逐 id 查询，146k 行会变 14 万次 | 删除该路径；新增分块 `getByIndexIds`；未知变更集仍用全量刷新（后台） |
| `exPos_` / `rowPos_` 在 UI 线程构建但从未读取 | **删除**（P1） |
| 备注编辑“按 IndexId 持久化”不成立 | 明确：当前仅内存、不持久化，属既有缺陷，**out of scope**；删除相关验收 |
| 7 列投影只减少读取/解析，不减少内存 | 区分 payload 与 `sizeof(Profileitem)`；RSS 不做硬门槛；索引视图提升为 P0 后必需项 |
| P1 预算算不到 p50 | 增加并行启动（订阅与 proxy 同时读）；P2 单 map/move 为**硬前置**；重定 t0/t_end 与分段预算 |
| 计数还漏 `SubscriptionPanel.cpp:288` 回退 | P3 明确删除/守卫该回退，两条查询都进后台 |
| `refreshResultsFor` 传 `before` 给 `syncHistoryFor` 是既有 bug | 列为 P4.5 前置修复（传 `cached/*rit`） |
| `journal_size_LIMIT` 拼写“修复”是 no-op | 删除该条；SQLite pragma 名大小写不敏感 |
| 冷启动库并非 WAL | 修正验收方法：`journal_mode=delete`，需缓存驱逐/复制策略 |

## 1. 现状（已核对）

1. `MainFrame` 构造末尾 → `loadSubscriptionsAsync()`（后台）→ UI 事件 → 首次选中订阅 → `loadProxiesAsync(firstSub)`（后台）。
2. `loadProxiesAsync()`：`ProfileitemDAO::getAll()`（全表 320,621 行 / 36 列）、`ProfileExItemDAO::getAll()`（320,626 行）、6 map。
3. UI 应用：
   - `model_->setMaps(std::move(maps))` 实为 `const&` **6 map 深拷贝**；
   - `applySubscriptionFilter` 对选中订阅逐行复制 `Profileitem`；
   - `exPos_`/`rowPos_` 在 UI 线程构建但**从未被读取**。
4. `refreshResults()`（测试/更新后，UI 线程）：全量 Ex + `computeBatch`（结果丢弃）+ 全量 map 重建。
5. 订阅计数：`loadSubscriptionsAsync` 只算 total；`SubscriptionPanel.cpp:288` 在 UI 线程算 valid；5 个同步 `loadSubscriptions()` 调用点会跑两次全表查询。

## 2. 基线

| 操作 | 行数 | 时间 |
|---|---|---|
| `SELECT *` ProfileItem（36 列，payload 51 MB） | 320,621 | 2.6–3.9 s |
| 7 列投影（payload 18.8 MB） | 320,621 | 0.70–0.96 s |
| `SELECT *` ProfileExItem（payload 18.7 MB） | 320,626 | 0.80–1.31 s |
| `countBySubId` | 45 组 | 0.20–0.43 s |
| `countValidBySubId` | 1 组（本库仅 386 行 delay>0） | 0.03–0.10 s |
| 合并计数 | 45 组 | 0.55–0.87 s（更慢，不采用） |
| 分块 `IN` 读 Ex（11,694 id） | 11,694 | 0.054 s |
| 最大订阅 scoped Ex（146k） | 146,441 | 1.36–1.72 s（> 全表） |

**内存口径**：`Profileitem` 含 36 个 `std::string`，`sizeof ≈ 1.2 kB/row`；全表缓存约 390 MB，7 列 lite 对象仍约 95 MB（空 string 仍占对象空间）。**投影的收益是读取/解析时间，不是 RSS。**

## 3. 目标

**计时定义**：`t0 = MainFrame` 构造入口；`t_end = 首次 applySubscriptionFilter 后完成一次 paint（proxies 非空）`。进程/框架初始化单列，不混入 p50。

- 首屏：p50 ≤ 2.0 s / p95 ≤ 3.0 s（P0 校准；由 P1+P2+并行启动共同达成）。
- 启动段 UI 线程：**0 次计数 SQL**；无单次 ≥50 ms 的 UI SQL；无 ≥100 ms 的整行复制。
- 列表缓存 7 列；完整 `Profileitem` 按 `IndexId` 懒加载。
- `ProxyListMaps` 单 map；`setMaps` 零深拷贝；删除空转 `computeBatch`。
- 不改变列表行集、默认顺序、搜索/排序、详情/测试/启动/导出。

### 非目标

- 备注编辑持久化（当前未实现，单独缺陷单）。
- `database.sql` 作为 GUI 列表源；新增索引（需单独决策）。
- 分页、排序算法重写、批量测试并发。

## 4. 方案

### P0 测量与验收脚手架

- `[StartupPerf]`（INFO）分段：t0、订阅/计数、profile SQL/解析、Ex SQL/解析、map、事件、setMaps、apply、paint、行数、`sizeof(Profileitem)`、RSS。
- UI 线程 SQL：每次调用记录 thread id + duration + 计数（不能只靠 >50 ms WARN）。
- 冷启动：目标库 `journal_mode=delete`（**不是 WAL**）；每次复制到独立目录并用 RAMMap `-Ew`（或重启）驱逐缓存；N≥20；记录 `journal_mode/page_count` 指纹。
- 首订阅样本：通过 `priority_subids` 强制 **409 行**与 **146,441 行**两种顺序分别跑。
- 提供 `t0/t_end` 标记与 p50/p95 聚合脚本。

### P1 核心：7 列列表投影 + 并行启动

1. 新增 `ProfileitemDAO::getAllLite()`：
   `SELECT IndexId, Subid, ConfigType, Address, Port, Remarks, Region FROM ProfileItem;`
   - 复用 `db::models::Profileitem`，用 `fromLiteStmt` **显式清零所有字段**（含 `int muxEnabled`，当前无初始化，不能留 indeterminate）。
   - `Region` 列在 `DatabaseBootstrap` 中已被要求存在；若 prepare 失败（异常旧库/自定义视图），回退 `getAll()` 并 WARN。
2. 字段审计（已核对）：列表/模型/搜索/排序/选择只用 7 列；启动/测试/详情/加入池/导出均按 `IndexId` 走 controller/DB。以运行时 debug guard + CI grep 代替不可实现的“编译期断言”。
3. **并行启动**：`MainFrame` 构造末尾同时启动 `loadSubscriptionsAsync()` 与 `loadProxiesAsync("")`；订阅事件到达时对已缓存的全表 `applySubscriptionFilter(subs[0].id)`。去掉“先订阅后代理”的串行等待。
4. **删除死 map**：移除 `exPos_`、`rowPos_` 成员及构建循环（从未读取）。
5. 备注编辑：保持现状（内存-only、不持久化），明确 out of scope；不写任何“已持久化”的验收。

### P2 内存/UI 应用（p50 硬前置，非可选）

1. `ProxyListMaps` 6 map → 1 个 `unordered_map<string, ProxyExStat>`；`ProxyListModel` 每列一次 find；同步修改 `rebuildMaps`/`updateResultFor`/`syncHistoryFor`/`setRunningDurations` 的增量路径。
2. `setMaps(utils::ProxyListMaps&&)`，消除首屏 190 万节点深拷贝。
3. 删除 `loadProxyResults()` 的 `computeBatch`（结果未使用）。
4. `filterBySearch` 改用 `setDataWithoutRebuild`（maps 按 indexId，与过滤无关），去掉每次按键的 320k×6 map 重建。
5. `applySubscriptionFilter`：P0 若显示 146k 行复制 >100 ms，改为 `std::vector<size_t>` 索引视图（模型按索引取 `allProxies_`）；该项在二轮评审后视为**必需候选**，不再“可选”。
6. 清理死代码：`loadProxies(subId)`/3 参重载与 `updateProxyList` 的双拷贝（仅非热路径使用）。

### P3 订阅计数后台化（全部调用点）

- `loadSubscriptionsAsync()` 同时计算 total 与 valid（**两条独立查询**，0.20+0.03～0.43+0.10）。
- `SubListLoadedEvent` 增加 optional validCounts；`MainFrame.cpp:425` 显式传给面板。
- **删除/守卫 `SubscriptionPanel.cpp:288` 的 UI 线程回退**。
- 5 个无参 `loadSubscriptions()` 调用点（`:413,479,543,568,729`）改为使用缓存/异步事件，事件 handler 传顶层窗口；禁止 UI 线程两次全表查询。

### P4 reader 统一

- 合并 4 处 PRAGMA 为 `openReaderConnection()`：保持 `sqlite3_open`（READWRITE，WAL/`-shm` 恢复需要）＋ `PRAGMA query_only=ON`；`busy_timeout`、`temp_store`、`mmap_size`；`cache_size=-65536` 需在 P0 解释 RSS 预算。
- 移除每 reader 的 `journal_mode=WAL` 前先记录 `PRAGMA journal_mode`；对 rollback-journal 库/共享盘给出失败日志与回退。
- 不修 `journal_size_LIMIT`（大小写不敏感，非 bug）。

### P4.5 增量刷新修复（若使用增量路径，必须前置）

- 新增 `ProfileExItemDAO::getByIndexIds(ids)`（分块 `IN` 900）。
- 修复 `ProxyListPanel::refreshResultsFor`：`syncHistoryFor(before)` 改为 `syncHistoryFor(cached)`（当前把更新前历史写回 UI）。
- `refreshResults()` 的“未知变更集”保留全量读，但移至后台并事件回投；**不要**传 `proxies_` 的 146k/320k id 给逐 id API。
- `refreshResultsFor` 仅用于已有小脏集（在线探测等）。

### 暂不实施

- 启动 scoped/按订阅懒加载（UX 变更；最大订阅反而更慢）。
- `ProfileItem(Subid)` 索引（`schema_init` 不作用于老库；`applyPragmas` 已有 CREATE INDEX 机制但新索引会改变 `countValid` 计划；需单独实测/固定 plan）。
- 去规范化投影表（若 P1+P2 仍不足再立项）。

## 5. 边界与风险

| # | 场景 | 处理 |
|---|---|---|
| E1 | lite 行未清零字段 | `fromLiteStmt` 显式初始化全部字段；debug guard + CI grep |
| E2 | 备注编辑 | 现状内存-only、不持久化；out of scope，不写验收 |
| E3 | 未投影字段被消费 | 运行时 guard；审计清单；发现即补列 |
| E4 | 老库缺 Region | `DatabaseBootstrap` 已拒绝；prepare 失败回退 `getAll()` + WARN |
| E5 | 只读连接/WAL/-shm | 保持 READWRITE+query_only；日志/回退；记录 journal_mode |
| E6 | `applySubscriptionFilter` 146k 复制 | P0 超 100 ms 即上索引视图 |
| E7 | 计数口径 | 全表口径；与旧 SQL 逐库比对；本库 valid 仅 386 行 |
| E8 | 冷启动缓存 | 复制库 + RAMMap 驱逐；N≥20；记录指纹 |
| E9 | 全量刷新仍在 UI | P4.5 移至后台事件；不接逐 id API |
| E10 | 搜索重建 maps | P2 改 setDataWithoutRebuild |

## 6. 测试与验收

### 单元测试

- `getAllLite`：行数与 `getAll` 一致；7 列逐行一致；**行序一致**（无 ORDER BY 时按 rowid，测试锁定）；Region 空值。
- `fromLiteStmt`：所有非投影字段为空/0（含 `muxEnabled`）。
- `ProxyListMaps` 单 map：delay/message/failures/start/runtime/health 与旧实现逐字段一致；增量路径一致；`setMaps` 后模型不再持有源副本（不依赖 moved-from 容器的具体状态）。
- 计数：total/valid 与旧 SQL 一致；5+1 个 UI 调用点不再触发查询（计数/延迟断言）。
- `getByIndexIds`：命中/缺失/空/重复/1000+；与逐 id 结果一致。
- `refreshResultsFor` 修复 `syncHistoryFor(cached)` 的回归测试。
- 现有 `ProxyListModelTest`、ProfileExItem 测试全绿；新增 `getAllLite` fixture 测试（当前无 ProfileitemDAO 测试）。

### 性能验收（320k 库）

| 指标 | 目标 |
|---|---|
| t0→t_end | p50 ≤2.0 s / p95 ≤3.0 s（P0 校准） |
| 分段预算 | 订阅+计数 ∥ 启动；lite ≤1.0 s；Ex ≤1.0 s（可与 lite 并行）；map ≤0.3 s；UI apply ≤0.3 s |
| 启动 UI SQL | 计数 0 次；无 ≥50 ms |
| 首订阅样本 | 409 行与 146k 行均跑 |
| RSS | 仅记录（无硬门槛；投影不降内存） |

### UI 回归

- `scripts/build-and-test.bat` Debug 门禁一次通过（规则 7）。
- 首屏、切换订阅/All、搜索、排序、详情、批量测试后刷新、启动独立代理、加入池、导出。
- 备注编辑不列为通过项（现状不持久化）。

## 7. 实施顺序

1. P0 埋点 + 并行启动基线。
2. P1 投影 + 删死 map + 字段审计。
3. P2 单 map + move + 删空转 + 搜索去重建 +（必要时）索引视图。
4. P3 计数后台化全部调用点。
5. P4 reader 合并。
6. P4.5 增量刷新修复 + `getByIndexIds`（仅在小脏集路径启用）。

## 8. 开放问题

1. P0 后 p50 是否达标；若否则索引视图是否足够，还是需要按订阅懒加载（UX 决策）。
2. `priority_subids` 强制首订阅顺序的测试夹具是否可接受。
3. `cache_size=-65536` 的 RSS 成本是否值得；reader 数量峰值。
4. `ProfileItem(Subid)` 索引是否单独立项（`applyPragmas` 建索引 + `countValid` plan 固定）。
5. 备注编辑持久化是否另开缺陷单。
## 9. 实施状态（2026-12-09，`db_read_speed` 分支）

### 已完成

- **P1 核心**
  - `ProfileitemDAO::getAllLite()`：7 列投影；`fromLiteStmt` 显式清零全部字段（含 `muxEnabled`，并给该字段加默认初始化）；Region 缺失时回退 `getAll()`。
  - 启动并行：`MainFrame` 构造末尾同时启动 `loadSubscriptionsAsync` 与 `loadProxiesAsync("")`；首订阅 id 到达后再应用过滤，避免先绘制 320k 的 All。
  - `ProfileListPanel` 删除从未读取的 `exPos_` / `rowPos_` 及构建循环。
  - `fromLiteStmt`/投影字段审计通过：列表/模型/搜索/排序/选择只用 7 列；详情/启动/测试/加池/导出按 `IndexId` 查库。
- **P2**
  - `ProxyListModel::setMaps` 改为按值 + `std::move`（消除 6 map 深拷贝）。
  - `ProxyListMaps` 6 map → 1 个 `unordered_map<string, ProxyExStat>`；rebuild/增量/排序/取值全部改为单次查找；历史 runtime 在 rebuild 时保留。
  - 删除 `loadProxyResults()` 中对 320k 行的 `computeBatch`（结果未使用）。
  - `filterBySearch` 改 `setDataWithoutRebuild`（不再每次按键重建 320k×6 map）。
  - `refreshResultsFor` 修复 `syncHistoryFor(before)` → `cached`。
  - 新增 `ProfileExItemDAO::getByIndexIds`（分块 IN 900），`loadProxyResultsFor` 不再逐 id prepare。
- **P3 计数**
  - `loadSubscriptionsAsync` 同时计算 total/valid；`SubListLoadedEvent` 携带 validCounts；`MainFrame` 传入。
  - `SubscriptionPanel::loadSubscriptions()` 改为异步；删除 `SubscriptionPanel.cpp:288` 的 UI 线程回退查询。
- **P4（部分）**
  - 删除 reader 连接上的 `journal_mode=WAL`（写操作；还会在 rollback-journal 库触发转换）；counts 从 1.6–1.9 s 降到 0.27 s。
- **P0 埋点（部分）**
  - `[StartupPerf]`：counts、lite/ex/map 分段耗时、行数、首订阅 UI apply 耗时。
  - 已实测 Debug（160 MB 库，首订阅 409 行）：
    - Debug：counts 1.74–1.80 s；lite 3.9–4.2 s；ex 0.82–0.88 s；map 1.58 s；UI apply 40 ms。
    - Release（160 MB 库，首订阅 409 行；warm）：counts 270 ms；lite 607 ms；ex 262 ms；map 132 ms；UI apply 10 ms。
    - Release cold（构建后首跑）：counts 1.9 s；lite 1.6 s；ex 424 ms；map 200 ms（磁盘缓存冷）。
    - 未再绘制 All；首订阅 409 行直接显示。

### 未完成 / 后续

- `refreshResults()` 全量 Ex 读仍可能在 UI 线程（按 P4.5 迁移到后台事件）。
- 4 处 reader PRAGMA 合并、`query_only`/cache 统一（WAL 移除已完成）。
- P0 的 N≥20 冷启动/RAMMap 缓存驱逐/RSS/409-vs-146k 双样本；Release 冷/暖各 1 次已测，但未满足 N≥20。
- 单 map 完成后再用 P0 数据确认 p50/p95 与是否需要索引视图。
### 修复记录（2026-12-10）：订阅列表始终为空

- 现象：首屏订阅列表为空。
- 根因：`SubscriptionPanel::loadSubscriptions(subs, counts, validCounts)` 的三参重载在编辑时丢失了末尾的 `updateSubscriptionList(subs, proxyCounts, &validProxyCounts_)` 调用，只设置了 valid 计数；`SubListLoaded` 事件虽到达（日志 subs=2），面板从未把数据装进列表模型。
- 修复：恢复 `updateSubscriptionList(...)` 调用；移除临时诊断日志。
- 验证：sandbox 启动 `subList display=3`（All + 2 订阅）；非 UI 72/72（166.88 s）；`build-and-test.bat` EXIT 0（275.46 s）。
### 修复记录（2026-12-10）：点击「全部」不刷新代理列表

- 现象：从某个订阅切到「全部」时，代理列表仍显示原订阅的子集。
- 根因：`applySubscriptionFilter` 的过滤分支把 `proxiesGen_` 设为 `allProxiesGen_`，使「全部」分支的 `proxiesGen_ != allProxiesGen_` 判定为假，跳过 `proxies_ = allProxies_`。过滤子集与全量缓存共享同一 generation，仅凭 generation 无法区分。
- 修复：新增 `proxiesFull_` 标记；仅当 `proxies_` 确实是全量副本时才允许跳过复制。过滤/搜索分支设为 false，全量/搜索清空分支设为 true；缓存替换时强制重置。
- 验证：非 UI 72/72（202.37 s）；`build-and-test.bat` EXIT 0（270.45 s）。