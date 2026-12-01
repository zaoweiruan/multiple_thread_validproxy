// ExitTlsGuard.cpp — 进程退出阶段 thread_local 析构顺序修复（Win7 关闭崩溃）。
//
// ===== 缺陷形态 =====
//
// MinGW-w64 v15 起，CRT 的 TLS 回调（.CRT$XLB -> tls_callback）在
// DLL_PROCESS_ATTACH 时执行：
//
//     TlsAlloc()                                  // tls_dtors_slot
//     _register_thread_local_exe_atexit_callback(tls_atexit_callback)
//         -> callback = tls_atexit_callback
//         -> atexit(run_callback)
//
// 这次 atexit 注册发生在**所有 C++ 静态初始化之前**，因此位于 atexit 队列的
// 最底部。exit() 按 LIFO 执行，结果是：
//
//     1) 全部静态析构函数（含 wxWidgets 的
//        wxCriticalSection UntranslatedStringHolder::ms_criticalSection）
//     2) 最后才 run_callback -> tls_atexit_callback -> 主线程 thread_local 析构
//
// 而 vcpkg 预编译的 wxWidgets 3.3.3 静态库是用 mingw-w64 < 15 的头编译的，
// 走的是 src/common/translation.cpp 里为「旧 MinGW thread_local 缺陷」准备的
// 兼容分支：
//
//     ~UntranslatedStringHolder() {
//         wxCriticalSectionLocker locker(ms_criticalSection);  // 锁已销毁
//         ms_setsMap.erase(wxThread::GetCurrentId());
//     }
//
// 于是关闭窗口时：静态析构先 DeleteCriticalSection，随后 thread_local 析构
// 再 EnterCriticalSection → ntdll!RtlWaitOnAddress 写 0x24，0xC0000005。
//
// 旧工具链（GCC 15.2 / mingw-w64 < 15）没有 _register_thread_local_exe_atexit_callback
// 这条路径，主线程 thread_local 析构根本不执行，所以同一份 wx 库不崩 —— 这正是
// wx 注释里「thread_local 在 mingw-w64 < 15 上不可靠」的由来。崩溃与 GCC ABI、
// SQLite、pthread shim 均无关。
//
// ===== 修复 =====
//
// 在 main() 返回前重新注册一次：callback 置空，并让 run_callback 成为 atexit
// 队列中最新的条目（最先执行）。退出时它看到 callback == nullptr 直接返回，
// 随后才轮到静态析构 —— 主线程 thread_local 析构不再在静态对象销毁后运行，
// 与 wx 静态库被编译时所依赖的旧 CRT 语义一致。
//
// 代价：进程退出时主线程的 thread_local 对象不再析构（随进程结束回收，不会
// 影响任何存活对象）。工作线程的析构仍由 tls_callback 的 DLL_THREAD_DETACH
// 分支执行，行为不变。

#include "platform/ExitTlsGuard.h"

#if defined(_WIN32)
#include <process.h> // _register_thread_local_exe_atexit_callback
#endif

namespace platform {

void suppressMainThreadTlsDtorsAtProcessExit() {
#if defined(_WIN32)
    // 传 nullptr：只清空回调，不安装替代实现。
    _register_thread_local_exe_atexit_callback(nullptr);
#endif
}

} // namespace platform
