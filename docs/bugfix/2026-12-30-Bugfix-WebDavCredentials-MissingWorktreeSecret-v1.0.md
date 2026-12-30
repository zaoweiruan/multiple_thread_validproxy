---
title: "Bugfix: WebDAV 凭据未配置（worktree 缺少 gitignored webdav_secret.inc）"
type: bugfix
status: implemented
date: 2026-12-30
module: build/cloud-sync
version: v1.0
---

# Bugfix — 云端同步提示「WebDAV 凭据未配置」v1.0

## 1. 现象

Release 产物点击「从云端同步订阅」时提示：

> WebDAV 凭据未配置：请先运行 `scripts/provision_webdav_secret.py` 并重新构建

## 2. 历史票据查找

- `docs/bugfix/`、`docs/INDEX.md`、`docs/plans/project-plans-tracker.md` 中未找到独立的 WebDAV 凭据缺陷修复票；相关权威约定只存在于：
  - `docs/specs/2026-11-13-Spec-WebDavCloudSync-v1.0.md` §5 / §13：凭据由 `scripts/provision_webdav_secret.py` 生成 `resources/webdav_secret.inc`（gitignored），构建期 `configure_file` 内嵌；未 provisioned 时构建成功但云同步统一报「凭据未配置」。
  - `docs/specs/2026-11-23-Spec-FreshDbAutoCloudSync-v1.0.md`（空库自动同步的静默降级语义）。
- Caura 记忆检索（`caura_recall` / `caura_list`，agent `validproxy`/`validproxy-dev`/`opencode`）无 WebDAV 凭据相关记录。
- 主工作区 `E:\eclipse_workspace\multiple_thread_validproxy\resources\webdav_secret.inc` 存在（49 B，mtime 2026-12-21），且主工作区 2026-12-22 的 `bin/validproxy.exe` 为已内嵌凭据版本；本次 worktree 创建时该 gitignored 文件未随之带入。

## 3. 根因

`resources/webdav_secret.inc` 被 `.gitignore:26` 忽略（凭据不入库）。当前 worktree `resources/` 下不存在该文件，故 CMake 配置期 `WEBDAV_SECRET_BLOB=""`：

- `build-msvcrt-win32-debug/generated/WebDavSecret.cpp`、`build-msvcrt-win32-release/generated/WebDavSecret.cpp` 的 `R"WDAVBLOB(...)WDAVBLOB"` 均为空；
- `net::WebDavCredentialsStore::load()` 读取空 blob → 返回 `WebDavCredentials_WebDAVCredentialsConfiguredRun` 文案；
- 2026-12-29 构建的 Release `bin/validproxy.exe` / `validproxy-cli.exe` 未包含凭据。

## 4. 修复

1. 从主工作区复制 `resources/webdav_secret.inc` 到当前 worktree（目标仍被 `.gitignore` 忽略，不进入仓库；不打印内容）。
   - 校验：源/目标均 49 B，SHA-256 一致。
2. 重新配置 Debug 与 Release，使 `configure_file` 重新生成 `generated/WebDavSecret.cpp`（blob 长度 48，非空）。
3. 重建 Debug 目标（`validproxy`、`validproxy-cli`、`test_cloud_sync`）并运行 `CloudSyncTest`。
4. 最后重建 Release 最终产物（`validproxy`、`validproxy-cli`），执行发布校验与 `validproxy-cli.exe -v`。

## 5. 验证

| 项 | 命令 | 结果 |
|---|---|---|
| 凭据文件复制 | `Copy-Item` + `Get-FileHash` | 49 B / hash 一致 |
| 凭据可解码 | 读取 inc 按 `validproxy-webdav-v1` XOR+Base64（仅输出长度） | 2 字段，`user_len=19`、`pass_len=16`、`usable=True` |
| Debug 生成物 | `build-msvcrt-win32-debug/generated/WebDavSecret.cpp` | `WDAVBLOB` 长度 48（非空） |
| Release 生成物 | `build-msvcrt-win32-release/generated/WebDavSecret.cpp` | `WDAVBLOB` 长度 48（非空） |
| Debug 构建 | `cmake --build --preset debug --target validproxy validproxy-cli test_cloud_sync --parallel 6` | EXIT 0 |
| 云同步单测 | `tests\test_cloud_sync.exe --gtest_brief=1` | 25/25 PASS |
| Release 构建 | `cmake --build --preset release --target validproxy validproxy-cli --parallel 6` | EXIT 0 |
| 发布校验 | `pwsh -File scripts/package-win7-release.ps1` | EXIT 0（仅系统 DLL） |
| 版本信息 | `bin\validproxy-cli.exe -v` | EXIT 0，`Git commit: e914d12`，`Runtime ABI: msvcrt` |
| 凭据已内嵌 | 在 `bin/validproxy.exe` / `bin/validproxy-cli.exe` 中搜索 blob 字节（不打印值） | 均 `embedded_blob_present=True` |
| Release 产物哈希 | `package-win7-release.ps1` | `validproxy.exe` SHA-256 `E3D62E91…367D5`；`validproxy-cli.exe` SHA-256 `74BE01D9…3368` |

未改业务源码，不需要重复 UI 自动化（按 DEV-PROCESS 规则 7）；GUI 云端同步的手动点击复验留给用户。

## 6. 预防与关联

- 新 worktree / 新机器构建 Release 前，需确认 `resources/webdav_secret.inc` 已通过 `scripts/provision_webdav_secret.py`（或从已 provisioned 的主工作区复制）存在；CMake 会打印 `WebDAV credentials: provisioned` / `NOT provisioned`。
- 相关文档：`docs/specs/2026-11-13-Spec-WebDavCloudSync-v1.0.md`、`docs/2026-11-17-Reference-ReleasePackaging-v1.0.md`。
