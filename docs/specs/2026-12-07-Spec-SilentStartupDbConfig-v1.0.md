# Spec 2026-12-07 启动空库创建 / 配置下载静默自动 v1.0

- **文档编号**: `2026-12-07-Spec-SilentStartupDbConfig`
- **类型**: spec
- **模块**: `main_gui`（启动数据库引导）、`MainFrame`（云端下载）
- **日期**: 2026-12-07
- **状态**: 📝 implemented（验证见 §5）
- **关联**: `docs/specs/2026-11-12-Spec-DatabasePathAutoInit-v1.0.md`（原交互式启动设计）

## 1. 背景

原启动流程在数据库缺失/空文件/结构损坏时弹确认框：

- `Startup.CreatePromptSame` / `CreatePromptOther`：「是否在…创建空库？」
- `Startup.RebuildPrompt`：「是否备份并重建？」
- `Startup.RecoverPrompt`：「是否恢复遗留备份？」

创建/重建/恢复成功后还会弹 `Startup.Created` / `Rebuilt` / `Restored` 信息框。云端「从云端同步订阅」下载完成后另弹结果框。

业主口径（2026-12-07）：**去除建立空库及下载配置确认框，改为静默自动**。

## 2. 需求

### R1 启动数据库创建

- `PromptCreate`：直接执行 `DatabaseBootstrap::mayCreateAt` 校验 + `create`，不再弹确认；成功后只写日志，不弹「已创建」信息框。
- 目标路径校验失败、创建失败仍保留错误弹窗（属于不可静默的失败）。

### R2 损坏库重建

- `PromptRebuild`：直接备份 + 重建，不再弹「备份并重建？」确认；成功后只写日志，不弹结果。
- 备份失败、重建失败/回滚信息仍弹错误框。

### R3 遗留备份恢复

- `PromptRecover`：直接 `restoreFromBackup`，不再弹确认；成功只写日志。
- 恢复失败仍弹错误框。

### R4 配置下载

- 「从云端同步订阅」（pull）不再弹成功/失败结果框；结果只写状态栏与日志。
- 云凭据缺失时 pull 也只写状态栏，不弹框。
- 「上传配置与订阅」（push）保留既有确认框与结果框（用户明确触发且是上传）。

### R5 不变项

- `Abort`（占用/只读/不可访问）仍弹错误并退出；不得静默忽略。
- 已存在的可用数据库不触发创建/重建。
- CLI 路径本来就是非交互，不受影响。
- 上传确认（`MainFrame.Dialog.UploadConfirm`）保留。

## 3. 边界

| # | 场景 | 期望 |
|---|------|------|
| E1 | 配置路径缺文件/空文件 | 静默建库后启动 |
| E2 | 父目录缺失 | 静默按 `defaultTargetPath` 建库并回写配置 |
| E3 | 结构损坏 / 非 SQLite / WAL 待恢复 | 静默备份+重建 |
| E4 | 存在可恢复 `.bak.<ts>` | 静默恢复 |
| E5 | 数据库被占用/目录只读 | 错误框 + 退出（不静默） |
| E6 | 云端 pull 成功 | 状态栏 + 日志，无弹框 |
| E7 | 云端 pull 失败/无凭据 | 状态栏 + 日志，无弹框 |
| E8 | 云端 push | 保留确认与结果框 |
| E9 | 正常已有库 | 不触发任何创建/重建 |

## 4. 实现

- `src/main_gui.cpp`：
  - 删除 `envFlagSet` / `askYesNo` / `showInfo` 及 `autoCreate`/`autoRebuild` 条件；
  - `PromptCreate`/`PromptRebuild`/`PromptRecover` 直接执行，成功仅 `Logger::write`；
  - 删除 `Startup.Created` / `Rebuilt` / `Restored` / `ConfigNotUpdated` 的成功信息框；
  - 保留 `showError` 的所有失败分支。
- `src/ui/MainFrame.cpp` `runCloudOperationAsync`：
  - pull：只 `SetStatusText`，不弹结果框；凭据错误同样只写状态栏；
  - push：保留确认与结果框。

## 5. 验证

| 项目 | 结果 |
|------|------|
| Debug 构建 | EXIT 0 |
| `UI_MAINWINDOW` / `UI_MENUACTION` / `UI_POPUPGUARD` | 3/3 passed |
| 完整 UI / `build-and-test.bat` | **18/18 passed；EXIT 0**（246.20 s） |
| Release 构建/打包 | EXIT 0；`validproxy.exe` 31,508,769 B `4ADD1EEC…0426`，`validproxy-cli.exe` 10,025,750 B `094CA4FB…E5EF`（`v1.6.3-29-gdd51902-dirty`，未发布） |
| 手工：临时配置指向不存在 DB 后启动 | 无确认框；日志 `database bootstrap: created … (probe=3)`，应用正常进入主界面；随后 fresh-db 云同步 `新增 2`。测试产生的 `bin/ui-test.db` 与临时配置已删除，`bin/config.json` 未改动 |
