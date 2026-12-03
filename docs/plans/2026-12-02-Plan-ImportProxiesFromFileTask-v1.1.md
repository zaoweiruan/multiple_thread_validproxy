# Plan 2026-12-02 从本地文本文件批量导入代理（TaskQueue 队列任务） 实现计划 v1.1

- **日期**: 2026-12-02
- **类型**: plan
- **来源 Spec**: `docs/specs/2026-12-02-Spec-ImportProxiesFromFileTask-v1.1.md`
- **取代**: `docs/plans/2026-12-02-Plan-ImportProxiesFromFileTask-v1.0.md`
- **模块**: `TaskQueue`、`TaskType`、`MutexPolicy`、`SubitemUpdaterV2`、新增 `ProxyFileImportService`、`AppController`、`MainFrame`、`SubscriptionPanel`、UITests
- **约束**: C++17；禁用 `auto`；行为变更先 Spec；单测 `TEST_F`；中文修改用 `edit`/`write`

## 实施顺序

| 阶段 | 内容 | 独立验证 |
|------|------|----------|
| P0 | 修复 `TaskContext::cancelFlag` 接线 | 新增 `TaskQueue` 取消回归 |
| P1 | 任务类型 + i18n + MutexPolicy | `TaskTypeLabelTest` / `MutexPolicyTest` |
| P2 | `ProfileWriteStats` + 跨订阅统计 + 写库取消 ROLLBACK | 写库统计单测 |
| P3 | `ProxyFileImportService` | 服务单测 |
| P4 | 控制器入队 + 入口 + 状态栏 + 添加订阅门禁 | 构建 + 手工冒烟 |
| P5 | UI 自动化 + 全量门禁 + 文档登记 | `ctest` 全量 |

---

## P0 修复 `TaskContext::cancelFlag`（前置 blocker）

### 现状

- `submit()` 创建 `shared_ptr<atomic<bool>>` 并在包装 lambda 中覆盖 `ctx.cancelFlag`（`TaskQueue.cpp:126-131`、`:147-155`）。
- `workerLoop` 把 `ctx.cancelFlag` 设为 `&localCancel`（`:520`），`cancel()/cancelCurrent()` 置位的是 `localCancel`（`:170-173`、`:222-225`）。
- 结果：任务体读到的 `ctx.cancelFlag` 永远为 false（死通道）。

### 改动

- `src/task/TaskQueue.cpp`：
  - 删除 `auto cancelFlag = std::make_shared<std::atomic<bool>>(false);`（`:126`）；
  - 删除包装 lambda（`:147-155`），改为 `queue_.push(std::move(entry));`；
  - 保留 worker 的 `ctx.cancelFlag = &localCancel;`；
  - 清理不再需要的 `<memory>` 使用（若头文件仍被其它成员需要则保留）。
- 不改 `cancel()`/`cancelCurrent()`/`forceRelease()` 的语义。

### 测试

`tests/test_task_queue.cpp` 新增：

```cpp
TEST_F(TaskQueueTest, ContextFlagReflectsCancelCurrent) {
    task::TaskQueue q;
    std::atomic<bool> started{false};
    std::atomic<bool> stopped{false};
    std::atomic<int> sinkStatus{-1};
    q.setTaskFinishedSink([&](const task::TaskHandle& h,
                              const task::TaskStats&,
                              const std::string&) {
        sinkStatus.store(static_cast<int>(h.status));
    });
    q.submit(task::TaskType::IMPORT_PROXY_FILE,
        [&](task::TaskContext& ctx) {
            started.store(true);
            while (!ctx.isCancelled()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            stopped.store(true);
        }, 1);
    ASSERT_TRUE(waitUntil([&] { return started.load(); }, 2000));
    q.cancelCurrent();
    EXPECT_TRUE(waitUntil([&] { return stopped.load(); }, 2000));
    EXPECT_TRUE(waitUntil([&] { return sinkStatus.load() >= 0; }, 5000));
    EXPECT_EQ(sinkStatus.load(), static_cast<int>(task::TaskStatus::CANCELLED));
}
```

