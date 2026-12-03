# Review 2026-12-02 从本地文本文件批量导入代理（TaskQueue 队列任务） v1.0 独立评审

- **文档编号**: `2026-12-02-Review-ImportProxiesFromFileTask`
- **类型**: review
- **版本**: v1.0
- **日期**: 2026-12-02
- **评审对象**:
  - `docs/specs/2026-12-02-Spec-ImportProxiesFromFileTask-v1.0.md`
  - `docs/plans/2026-12-02-Plan-ImportProxiesFromFileTask-v1.0.md`
- **修订结果**: v1.1（Spec/Plan）
- **结论**: **CONDITIONAL PASS** → 已按发现修订为 v1.1

---

## 0. 评审过程与限制（必须如实记录）

计划采用两路并行独立评审：

| 视角 | 执行方式 | 结果 |
|------|----------|------|
| 对抗视角（失败场景、数据一致性、验收假绿、范围） | 子代理（独立会话） | 首次 `Unauthorized`，重试后 ✅ 完成，输出 F1–F10 |
| 可行性视角（队列/写库/统计/测试/CMake） | 子代理 | ❌ 一次尝试返回 `Unauthorized`（未重试） |

因此：

- **F1–F10 来自对抗视角的独立评审会话**，本会话逐条对代码复核后才采纳；
- 可行性核对由本会话按同一检查表完成（队列、写库、统计、测试、CMake），证据均给到文件:行；
- 未执行构建/测试（本阶段只交付设计文档），所有"可实现/不可实现"结论均为代码走查，不是运行验证。

---

## 1. 结论摘要

设计方向成立：`SubscriptionParser` + `updateProfileItems` + 单 worker 队列可以承载该功能。但 v1.0 有 **2 个承重假设被代码证伪**：

1. **`TaskContext::cancelFlag` 是死通道**：`submit()` 的包装把 `ctx.cancelFlag` 覆盖为提交时的原子量，而 `cancelCurrent()` 置位的是 worker 的 `localCancel`。因此 v1.0 的 R8/AC-16/E16/E17 全部无法成立，且"手工预置 flag"的服务单测会假绿。
2. **状态栏摘要顺序与 `MainFrame` 的 `statusTextProtected_` 机制相反**：`kRowsChanged` 先设置"数据已更新"保护位，异步列表加载完成后再把它写回，必然覆盖随后投递的导入摘要。

另有 3 个方案层问题：全局去重不区分订阅（跨订阅重复会让目标订阅"零新增"且无提示）、CRLF 空行被解析器计入 `unrecognizedLines`（干净文件报"失败 N"）、既有「添加订阅」无 `isBusy()` 门禁（会插入导入事务的 `BEGIN..COMMIT` 窗口）。

以上均可局部修复，不需要推翻架构，故不是 FAIL。修订版 v1.1 已全部处置。

---

## 2. 独立评审发现（F1–F10）与处置

