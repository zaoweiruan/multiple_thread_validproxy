---
title: "spec: Win10 虚机调试环境搭建方案（方案 C：仅复制构建产物）"
type: spec
status: implemented
date: 2026-11-18
updated: 2026-11-30
module: build-system
version: v1.1
---

# Win10 虚机调试环境搭建方案 v1.1

> 目标读者：需在 `win10-lstc` 虚机上独立运行/调试本项目的开发者与 AI Agent。
> 决策背景：虚机磁盘有限（C:），无法容纳完整构建环境（工具链+依赖+源码 ≈ 2GB+）；经评估选定**方案 C（仅复制构建产物）**，用户确认「节省空间且不影响运行/调试效率」。
> 关联：`docs/specs/2026-11-11-Spec-MultiToolchainBuildMatrix-v1.0.md`、`docs/2026-11-16-Reference-MinGW-Toolchain-Usage-v1.0.md`、`docs/reference/2026-11-26-Reference-MsvcrtWin32DefaultToolchain-v1.0.md`。
> **v1.1 修订（2026-11-30）**：默认工具链已切换为 **`msvcrt-win32`（全静态）**，GUI/CLI 产物**不含任何 MinGW/wx 运行时 DLL**，复制集由原估算 853MB 降至 **≈262MB**；VM 实名为 `win10-lstc`；已完成复制并验证（见 §9）。

---

## 1. 目标

在 `win10-lstc` 虚机上建立**可独立运行与调试**本项目 GUI 应用的最小环境：复制已构建产物（exe + xray + 测试库 + 改写配置），使虚机能启动 `validproxy.exe` 并调试界面/逻辑。**不**在虚机内重建（无工具链，见 §8 边界）。

## 2. 背景与现状

| 项 | 值 |
|---|---|
| 虚机 | 实名为 **`win10-lstc`**，运行中，Gen 1，2 CPU，~3.4GB RAM（注意：不是 `win10-ltsc`） |
| OS | Microsoft Windows 10 IoT 企业版 LTSC，Build 19044（PS 5.1） |
| 网络 | 内网 `192.168.10.21`（主机 `.1`），hyper-v internal switch |
| 远程通道 | **PowerShell Direct 实测可用**（`New-PSSession -VMName win10-lstc -Credential` 成功；凭据经 User 作用域 `win10_ltsc_user`/`win10_ltsc_user_password` 提供） |
| 磁盘 | C: 空闲经清理后 **~2.8GB**（复制集 ≈262MB，余量充足）；VHDX Dynamic 31GB |
| 已有工具 | 虚机内**无** cmake/ninja/gcc/git/clang（本方案不在虚机内构建） |
| 主机工具链 | 默认 **`msvcrt-win32`**（MinGW-Builds GCC 16.2 / MSVCRT / win32 线程，`D:/mingw64-win32-msvcrt`）；GUI/CLI `-static` 全静态，导入表仅系统 DLL |

**为何方案 C**：完整构建环境需 2GB+，虚机空间与"仅需运行/调试"诉求不符；只复制产物最直接、零风险、即刻可用。**且因默认工具链已全静态，复制集仅 ≈262MB，无需任何 DLL**。

## 3. 方案（C：只复制已构建产物）

- **原理**：虚机仅作**运行/调试目标**，不承载构建。主机 `msvcrt-win32` 全静态产物经 PSDirect 复制到虚机直接启动。
- **空间**：复制集 ≈ **262MB**（见 §4），远小于完整环境；C: 空闲 2.8GB 充足。
- **效率**：运行时/调试**零损失**——同一 exe，行为与主机一致。
- **全静态优势**：GUI/CLI 由 `msvcrt-win32` 链 `-static` 链接，导入表仅系统 DLL（msvcrt/KERNEL32/USER32…），**不含 libstdc++/libgcc/libwinpthread/wx DLL**。因此**无需复制任何 DLL，也彻底消除 DLL 错配导致的 `0xC0000374` 闪退风险**（该风险仅存在于旧的动态 UCRT/msvcrt 混搭场景）。
- **DRT/线程**：MSVCRT + win32 线程，与系统运行时一致。

## 4. 输入（复制集明细，实测）

