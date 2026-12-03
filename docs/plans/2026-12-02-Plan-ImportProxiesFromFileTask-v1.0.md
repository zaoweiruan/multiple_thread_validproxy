# Plan 2026-12-02 从本地文本文件批量导入代理（TaskQueue 队列任务） 实现计划 v1.0

- **日期**: 2026-12-02
- **类型**: plan
- **来源 Spec**: `docs/specs/2026-12-02-Spec-ImportProxiesFromFileTask-v1.0.md`
- **模块**: `TaskType`、`MutexPolicy`、`SubitemUpdaterV2`、新增 `ProxyFileImportService`、`AppController`、`MainFrame`、`SubscriptionPanel`、UITests
- **约束**: C++17；禁用 `auto`；行为变更先 Spec；单测用 `TEST_F`；中文修改用 `edit`/`write`

## 实施顺序

| 阶段 | 内容 | 可独立验证 |
|------|------|------------|
| P1 | 任务类型 + i18n + MutexPolicy 分类 | `TaskTypeTest` / `MutexPolicyTest` |
| P2 | `ProfileWriteStats` 出参（行为保持） | 新增写库统计单测 + 既有测试全绿 |
| P3 | `ProxyFileImportService`（读取/解析/统计/取消） | 新增服务单测 |
| P4 | 控制器入队 + 两个入口 + 文件对话框 + 刷新 | 构建 + 手工冒烟 |
| P5 | UI 自动化 + 全量门禁 + 文档登记 | `ctest` 全量 |

---

## P1 任务类型与静态分类

### 文件

- `include/task/TaskType.h`：`enum class TaskType` 增 `IMPORT_PROXY_FILE`（建议放在 `EXPORT_SHARE_LINKS` 之后、`RESOLVE_REGION` 之前；只追加不改既有值顺序——枚举无显式值，追加在末尾也可，选末尾以避免任何序列化假设）。
- `src/task/TaskType.cpp`：`taskTypeToString` 增分支，返回 `i18n::u8(i18n::StrId::TaskType_ImportProxyFile)`。
- `src/task/MutexPolicy.cpp`：`isWorkerTask` 增 `case TaskType::IMPORT_PROXY_FILE: return true;`。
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

- `tests/test_task_type.cpp`：确认新枚举有本地化标签且不等于 `TaskType_Unknown` 文案（按该文件既有断言风格扩展）。

### 验收

- 构建 0 error；`ctest -R "TaskTypeTest|MutexPolicyTest"` 全绿。

---

## P2 写库统计出参（行为保持）

### 文件

- `include/SubitemUpdaterV2.h`：在 `namespace update` 增加：

```cpp
struct ProfileWriteStats {
    int inserted = 0;
    int duplicates = 0;
    int invalid = 0;
    int failed = 0;
};
```

- `src/SubitemUpdaterV2.cpp`：
  - `updateProfileItems` 签名追加 `ProfileWriteStats* stats = nullptr`（默认值只放头文件）。
  - 函数入口 `if (stats) *stats = ProfileWriteStats{};`。
  - `isValidProxy` 过滤时累加 `invalid`；空输入/全过滤提前返回时也写入统计。
  - 去重命中累加 `duplicates`；`sqlite3_step` 失败累加 `failed`；成功累加 `inserted`。
  - 返回值语义不变：事务正常即 true（重复不是失败）。
  - 不改变 `subid` 形参被忽略的既有事实；不重写事务结构（见 Spec §8 R1）。

### 测试

新增 `tests/test_profile_write_stats.cpp`（临时 SQLite 文件，建 `ProfileItem` / `ProfileExItem` 最小表）：

1. `CountsInsertedProfiles`
2. `CountsDuplicatesWithoutSecondInsert`
3. `CountsInvalidProfilesFiltered`
4. `NullStatsKeepsLegacyBehaviour`（传 `nullptr` 不崩，返回值与旧调用一致）