| ID | 严重度 | 发现（触发场景） | 代码证据 | 处置（v1.1） |
|----|--------|------------------|----------|--------------|
| F1 | **高（阻塞）** | 运行中取消（工具栏终止/关窗）时，service 轮询的 `ctx.cancelFlag` 是永不置位的原子量；取消后仍完整读-解析-写库并 COMMIT，而 `forceRelease` 已把行归档为 CANCELLED → "显示已取消，数据照进" | `TaskQueue.cpp:126-131,150-155,499-500,520`；`AppController.cpp:1015-1020` 注释承认 task body 从不轮询 `ctx.isCancelled()`；`cancelTest` `AppController.cpp:941-960` | **采纳**：新增 R0，删除 submit 包装，令 `ctx.cancelFlag` 指向 worker `localCancel`；新增"任务体轮询 `ctx.isCancelled()` + `cancelCurrent()`"回归测试（修复前必失败） |
| F2 | **高** | 去重 SQL 不含 `Subid`：节点已在订阅 A 时导入 B → B 零新增，任务仍 COMPLETED + "重复跳过 N"，无任何提示；AC-5/6 只在空库跑，覆盖不到 | `SubitemUpdaterV2.cpp:875,902-908` | **采纳**：R3/R7 区分 `skippedOtherSub`；去重 SELECT 增 `Subid`；`success==0 && otherSub>0` 时摘要明确"目标订阅未新增"；新增跨订阅单测 |
| F3 | 中 | 任务先投 `kRowsChanged` 再投摘要；`onStatusUpdate` 设置 `statusTextPending_/statusTextProtected_`，异步 `ProxyListLoadedEvent` 回来执行 `rewriteRefreshStatusText()`，把"数据已更新"写回 → 摘要必被覆盖 | `MainFrame.cpp:1863-1868,391-408,1931-1937` | **采纳**：R9 + Plan P4：未知文本分支先 `statusTextPending_.clear(); statusTextProtected_=false;` 再写摘要；新增 AC-18 |
| F4 | 中 | 解析器先判 `line.empty()` 再剥 `\r`；`"\r\n"` 空行剥完为空仍继续，最终 `unrecognizedLines++` → 21 节点 + 20 空行被报"失败 20" | `SubscriptionParser.cpp:222-226,768-771` | **采纳**：R4 在 service 侧归一化 CRLF/CR；R7 改用显式失败桶；新增"CRLF + 空行 → failed==0"单测 |
| F5 | 中 | 私网地址、非 UUID、非法 network 被 `isValidProxy` 静默过滤，报告只有"失败 N"，用户无法区分格式错误与策略拒绝 | `SubitemUpdaterV2.cpp:41-76` | **部分采纳**：`ProfileWriteStats.invalid` + 前 10 条 `address:port` 样本 → `TaskStats.failures`；摘要单列"无效 {}"；逐节点原因仍只进日志（不新增 reason 通道） |
| F6 | 中 | 16 MiB 文件写库中关窗：F1 使取消不可见，`TaskQueue::stop` join 无超时，`~AppController` 先 `stop(false)`；窗口可能假死 | `TaskQueue.cpp:90`；`AppController.cpp:100`；`SubitemUpdaterV2.cpp:899/1034` | **部分采纳**：R0 修复取消 + R6 写库检测取消并 `ROLLBACK` + R5 节点上限，使写窗口有界；`stop` join 超时不在本次范围，记为残余 R6 |
| F7 | 中 | 「添加订阅」同步 `insertSubItem` 无 `isBusy()` 门禁，会在导入事务 `BEGIN..COMMIT` 内插入同一连接；异步订阅列表读不到，极端时随事务回滚消失 | `MainFrame.cpp:1253-1261`；`SubscriptionPanel.cpp:545-555`；`AppController.cpp:460-473`；`Importer.cpp:220`；`SubitemUpdaterV2.cpp:899/1034` | **采纳**：新增 R12，两个入口补 `isBusy()` 门禁（与 G10/G11 同文案）；纳入 AC-19/E3 |
| F8 | 低 | 空闲时 `submit` 后 worker 立刻 pop+RUNNING，秒级轮询大概率看不到 `QUEUED`；AC-4 会抖动或退化为"行存在" | `TaskQueue.cpp:484-502` | **采纳**：AC-4/UI 用例先压长任务再断言 QUEUED；空闲场景只断言行出现 |
| F9 | 低 | 16 MiB 只限字节不限节点数；极短行可产出数十万对象，单事务逐行 SELECT+INSERT，内存/事务窗口过大；`bad_alloc` 会跳过 COMMIT | `SubscriptionParser.cpp:773`；`SubitemUpdaterV2.cpp:946-1028` | **采纳**：R5 增加 `kMaxImportProfiles = 200000`；服务测试可注入更小上限；完整 `db::Transaction` RAII 仍记为后续项 |
| F10 | 低 | wildcard 含 `*.json`，但解析器无 JSON 分支；用户选 Clash/sing-box JSON 只会得到 `no-proxies` | `SubscriptionParser.cpp:178-775` | **采纳**：R10 去掉 `*.json`；新增"JSON 文件 → no-proxies"用例 |

