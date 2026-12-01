---
title: "bugfix: Win7 关闭 GUI 崩溃（ntdll c0000005）根因 = MinGW-w64 >= 15 在主线程 thread_local 析构晚于静态析构，wx 3.3.3 静态库（按 mingw-w64 < 15 编译）去 lock 已销毁的 wxCriticalSection"
type: bugfix
status: completed
date: 2026-11-27
module: platform
version: v1.0
---

# Win7 关闭 GUI 崩溃：主线程 thread_local 析构顺序 vs wx 静态 wxCriticalSection

## 1. 症状

Win7 SP1 虚机（`win7` / 192.168.10.22）上关闭 `validproxy.exe` 主窗口后弹出
`APPCRASH`：

```
validproxy.exe  模块时间戳 0x6B08E785
ntdll.dll 6.1.7601.24384
异常代码 c0000005，偏移 0x32b04
```

进程退出码 `0xC0000005`。`temp\crash_*.dmp` 每次关闭都会新增；2026-11-27 当天
新构建共产生 4 个 dump（14:16:45 / 14:17:04 / 14:18:07 / 14:33:10），模块时间戳
全部为 `0x6B08E785`。

## 2. 复现与对照实验（先分清变量）

新构建与旧发布版之间同时差了两个变量：**17 个源码提交**和**工具链**
（GCC 15.2 / mingw-w64 < 15 → GCC 16.2 / mingw-w64 >= 15）。为定位，做了
「只换二进制」的对照实验（同一 `config.json`、同一 `guiNDB.db`）：

| 组 | 二进制 | 大小 | PE 时间戳 | 结果 |
|---|---|---|---|---|
| A（旧发布版） | `validproxy_old_6AFC12FC.exe`（需 `libwinpthread-1.dll`） | 30,853,388 | `0x6AFC12FC` | **10/10 不崩** |
| B（新构建） | `validproxy.exe` | 31,395,387 | `0x6B08E785` | **稳定崩** |

实验目录与备份：`Z:\validproxy\temp\abtest-20261127-171925\`（含 `PROTOCOL.txt`、
`guiNDB.db` / `config.json` / `autotask_state.json` 备份、4 个基线 dump）。

旧发布版对照代码确认：`temp\release-stage\validproxy.exe`（30,853,388 B，
`0x6AFC12FC`）含逐字节同构的 `~UntranslatedStringHolder → wxCriticalSection::Enter`
关闭路径。**因此不可能是源码回归，也不是 GCC C++ ABI 回归**（同一 Itanium ABI、
libstdc++ 前向兼容）。

本地（Win10）同样复现：`bin\validproxy.exe` 启动 → 4 秒后关窗 → 退出码
`-1073741819`（`0xC0000005`），生成 `bin\temp\crash_20261127_173730.dmp`，
栈与虚机 dump 一致。**本地可 1 次稳定复现，无需虚机。**

## 3. 崩溃点定位（dump + 符号化）

以崩溃 exe 本体（`Z:\validproxy\validproxy.exe`，31,395,387 B，PE TS `0x6B08E785`）
符号化：

```
ntdll!RtlWaitOnAddress+0xc6        inc dword ptr [rax+24h]   rax=0 → c0000005
ntdll!RtlEnterCriticalSection+0x214
validproxy+0x284191                 = (anonymous)::UntranslatedStringHolder::~UntranslatedStringHolder()
                                    (返回地址，call wxCriticalSection::Enter 之后)
validproxy+0xAA10CD                 = tls_atexit_callback
validproxy+0xABB009                 = run_callback
msvcrt!initterm_e
exit
```

从 dump 读出 `ms_criticalSection`（重定位地址 `0x14044AB00`）状态：

| 字段 | 值 | 含义 |
|---|---|---|
| DebugInfo | 0 | 无调试信息 |
| LockCount | `0xFFFFFFFC` (-4) | 约 3 个等待者 |
| RecursionCount | 0 | 无持有者 |
| **OwningThread** | **0** | **锁已被遗弃/销毁** |
| LockSemaphore | `0x198` | 已被复用的句柄值 |
| SpinCount | 0 | — |

「无持有者 + 多等待者 + 写地址 0x24（`rax=0`）」= 临界区对象本身已被
`DeleteCriticalSection` 销毁，`EnterCriticalSection` 在已释放的对象上自旋/等待。

## 4. 根因（已确认，含反汇编证据）

### 4.1 CRT 侧：退出阶段先跑静态析构，最后才跑主线程 thread_local 析构

MinGW-w64 v15 起，CRT 的 TLS 回调（`.CRT$XLB` → `tls_callback`）在
`DLL_PROCESS_ATTACH` 时执行（`validproxy+0xaa1140`，反汇编）：

```
reason == 1 (DLL_PROCESS_ATTACH):
    InitializeCriticalSection(&lock)
    tls_dtors_slot = TlsAlloc()
    if (!__mingw_module_is_dll)
        _register_thread_local_exe_atexit_callback(tls_atexit_callback)
