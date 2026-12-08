# Spec 2026-12-07 启动时采用程序目录下同名可用库 v1.0

- **文档编号**: `2026-12-07-Spec-AdoptExistingDbTarget`
- **类型**: spec
- **模块**: `service::DatabaseBootstrap`、`src/main_gui.cpp`
- **日期**: 2026-12-07
- **状态**: 📝 implemented
- **关联**: `docs/specs/2026-11-12-Spec-DatabasePathAutoInit-v1.0.md` §4.4「采用既有可用库的分支」、`docs/specs/2026-12-07-Spec-SilentStartupDbConfig-v1.0.md`

## 1. 问题

启动建库流程中，配置的 `database.path` 不可用（缺失/空/父目录不存在）会进入 `PromptCreate`。该流程只按配置文件名在 exe 目录派生目标路径，然后调用 `mayCreateAt` 做安全门禁。门禁发现目标路径**已是可用数据库**时返回 false，启动直接弹出：

```text
无法在该位置创建数据库：
a usable database already exists at Z:\validproxy\guiNDB1.db
```

典型触发：用户从 `Z:\validproxy` 运行程序，而 `config.json` 的 `database.path` 仍指向 `C:\validproxy\guiNDB1.db`（另一块盘/另一台机器）。程序目录里其实已有一份同名可用库，但没有被采用，反而以内部英文错误终止启动。

旧 Spec §4.4 已经设计「采用既有可用库」分支，但实现缺失；本次补齐，并按 2026-12-07 的静默启动决策取消成功确认框。

## 2. 行为

在 `PromptCreate` 且 `mayCreateAt` 拒绝时：

1. 调用新增的 `DatabaseBootstrap::existingUsableTarget(exeDir, configuredPath, target, error)`；
2. 该函数复用 `mayCreateAt` 的路径安全规则（exe 目录、重解析点、逃逸、保留名），再对派生目标执行 `inspect`；
3. 仅当 `inspect(target) == Ok` 时返回 true，表示可以**原样采用**该库：
   - 不创建、不覆盖、不备份、不删除任何文件；
   - 若 `target != dbPath`，改写 `config.json` 的数据库路径；
   - 设置 `appConfig.database_path = target` 并继续启动循环；
   - 只写 `REPORT` 日志，不弹确认/成功框；
   - `freshCreated` 保持 false，因此不会触发云端订阅自动拉取。
4. 目标不存在/空文件/无关文件/重解析点/路径不安全 → 仍按原行为弹错并退出。

## 3. 边界

| # | 场景 | 期望 |
|---|------|------|
| E1 | 配置指向 `C:\x\guiNDB1.db`，exe 目录下 `guiNDB1.db` 可用 | 静默采用并改写配置，正常启动 |
| E2 | 同上，但改写配置失败（只读/占用） | 仍采用该库启动，仅写 WARN 日志 |
| E3 | exe 目录下同名文件是无关非数据库文件 | 拒绝，弹 `Startup_CreateRefused` |
| E4 | exe 目录下同名文件缺失/0 字节 | 走原建库流程 |
| E5 | 目标或 exe 目录是重解析点 | 拒绝，不采用 |
| E6 | `VALIDPROXY_DB_AUTOCREATE` 无人值守路径 | 不变：仍只允许从无到有，禁止接管已有库 |
| E7 | CLI | 不变（`main_cli.cpp` 独立逻辑） |

## 4. 实现

- `include/service/DatabaseBootstrap.h` / `src/service/DatabaseBootstrap.cpp`：
  新增 `existingUsableTarget()`；失败时不修改文件系统。
- `src/main_gui.cpp`：`PromptCreate` 分支在 `mayCreateAt` 拒绝后先尝试采用，再弹错。
- 测试：`tests/test_database_bootstrap.cpp` 新增三例（采用、目标缺失、无关文件）。

## 5. 验证

- `DatabaseBootstrapTest`：新增 3 例通过；
- 非 UI 全量 **71/71**（143.39 s）；`scripts/build-and-test.bat` **EXIT 0**（343.90 s）；
- Release `v1.6.3-32-g34d4087-dirty`：`validproxy.exe` 31,509,863 B
  `5356BFF4…BD79A`；`validproxy-cli.exe` 10,026,898 B `1151D455…3B210`（未发布）。
