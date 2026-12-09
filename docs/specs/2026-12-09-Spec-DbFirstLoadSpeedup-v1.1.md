# Spec 2026-12-09 大库首次加载提速方案 v1.1

- **文档编号**: `2026-12-09-Spec-DbFirstLoadSpeedup`
- **类型**: spec / 性能方案
- **模块**: `AppController`、`ProxyListPanel`、`ProxyListModel`、`SubscriptionPanel`、`ProfileitemDAO`、`ProfileExItemDAO`、`utils::buildProxyListMaps`
- **日期**: 2026-12-09
- **状态**: 📝 draft（v1.0 经两路独立评审 FAIL，本版为评审后方案）
- **目标库**: `test/guiNDB.db`（160 MB；320,621 ProfileItem / 320,626 ProfileExItem / 53 SubItem）

## 0. 评审结论与修订

v1.0 被两路独立评审（对抗性 + 可行性）一致判 **FAIL**，本版已修正：

| 评审项 | 结论 | 本版处理 |
|---|---|---|
| GUI 启动数据源 | **v1.0 错误**：启动是 `dao.getAll()` → `SELECT * FROM ProfileItem` **320,621 行**；`config.database.sql`（11,694 行）只用于批量测试/CLI | 删除“配置 SQL”前提；基线改为全表 |
| Ex scoped 收益 | 全表 ProfileItem 前提下，scoped Ex 仍 320k，**零收益**；对最大订阅 scoped 反而 1.36–1.72 s > 全表 0.83–1.31 s | 删除“启动 scoped Ex”作为核心；仅在 P2 可选 |
| TEMP + query_only | **互斥**：只读连接 `query_only=ON` 下 `CREATE TEMP TABLE` 报 `attempt to write a readonly database` | 删除 TEMP；只用分块 `IN` |
| 配置 SQL 作为 GUI 源 | 会隐藏代理、丢 Region、与 320k 计数不一致 | **明确不采用** |
| `setMaps` | `std::move` 实际是 6 map 深拷贝；`computeBatch` 空转 320k | 纳入 P1 |
| 计数 | 5 个 `loadSubscriptions()` 调用点仍在 UI 线程查询 | P1 全覆盖 |
| 索引 | `schema_init.sql` 只在建库时执行，老库不会建；`Subid` 索引会把 `countValid` 计划从 0.1 s 变成 3.9 s；建索引 0.9–3.6 s | 索引移出核心方案，单独立项实测 |
| 最大杠杆 | **列表只用 7 列，全 36 列读取 2.76 s vs 7 列 0.96 s** | 提为 P1 核心“列表投影” |

## 1. 现状（已核对）

1. `MainFrame` 构造末尾 → `loadSubscriptionsAsync()`（后台）：SubItem + `countBySubId()`。
2. UI 事件 → `SubscriptionPanel::loadSubscriptions(subs, proxyCounts)`：`validCounts` 为空时在 **UI 线程**跑 `countValidProxiesBySubId()`（`SubscriptionPanel.cpp:288`）。
3. 首次选中订阅 → `loadProxiesAsync(firstSub)`（后台，`AppController.cpp:562-601`）：
   - `ProfileitemDAO::getAll()` → **全表 320,621 行 / 36 列 / ~51 MB**
   - `ProfileExItemDAO::getAll()` → **320,626 行 / 18.7 MB**
   - `buildProxyListMaps` → **6 个 map × 32 万**
4. UI 应用：
   - `ProxyListPanel::loadProxies(move)` → `model_->setMaps(std::move(maps))`，但签名是 `const&` → **UI 线程深拷贝 ~190 万节点**
   - `applySubscriptionFilter(firstSub)`：对选中订阅的 `Profileitem` **逐行深拷贝**（最大订阅 146k 行 × 36 个 string）
5. `refreshResults()`（测试/更新后，UI 线程）：全量 Ex + `computeBatch`（结果丢弃）+ `exPos_`/`rebuildMaps`/`setRunningDurations` 全量遍历。

`proxyPanel` 的功能动作（启动、测试、详情、加入池）绝大多数按 `indexId` 走 controller/DB，不依赖列表缓存里的完整配置字段；详情在选中时已按 `IndexId` 重新查询完整 profile（`MainFrame.cpp:443-448`）。

## 2. 基线（Python 只读；用于排序，最终以 P0 C++ 实测为准）

| 操作 | 行数/列 | 时间 |
|---|---|---|
| `SELECT *` ProfileItem | 320,621 / 36 列 | 2.6–3.9 s / 51 MB |
| **7 列投影**（IndexId,Subid,ConfigType,Address,Port,Remarks,Region） | 320,621 | **0.96 s / 18.8 MB** |
| `SELECT *` ProfileExItem | 320,626 | 0.8–1.3 s / 18.7 MB |
| `countBySubId` | 45 组 | 0.34–0.43 s |
| `countValidBySubId` | 1 组 | 0.08–0.10 s |
| 合并计数 | 45 组 | 0.868 s（更慢，不采用） |
| 11.7k id 分块 IN 读 Ex | 11,694 | 0.054 s |
| 为最大订阅（146k）scoped Ex | 146,441 | 1.36–1.72 s（> 全表） |