---

## 3. 本会话补充核对（独立评审未覆盖/需交叉验证）

| ID | 发现 | 证据 | 处置 |
|----|------|------|------|
| S1 | 排队取消（`cancel/cancelAllPending/stop`）只调用 `onComplete`，不调用 `TaskFinishedSink` → 排队取消的导入**不会生成报告** | `TaskQueue.cpp:162-220,79-85`；sink 仅在 worker 收尾 `:587-589` | Spec R8 明确"排队取消无报告"；不补造 |
| S2 | `ParseStats` 有精确失败分桶，v1.0 的减法公式会受 CRLF 空行影响 | `SubscriptionParser.h:15-28`；`SubscriptionParser.cpp:768-771` | R7 改为 `vmessFailParse + vmessSkipEmpty + unrecognizedLines + droppedMalformedLine` |
| S3 | `SubitemUpdaterV2` 构造函数无 I/O/Xray 启动，可在 worker 安全创建 | `SubitemUpdaterV2.cpp:140-150` | 风险 R7 保持"构造轻量"约束 |
| S4 | `MainFrame` 未知状态文本会被后续 `rewriteRefreshStatusText()` 覆盖（与 F3 同源，但影响所有显式消息） | `MainFrame.cpp:1917-1923,1931-1937` | 与 F3 一并修复 |
| S5 | 文件路径若用 `wxString::ToStdString()` 的 ANSI 结果，中文用户名/目录会打不开；`std::ifstream(std::string)` 不保证 UTF-8 | `wxFileDialog` 路径未在 v1.0 规定编码；项目内既有 `ToStdString()` 多用于 URL | R4/Plan P3 改为 `std::filesystem::path`/宽字符；UI 传 `ToStdWstring()` |

### 独立评审中核对为真的点（无需改）

- `updateProfileItems` 确实忽略 `subid` 形参（`SubitemUpdaterV2.cpp:875`）。
- 网络更新路径不按 Subid 删除（无 `deleteBySubId` 调用），E15 成立。
- `TaskQueue` 只有一个 worker（`TaskQueue.cpp:479-595`）。
- DB 切换被 `isRunning()` + `queueDepth>0` 拒绝，"排队期间换库"不成立。
- `ID_MENU_IMPORT_PROXY_FILE = wxID_HIGHEST + 115` 未被占用（现最高 `+114`）。

---

## 4. 最可能在生产现场出问题的场景

1. **干净文件报"失败 N"（F4）**：Notepad 生成的 CRLF + 空行文件，数据正确但统计错误，用户据此认为导入丢节点。
2. **取消/关窗显示"已取消"，代理却进库或界面假死（F1+F6）**：终态与实际数据不一致，比"不支持取消"更伤信任。
3. **选错订阅 / 节点已在其他订阅，任务 COMPLETED 且目标订阅零变化（F2+F3）**：摘要被覆盖、无失败信号，用户无法纠正。

---

## 5. 处置汇总

| 类别 | 数量 |
|------|------|
| 阻塞级采纳 | 2（F1、F2） |
| 中级采纳/部分采纳 | 5（F3、F4、F5、F6、F7） |
| 低级采纳 | 3（F8、F9、F10） |
| 本会话补充 | 5（S1–S5） |
| 未纳入本次范围 | `TaskQueue::stop` join 超时、逐节点 invalid reason、`db::Transaction` RAII 完整改造 |

修订后的 Spec/Plan 版本：**v1.1**。实现前仍需按 Spec §6 的 21 条 AC 与 Plan P0–P5 执行构建/测试门禁；本评审不构成"已验证"。