- 该用例在修复前应失败（任务 2 s 内不退出）；修复后通过。
- 既有 `TaskCancelResetGuardTest` / `TaskQueueReportTest` 必须保持绿。

### 验收

- `ctest -R "TaskQueueTest|TaskCancelResetGuard"` 全绿。

---

## P1 任务类型与静态分类

### 文件

- `include/task/TaskType.h`：`IMPORT_PROXY_FILE` **追加在 `PROBE_MEMBER` 之后**（不改既有值/顺序）。
- `src/task/TaskType.cpp`：`taskTypeToString` 增分支，返回 `TaskType_ImportProxyFile`。
- `src/task/MutexPolicy.cpp`：`isWorkerTask()` 增 `case TaskType::IMPORT_PROXY_FILE: return true;`。
- `resources/i18n/strings.json`：新增 `TaskType.ImportProxyFile`（zh/en）。
- 运行 `powershell -File scripts/gen-i18n.ps1`，再 `-Check`。

### 测试

- `tests/test_mutex_policy.cpp`：

```cpp
TEST_F(MutexPolicyTest, ImportProxyFileIsWorkerTask) {
    EXPECT_FALSE(MutexPolicy::canRunConcurrently(
        TaskType::IMPORT_PROXY_FILE, TaskType::UPDATE_ALL));
    EXPECT_FALSE(MutexPolicy::canRunConcurrently(
        TaskType::IMPORT_PROXY_FILE, TaskType::DEDUP));
}
```

- `tests/test_task_type.cpp`：`kAllTypes[]` 与 `enumName()` 增 `IMPORT_PROXY_FILE`（否则 `CoversEveryEnumerator` 不覆盖新项）。

### 验收

- `ctest -R "TaskTypeLabelTest|MutexPolicyTest"` 全绿；`gen-i18n.ps1 -Check` EXIT 0。

---

## P2 写库统计、跨订阅识别与取消回滚（行为保持 + 新增可选能力）

### 文件

- `include/SubitemUpdaterV2.h`（`namespace update`）：

```cpp
struct ProfileWriteStats {
    int inserted = 0;
    int duplicates = 0;
    int duplicatesOtherSub = 0;
    int invalid = 0;
    int failed = 0;
    bool cancelled = false;
    bool transactionFailed = false;
    std::vector<std::string> invalidSamples; // <= 10
};
```

- `src/SubitemUpdaterV2.cpp`：`updateProfileItems` 追加尾参：

```cpp
bool updateProfileItems(const std::string& subid,
                        const std::vector<db::models::Profileitem>& profiles,
                        ProfileWriteStats* stats = nullptr,
                        const std::atomic<bool>* cancelFlag = nullptr);
```

实现的硬要求：

1. 入口清零 `*stats`；`nullptr` 时全部统计逻辑跳过。
2. 去重 SQL 改为 `SELECT IndexId, Subid FROM ProfileItem ...`；命中时：
   - `duplicates++`；
   - 读取第 2 列 `Subid`，与 `subid` 形参比较：不同（含 NULL/空串）→ `duplicatesOtherSub++`。
3. `isValidProxy` 过滤：`invalid++`；前 10 条把 `address + ":" + port` 放入 `invalidSamples`。
4. 插入失败：`failed++`。
5. 取消：循环每 256 条检查 `cancelFlag`；命中 → 跳出循环、finalize 所有 stmt、`sqlite3_exec(db_, "ROLLBACK;")`、`stats->cancelled = true`、返回 `false`。
6. prepare 失败/事务失败：`stats->transactionFailed = true`；保持既有 `COMMIT` 清理路径（不改既有语义）。
7. 既有调用点（`run()`、`runSingle()`、`updateProfileItems(subId, profiles)`）无需改动。

### 测试

新增 `tests/test_profile_write_stats.cpp`（临时 SQLite 文件）：

