# Plan 2026-12-02 从本地文本文件批量导入代理（TaskQueue 队列任务） 实现计划 v1.3

- **日期**: 2026-12-02
- **状态**: 📝 implemented（2026-12-04；验证见 Spec v1.3 §9）
- **来源 Spec**: `docs/specs/2026-12-02-Spec-ImportProxiesFromFileTask-v1.3.md`
- **取代**: `docs/plans/2026-12-02-Plan-ImportProxiesFromFileTask-v1.0.md`、`…-v1.1.md`、`…-v1.2.md`
- **评审**: `docs/reviews/2026-12-02-Review-ImportProxiesFromFileTask-v1.2.md`（第三轮）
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
  - `currentCancelFlag_` 改为 `std::atomic<std::atomic<bool>*>`（或统一在 `mutex_` 内读写），避免 worker 无锁写 / `cancelCurrent` 无锁读的数据竞争；
  - 清理不再需要的 `<memory>` 使用（若头文件仍被其它成员需要则保留）。
- `include/task/TaskQueue.h`：`TaskContext` 增 `bool committed = false;`，注释说明"任务已越过不可回滚的提交点；队列不得把终态降级为 CANCELLED"。
- `workerLoop` 终态：`const bool cancelled = (localCancel.load() || cancelRequested_.load()) && !ctx.committed;`。
- 不改 `cancel()`/`cancelCurrent()`/`forceRelease()` 的语义。

### 测试

`tests/test_task_queue.cpp` 新增（**P0 用既有 `TEST_ALL`**，不要用 P1 才加入的 `IMPORT_PROXY_FILE`）：

```cpp
TEST_F(TaskQueueTest, ContextFlagReflectsCancelCurrent) {
    task::TaskQueue q;
    std::atomic<bool> started{false};
    std::atomic<bool> observed{false};
    std::atomic<int> sinkStatus{-1};
    q.setTaskFinishedSink([&](const task::TaskHandle& h,
                              const task::TaskStats&,
                              const std::string&) {
        sinkStatus.store(static_cast<int>(h.status));
    });
    q.submit(task::TaskType::TEST_ALL,
        [&](task::TaskContext& ctx) {
            started.store(true);
            for (int i = 0; i < 600 && !observed.load(); ++i) {
                observed.store(ctx.isCancelled());
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }, 1);
    ASSERT_TRUE(waitUntil([&] { return started.load(); }, 2000));
    q.cancelCurrent();
    EXPECT_TRUE(waitUntil([&] { return sinkStatus.load() >= 0; }, 15000));
    EXPECT_TRUE(observed.load()) << "ctx.isCancelled() never saw cancelCurrent()";
    EXPECT_EQ(sinkStatus.load(), static_cast<int>(task::TaskStatus::CANCELLED));
}
```

- 有界循环保证旧代码是"断言失败"而不是 join 挂死；**不承诺墙钟秒数**（Windows 睡眠粒度），旧代码约 6 s 后 `observed` 仍 false。
- 另加 `CommittedTaskIsNotDowngradedToCancelled`：任务体设 `ctx.committed=true` 后 sleep，`cancelCurrent()` 后断言 `COMPLETED`。
- **加 `CommittedTaskSurvivesForceRelease`**：在既有 forceRelease 用例上加 `ctx.committed=true`，断言 history 单行、最终 COMPLETED、sink COMPLETED（AC-24）。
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
  - **把 `updateProfileItems` 从 `private:`（`:88` 起）移到类内 `public:`**；否则 service 与单测无法调用（编译阻塞）。
  - `ProfileWriteStats` 保持**命名空间级**（不是类内嵌套），测试写 `update::ProfileWriteStats`。

```cpp
namespace update {

struct ProfileWriteStats {
    int inserted = 0;
    int duplicates = 0;
    int duplicatesOtherSub = 0;
    int invalid = 0;
    int failed = 0;
    bool cancelled = false;
    bool committed = false;
    bool transactionFailed = false;
    std::vector<std::string> invalidSamples; // <= 10
};

class SubitemUpdaterV2 {
public:
    // ... 既有 public ...
    bool updateProfileItems(const std::string& subid,
                            const std::vector<db::models::Profileitem>& profiles,
                            ProfileWriteStats* stats = nullptr,
                            const std::atomic<bool>* cancelFlag = nullptr);
};

} // namespace update
```

实现的硬要求：