## 3. 目标

- 首屏代理列表可见 **p50 ≤ 2.0 s / p95 ≤ 3.0 s**（P0 校准）；每阶段有单独预算。
- 启动 UI 线程：无 >50 ms SQL；无 >100 ms 深拷贝。
- 列表缓存只保留 7 个显示字段；完整 `Profileitem` 仅按 `IndexId` 懒加载。
- `ProxyListMaps` 1 map；`setMaps` 真 move；删除空转 `computeBatch`。
- 不改变列表行集、排序、搜索、详情、测试/启动/导出语义。

### 非目标

- 不采用 `database.sql` 作为 GUI 列表源。
- 不改 v2rayN 兼容表结构；本方案不新增索引。
- 不做分页/排序算法重写；不改变量测试并发。

## 4. 方案

### P0 埋点与验收脚手架（先做，决定后续取舍）

- `[StartupPerf]`（INFO）：连接/PRAGMA、Profile SQL/解析、Ex SQL/解析、map 构建、事件排队、UI `setMaps`、`applySubscriptionFilter`、`Reset`、计数、行数、RSS。
- UI 线程 SQL 计时包装：>50 ms WARN。
- 冷启动 N≥20（复制库，含 `-wal/-shm`），记录 p50/p95；分别用 **409 行首订阅** 与 **146k 行首订阅** 两种库/订阅顺序，避免“小订阅 demo 通过”。
- 记录 `allProxies_.size()`、`exItems_.size()`、map 节点数。

### P1 列表投影（核心，零 UX 变化）

- 新增 `ProfileitemDAO::getAllLite()`：
  `SELECT IndexId, Subid, ConfigType, Address, Port, Remarks, Region FROM ProfileItem;`
  - 复用 `db::models::Profileitem`，只填充这 7 个字段（`fromLiteStmt`），其余为空；**不改结构体、不改表**。
- `loadProxiesAsync()` 的“列表缓存”改用 `getAllLite()`；完整 profile 由详情/动作按 `IndexId` 懒加载（现状已有）。
- 逐项审计 `allProxies_` / `proxies_` / `model_->getProfileAtRow()` 的字段使用：
  - 列表列：type/address/port/remarks/region/indexid（7 列内）；
  - 搜索：address/remarks/region/indexid（7 列内）；
  - 启动/测试/加入池/详情/导出：确认全部走 `indexId` + controller/DB，不读 lite 空字段；
  - 备注编辑：`ProxyListModel::SetValue` 只改内存 remarks，由上层按 indexId 持久化（需补审计/测试）。
- 预期 ProfileItem 读取 2.76 s → 0.96 s，字节 51 MB → 18.8 MB。
- `applySubscriptionFilter` 仍复制选中订阅的 lite 行（最大 146k × 7 string，约 1/5 成本）；若 P0 显示仍 >100 ms，再改为索引视图（见 P2）。

### P2 内存与 UI 应用（低风险）

1. `ProxyListMaps` 6 map → 1 个 `unordered_map<string, ProxyExStat>`；模型每列一次 find。
2. `setMaps(utils::ProxyListMaps&&)`（按值/右值），`loadProxies` 真正 move，消除首屏 190 万节点深拷贝。
3. 删除 `loadProxyResults()` 里对 32 万行的 `computeBatch`（结果从未使用）。
4. `applySubscriptionFilter`/`filterBySearch` 的整行复制：P0 超预算时改为保存 `std::vector<size_t>` 索引视图，模型按索引取 `allProxies_`（需 model API 小改）。
5. `refreshResults()`：优先 `refreshResultsFor(proxies_ 的 indexId)` 增量路径；全量路径仅在没有增量信息时使用，并去掉 `exPos_`/`rebuildMaps` 的全量 UI 遍历（按需）。

### P3 计数后台化（全部调用点）

- `loadSubscriptionsAsync()` 同时返回 total 与 valid 计数（**两条独立查询**；合并更慢）。
- `SubListLoadedEvent` 增加 optional validCounts；`MainFrame.cpp:425` 传给面板。
- `SubscriptionPanel::loadSubscriptions()` 的 5 个调用点全部改为使用缓存/后台刷新；禁止 UI 线程 `countValid`/`countBySubId`。
- 计数与列表源保持一致：均为全表（`All`）口径；不引入配置 SQL 的过滤口径。

### P4 reader 统一（不改变打开方式）