> 若建表 SQL 在测试里过长，复用 `tests/test_task_auto_step_reports.cpp` 的临时库初始化辅助；禁止指向 `test/guiNDB.db` 或生产库。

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
    int skipped = 0;
    int failed = 0;
    std::string error;   // open-failed / too-large / no-proxies / sub-missing / write-failed
    bool ok() const { return status == Status::Ok; }
};

class ProxyFileImportService {
public:
    ProxyFileImportService(sqlite3* db, const config::AppConfig& config);

    ProxyFileImportResult importFile(const std::string& filePath,
                                     const std::string& subId,
                                     const std::atomic<bool>* cancelFlag = nullptr);

private:
    sqlite3* db_;
    config::AppConfig config_;
};

} // namespace service
```

- 新增 `src/service/ProxyFileImportService.cpp`：
  1. `SubitemDAO dao(db_).getAll()` 校验 `subId` 存在；不存在 → `Failed{error="sub-missing"}`。
  2. 取消检查（`cancelFlag && cancelFlag->load()`）→ `Cancelled`。
  3. 打开文件/取大小；> `16 * 1024 * 1024` → `Failed{too-large}`；打不开 → `Failed{open-failed}`。
  4. 读入 `std::string`；去 UTF-8 BOM。
  5. `update::SubscriptionParser parser; parser.parse(content, subId, parseStats)`；为空 → `Failed{no-proxies}`。
  6. 取消检查 → `Cancelled`。
  7. 逐条强制 `profile.subid = subId`。
  8. `update::SubitemUpdaterV2 updater(db_, config_.proxy.xray_executable, config_, nullptr, "")`；`ProfileWriteStats ws; bool ok = updater.updateProfileItems(subId, profiles, &ws);` 失败 → `Failed{write-failed}`。
  9. 按 Spec R7 计算 `total/success/skipped/failed`，clamp 并写日志；返回 `Ok`。
  - 不在服务内发 wx 事件（保持纯 C++ 可测）。
  - 不使用 `auto`。
- `CMakeLists.txt`：把 `src/service/ProxyFileImportService.cpp` 加入 `CORE_SOURCES`（与既有 service 文件同区）。

### 测试

新增 `tests/test_proxy_file_import.cpp`：

- 复用 `tests/test_subscription_parser.cpp` 的 `b64`/`vmessLine` 辅助（复制最小实现或抽公共头，避免跨文件依赖）。
- 临时目录建库；用最小 `SubItem`/`ProfileItem`/`ProfileExItem` 建表（与 P2 测试共享 helper）。
- 覆盖 Spec §7.1 的 12 个用例；其中：
  - `CancelledBeforeWriteLeavesNoRows`：cancelFlag 预先置 true，断言目标订阅下 `COUNT(*)=0`；
  - `OversizeFileFailsWithoutReading`：创建 16 MiB + 1 字节的临时文件（`std::ofstream::seekp` 稀疏写），断言 `error=too-large`；
  - `SubIdIsForcedOntoEveryProfile`：传入错误 subid 的 parser 输出（直接构造 profiles 或经服务后查库），断言入库行 Subid=目标。
- `CMakeLists.txt`：新增目标，链接方式对齐 `test_task_stats_exposure`：

```cmake
add_executable(test_proxy_file_import tests/test_proxy_file_import.cpp ${CORE_SOURCES})
target_include_directories(test_proxy_file_import PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(test_proxy_file_import PRIVATE
    gtest_main gtest
    ${VCPKG_ROOT}/installed/x64-mingw-static/lib/libsqlite3.a
    ${VCPKG_ROOT}/installed/x64-mingw-static/lib/libboost_json-gcc14-mt-x64-1_91.a
    Threads::Threads CURL::libcurl -ldbghelp -lws2_32)
add_test(NAME ProxyFileImportServiceTest COMMAND test_proxy_file_import)
```

### 验收

- `ctest -R "ProxyFileImportServiceTest|ProfileWriteStatsTest"` 全绿。
- 服务层无 wx 依赖（可在 CLI/测试中复用）。

---

## P4 控制器入队与 UI 入口

### 文件

- `src/ui/AppController.h`：声明 `void importProxiesFromFileAsync(const std::string&, const std::string&, wxEvtHandler*);`
- `src/ui/AppController.cpp`：按 Spec R2 实现；任务体：
  - `ScopeGuard` 复位 `isRunning_` / `currentTaskType_`；`cancelRequested_ = false`；
  - 调 `service::ProxyFileImportService(db_, config_).importFile(filePath, subId, ctx.cancelFlag)`；
  - `ctx.addStats(...)` 映射 `proxyFileResult` → `task::TaskStats`；
  - `ctx.hasOutcome/outcome`：`Failed` → `FAILED`；`Cancelled` → 直接 `return`（队列按取消意图归档）；
  - 事件投递：先 `wxQueueEvent(wxHandler, new StatusUpdateEvent(0, std::string(ui::refresh_cmd::kRowsChanged)))`，再投摘要（成功/失败）或取消不投摘要；
  - 异常兜底：`catch (const std::exception&)` → `FAILED` + 日志（与 `importSubscription` 一致）。
- `src/ui/MainFrame.cpp`：
  - 匿名枚举增 `ID_MENU_IMPORT_PROXY_FILE = wxID_HIGHEST + 115`；
  - `EVT_MENU` 绑定 `onMenuImportProxyFile`；
  - `initMenuBar` 在「导入订阅链接…」之后追加菜单项（i18n）；
  - 处理器：取 `subPanel_->getSelectedSubId()`；空 → `wxMessageBox` + 返回；非空 → `wxFileDialog` → `controller_->importProxiesFromFileAsync(path, subId, this)`。
- `src/ui/MainFrame.h`：声明处理器。
- `src/ui/SubscriptionPanel.cpp`：
  - 枚举增 `ID_SUB_IMPORT_PROXY_FILE = wxID_HIGHEST + 407`；
  - 事件表绑定；
  - 右键菜单在「添加订阅」附近插入；无选中订阅时 `Enable(false)`；
  - 处理器与 MainFrame 共用同一文件对话框逻辑（可抽 `MainFrame`/面板内的静态 helper，避免复制；若抽 helper，放在 `SubscriptionPanel.cpp` 匿名命名空间并接受 `wxWindow* parent, AppController*, wxEvtHandler*`）。
- `resources/i18n/strings.json` + 生成文件：新增 Spec R11 的条目。
- `CMakeLists.txt`：`UI_SOURCES` 无需新增（处理器在既有文件）；若新增 `src/ui/ImportProxyFileDialog.cpp` 再登记（默认不新增）。

### 交互细节

- 文件对话框 wildcard 用 i18n 字符串（含 `|` 的条目在 strings.json 中按既有转义规则书写，生成器校验占位符数量）。
- 默认目录：函数内 `static std::string lastDir;`，成功后更新为 `wxFileName(path).GetPath()`；仅进程内。
- 入队后不等待、不刷新面板（`kRowsChanged` 由任务体完成后发）。
- 任务运行时入口可用；`isBusy()` 会阻止同步写操作（既有 G10/G11/G12）。

### 手工冒烟

1. 选中订阅 → 文件菜单入口 → 选 `docs/test/vmes_list.txt` → 任务列表出现 `QUEUED` → 完成。
2. 代理面板新增节点；订阅「代理数」增加；报告可悬停。
3. 批量测试运行时重复步骤 1 → 先排队后执行，主窗口不卡。

---

## P5 UI 自动化与门禁

### UI 用例

新增 `tests/ui/TestImportProxyFile.cpp`（tag `[importproxyfile]`）：

- 沙箱：复制 `TestAutoTaskReport.cpp` 的自建沙箱模式（独立 `test/ui-sandbox-importproxy`），种子 1 个订阅。
- 步骤：
  1. 选中订阅行（复用 `framework/ListView.h` / 既有 `clickRow` 模式）；
  2. 向主窗口 `PostMessageW(WM_COMMAND, MAKEWPARAM(kImportProxyCmd, 0), 0)`；
  3. `findPopup(pid, WindowKind::Dialog, timeout)`；在对话框内 `UiElement::findAll` 找 `Edit`，`setText(path)`；找「打开/Open」按钮 `click()`；
  4. 轮询任务列表，断言出现 `IMPORT_PROXY_FILE` 行并到 `COMPLETED`；
  5. 断言代理列表新增行数（读取临时库或列表行数）；
  6. 断言 `log/report_<taskId>.txt` 存在且含 `total:`。
- 新增常量到 `tests/ui/UIIds.h`：`MenuImportProxyFile = L"从文件导入代理…"`、`ImportProxyDialogTitle = L"从文件导入代理"`。
- `CMakeLists.txt`：`add_test(NAME UI_IMPORTPROXYFILE COMMAND UITests "[importproxyfile]")`，并把 `tests/ui/TestImportProxyFile.cpp` 加入 `UI_TEST_SOURCES`（按现有列表方式）。

> 若第 3 步在目标环境不可自动化（common item dialog 的 UIA 差异），保留用例骨架并标记 `[.]`/手动验收；不得把「自动化为空」当成 AC 通过。Spec §7.3 的手工清单仍须执行。

### 门禁

```powershell
cmake --build --preset debug --parallel 6
ctest --test-dir build-msvcrt-win32-debug -R "TaskTypeTest|MutexPolicyTest|ProfileWriteStatsTest|ProxyFileImportServiceTest" -V
ctest --test-dir build-msvcrt-win32-debug -E "UI_" -V
ctest --test-dir build-msvcrt-win32-debug -R "^UI_" -V
```

- 若 UI 变更交付：执行 `scripts/build-and-test.bat` 并确认 EXIT 0。
- 完成后按 DEV-PROCESS 更新 `docs/INDEX.md` 与 `docs/plans/project-plans-tracker.md`。

---

## 文件清单

| 动作 | 文件 |
|------|------|
| 改 | `include/task/TaskType.h`、`src/task/TaskType.cpp`、`src/task/MutexPolicy.cpp` |
| 改 | `include/SubitemUpdaterV2.h`、`src/SubitemUpdaterV2.cpp` |
| 新 | `include/service/ProxyFileImportService.h`、`src/service/ProxyFileImportService.cpp` |
| 改 | `src/ui/AppController.h/.cpp`、`src/ui/MainFrame.h/.cpp`、`src/ui/SubscriptionPanel.h/.cpp` |
| 改 | `resources/i18n/strings.json` + 生成 `include/i18n/StringId.h`、`src/i18n/StringTable.cpp` |
| 新 | `tests/test_profile_write_stats.cpp`、`tests/test_proxy_file_import.cpp` |
| 改 | `tests/test_mutex_policy.cpp`、`tests/test_task_type.cpp` |
| 新 | `tests/ui/TestImportProxyFile.cpp`；改 `tests/ui/UIIds.h` |
| 改 | `CMakeLists.txt`（CORE_SOURCES、测试目标、UI 测试注册） |
| 文档 | Spec/Plan/Review、`docs/INDEX.md`、tracker |

## 风险与缓解

| 风险 | 缓解 |
|------|------|
| `CORE_SOURCES` 让服务测试编译/链接变重 | 与 `test_task_stats_exposure` 一致；若耗时不可接受，后续抽轻量写库组件 |
| `updateProfileItems` 事务失败分支已 `COMMIT` | 本次只加统计不改语义；记录在 Spec R1，后续单独改造 |
| 文件对话框 UIA 不稳定 | 保留手工验收；不伪造 AC |
| 统计等式不闭合 | 实现时 clamp + WARN；单测用混合样例固定口径 |
| UI 入口与既有「添加订阅」文案混淆 | 两个文案分别为「导入订阅链接…」与「从文件导入代理…」；UIIds 常量区分 |
| 选中订阅在排队期间变化 | 入队时快照 `subId`；任务体二次校验；删除被 `isBusy()` 阻止 |

## 回滚

- 全部为追加式改动：删除新 TaskType 分支/新服务/新入口/新测试即可回退。
- 不涉及数据库 schema 变更；不写生产库。