1. 入口清零 `*stats`；`nullptr` 时全部统计逻辑跳过。
2. 去重 SQL 改为 `SELECT IndexId, Subid FROM ProfileItem ...`；命中时：
   - `duplicates++`；
   - **NULL 安全**读取第 2 列：
     ```cpp
     const unsigned char* raw = sqlite3_column_text(checkStmt, 1);
     const std::string owner = raw ? reinterpret_cast<const char*>(raw) : std::string();
     ```
   - `owner != subid`（NULL/空串同样）→ `duplicatesOtherSub++`。
3. **去掉 `validProfiles` 整对象副本**：改为 `std::vector<std::size_t> validIndices`（先判 `isValidProxy` 后 push 索引），插入循环用 `const Profileitem& p = profiles[idx]`；避免 100k 条 × 36 string 的二次复制。
4. `isValidProxy` 过滤：`invalid++`；前 10 条把 `address + ":" + port` 放入 `invalidSamples`。
5. 插入失败：`failed++`。
6. **事务入口护栏**：`sqlite3_get_autocommit(db_) == 0` → `ERR` + `transactionFailed` + 返回 `false`；`BEGIN` 返回码非 `SQLITE_OK` 同样拒绝。
7. 取消：循环每 **16** 条检查 `cancelFlag`，并在 **COMMIT 前**再检查一次；命中 → 跳出、finalize、`int rc = sqlite3_exec(db_, "ROLLBACK;", ...)`；`rc != SQLITE_OK` → `ERR` 日志 + `transactionFailed=true`；`stats->cancelled = true`、返回 `false`。
8. `COMMIT` 返回码必须校验：`SQLITE_OK` → `stats->committed = true`；否则 `ERR`、尝试 `ROLLBACK`、`transactionFailed=true`、`committed=false`、返回 `false`。
9. **异常路径**：写循环 `try/catch(...)`；捕获后 finalize 全部 stmt、`sqlite3_get_autocommit==0` 时 `ROLLBACK`、`transactionFailed=true`，再 `throw`。
10. prepare 失败/事务失败：`stats->transactionFailed = true`；保持既有清理路径。
11. 既有调用点（`run()`、`runSingle()`、`updateProfileItems(subId, profiles)`）无需改动。

### 测试

新增 `tests/test_profile_write_stats.cpp`（临时 SQLite 文件）：

1. `CountsInsertedProfiles`
2. `CountsSameSubscriptionDuplicates`
3. `CountsCrossSubscriptionDuplicatesSeparately`（A 有节点 → 导入到 B）
4. `CountsNullSubIdAsOtherSubscription`（NULL 行不崩、计入 otherSub）
5. `CountsInvalidProfilesAndSamples`（私网地址）
6. `NullStatsKeepsLegacyBehaviour`
7. `CancelledFlagRollsBackAndWritesNothing`（N=1 与 N=300 两档；0 行，`cancelled=true`）
8. `CommittedFlagSetAfterSuccessfulCommit`
9. `CommitFailureDoesNotSetCommitted`
10. `ExceptionDuringWriteRollsBackAndRethrows`（无开放事务）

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
    bool committed = false;   // COMMIT 已成功
    std::string error;        // open-failed / too-large / too-many-nodes /
                              // no-proxies / sub-missing / write-failed
    bool ok() const { return status == Status::Ok; }
};