- 合并 4 处重复 PRAGMA（`AppController.cpp:370-378, 574-582, 688-700, 757-761`）为 `openReaderConnection()`：
  - 保持 `sqlite3_open`（READWRITE；WAL 恢复/`-shm` 需要）＋ `PRAGMA query_only=ON` 逻辑只读；
  - `cache_size=-65536`、`mmap_size=256MB`、`temp_store=MEMORY`、`busy_timeout=5000`；
  - 移除每个 reader 上的 `journal_mode=WAL`；修正 `journal_size_LIMIT` 拼写。
- 明确 WAL + 共享盘/无 `-shm` 的失败日志与回退；不得静默返回空列表。
- `query_only` 与 TEMP 不再组合（本方案无 TEMP）。

### P5 不再单列

首屏渐进是 P1+P3 的结果，不单独实施“订阅行先渲染”之类的额外改动。

### 暂不实施 / 单独立项

- **启动 scoped 到当前订阅**：会改变“其它订阅/All 即时”的 UX，且最大订阅 scoped Ex 反而慢；仅当 P1+P2 仍不达标且业主接受渐进切换时再单独 Spec。
- **`ProfileItem(Subid)` 索引**：`schema_init.sql` 不会作用于老库；改在 `DatabaseConnectionService::applyPragmas` 会引入启动写操作（0.9–3.6 s）并可能让 `countValidBySubId` 计划劣化到 3.9 s。需要单独实测 + plan pin，不纳入本方案。
- **更激进的投影表/去规范化**：后续可选。

## 5. 边界与风险

| # | 场景 | 处理 |
|---|---|---|
| E1 | lite 行缺少完整配置字段 | 所有动作按 `IndexId` 懒加载完整 profile；审计清单见 P1 |
| E2 | 备注编辑/搜索/排序 | 7 列均包含；编辑持久化按 indexId 回归 |
| E3 | 列表列依赖未投影字段 | 编译期/测试断言：model 只访问 7 字段；发现即补列 |
| E4 | Ex 全量仍慢 | P2 单 map/move；必要时再评估按订阅懒加载（UX 决策） |
| E5 | 只读连接 WAL/-shm | 保持 READWRITE+query_only；失败日志/提示 |
| E6 | UI 深拷贝仍超预算 | P2 第 4 条索引视图 |
| E7 | 计数口径不一致 | 全表口径；与旧 SQL 逐库比对 |
| E8 | 未加载/空缓存 | 现有空结果保护不变 |

## 6. 测试与验收

### 单元测试（TDD）

- `getAllLite`：行数=ProfileItem；7 列值与 `SELECT *` 对应列逐行一致；Region 含空值。
- 审计测试：`ProxyListModel` 只读取 7 字段；`ProxyListPanel` 动作使用 indexId（可用编译期/接口断言）。
- `ProxyListMaps` 单 map：delay/message/failures/start/runtime/health 与旧实现逐字段一致；`setMaps` move 后源为空。
- 计数：两条查询与旧实现一致；所有 `SubscriptionPanel` 路径无 UI SQL（latency 断言/mock）。
- `refreshResults`/`refreshResultsFor`：增量与全量行集一致；不再调用 `computeBatch`。
- 现有 `ProxyListModelTest`、Profile DAO、AppController 测试全绿。

### 性能验收（320k 库）

| 指标 | 目标 |
|---|---|
| ProfileItem lite 读取 | ≤1.2 s（P0） |
| Ex + map | ≤1.5 s（P0；单 map/move 后） |
| UI 应用（setMaps/Reset/filter） | ≤300 ms |
| 首屏总耗时 | p50 ≤2.0 s / p95 ≤3.0 s |
| UI 线程 SQL | 0 次（计数 0；其它 ≤50 ms） |
| 首订阅样本 | 409 行与 ≥146k 行两种均达标 |

### UI 回归

- `scripts/build-and-test.bat` Debug 门禁一次通过（规则 7）。
- 首屏、切换订阅/All、搜索、排序、备注编辑、详情、批量测试后刷新、启动独立代理、加入池、导出。

## 7. 实施顺序

1. P0 埋点 + 基线（单独提交，可回滚）。
2. P1 列表投影 + 字段审计（核心）。
3. P2 单 map + move + 删空转 +（可选）索引视图。
4. P3 计数后台化（全部调用点）。
5. P4 reader 合并。
6. 用 P0 数据决定是否单独立项：scoped/懒加载或 Subid 索引。

## 8. 开放问题

1. 列表投影后，备注编辑/复制/导出/池操作是否全部只依赖 IndexId？（P1 审计结论）
2. 146k 行首订阅的 `applySubscriptionFilter` 复制是否仍超 100 ms？决定是否需要索引视图。
3. Ex 全量 + 单 map 的实测是否已满足 p95；若否则单独评估“按订阅懒加载 Ex”的 UX。
4. 是否需要在 `applyPragmas` 建 `Subid` 索引（需 pin `countValid` 计划并实测写放大）。
5. 验收脚本的冷启动库/订阅顺序如何固定，避免“首个订阅很小”掩盖问题。