| 来源（主机） | 目标（虚机） | 体积 |
|---|---|---|
| `bin\validproxy.exe`（全静态） | `C:\validproxy\` | 29.95 MB |
| `bin\validproxy-cli.exe`（全静态） | `C:\validproxy\` | 9.51 MB |
| `E:\v2rayN-windows-64\bin\xray\xray.exe` | `C:\Xray-windows-64\` | 33.96 MB |
| `E:\v2rayN-windows-64\bin\{geoip.dat, geosite.dat, geoip.metadb, geoip-only-cn-private.dat}` | `C:\Xray-windows-64\` | 36.15 MB |
| `test\guiNDB.db`（**测试库**，非生产 `bin\guiNDB.db`） | `C:\validproxy\data\guiNDB.db` | 152.97 MB |
| `bin\config.json`（**改写路径后**） | `C:\validproxy\config.json` | ~4 KB |

> 体积合计 ≈ **262.5 MB**，无需任何 DLL。

## 5. 输出（虚机目标布局）

> **运行目录 = `C:\validproxy\`（=exeDir）**：exe、`config.json` 同目录。依据 `ConfigReader.cpp:41`（默认 config = `<exeDir>\config.json`，**自动被找到**，无需 `-c`）+ `ConfigReader.cpp:67`（config 内相对路径以 exeDir 为基准）。因全静态无 DLL，**不存在 DLL 搜索路径问题**。

```
C:\validproxy\                        ← ① 产出物保存/运行目录（=exeDir）
  validproxy.exe  validproxy-cli.exe  config.json
  worker\                            ← 运行时状态（exeDir\worker\autotask_state.json，默认可移植）
  data\
    guiNDB.db

C:\Xray-windows-64\                   ← ② xray 目录（独立，与运行目录同级）
  xray.exe  geoip.dat  geosite.dat  geoip.metadb  geoip-only-cn-private.dat
```

**config.json 改写**（主机绝对路径 → **虚机绝对路径**，实测已写入）：

| 键 | 原值（主机） | 新值（虚机，已生效） |
|---|---|---|
| `database.path` | `E:\eclipse_workspace\...\bin\guiNDB.db` | `C:\validproxy\data\guiNDB.db` |
| `proxy.xray_executable` | `E:\v2rayN-windows-64\bin\xray\xray.exe` | `C:\Xray-windows-64\xray.exe` |
| `proxy.xray_asset_dir` | `E:\v2rayN-windows-64\bin` | `C:\Xray-windows-64` |
| `auto_task.state_file` | 空 | 保持空（默认 `exeDir\worker`） |
| `proxy.singbox_executable` / `singbox_asset_dir` | 主机路径（`use_singbox=false`） | 保留（未启用，不访问） |

> 运行入口：`C:\validproxy\validproxy.exe`（GUI）；CLI `C:\validproxy\validproxy-cli.exe`。

## 6. 前置条件

1. 虚机 `win10-lstc` 运行中；PowerShell Direct 凭据可用（User 作用域变量，仅会话内使用）。
2. 主机已构建 `msvcrt-win32` 链产物（`bin\validproxy.exe` 全静态）。
3. 虚机 C: 空闲 ≥ 300MB（实测 2.8GB，满足）。
4. 测试库 `test\guiNDB.db` 存在；**不使用**生产 `bin\guiNDB.db`。

## 7. 实施步骤（PSDirect 全自动，已执行）

```powershell
# 1. 建立会话（VM 实名为 win10-lstc）
$cred = New-Object System.Management.Automation.PSCredential(
  [Environment]::GetEnvironmentVariable('win10_ltsc_user','User'),
  (ConvertTo-SecureString [Environment]::GetEnvironmentVariable('win10_ltsc_user_password','User') -AsPlainText -Force))
$s = New-PSSession -VMName win10-lstc -Credential $cred

# 2. 虚机内建目录 + 复制（全静态，无 DLL）
Invoke-Command -Session $s -ScriptBlock { New-Item -ItemType Directory -Force -Path 'C:\validproxy\data','C:\Xray-windows-64' | Out-Null }
Copy-Item 'bin\validproxy.exe','bin\validproxy-cli.exe' -Destination 'C:\validproxy' -ToSession $s -Force
Copy-Item 'E:\v2rayN-windows-64\bin\xray\xray.exe','E:\v2rayN-windows-64\bin\geoip.dat','E:\v2rayN-windows-64\bin\geosite.dat','E:\v2rayN-windows-64\bin\geoip.metadb','E:\v2rayN-windows-64\bin\geoip-only-cn-private.dat' -Destination 'C:\Xray-windows-64' -ToSession $s -Force
Copy-Item 'test\guiNDB.db' -Destination 'C:\validproxy\data\guiNDB.db' -ToSession $s -Force
Copy-Item 'temp\vm-config.json' -Destination 'C:\validproxy\config.json' -ToSession $s -Force

