---
title: "bugfix: 切换数据库后批量测试 SQLITE_MISUSE / Template not found（XrayManager 单例缓存旧 sqlite3*）"
type: bugfix
status: completed
date: 2026-11-27
module: database
version: v1.0
---

# 切库后批量测试 `SQLITE_MISUSE`：XrayManager 单例缓存了已关闭的 sqlite3*

## 1. 症状

Win7 实体机（`F:\validproxy`，v1.6.2）在配置对话框切换数据库到
`F:\validproxy\guiNDB1.db` 后运行批量测试：

```
[2026-11-27 21:42:51] [INFO] [AppController] Database switched to: F:\validproxy\guiNDB1.db
[2026-11-27 21:45:48] [ERROR] [FullConfigTemplateDAO] Failed to prepare statement:
    bad parameter or other API misuse
    SQL: SELECT ... FROM FullConfigTemplateItem WHERE Id = ?
[2026-11-27 21:45:48] [ERROR] [XrayInstance] ConfigBuilder failed:
    [ConfigBuilder] Failed to load template for key: test_xray (id=xray_test_001):
    [ConfigBuilder] Template not found: xray_test_001
[2026-11-27 21:45:48] [ERROR] [XrayInstance] Failed to create config file
[2026-11-27 21:45:48] [WARN] XrayManager: failed to start instance 0
[2026-11-27 21:45:50] [REPORT] Batch test failed
```

未切库的虚机（`Z:\validproxy`）始终正常。日志 `bin\log\ui_20261127_203455.log`。

## 2. 根因

`XrayManager` 是进程级单例。`getInstance(path, dir, workers, db)`
（`src/XrayManager.cpp:102`）把 `db` 存进 `db_`，但**只在首次创建实例时**执行
（`if (!instance_) instance_ = new XrayManager(..., db)`）。当后端设置
（xray 路径 / worker 数）不变时，后续调用直接复用已有 `instance_`，传入的新
`db` 被忽略。

`AppController::switchDatabase()`（`src/ui/AppController.cpp:216`）的流程：

1. 打开新 `newDb`；
2. `sqlite3_close(oldDb)`；
3. `db_ = newDb`；
4. `historyDao_.setDb(db_)`、`exDao_.setDb(db_)` —— **但没有任何地方通知
   `XrayManager` 单例**。

于是池中 `XrayManager::db_` 仍指向已 `close()` 的旧句柄。批量测试时
`XrayManager::start()` → `XrayInstance(xrayPath_, ..., db_)` →
`createConfigFile()` → `ConfigBuilder::loadTemplateById(db_)` →
`FullConfigTemplateDAO::getById()` → `sqlite3_prepare_v2(已关闭句柄)` →
返回 `SQLITE_MISUSE`（日志文案 `bad parameter or other API misuse`），
`getById()` 返回 `nullopt`，最终报 `Template not found: xray_test_001`。

同类问题此前已在 `XrayInstance` 的 relaunch 路径出现过一次（D4, 2026-10-19：
`evaluateInstanceHealth` 重建实例时漏传 `db_`，当时修复是补上实参）。本次是
同一类缺陷的**切库变体**：缓存的句柄本身在外部被关闭。

## 3. 修复

| 文件 | 变更 |
|---|---|
| `include/XrayManager.h` | 新增 `setDb(sqlite3*)` / `getDb()`（互斥量 `dbMutex_` 保护），供切库时重绑定；构造与 `start()`/`evaluateInstanceHealth()` 内的实例创建改为通过 `getDb()` 读取 |
| `src/XrayManager.cpp` | 两处 `std::make_unique<XrayInstance>(..., db_)` 改为 `getDb()`，避免快照读竞态 |
| `src/ui/AppController.cpp` | `switchDatabase()` 在 `historyDao_.setDb(db_)` / `exDao_.setDb(db_)` 之后新增：若池已存在则 `XrayManager::getInstance()->setDb(db_)`；池尚未创建时，下一次 `getInstance(..., db_)` 自然拿到新句柄 |

设计约束：

- 不改 `getInstance()` 的复用语义（xray 路径/worker 变化才重建池）；只更新句柄。
- `dbMutex_` 保护读写，切库线程与批量测试线程可安全并发。
- 若切库时还有实例正在跑，它们沿用创建时快照的旧句柄（配置已经生成完毕，不
  受后续模板读取影响）；新启动的实例使用新句柄。

## 4. 回归测试

`tests/test_xray_manager_startup.cpp` 新增
`XrayManagerStartupTest.SetDbRebindsHandleOnReusedSingleton`：

- 用两个 `sqlite3_open(":memory:")` 句柄模拟切库；
- 首次 `getInstance(..., first)` 固定池句柄；
- 后端设置相同再 `getInstance(..., second)` → 单例复用（RED 时新句柄被忽略）；
- `pool->setDb(second)` 后 `getDb()` 必须是 `second`；
- 再次传入陈旧的 `first` 不能把池拉回旧值。

RED 证据：加入用例但不提供 `setDb/getDb` 时编译失败；提供 API 但不调用时
`EXPECT_EQ(second, pool->getDb())` 失败。GREEN：见 §5。

## 5. 验证证据

| 项 | 结果 |
|---|---|
| `cmake --build build-msvcrt-win32-release --target test_xray_manager_startup validproxy` | EXIT 0 |
| `ctest -R XrayManagerStartupTest` | 1/1 Passed（9.92 s，含 flash-crash 与真实 xray 路径） |
| 非 UI 全量 ctest | `temp/ctest-release-sqlitemisuse-20261127.log`，**69/69，220.67 s** |

## 6. 发布产物（含本修复 + ExitTlsGuard 修复）

`powershell -File scripts/package-win7-release.ps1` EXIT 0（两个全静态 EXE，仅系统 DLL）：

| 文件 | 大小 | SHA256 |
|---|---|---|
| `bin\validproxy.exe` | 31,401,555 | `75E495E79AB3A46E1E129F5B007A62857DF88124F9AA4C72D3D8B594185979F5` |
| `bin\validproxy-cli.exe` | 9,972,104 | `6C7F0FA008BE22AFE8DC4D602C03FADA516E4071EEA71E6C5607765971009950` |

## 7. 遗留

1. Win7 实体机需实测切库→批量测试，确认 `SQLITE_MISUSE` 消失；本轮只做代码级修复与本地验证。
2. 两个 bugfix 的资产尚未发布；确认后统一替换 v1.6.2 的 2 个资产。
