#ifndef PLATFORM_EXIT_TLS_GUARD_H
#define PLATFORM_EXIT_TLS_GUARD_H

namespace platform {

// 关闭 MinGW-w64 CRT 在「进程退出阶段」执行主线程 thread_local 析构的钩子。
//
// 必须在 main() 返回前调用一次（静态析构开始之前）。只影响进程退出时的
// 主线程：工作线程在 DLL_THREAD_DETACH 阶段的 thread_local 析构不受影响。
//
// 根因与证据见 src/platform/ExitTlsGuard.cpp 顶部注释，以及
// docs/bugfix/2026-11-27-Bugfix-GuiShutdownTlsAtexitCrash-v1.0.md。
void suppressMainThreadTlsDtorsAtProcessExit();

} // namespace platform

#endif // PLATFORM_EXIT_TLS_GUARD_H
