# 独立评审：大库首次加载提速方案 v1.0

- **评审对象**: `docs/specs/2026-12-09-Spec-DbFirstLoadSpeedup-v1.0.md`（已被 v1.1 取代）
- **评审日期**: 2026-12-09
- **评审方式**: 两路独立子代理（对抗性 / 可行性），只读代码与测试库，不修改文件
- **结论**: **FAIL**（v1.0），已按评审输出 v1.1

## 1. 对抗性评审（Verdict: FAIL）

### Blocking

| # | 结论 | 证据 |
|---|---|---|
| B1 | **GUI 启动不读配置 SQL**。v1.0 的 11,694 行前提错误；实际 `AppController::loadProxiesAsync()` 调 `dao.getAll()` → `SELECT * FROM ProfileItem` → 320,621 行；`config_.sql` 在 GUI 列表路径零引用 | `AppController.cpp:587`、`Profileitem.h:332`、`ProfileitemDAO.cpp:14` |
| B2 | `loadProxyResultsFor` 是逐 id `prepare/step`，不是“已有的小查询”；接入 UI 线程会冻结 | `AppController.cpp:705-711`，且每次新建 `sqlite3_open` |
| B3 | **TEMP 表与 `query_only=ON` 互斥**；只读连接创建 TEMP 表报 `attempt to write a readonly database`；失败会静默返回空 Ex，列显示 `-` | 实测（本项目 Python + SQLite） |
| B4 | 采用配置 SQL 会隐藏代理（blacklist/ConfigType/失败过滤）、丢失 Region、与侧栏 320k 计数不一致，违反“不改业务语义” | 配置 SQL 35 列、Region 在 `Profileitem::fromStmt` 依赖第 36 列 |
| B5 | `setMaps(std::move(maps))` 实际是 `const&` 深拷贝 6 个 map；`loadProxyResults()` 对 32 万行 `computeBatch` 后丢弃结果 | `ProxyListModel.h:65`、`ProxyListModel.cpp:52-58`、`AppController.cpp:659-665` |
| B6 | 订阅计数仍在 UI 线程：`SubscriptionPanel::loadSubscriptions()` 的 5 个调用点都会跑两次全表扫描 | `SubscriptionPanel.cpp:271-279,288,413,479,543,568,729` |

### 其它高价值结论

- ProfileItem 全表读取（约 2.6–3.9 s / 51 MB）比 Ex（0.8–1.3 s / 18.7 MB）更大；只优化 Ex 而不改 ProfileItem 加载范围，收益有限。
- `query_only=TEMP` 失败必须区分“查询失败/空集”，并有一次全量回退与 WARN。
- 验收需要真实 C++ 冷启动采样（N≥20）、UI SQL 计时、RSS 采样，不能只用 Python 估算。

### 建议

1. 先做 P0 真实测量。
2. 先落 P3（单 map + 真 move + 删空转）这类低风险收益，再决定 SQL/加载范围。
3. 若追首屏，改用“当前订阅 scoped 加载 + 后台预取”，不要采用配置 SQL，也不要给 UI 线程接逐 id 查询。
4. scoped Ex 用分块 `IN`，不要 TEMP。

## 2. v1.1 的响应

- 修正 §1/§2：GUI 使用全表 320,621 行，删除配置 SQL 前提。
- P0 先测量；P1 计数后台化覆盖全部 5 个调用点、单 map + move、删空转、reader 统一。
- P2 改为“当前订阅 scoped（ProfileItem+Ex）+ 后台预取”，明确不采用配置 SQL；All 渐进。
- P3 投影表作为“All 必须即时”时的独立大改，不与 P2 混做。
- 修正 TEMP/query_only 边界、WAL/-shm open flags、索引迁移风险与验收脚手架。

## 3. 可行性评审（Verdict: FAIL）

### 关键结论

| # | 结论 | 证据/测量 |
|---|---|---|
| B1 | GUI 加载 320,621 行 ProfileItem，config SQL（11,694）仅属于 `ProxyBatchTester`/CLI | `AppController.cpp:587` + 默认 `getAll()` |
| B2 | 只给首个订阅 Ex 会让其它订阅 Delay/Health 显示 `-`；`applySubscriptionFilter` 无覆盖缺失路径；首个订阅 409 行会掩盖 146k 行订阅问题 | `ProxyListPanel.cpp:356-412`、`ProxyListModel.cpp:374-432` |
| B3 | `query_only=ON` 阻断 TEMP 表；11.7k id 的 IN 分块 0.134–0.142 s，与 TEMP join 相当 | SQLite 3.45.1 实测 |
| B4 | `loadProxyResultsFor` 逐 id 查询 320k ≈1.8 s；仅换 SQL 仍留下 `exPos_`/`rebuildMaps`/`setRunningDurations` UI 全量 | `AppController.cpp:702-712`、`ProxyListPanel.cpp:231-256` |
| B5 | `Subid` 索引建在 `schema_init.sql` 不会作用于老库；`applyPragmas` 建索引 0.9–3.6 s，且会把 `countValidBySubId` 计划从 0.1 s 劣化到 3.9 s（ANALYZE 不修复） | `DatabaseBootstrap.cpp:405-425`、`DatabaseConnectionService.cpp:28-38` |
| M5 | **7 列投影 0.96 s vs 36 列 2.76 s**，是最大且零 UX 风险的杠杆；详情已按 IndexId 重查 | `ProxyListModel.cpp:361-436`、`MainFrame.cpp:443-448` |
| M4 | `applySubscriptionFilter` 对 146k 行逐行深拷贝；`setMaps` 6 map 深拷贝 | `ProxyListPanel.cpp:378-386,213` |
| M7 | `SubListLoadedEvent` 第三字段兼容，但 `MainFrame.cpp:425` 必须显式传 counts，否则 P1 无效 | `Events.h:290-306` |

### 可行性评审建议（已纳入 v1.1）

1. **先做列表 7 列投影**（`getAllLite`），这是最高收益、低风险项；详情/动作按 IndexId 懒加载。
2. 先修 `setMaps` move、删空转 `computeBatch`、修 `applySubscriptionFilter` 深拷贝。
3. 计数两条查询后台化，覆盖 5 个调用点，并更新 `MainFrame` 事件传递。
4. reader 合并（4 处），保持 READWRITE + `query_only`，不引入 TEMP；WAL/-shm 失败要显式记录。
5. **不要**把 Subid 索引放进核心方案；建索引与 plan 劣化需单独实测。
6. 验收需覆盖 409 行与 ≥146k 行首订阅；用 P0 分段预算。

## 4. 总体结论

两路评审一致 **FAIL** v1.0，但可修复。v1.1 已改为：

- 以**列表 7 列投影**为核心（不改变可见行集/UX）；
- 保留全量 Ex 但优化为单 map + 真 move + 删空转；
- 计数后台化覆盖全部调用点；
- reader 合并，删除 TEMP、索引、启动 scoped 等高风险项；
- 验收增加 409 行/146k 行双样本与分段预算。

修订后的 v1.1 仍需一轮实现前复核（P0 数据出来后确认是否追加懒加载/索引）。