1. `CountsInsertedProfiles`
2. `CountsSameSubscriptionDuplicates`
3. `CountsCrossSubscriptionDuplicatesSeparately`（A 有节点 → 导入到 B）
4. `CountsInvalidProfilesAndSamples`（私网地址）
5. `NullStatsKeepsLegacyBehaviour`
6. `CancelledFlagRollsBackAndWritesNothing`（预置 true → 首轮检查回滚，0 行，`cancelled=true`）

### 验收

- `ctest -R "ProfileWriteStatsTest"` 全绿；既有 `TaskStatsExposureTest` / `UpdateBreakdownTest` 不回归。

---

## P3 导入服务

### 文件

- 新增 `include/service/ProxyFileImportService.h`：

```cpp
namespace service {

struct ProxyFileImportResult {
    enum class Status { Ok, Cancelled, Failed };
    Status status = Status::Failed;
    int total = 0;
    int success = 0;
    int skipped = 0;          // 含 otherSub
    int skippedOtherSub = 0;  // skipped 的子集
    int invalid = 0;
    int failed = 0;
    std::string error;        // open-failed / too-large / too-many-nodes /
                              // no-proxies / sub-missing / write-failed
    bool ok() const { return status == Status::Ok; }
};

class ProxyFileImportService {
public:
    ProxyFileImportService(sqlite3* db, const config::AppConfig& config,
                           int maxProfiles = 200000);
    ProxyFileImportResult importFile(const std::string& filePath,
                                     const std::string& subId,
                                     const std::atomic<bool>* cancelFlag = nullptr);
private:
    sqlite3* db_;
    config::AppConfig config_;
    int maxProfiles_;
};

} // namespace service
```

- 新增 `src/service/ProxyFileImportService.cpp`：
  1. 校验 `subId` 存在（`SubitemDAO::getAll()` 只读扫描）→ `sub-missing`。
  2. 取消检查 → `Cancelled`。
  3. 打开/取大小；>16 MiB → `too-large`；失败 → `open-failed`。**文件路径用 `std::filesystem::path`/宽字符**；UI 侧不要用 `ToStdString()` 的 ANSI 路径（中文目录会失败）。
  4. 读入；去 BOM；**换行归一化**（`\r\n`→`\n`，孤立 `\r`→`\n`）。
  5. 解析（`ParseStats`）；空 → `no-proxies`；`profiles.size() > maxProfiles_` → `too-many-nodes`。
  6. 取消检查 → `Cancelled`。
  7. 逐条 `profile.subid = subId`。
  8. `SubitemUpdaterV2 updater(db_, config_.proxy.xray_executable, config_, nullptr, "");`
     `ProfileWriteStats ws; ok = updater.updateProfileItems(subId, profiles, &ws, cancelFlag);`
     - `ws.cancelled` → `Cancelled`；
     - `!ok` → `write-failed`。
  9. 按 Spec R7 计算；`failed = unparsed + invalid + insertFailed`；`total = parsed + unparsed`；clamp + WARN。
  - 纯 C++，不发 wx 事件。
- `CMakeLists.txt`：`src/service/ProxyFileImportService.cpp` 加入 `CORE_SOURCES`。

### 测试

新增 `tests/test_proxy_file_import.cpp`（16 例，见 Spec §7.2），要点：

- 用 `b64`/`vmessLine` 辅助生成节点（参考 `tests/test_subscription_parser.cpp`）。
- 临时库建 `SubItem` / `ProfileItem` / `ProfileExItem` 最小表；字段名与 DAO/insert 语句一致。
- `TooManyNodesFailsBeforeWrite`：构造服务时传 `maxProfiles=2`，文件 3 条 → `too-many-nodes`。
- `CancelledDuringWriteRollsBack`：直接调用 `updateProfileItems` 并预置 cancelFlag（服务层写中取消由 P2 单测覆盖）。
- `CountsCrossSubscriptionDuplicatesSeparately`：节点先入 A，再导入 B → `skippedOtherSub=1`，B 无行。

### 验收

- `ctest -R "ProxyFileImportServiceTest|ProfileWriteStatsTest"` 全绿。

