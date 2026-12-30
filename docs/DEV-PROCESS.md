# 开发流程规范 (Development Process Rules)

> 版本: v1.7
> 创建日期: 2026-05-11
> 最后更新: 2026-12-30（v1.7 规则 6 补充 WebDAV 凭据准备与显式配置入口；v1.6 新增「UI 失败分诊与根因隔离」；v1.5 新增规则 7「UI 自动化只在 Debug 验收一次，Release 不重复跑 UI 测试」；
> v1.4 新增规则 6「默认发布构建为 Release 全静态，产物固定两个 EXE」；
> v1.3 新增「只使用环境中的 DLL，禁止复制依赖 DLL」核心规则；
v1.2 新增「非本会话源码变更不得修改」「库表 Schema 变更基准」「高危数据重建命令」三条核心规则）

---

## ⚠️ 核心规则

### **规则 1：任何源代码修改前，必须先创建计划文档并经过审核**

> **"先创建计划文档、审核后再执行"**

此规则适用于所有代码变更，无论大小。

---

### **规则 2：非本会话产生的源码变更，一律不得修改**

**判定**：若某个文件的工作区改动**不是当前会话产生的**（例如来自他人在并行工作线上的
未提交改动、来自 `git checkout`/`git stash`/合并产生的他方改动），则：

- **不得**修改该文件，也**不得**将其纳入自己的提交
- 必须**暂停并提示用户**：该变更由谁产生、属于哪条工作线、以及「未经修改方确认，
  不得代为提交」
- 需要基于该变更继续工作时，先请用户确认，或请修改方先自行提交

**原因**：2026-10-13 实际发生——提交 `2ff9089`（另一工作线「修正 Task 1-6 拆分缺陷」）
以一份过期快照盖写了 `src/ui/ConfigDialog.cpp` / `.h`，把本会话在该两文件的**全部**改动
一次性抹掉。因未提交，工作量全部丢失，需逐行重做。

**适用范围**：`src/`、`include/`、`tests/`、`CMakeLists.txt` 等一切源码与构建文件；
数据文件（`bin/config.json` 等）同理。

---

### **规则 3：库表 Schema 变更后，必须同步 `scripts/sync_db_schema.sql`**

**触发条件**：本次变更新增/修改/删除任何库表、列、索引或约束时
（例如 `FullConfigTemplateItem` 增列、`ComponentBundle` 建表、既有表 ALTER）。

**基准库**（唯一事实来源）：

```
E:\v2rayN-windows-64\guiConfigs\guiNDB_Original.db
```

**动作**：以该基准库的结构为准，更新

```
E:\eclipse_workspace\multiple_thread_validproxy\scripts\sync_db_schema.sql
```

使「v2rayn 原生库 → 本项目库」的同步脚本覆盖全部本次 schema 差异。

**要求**：

- 更新前先核对基准库结构（如 `PRAGMA table_info`），确认差异清单
- 脚本头部的「差异」说明须同步更新，列出本次新增的差异项
- 脚本中的 `ALTER TABLE ... ADD COLUMN` 语句在列已存在时会报错，
  故须通过 `scripts/run_sync_db_schema.ps1` 执行（自动处理「列已存在」等错误），
  不要裸跑 `.sql`
- 若本次变更**未**触及 v2rayn 原生库的表，则明确记录「无需改动脚本」及理由，
  不要留下未说明的空档

---

### **规则 4：执行会重建既有数据的命令前，必须先确认**

**高危命令**（会**重建/覆盖**既有数据，不可回退）：

| 命令 | 危害 |
|---|---|
| `validproxy-cli.exe -RB` | 按「core × component-type」**重建**最小组件包并**改写**各模板组件链 |
| `validproxy-cli.exe -DC` | 基于 `decomposeAll()` **重新拆包** |
| 任何直接写 `FullConfigTemplateItem.Config` 的操作 | 可能覆盖已物化的正确配置 |