# 3. 验证
Invoke-Command -Session $s -ScriptBlock {
  Set-Location 'C:\validproxy'
  & 'C:\validproxy\validproxy-cli.exe' -h          # 帮助（CLI 可运行）
  & 'C:\validproxy\validproxy-cli.exe' -show-sub   # 加载 config + DB，读订阅
}
Remove-PSSession $s
```

> config 改写：以 host 上 `bin\config.json` 原文为基础，对 3 个活跃键做精确字符串替换后写入 `temp\vm-config.json`（UTF-8 无 BOM），再复制进虚机。

## 8. 边界条件与风险

| 项 | 说明 | 等级 |
|---|---|---|
| 虚机内不能重编译 | 无工具链/依赖；改码须在主机构建后增量复制 `validproxy.exe` | 中 |
| **全静态，无需 DLL** | `msvcrt-win32` 全静态；若未来切回动态链，须同步复制对应运行时 DLL | 低 |
| 配置路径改写 | 主机绝对路径在虚机无效；已改写并验证 | 低 |
| 数据库 | 用**测试库** `test\guiNDB.db`，**禁止**生产 `bin\guiNDB.db`（数据安全红线） | 高 |
| xray 资产 | 需 `geoip.dat`/`geosite.dat`/`geoip.metadb`；`xray_asset_dir` 已指向 `C:\Xray-windows-64` | 低 |
| 磁盘余量 | 复制集 ≈262MB；C: 空闲 2.8GB 充足 | 低 |
| GUI 交互 | `validproxy.exe` 为 GUI，需 RDP(3389)/Hyper-V 控制台交互；PSDirect 为 session 0，**无法目视窗口**（仅能确认进程不崩溃） | 低 |
| 控制台编码 | PSDirect 回显中文可能 GBK/UTF-8 乱码，属显示问题，非数据问题 | 低 |
| 凭据安全 | 仅会话内使用，不入库/文档/记忆；严禁打印明文 | 低 |

## 9. 验收标准与结果（2026-11-30 实测）

| # | 验收项 | 结果 |
|---|---|---|
| 1 | CLI 可运行（`-h` 打印 Usage） | ✅ 通过（静态链接，无缺 DLL） |
| 2 | config.json 加载成功（VM 路径） | ✅ `-show-sub` 正常启动并读配置 |
| 3 | 测试库可读（订阅列表有数据） | ✅ 读出真实订阅（含 18374/4723/1388 等代理数） |
| 4 | GUI exe 启动无 `0xC0000374` | ✅ 进程运行 3s 无崩溃（目视窗口需 RDP/控制台） |
| 5 | 复制集体积 & 剩余空间 | ✅ ≈262MB；C: 空闲 2,835 MB |
| 6 | 文件就位 | ✅ `C:\validproxy\{validproxy.exe, validproxy-cli.exe, config.json, data\guiNDB.db}` + `C:\Xray-windows-64\{xray.exe + 4 资产}` |

> 结论：**虚机 `win10-lstc` 已具备独立运行/调试条件**（GUI 目视验证需经 RDP 或 Hyper-V 控制台）。

## 10. 关联文档

- `docs/reference/2026-11-26-Reference-MsvcrtWin32DefaultToolchain-v1.0.md`（默认全静态工具链）
- `docs/specs/2026-11-11-Spec-MultiToolchainBuildMatrix-v1.0.md`（工具链矩阵）
- `docs/2026-11-16-Reference-MinGW-Toolchain-Usage-v1.0.md`（工具链使用规范）
- `docs/bugfix/2026-11-13-Bugfix-GuiFlashCrash-WxToolchainMismatch-v1.0.md`（动态混搭 `0xC0000374` 根因）

## 11. 修订记录

- **v1.1（2026-11-30）**：默认工具链改为 `msvcrt-win32` 全静态 → 删去原 564.8MB UCRT wx DLL 与 MinGW 运行时 DLL，复制集 853MB→≈262MB，CRT 错配风险消除；VM 实名更正为 `win10-lstc`；完成 PSDirect 复制与 §9 全部验证。文件名保留 v1.0 以稳定既有引用。
- v1.0（2026-11-18）：初版（基于当时 UCRT 动态链估算）。