reason == 3 (DLL_THREAD_DETACH):  遍历 tls_dtors_slot 跑本线程析构
```

`_register_thread_local_exe_atexit_callback`（`validproxy+0xabb020`）实现为：

```
callback = rcx;            // = tls_atexit_callback
atexit(run_callback);      // 注意：注册发生在所有 C++ 静态初始化之前
```

这次 `atexit` 是**最早的条目**，`exit()` 按 LIFO 执行 → `run_callback` **最后**
执行。于是退出顺序固定为：

```
1) 全部 C++ 静态析构（含 wx 的 ms_criticalSection → DeleteCriticalSection）
2) run_callback → tls_atexit_callback → 主线程 thread_local 析构
```

旧工具链（GCC 15.2 / mingw-w64 < 15）产物中**没有** `run_callback` /
`tls_atexit_callback` / `_register_thread_local_exe_atexit_callback` 符号
（`nm` 对比 `temp\release-stage\validproxy.exe` 与 `bin\validproxy.exe` 可证），
主线程 thread_local 析构根本不在退出阶段执行 —— 这正是 wx 注释里所说的
「MinGW thread_local 长期缺陷」。

### 4.2 wx 侧：预编译静态库走的是「旧 MinGW 兼容分支」

`D:\vcpkg\buildtrees\wxwidgets\src\v3.3.3-bba7ea9805.clean\src\common\translation.cpp`：

```cpp
#if defined(__MINGW32__) && \
    (!defined(__MINGW64_VERSION_MAJOR) || __MINGW64_VERSION_MAJOR < 15)

class UntranslatedStringHolder
{
private:
    static wxCriticalSection ms_criticalSection;      // 命名空间级静态
    static std::map<wxThreadIdType, UntranslatedStrings> ms_setsMap;
    ...
    ~UntranslatedStringHolder()
    {
        // 该对象内存已被释放，只能访问全局对象
        wxCriticalSectionLocker locker(ms_criticalSection);   // ← 崩溃点
        ms_setsMap.erase(wxThread::GetCurrentId());
    }
};
wxCriticalSection UntranslatedStringHolder::ms_criticalSection;   // 静态析构注册点
#else
// mingw-w64 >= 15：thread_local 已可靠，使用纯成员实现（无全局锁）
#endif

const wxString& wxTranslations::GetUntranslatedString(const wxString& str)
{
    thread_local UntranslatedStringHolder wxPerThreadStrings;
    return wxPerThreadStrings.get(str);
}
```

vcpkg 预编译的 wx 静态库由 mingw-w64 < 15 的头编译，因此固化了上面这条
「全局 `ms_criticalSection` + thread_local 析构」的兼容路径；而它链接进的是
**mingw-w64 >= 15 的 CRT**。两者语义不一致，形成跨版本组合缺陷。

触发条件本身不可回避：`include/wx/translation.h` 的 `wxGetTranslation` 内联在
「没有翻译命中」时**总是**调用 `GetUntranslatedString`（要返回引用，必须保存
副本），wx 自身大量 `_()` 调用必然命中。

### 4.3 完整链条

```
用户点 X → wxEntry 返回 → main 收尾 → return
  → exit()（LIFO 执行 atexit）
      → 静态析构：~wxCriticalSection(ms_criticalSection) → DeleteCriticalSection
      → run_callback（最早注册，最后执行）
          → tls_atexit_callback → ~UntranslatedStringHolder()
              → wxCriticalSectionLocker → EnterCriticalSection(已销毁的 CS)
                  → ntdll 在 0x0+0x24 自旋 → c0000005
