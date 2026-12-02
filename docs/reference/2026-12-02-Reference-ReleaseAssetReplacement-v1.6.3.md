# Reference 2026-12-02 GitHub Release v1.6.3 资产替换记录 v1.0

- **文档编号**: `2026-12-02-Reference-ReleaseAssetReplacement-v1.6.3`
- **类型**: reference（发布记录）
- **日期**: 2026-12-02
- **仓库**: `zaoweiruan/multiple_thread_validproxy`
- **Release**: `v1.6.3`（既有，非草稿）
- **状态**: ✅ 已完成（资产已替换并核对 digest）

## 1. 操作

用本次 Release 静态构建（源码提交 **`3bb4065`**）替换 `v1.6.3` 的两个资产：

```powershell
powershell -File scripts/package-win7-release.ps1          # EXIT 0：两个 EXE 无 MinGW 运行时 DLL
gh release upload v1.6.3 bin\validproxy.exe bin\validproxy-cli.exe --clobber `
   -R zaoweiruan/multiple_thread_validproxy
```

## 2. 资产对照

| 资产 | 旧大小 | 新大小 | 旧 sha256 | 新 sha256（远端 digest 已核对一致） |
|---|---|---|---|---|
| `validproxy.exe` | 31,401,043 | **31,444,449** | `1057bfb5c68395912e18ff071d844d0a517812dc96b583c737f7bfd70a108e12` | `1942e224bace525ea321a34e8f320d89b3a3a62f3baec8b68b20d58fae35f61e` |
| `validproxy-cli.exe` | 9,972,104 | **9,997,075** | `f7bb0426e13d8772b8f93da8e7d0870bcf111cfd4f7939f0b7405d7344cd5e2b` | `e39943932c902ee7e53021e0aafc62156fc989147afbe97c2f5654778f07ea09` |

- 资产记录被重建（asset id 变更，下载计数归零）。
- 导入表核对：仅系统 DLL（`msvcrt.dll` + KERNEL32/USER32/…），无 `libstdc++`、`libgcc`、
  `libwinpthread`、`wx*.dll`、`api-ms-win-crt*`。

## 3. 构建自报版本

```
validproxy 1.6.3
Git tag: v1.6.3-4-g3bb4065
Git commit: 3bb4065
Build: Release 2026-12-01 17:46:10
Compiler: 16.2.0
Runtime ABI: msvcrt (MSVCRT)
```

`version.h`：`APP_GIT_TAG="v1.6.3-4-g3bb4065"`、`APP_GIT_COMMIT="3bb4065"`、`APP_GIT_DIRTY=0`。

## 4. 已知偏差（重要）

Release **tag `v1.6.3` 仍指向 `8d6bd2d`**，新资产由 `3bb4065` 构建（tag 之后第 4 个提交）。
即下载 `v1.6.3` 得到的是“tag 后 4 个提交”的构建。

后续处理建议（本次未执行）：

1. **新建 `v1.6.4`**（推荐）：发布历史不可变，资产与 tag 一致；
2. 强制移动 `v1.6.3` tag 到 `3bb4065`（会改写已发布 tag，不建议）。

## 5. 验证

- `scripts/package-win7-release.ps1` → EXIT 0（两个全静态 EXE，无需 zip）。
- `gh release view v1.6.3 --json assets` → 两个资产的 `size`/`digest` 与本地一致。
- Release 关联测试（`TaskAutoStepReportsTest` / `TaskReportServiceTest` / `TaskQueue*` /
  `PendingVisibilityTest` / `AutoTaskTest`）5/5 通过（2.53 s）。
- 完整 Release 非 UI ctest 未跑完（被中断）。