---

## P4 控制器、入口、状态栏与添加订阅门禁

### 控制器

- `src/ui/AppController.h/.cpp`：`importProxiesFromFileAsync`（路径参数用 `std::filesystem::path` 或宽字符；入口从 `wxFileDialog::GetPath()` 取宽字符，不经 ANSI `ToStdString()`）。
  - `ScopeGuard` 复位 `isRunning_`/`currentTaskType_`；**不在任务体内重置 `cancelRequested_`**（`workerLoop` 已在启动前重置，重复重置会吞掉 RUNNING 后立刻的取消）；
  - `service::ProxyFileImportService(db_, config_).importFile(filePath, subId, ctx.cancelFlag)`；
  - 结果映射 `ctx.stats`（含 `failures` 样本）；
  - `Failed` → `ctx.hasOutcome=true; ctx.outcome=FAILED`；
  - `Cancelled` → 直接 `return`；
  - 事件：先 `kRowsChanged`，再摘要（`i18n::u8f` 5 参数）；取消不发摘要；
  - `catch (const std::exception&)` → `FAILED` + 日志。

### 入口

- `src/ui/MainFrame.cpp/.h`：
  - `ID_MENU_IMPORT_PROXY_FILE = wxID_HIGHEST + 115`；
  - `EVT_MENU` + 菜单项（i18n）；
  - 处理器：选中 subId 为空 → 提示；否则文件对话框（wildcard 不含 json）→ 入队。
  - 同一处理器复用给右键入口（由面板调用 controller 或共享 helper）。
- `src/ui/SubscriptionPanel.cpp/.h`：
  - `ID_SUB_IMPORT_PROXY_FILE = wxID_HIGHEST + 407`；
  - 右键菜单项，无选中订阅时 `Enable(false)`；
  - 处理器执行同样的 subId 校验 + 文件对话框 + 入队。
- 默认目录：进程内 `static wxString lastDir`，成功选择后更新。

### 状态栏

- `src/ui/MainFrame.cpp` 未知文本分支（`:1922-1923`）：

```cpp
statusTextPending_.clear();
statusTextProtected_ = false;
setStatusText(0, wxString::FromUTF8(text));
```

- 保证导入摘要不被 `ProxyListLoadedEvent` 的 `rewriteRefreshStatusText()` 覆盖（AC-18）。

### 添加订阅门禁（R12）

- `MainFrame::onMenuImportSub`（`:1253`）与 `SubscriptionPanel::onImportSubscription`（`:545`）入口加：

```cpp
if (controller_->isBusy()) {
    wxMessageBox(i18n::wx(i18n::StrId::Subscription_Message_QueueBusySave),
                 i18n::wx(i18n::StrId::Subscription_Dialog_TaskInProgress),
                 wxOK | wxICON_WARNING);
    return;
}
```

- 与 G10/G11 同文案/同口径。

### i18n

- 按 Spec R11 新增条目并生成；`ImportProxy.Status.Imported` 5 个占位符，zh/en 数量一致。
- wildcard 条目含 `|`，按 JSON 原样写入。

### 手工冒烟

1. 空闲导入 21 条 → 新增、状态栏摘要。
2. 批量测试中导入 → QUEUED、不卡。
3. 跨订阅重复 → 摘要显示"其中 N 已属于其他订阅"。
4. 导入中「添加订阅」→ 提示任务进行中。
5. 取消排队/运行中 → 零写入。

---

## P5 UI 自动化与门禁

### UI 用例

新增 `tests/ui/TestImportProxyFile.cpp`（tag `[importproxyfile]`）：