**实测教训（2026-10-14）**：为「去除父模板」而重新物化 Config 时误用 `-RB`，
它把链引用的 `xray_DNS` 拆成了 `xray_DNS_base` / `xray_DNS_pool` / `xray_DNS_standalone`，
导致链引用失效、3 个模板丢失 `log`/`dns` 节。已从 DB 备份恢复，并新增
`-SM/-sync-materialize`（只按现有链物化、**不碰组件包表**）作为安全替代。

**要求**：

- 执行前先备份数据库（`bin/worker/guindb.backup-*.db`）并关闭占用它的进程
  （含 `bin/worker/validproxy-*.exe` 携带副本——它会以内存映射方式持有 DB，
  导致文件无法被覆盖，复制静默失败）
- 只想「按现有链重新物化 Config」时，用 `-SM`，**不要**用 `-RB` / `-DC`
- 执行后必须**逐节比对**变更前后的配置，确认没有节丢失

---

### **规则 5：只使用环境中的 DLL，禁止复制依赖 DLL**

**规范**：
- 构建产物**只**使用运行环境中已存在的依赖 DLL（vcpkg 安装目录、系统 `PATH` 等），
  **禁止**在构建流程中把依赖 DLL 复制到输出/部署目录（`bin/`、`tests/` 等）。
- 依赖 DLL 的定位由运行时环境负责（`PATH` / vcpkg 安装目录），构建与部署**不承载**
  DLL 分发；产物目录内不得出现依赖 DLL 的副本。
- 本规则适用于 `CMakeLists.txt` 中的 `copy_wx_dlls()` 等一切 DLL 复制逻辑，以及任何
  新增构建目标——不得引入新的依赖 DLL 复制。

**适用范围**：`CMakeLists.txt`（尤其 `copy_wx_dlls()`，见 370-434 行）、`install`/`POST_BUILD`
指令、`scripts/` 下任何复制 DLL 的构建脚本。

