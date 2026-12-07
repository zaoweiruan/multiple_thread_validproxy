# Plan 2026-12-07 启动空库创建 / 配置下载静默自动 v1.0

- **日期**: 2026-12-07
- **类型**: plan
- **来源 Spec**: `docs/specs/2026-12-07-Spec-SilentStartupDbConfig-v1.0.md`
- **模块**: `main_gui`、`MainFrame`

## P1 启动数据库静默

- `src/main_gui.cpp`：
  - 删除 `envFlagSet`/`askYesNo`/`showInfo` 与 `VALIDPROXY_DB_AUTO*` 分支；
  - `PromptCreate`：`mayCreateAt` → `create` → 日志；不再确认/成功框；
  - `PromptRebuild`：`backupFile` → `create` → 删备份 → 日志；不再确认/成功框；
  - `PromptRecover`：直接 `restoreFromBackup` → 日志；不再确认/成功框；
  - 所有 `showError` 失败分支保留。

## P2 云端 pull 静默

- `src/ui/MainFrame.cpp` `runCloudOperationAsync`：
  - `push=false` 时只 `SetStatusText`，不弹结果框；
  - 凭据错误在 pull 时只写状态栏；
  - `push=true` 保持确认/结果框。

## P3 门禁

```powershell
cmake --build --preset debug --parallel 6
ctest --test-dir build-msvcrt-win32-debug -R "UI_MAINWINDOW|UI_MENUACTION|UI_POPUPGUARD"
scripts\build-and-test.bat
cmake --preset release && cmake --build --preset release --parallel 6
scripts\package-win7-release.ps1
```

- 手工：删除 sandbox DB → 启动无确认框、日志出现 `database bootstrap: created`。
- 登记 INDEX/tracker；不发布。

## 风险

| 风险 | 缓解 |
|------|------|
| 静默重建损坏库导致数据不可见 | 仍先备份 `.bak.<ts>`，失败回滚并弹错误 |
| 静默恢复错误备份 | 仅 `BackupRecoverable` 分支且备份存在；失败弹错误 |
| 云端 pull 失败无感 | 状态栏 + 日志仍给出结果 |
| UI 测试依赖确认框 | 现有沙箱 DB 始终存在；`UI_POPUPGUARD` 验证无多余弹窗 |