- 沙箱：`test/ui-sandbox-importproxy`；种子 1 个目标订阅 + 另一订阅含 1 个与文件相同的节点。
- 先投递长任务（参考 `TestAutoTaskReport` 的等待/轮询模式）使队列忙。
- `PostMessageW(hMain, WM_COMMAND, MAKEWPARAM(kImportProxyCmd, 0), 0)`。
- `findPopup(pid, WindowKind::Unknown)`；在对话框内找 `Edit`（UIA `setText`）写路径；找「打开」按钮 `click()`。
- 断言：
  - 任务列表出现 `IMPORT_PROXY_FILE` 行，最终 `COMPLETED`；
  - 代理列表新增（跨订阅节点除外）；
  - 状态栏最终含"导入完成"（AC-18）；
  - `log/report_<taskId>.txt` 存在且含 `total:`。
- `tests/ui/UIIds.h` 增 `MenuImportProxyFile`、`ImportProxyDialogTitle`。
- `CMakeLists.txt`：加入 `UI_TEST_SOURCES` + `add_test(NAME UI_IMPORTPROXYFILE ...)`。
- 若文件对话框 UIA 不可用：保留骨架并标记手动，执行 Spec §7.4；不得空断言。

### 全量门禁

```powershell
cmake --build --preset debug --parallel 6
ctest --test-dir build-msvcrt-win32-debug -R "TaskQueueTest|TaskTypeLabelTest|MutexPolicyTest|ProfileWriteStatsTest|ProxyFileImportServiceTest" -V
ctest --test-dir build-msvcrt-win32-debug -E "UI_" -V
ctest --test-dir build-msvcrt-win32-debug -R "^UI_" -V
```

- UI 变更交付前执行 `scripts/build-and-test.bat`，EXIT 0。
- 登记 `docs/INDEX.md` + `docs/plans/project-plans-tracker.md`（v1.1 Spec/Plan/Review）。

---

## 文件清单

| 动作 | 文件 |
|------|------|
| 改 | `src/task/TaskQueue.cpp`（P0） |
| 改 | `include/task/TaskType.h`、`src/task/TaskType.cpp`、`src/task/MutexPolicy.cpp` |
| 改 | `include/SubitemUpdaterV2.h`、`src/SubitemUpdaterV2.cpp` |
| 新 | `include/service/ProxyFileImportService.h`、`src/service/ProxyFileImportService.cpp` |
| 改 | `src/ui/AppController.h/.cpp`、`src/ui/MainFrame.h/.cpp`、`src/ui/SubscriptionPanel.h/.cpp` |
| 改 | `resources/i18n/strings.json` + 生成文件 |
| 新 | `tests/test_profile_write_stats.cpp`、`tests/test_proxy_file_import.cpp` |
| 改 | `tests/test_task_queue.cpp`、`tests/test_mutex_policy.cpp`、`tests/test_task_type.cpp` |
| 新 | `tests/ui/TestImportProxyFile.cpp`；改 `tests/ui/UIIds.h` |
| 改 | `CMakeLists.txt` |
| 文档 | Spec/Plan/Review v1.1、`docs/INDEX.md`、tracker |

## 风险与缓解

| 风险 | 缓解 |
|------|------|
| P0 改队列取消接线引入回归 | 新用例在旧代码上必失败；全套 `TaskQueueTest`/报告测试回归 |
| 写库取消回滚与既有 `COMMIT` 路径冲突 | 取消走独立分支：finalize → ROLLBACK → return false；不执行 COMMIT；单测断言 0 行 |
| 跨订阅重复被误计 | 去重 SELECT 显式取 `Subid`；`NULL/空` 算跨订阅；单测覆盖 |
| 状态栏摘要仍被覆盖 | 未知文本分支清 pending/protected；UI 断言最终文案 |
| 添加订阅门禁影响既有流程 | 与 G10/G11 同文案；忙时提示，空闲行为不变 |
| UI 文件对话框自动化不稳 | 手工验收兜底；不伪造 AC |
| 服务测试链接 `CORE_SOURCES` 过重 | 与 `test_task_stats_exposure` 一致；必要时后续抽轻量写库组件 |

## 回滚

- P0 可单独 revert（恢复原包装 lambda）。
- 其余为追加式改动：删除新类型/服务/入口/统计参数即可回退。
- 不涉及 DB schema 变更；不写生产库。