class ProxyFileImportService {
public:
    ProxyFileImportService(sqlite3* db, const config::AppConfig& config,
                           int maxLines = 100000, int maxProfiles = 100000);
    ProxyFileImportResult importFile(const std::filesystem::path& filePath,
                                     const std::string& subId,
                                     const std::atomic<bool>* cancelFlag = nullptr);
private:
    sqlite3* db_;
    config::AppConfig config_;
    int maxLines_;
    int maxProfiles_;
};

} // namespace service
```

- 新增 `src/service/ProxyFileImportService.cpp`：
  1. 校验 `subId` 存在（`SubitemDAO::getAll()` 只读扫描）→ `sub-missing`。
  2. 取消检查 → `Cancelled`。
  3. 打开；失败 → `open-failed`。按 64 KiB 块读取并累计字节，>16 MiB → `too-large`（**不依赖 tellg**）。
  4. 去 BOM；**换行归一化**（`\r\n`→`\n`，孤立 `\r`→`\n`）；`lineCount = count('\n') + (非空且不以 '\n' 结尾 ? 1 : 0)`；仅当内容含 `"://"`（明文）且 `lineCount > maxLines_` → `too-many-nodes`（**parse 前**）。base64 不做行数门禁，只靠解析后 `maxProfiles_`。
  5. 解析（`ParseStats`）；空 → `no-proxies`；`profiles.size() > maxProfiles_` → `too-many-nodes`。
  6. 取消检查 → `Cancelled`。
  7. 逐条 `profile.subid = subId`。
  8. `SubitemUpdaterV2 updater(db_, config_.proxy.xray_executable, config_, nullptr, "");`
     `ProfileWriteStats ws; ok = updater.updateProfileItems(subId, profiles, &ws, cancelFlag);`
     - `ws.cancelled` → `Cancelled`；
     - `!ok` → `write-failed`；
     - `ws.committed` → `result.committed = true`。
  9. 按 Spec R7 计算；`failed = unparsed + invalid + insertFailed`；`total = parsed + unparsed`；clamp + WARN。
  - 纯 C++，不发 wx 事件。
- `CMakeLists.txt`：`src/service/ProxyFileImportService.cpp` 加入 `CORE_SOURCES`。

### 测试

新增 `tests/test_proxy_file_import.cpp`（20 例，见 Spec §7.2），要点：

- 用 `b64`/`vmessLine` 辅助生成节点（参考 `tests/test_subscription_parser.cpp`）。
- **直接复用 `tests/test_task_stats_exposure.cpp:36-63` 的完整 36 列（含 `Region`；INSERT 只写 35 列）/15 列表 fixture**；不要削减列（`SubitemDAO::getAll` 是 `SELECT *` + 下标读取）。
- `TooManyLinesFailsBeforeParse`：`maxLines=2`，明文 3 行 → `too-many-nodes`；**带尾换行与不带尾换行两种**都覆盖；不要求 spy "解析器未调用"。
- `Base64OverNodeLimitFailsAfterParse`：base64 展开 >maxProfiles → `too-many-nodes`（承认只有解析后兜底）。
- `AllInvalidProfilesStillCommit`：全部过滤 → `Ok` + `committed`，0 行。
- `CancelledDuringWriteRollsBack`：直接调用 `updateProfileItems`，N=1 与 N=300 两档（P2 单测）。
- `CommittedWriteSurvivesLateCancel`：`ws.committed` → `result.committed` → 任务体 `ctx.committed=true`。
- `ChineseDirectoryPathImports`：`fs::temp_directory_path() / L"导入测试"`。
- `CountsCrossSubscriptionDuplicatesSeparately`：节点先入 A，再导入 B → `skippedOtherSub=1`，B 无行。

### 验收

- `ctest -R "ProxyFileImportServiceTest|ProfileWriteStatsTest"` 全绿。

---

## P4 控制器、入口、状态栏与添加订阅门禁

### 控制器

- `src/ui/AppController.h/.cpp`：`importProxiesFromFileAsync(const std::filesystem::path&, ...)`（入口从 `wxFileDialog::GetPath().ToStdWstring()` 构造 `fs::path`，不经 ANSI `ToStdString()`）。
  - `ScopeGuard` 复位 `isRunning_`/`currentTaskType_`；**守卫后立即 `isRunning_ = true;`**（既有任务体一致；否则 `forceRelease` 后 `isBusy()` 为 false，门禁失效）；**保留 `cancelRequested_ = false;`**（`AppController` 的原子量，防取消投毒；`TaskCancelResetGuardTest` 强制；与 `TaskQueue::cancelRequested_` 无关）；
  - `service::ProxyFileImportService(db_, config_).importFile(filePath, subId, ctx.cancelFlag)`；
  - **先判 `Cancelled`**：直接 `return`，**不要映射写库计数**（否则被回滚的 inserted 会进入报告）；不设 outcome；
  - 非取消时映射 `ctx.stats`（含 `skippedOtherSub` 与 `failures` 样本；`failed` 用 `failedTotal`）；
  - `Failed` → `ctx.hasOutcome=true; ctx.outcome=FAILED`；
  - `Ok` → `ctx.committed = true`（含全无效/空输入；队列收尾不得降级为 CANCELLED）；
  - 事件：先 `kRowsChanged`，再摘要（`i18n::u8f` 5 参数：success/skipped/skippedOtherSub/invalid/failedOnly）；取消不发摘要；
  - `catch (const std::exception&)` → `FAILED` + 日志。

### 入口

- `src/ui/MainFrame.cpp/.h`：
  - `ID_MENU_IMPORT_PROXY_FILE = wxID_HIGHEST + 115`；
  - `EVT_MENU` + 菜单项（i18n）；
  - 处理器：选中 subId 为空 → 提示；否则文件对话框（wildcard 不含 json）→ 入队。
  - 同一处理器复用给右键入口（由面板调用 controller 或共享 helper）。
- `src/ui/SubscriptionPanel.cpp/.h`：
  - `ID_SUB_IMPORT_PROXY_FILE = wxID_HIGHEST + 410`（`+407` 已被 `ProxyListPanel::ID_CONTEXT_ADD_TO_POOL` 使用）；
  - 右键菜单项，无选中订阅时 `Enable(false)`；
  - 处理器执行同样的 subId 校验 + 文件对话框 + 入队。
- 默认目录：进程内 `static wxString lastDir`，成功选择后更新。

### 状态栏

- `src/ui/MainFrame.cpp` 未知文本分支（`:1922-1923`）改为**接管保护位**：

```cpp
statusTextPending_ = text;
statusTextProtected_ = true;
setStatusText(0, wxString::FromUTF8(text));
```

- 原因：`ProxyListLoadedEvent` 在保护位为 true 时才走 `rewriteRefreshStatusText()`（写回 pending）；若清空保护位则走 else，写 "Loaded subscription" 覆盖摘要（`MainFrame.cpp:403-407`）。
- 同时删除 `MainFrame.cpp:371-381` 的**重复 if/else 块**（第二段必然覆盖受保护文案）。
- AC-18 的 UI 断言必须在异步加载完成之后取，并再等 3 s 复查；启动初期双加载/用户点击覆盖为已知残余（入口要求已选中订阅，实际不可达）。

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

- 与 G10/G11 同文案/同口径。注意 `isBusy()` 含排队任务：长批量测试期间也会拒绝添加订阅，这是既有 G10/G11 的一致行为，文案已提示"任务进行中"。

### i18n

- 按 Spec R11 新增条目并生成；`ImportProxy.Status.Imported` 5 个占位符，zh/en 数量一致。
- wildcard 条目含 `|`，按 JSON 原样写入。

### 手工冒烟

1. 空闲导入 21 条 → 新增、状态栏摘要；等列表加载完成后再看 3 s。
2. 批量测试中导入 → QUEUED、不卡。
3. 跨订阅重复 → 摘要与报告显示"其中 N 已属于其他订阅"。
4. 导入中「添加订阅」→ 提示任务进行中。
5. 取消排队/运行中 → 零写入；COMMIT 后取消 → COMPLETED。
6. 中文用户名目录 → 能导入；>MAX_PATH → `open-failed` 不崩。

---

## P5 UI 自动化与门禁

### UI 用例

新增 `tests/ui/TestImportProxyFile.cpp`（tag `[importproxyfile]`）：

- 沙箱：`test/ui-sandbox-importproxy`；种子 1 个目标订阅 + 另一订阅含 1 个与文件相同的节点。
- **等初始订阅列表加载完成并选中种子订阅行**（`getSelectedSubId()` 非空），否则会先弹"请先选择一个订阅"而非文件对话框（V1）。
- 先投递长任务（参考 `TestAutoTaskReport` 的等待/轮询模式）使队列忙。
- `PostMessageW(hMain, WM_COMMAND, MAKEWPARAM(kImportProxyCmd, 0), 0)`。
- `findPopup(pid, WindowKind::Unknown)`；在对话框内找 `Edit`（UIA `setText`）写路径；找「打开」按钮 `click()`。
- 断言：
  - 任务列表出现 `IMPORT_PROXY_FILE` 行，最终 `COMPLETED`；
  - 代理列表新增（跨订阅节点除外）；
  - **等异步列表加载完成后再断言**状态栏含"导入完成"，并再等 3 s 复查（AC-18 防覆盖）；
  - `log/report_<taskId>.txt` 存在且含 `total:`；跨订阅场景含 `skipped (other subscription):`。
- `tests/ui/UIIds.h` 增 `MenuImportProxyFile`、`ImportProxyDialogTitle`；注释命令 ID `+410` 的数值来源。
- `CMakeLists.txt`：加入 `UI_TEST_SOURCES` + `add_test(NAME UI_IMPORTPROXYFILE ...)`。
- 若文件对话框 UIA 不可用：保留骨架并**不注册为通过**（`[.]` 或明确未验证），执行 Spec §7.4；不得空断言/`GTEST_SKIP` 冒充验证。

### 全量门禁

```powershell
cmake --build --preset debug --parallel 6
ctest --test-dir build-msvcrt-win32-debug -R "TaskQueueTest|TaskCancelResetGuard|TaskTypeLabelTest|MutexPolicyTest|ProfileWriteStatsTest|ProxyFileImportServiceTest|TaskReportServiceTest" -V
ctest --test-dir build-msvcrt-win32-debug -E "UI_" -V
ctest --test-dir build-msvcrt-win32-debug -R "^UI_" -V
```

- `TaskCancelResetGuardTest` 必须绿：新任务体保留 `cancelRequested_ = false;`，且新增 1 处 submit 后 `checked>=10` 仍成立。
- `TaskReportServiceTest` 增 `SkippedOtherSubscriptionLine`（为 0 不输出，>0 输出）。
- `test_task_stats.cpp` 增 `addStats` 对 `skippedOtherSub` 的累加断言。
- UI 变更交付前执行 `scripts/build-and-test.bat`，EXIT 0。
- 登记 `docs/INDEX.md` + `docs/plans/project-plans-tracker.md`（v1.3 Spec/Plan/Review）。

---

## 文件清单

| 动作 | 文件 |
|------|------|
| 改 | `src/task/TaskQueue.cpp`（P0） |
| 改 | `include/task/TaskType.h`、`src/task/TaskType.cpp`、`src/task/MutexPolicy.cpp` |
| 改 | `include/task/TaskQueue.h`（`TaskContext::committed`）、`src/task/TaskQueue.cpp`（终态判定） |
| 改 | `include/task/TaskType.h`（`TaskStats.skippedOtherSub`）、`src/task/TaskReportService.cpp` |
| 改 | `include/SubitemUpdaterV2.h`（**`updateProfileItems` 提 public**）、`src/SubitemUpdaterV2.cpp` |
| 新 | `include/service/ProxyFileImportService.h`、`src/service/ProxyFileImportService.cpp` |
| 改 | `src/ui/AppController.h/.cpp`、`src/ui/MainFrame.h/.cpp`、`src/ui/SubscriptionPanel.h/.cpp` |
| 改 | `resources/i18n/strings.json` + 生成文件 |
| 新 | `tests/test_profile_write_stats.cpp`、`tests/test_proxy_file_import.cpp` |
| 改 | `tests/test_task_queue.cpp`、`tests/test_mutex_policy.cpp`、`tests/test_task_type.cpp` |
| 新 | `tests/ui/TestImportProxyFile.cpp`；改 `tests/ui/UIIds.h` |
| 改 | `CMakeLists.txt` |
| 文档 | Spec/Plan v1.3、Review v1.0/v1.1/v1.2、`docs/INDEX.md`、tracker |

## 风险与缓解

| 风险 | 缓解 |
|------|------|
| P0 改队列取消接线引入回归 | 新用例在旧代码上必失败；全套 `TaskQueueTest`/报告测试回归 |
| 写库取消回滚与既有 `COMMIT` 路径冲突 | 取消走独立分支：finalize → 校验 ROLLBACK rc → return false；不执行 COMMIT；单测 N=1/N=300 |
| 已 COMMIT 仍被标取消 | `COMMIT` rc 校验后 `committed` → `ctx.committed`（`Ok` 即设）→ 队列终态不降级；单测含 forceRelease 变体 |
| COMMIT/异常留下开放事务 | `BEGIN/COMMIT` rc 校验；异常 finalize+ROLLBACK+rethrow；入口检测 `sqlite3_get_autocommit==0` 拒绝 |
| 跨订阅重复被误计 | 去重 SELECT 显式取 `Subid`；NULL 安全读取；NULL/空算跨订阅；单测覆盖 |
| 状态栏摘要仍被覆盖 | 未知文本分支**接管** pending/protected（不是清空）；删除重复 if/else；UI 等异步完成 + 3 s 复查 |
| 添加订阅门禁影响既有流程 | 与 G10/G11 同文案；忙时提示，空闲行为不变 |
| UI 文件对话框自动化不稳 | 手工验收兜底；不伪造 AC |
| 服务测试链接 `CORE_SOURCES` 过重 | 与 `test_task_stats_exposure` 一致；必要时后续抽轻量写库组件 |

## 回滚

- P0 可单独 revert（恢复原包装 lambda）。
- 其余为追加式改动：删除新类型/服务/入口/统计参数即可回退。
- 不涉及 DB schema 变更；不写生产库。