> **例外（2026-11-06 登记）**：MinGW 编译器运行时（`libstdc++-6.dll` / `libgcc_s_seh-1.dll` /
> `libwinpthread-1.dll`）**不在本规则禁止之列**——它们是编译器自身的 C++ 运行时，非可复制
> 的依赖 DLL（wxWidgets 等）。若系统 `PATH` 早于 MinGW/vcpkg 目录出现**不兼容的旧版** MinGW
> 运行时（如 `C:\Program Files (x86)\Tesseract-OCR\`，2026-11-06 实测导致 validproxy.exe
> `ntdll!NtRaiseHardError` 入口点不匹配死锁），构建须经 CMake `POST_BUILD` 将编译器目录的
> 运行时 DLL 复制到输出目录（加载器优先搜索 exe 目录，不受 PATH 顺序影响）。

**原因**：依赖 DLL 由包管理（vcpkg `x64-mingw-dynamic`）统一管理，复制到输出目录会造成：
1. **双份 DLL 版本漂移**——产物目录与包管理目录各持一份，版本不一致难排查；
2. **构建期文件锁冲突**——与 AGENTS.md §4.1「禁止 POST_BUILD 写入 `bin/worker/`」同理，
   运行中的进程会锁定 DLL，导致复制失败；
3. **部署不一致隐患**——本机复制成功的 DLL 版本可能与部署机包管理环境不符，
   运行时行为漂移。

> **当前冲突（待对齐）**：`CMakeLists.txt` 的 `copy_wx_dlls()`（370-434 行）仍在构建时
> 将 wxWidgets 动态 DLL 复制到 `bin\`。本规则生效后，该函数应被移除或改造为「仅校验
> 环境存在、不复制」；对齐属代码变更，须按 §6.1 文档先行另立变更。

---

### **规则 6：默认发布构建为 Release 全静态，产物固定两个 EXE**

**规范**：
- 默认工具链 `msvcrt-win32`（MinGW-Builds GCC 16.2 / MSVCRT / win32 threads）下的
  **Release 构建是唯一的发布口径**：GUI/CLI 均 `-static` 全静态，只依赖系统 DLL。
- 构建命令（默认，逐条执行并检查退出码）：

  ```powershell
  cmake --preset release
  cmake --build --preset release --parallel 6
  ```

- 发布产物固定为 **2 个文件，不生成压缩包、不附带任何依赖 DLL**：
  - `bin/validproxy.exe`（GUI）
  - `bin/validproxy-cli.exe`（CLI）
- 导入表只允许系统 DLL（`msvcrt.dll` + KERNEL32/USER32/…）；禁止出现
  `libwinpthread-1.dll`、`libstdc++-6.dll`、`libgcc_s_*.dll`、`wx*.dll`、
  `api-ms-win-crt-*`、`ucrtbase.dll`（规则 5 的延伸）。
- 发布前必须通过打包校验（EXIT 0 才可发布）：

  ```powershell
  powershell -File scripts/package-win7-release.ps1
  ```

- **版本标识**：产物自报 `Git tag` / `Git commit` / `Runtime ABI`；发布构建前必须先提交
  工作区（否则版本带 `-dirty`，且 `Git commit` 不指向可复现的提交）。
  核对：`bin\validproxy-cli.exe -v` 应显示 `Runtime ABI: msvcrt (MSVCRT)`、
  `Git commit: <短哈希>`、`Dirty: 0`。
- `Debug` 构建（`cmake --preset debug`，`build-msvcrt-win32-debug`）**只用于开发/测试**，
  不得作为发布产物；Release 构建会把测试可执行文件输出到共享的 `tests/` 目录
  （与 Debug 同名，属既有约定）。
- **WebDAV 凭据准备（gitignored，不入库）**：
  - `resources/webdav_secret.inc` 被 `.gitignore` 忽略，新建 worktree / 新机器 / 新 clone
    不会自动带入；未配置时构建仍成功，但云端同步统一提示「WebDAV 凭据未配置」。
  - 准备方式（显式，二选一）：① 运行 `scripts/provision_webdav_secret.py`（凭据经环境
    变量 `VALIDPROXY_WEBDAV_USER` / `VALIDPROXY_WEBDAV_PASS` 或交互输入提供）；② 从已
    provisioned 的本地 checkout **显式复制** `resources/webdav_secret.inc` 到本工作区。
    严禁提交该文件、打印内容或写入日志。
  - 亦可构建时显式指定外部凭据文件路径（不在源码树自动探测其他 worktree/主分支）：
    - 优先级：`-DVALIDPROXY_WEBDAV_SECRET_FILE=<path>` > 环境变量
      `VALIDPROXY_WEBDAV_SECRET_FILE` > 默认 `resources/webdav_secret.inc`；
    - 示例：`cmake --preset release -DVALIDPROXY_WEBDAV_SECRET_FILE=E:/path/webdav_secret.inc`；
    - 显式指定的路径不存在或文件为空时，configure 必须 `FATAL_ERROR` 失败；默认文件
      缺失保持既有 Spec 语义（构建成功、云端禁用）。
  - 配置检查：configure 日志应出现 `WebDAV credentials: provisioned (source: ...)`；
    若出现 `WebDAV credentials: NOT provisioned (cloud sync disabled)`，则发布包不含凭据，
    **Release 发布前必须先完成凭据准备并重新 configure/rebuild**。

**适用范围**：`CMakePresets.json`（`release` 预设）、`scripts/package-win7-release.ps1`、
`docs/2026-11-17-Reference-ReleasePackaging-v1.0.md`、发布资产上传流程。

**原因**：全静态 EXE 只依赖系统 DLL，可直接在无 MinGW 运行时、无 UCRT 更新的
Windows 7 SP1 上运行；同时避免 CRT 混用（UCRT/MSVCRT、不同 GCC 版本）导致的
`0xC0000374` 堆损坏（2026-12-01 Catch2/wx 事故）。

---

### **规则 7：UI 自动化只在 Debug 验收一次，Release 不重复跑 UI 测试**

**规范**：
- UI 自动化（`scripts\build-and-test.bat` / `ctest -R "^UI_"`）**只对 Debug 构建
  （`build-msvcrt-win32-debug`）执行一次**；该门禁 GREEN（exit 0）即视为 UI 验收通过。
- 随后构建 Release（`cmake --preset release`）**不得再跑 UI 测试**，也不得用
  `ctest --test-dir build-msvcrt-win32-release -R "^UI_"` 做“Release 冒烟”。
- Release 的验证口径只有：
  1. 构建 EXIT 0；
  2. `scripts\package-win7-release.ps1` EXIT 0（全静态 / 导入表校验）；
  3. `bin\validproxy-cli.exe -v`（版本、commit、`Runtime ABI: msvcrt`）；
  4. 有需要时由业主在目标 Win7 实机做人工冒烟。
- 原因：UI 自动化启动真实 GUI 进程 + UIA + 固定 sleep，单轮约 4-6 分钟；Release
  与 Debug 的 UI 行为差异不在断言覆盖范围内（断言只测业务/交互门禁），重复执行
  只增加时间与 headless 桌面抖动风险，不增加有效信息。
- 例外：仅当 **Release 专属问题**（如全静态链接、优化级别导致的 UI 崩溃）被怀疑
  时，才允许针对单个失败用例手动跑一次 Release，并在交付说明中标注为“例外”。

**适用范围**：`scripts\build-and-test.bat`、`scripts\test-ui.bat`、发布流程、
AI 交付验证清单。

---

## 流程

```
1. 识别需要修改的代码或功能
       ↓