```

## 5. 已作废的错误假设（避免复发误判）

| 假设 | 结论 | 依据 |
|---|---|---|
| SQLite + GCC 三重 ABI 混用 | **作废** | 当时符号映射用错了二进制；真实崩溃点在 wx i18n 静态析构 |
| pthread_win32_shim 的 `-1` 哨兵导致 | **作废**（shim 小修本身正确，保留） | 崩溃对象是 `wxCriticalSection`（原生 `CRITICAL_SECTION`），与 pthread shim 无关 |
| GCC 16.2 ABI 回归，需重建整棵 vcpkg 依赖树 | **作废** | 旧发布版存在逐字节同构的关闭路径且 10/10 不崩；GCC 官方 ABI 政策为同一 Itanium ABI |
| 本地 `0xC0000374` 堆越界 | **独立问题** | `UITests.exe` 无 `pthread_*` 符号，shim 未被拉入，与本崩溃无关 |

## 6. 修复

新增 `include/platform/ExitTlsGuard.h` + `src/platform/ExitTlsGuard.cpp`：

```cpp
void platform::suppressMainThreadTlsDtorsAtProcessExit() {
    _register_thread_local_exe_atexit_callback(nullptr);
}
```

在 `src/main_gui.cpp` 的 `main()` 返回前调用一次。语义：

1. `callback` 置空，并让 `run_callback` 成为 atexit 队列中**最新**的条目
   （最先执行）。
2. 退出时它看到 `callback == nullptr` 直接返回，之后才轮到静态析构。
3. 主线程 thread_local 析构不再在静态对象销毁后执行 —— 与 wx 静态库被编译时
   所依赖的旧 CRT 语义一致。

影响面：

- 只影响**进程退出时主线程**的 thread_local 析构（对象随进程回收，无泄漏风险）。
- 工作线程的 thread_local 析构仍由 `tls_callback` 的 `DLL_THREAD_DETACH`
  分支执行，行为不变（该分支不读 `callback`）。
- 在 mingw-w64 < 15 工具链上调用同样安全（只是多注册一个空回调）。

## 7. 回归测试

`tests/test_exit_tls_order.cpp`（独立可执行，非 gtest —— 观察的是 `main` 返回后的
退出序列）：

- 默认模式：静态对象 + thread_local 持有者，`main` 返回前调用 guard →
  输出不得含 `VIOLATION`。
- `--control` 模式（不调用 guard）：应输出
  `VIOLATION HOLDER_DTOR_AFTER_STATIC_DTOR resource_alive=0`，用于证明缺陷可复现。

CTest：`ExitTlsOrderGuardTest`（`PASS_REGULAR_EXPRESSION "setup done \(guarded\)"`，
`FAIL_REGULAR_EXPRESSION "VIOLATION"`）。

> 注意：用例中的 `alive` 必须声明为 `volatile`。首版用普通 `bool` 时，优化器把
> 「析构置位」当死存储消掉，control 模式误报 `resource_alive=1`。

## 8. 验证证据

| 项 | 命令 / 操作 | 结果 |
|---|---|---|
| 修复前本地复现 | 启动 `bin\validproxy.exe` → 4s 后关窗 | 退出码 `-1073741819`，新增 dump（1/1） |
| control 模式 | `tests\test_exit_tls_order.exe --control` | 打印 `VIOLATION ... resource_alive=0` |
| 修复后用例 | `tests\test_exit_tls_order.exe` | 仅 `setup done (guarded)`，无 VIOLATION |
| 修复后 GUI（本地） | 启动 → 4s 关窗，重复 5 次 | 5/5 退出码 `0`，无新增 dump |
| 全量回归 | `ctest --test-dir build-msvcrt-win32-release` | 见 §8.1 |

### 8.1 全量回归结果

（构建目录 `build-msvcrt-win32-release`，`cmake --build --preset release`）

- 见 `temp/ctest-release-20261127.log` 与本轮交付说明。

## 9. 遗留与后续

1. **长期方案（可选）**：用当前工具链（GCC 16.2 / mingw-w64 >= 15）重建
   wxWidgets 3.3.3 静态库。这样 wx 会走 `#else` 分支（无全局 `ms_criticalSection`），
   可以从根上消除该跨版本组合，且可移除本 guard。代价是一次 wx 依赖重建，
   需保证 `setup.h` / `wxUSE_*` 与现用 vcpkg 构建完全一致（ABI 一致性）。
2. 本 guard 不解决「关闭期线程/锁生命周期」类问题（如 `AppController` 析构中
   `workerThread_` / `probeThread_` 超时 `detach()`）。该风险独立存在，未在本次
   崩溃中体现。
3. 本地 `UITests.exe` 的 `0xC0000374` 堆越界仍是独立缺陷，另行处理。

## 10. 变更文件

| 文件 | 变更 |
|---|---|
| `include/platform/ExitTlsGuard.h` | 新增：退出期 TLS 析构守卫声明 |
| `src/platform/ExitTlsGuard.cpp` | 新增：实现 + 根因注释 |
| `src/main_gui.cpp` | `main()` 返回前调用守卫 |
| `tests/test_exit_tls_order.cpp` | 新增：退出顺序回归（含 `--control`） |
| `CMakeLists.txt` | GUI 目标加入 `ExitTlsGuard.cpp`；新增测试目标与 CTest |