2. 在 docs/plans/ 下创建或更新计划文档
   - 文件命名: YYYY-MM-DD-XXX-descriptive-name.md
   - 必须包含 YAML frontmatter (title, type, status, date)
   - 详细描述: 问题描述、范围边界、具体变更、验证步骤
       ↓
3. 计划文档审核 (自审或 peer review)
   - 确认变更范围合理
   - 确认不会引入回归
   - 确认验证方法可行
       ↓
4. 执行代码修改
   - 严格按计划文档执行
   - 如需偏离计划，先更新文档再修改
       ↓
5. 验证
   - 编译通过 (0 errors)
   - 单元测试通过
   - 功能测试通过 (如适用)
       ↓
6. 更新计划文档状态
   - status: completed
   - 记录验证结果
       ↓
7. 更新 docs/plans/project-plans-tracker.md 中的进度
```

---

## 计划文档规范

### Frontmatter (必须)

```yaml
---
title: "fix/feat/docs: 简要描述"
type: fix | feat | refactor | docs
status: draft | in_progress | completed | cancelled | superseded
date: YYYY-MM-DD
origin: "(可选) 来源说明"
supersedes: (可选) ["被替代的文档名"]
---
```

### 内容结构 (推荐)

```markdown
# 标题

## 问题描述

## 范围边界
- 修改: xxx
- NOT 修改: xxx

## 详细变更
### U1: 文件1 — 变更描述
### U2: 文件2 — 变更描述

## 验证步骤

## 文件变更列表

## 风险
```

---

## 状态定义

| 状态 | 含义 |
|------|------|
| `draft` | 计划已创建，待审核 |
| `in_progress` | 已开始执行 |
| `completed` | 已执行完毕并通过验证 |
| `cancelled` | 计划不再执行，说明原因 |
| `superseded` | 被其他计划取代，保留参考 |

---

## 日志等级规范 (补充)

| 等级 | 用途 | 示例 |
|------|------|------|
| `TRACE` | 深挖定位：临时诊断、热路径可恢复异常、二分定位锚点 | "GetValueByRow: row=... >= size=..."、"AUI panes registered, calling Update()" |
| `INFO` | 常规流程、生命周期事件 | "Started successfully", "SQL returned N profiles" |
| `WARN` | 边界条件、可恢复异常；**不变量破坏**（即使位于热路径） | "No proxies to test", "Using default network", "getDataIndex: GetItem returned INVALID item!" |
| `ERR` | 错误路径、失败操作 | "Failed to create process", "Sync failed: N proxy(es)" |
| `REPORT` | 统计汇总、性能指标 | "Migration Result — Total: 703, Succeeded: 703" |
| `DEBUG` | 调试信息、详细追踪 | "Source database opened" |

**所有 `Logger::write` 调用必须包含显式的 `LogLevel` 参数。**

**临时诊断日志红线：** 为排查问题临时加入的诊断日志必须带 `[TEMP]` 前缀，并在同一 PR 内删除；禁止把 `step N` 式启动叙事日志、`[DIAG]` 式前缀、`@ <ms>` 计时探针留在提交里。需要长期保留的定位锚点一律定级 `TRACE` 并在代码旁写明用途。

---

## UI 自动化测试规范

> 生效基础: [`docs/plans/2026-08-24-Plan-UITestFramework-v1.0.md`](./plans/2026-08-24-Plan-UITestFramework-v1.0.md)（已交付）
> 交付报告: [`docs/reports/2026-08-24-Report-UITestFramework-v1.0.md`](./reports/2026-08-24-Report-UITestFramework-v1.0.md)

### 适用范围（强制）

以下变更**必须**随附 UI 自动化用例（新增或扩展既有用例）：

| 变更类型 | 要求 |
|------|------|
| 新增 / 修改窗口、对话框、面板及其中的控件行为 | 随附对应用例 |
| 修改 MainFrame / AppController 中影响 UI 可见状态的调度逻辑 | 随附或回归相关用例 |
| 修改 Events 自定义事件中影响 UI 刷新的链路 | 回归相关用例 |

纯算法 / DAO / 网络层变更由 GTest 覆盖，不强制 UI 用例。

### 框架组成与命令

| 组件 | 位置 |
|------|------|
| 测试框架（UIA COM RAII / 元素封装 / 进程生命周期 / 失败截图+树dump+JUnit 监听器） | `tests/ui/framework/` |
| 测试用例（Catch2 3.x，`catch2:x64-mingw-static`） | `tests/ui/Test*.cpp` |
| 控件定位常量（**唯一定位标识源，禁止在用例内硬编码选择器**） | `tests/ui/UIIds.h` |
| 一键验收脚本（工具链→依赖→构建→沙箱→测试 五步流水线） | `scripts\build-and-test.bat` |
| 分步脚本（构建 / 沙箱重置 / 仅跑测试） | `scripts\build.bat`、`scripts\prepare-ui-sandbox.bat`、`scripts\test-ui.bat` |
| 测试沙箱（隔离 DB 与配置，每次运行自动重建） | `test/ui-sandbox/` |

### 开发流程（TDD + 定位先行）

1. **定位先行**: 新控件的 UIA 标识必须先用发现工具实测获取（运行 TestDiscovery 或 `UITests.exe --dumptree`），再固化进 `UIIds.h`；**禁止凭猜测写死 Name/ClassName**
2. 先写用例（RED）→ 实现功能 → 用例转绿（GREEN）
3. 交付前 `.\scripts\build-and-test.bat` 必须 **ALL TESTS PASSED**（exit 0）
4. 失败按 **A业务 / B框架 / C用例 / D环境** 四分类处置；B 类（框架级）累计 ≥3 次停止修复并升级评审；**严禁削弱或删除断言使测试通过**

### UI 失败分诊与根因隔离（强制）

> 背景：2026-12-08 的 Win7 关闭崩溃排查中，UI 套件在 headless 桌面上的随机失败（窗口被最小化、`GetCursorPos` 返回 0,0）与真实崩溃无关，却一度占用主要时间。规则如下。

1. **UI 套件不是根因判据**：排查崩溃/异常时，先用 dump、日志、单元测试和**单个**相关用例取证；不得用整套 UI 的随机红/绿来推断产品是否回归。
2. **先证明“是不是产品问题”再改产品代码**：单个失败用例按固定顺序 + 固定种子连跑 3 次：
   - `UITests.exe "<用例名>" --order decl --rng-seed 1`
   - 3 次中出现任意一次通过且未改代码 → 判 **flaky（B/D）**，只记录环境指纹，**禁止**据此修改业务代码。
   - 3 次都在**同一断言、同一状态**失败 → 才是产品 bug 候选，进入正常根因流程。
   - 单跑通过、套件内失败 → **测试隔离/状态泄漏（C）**，修夹具或清理顺序，不动产品。
   - 仅 Release 出现 → Release 专属（链接/优化），按规则 7 的例外处理。
3. **必须记录环境指纹**（失败时写入交付说明或 `test-results/ui-artifacts/`）：
   - 用例名、Catch2 顺序/种子、执行时刻；
   - 目标进程 pid、`IsIconic` / `IsWindowVisible`、`GetForegroundWindow`、`GetCursorPos`、`WindowFromPoint` 归属 pid；
   - 被测 exe 的路径、大小、mtime、SHA-256（或 PE 时间戳/校验和）；
   - 应用日志中同一时刻的 `gate fail` / 窗口事件。
4. **flaky 预算**：同一用例一周内 flaky ≥3 次，停止该用例上的功能开发，先修夹具/环境（B/C/D），并登记到 `docs/plans/project-plans-tracker.md`。
5. **时间盒**：单个 UI 失败的分诊上限 15 分钟；超时则判 flaky、留证、继续根因工作，交付时再用 `build-and-test.bat` 的 `--repeat until-pass:2` 与单例复验处理。
6. **禁止“改产品迁就测试”**：除非已证明产品级根因（稳定复现 + 状态/日志/代码链路自洽），否则不得为让 UI 变绿而改业务逻辑或弱化断言。
7. **排查期间冻结门禁**：根因排查阶段不反复跑全量 UI；代码稳定后只在交付前跑一次 Debug 门禁（规则 7）。
8. **二进制身份先核对**：任何 dump/崩溃符号化前，先核对 PE 时间戳、校验和、ImageSize 或 SHA-256 与目标 exe 一致；`bin/` 可能被 Debug 构建覆盖，不能默认它就是崩溃时的镜像。

### 数据隔离红线

- 测试只允许触碰 `test/ui-sandbox/`；**严禁读写 `bin/worker/guindb.db` 与 `test/guindb.db`**
- **调试/修复验证一律使用 `bin/` 下的最新构建产物**；`bin/worker/validproxy.exe` 为陈旧副本（非构建输出），禁止作为调试、验证或复现对象（2026-09-11 AppHang 排查教训：曾误将 bin/worker 陈旧副本纳入排查范围）
- GUI 以真实 `bin\validproxy.exe -c <沙箱配置>` 启动；测试进程只依赖 Win32/UIA/COM，不链接 wxWidgets
- 失败产物（PNG 截图 + UTF-8 控件树 dump + `.env.txt` 环境指纹：目标 exe 的 PE 时间戳/校验和/ImageSize、前台窗口、光标与 `WindowFromPoint`、目标进程全部顶层窗口的 visible/iconic/rect）自动输出至 `test-results/ui-artifacts/`

### 已知限制（二期）

- wxDataViewCtrl 自绘单元格内容断言未支持（决策 D5），列表数据暂以间接信号断言
- 沙箱 config 未显式写 `xray.executable`（D8 弹窗由 prepare 脚本存在性守卫兜底）

---

## 引用

- [计划文档目录](./plans/)
- [长期记忆](../project-knowledge.md)