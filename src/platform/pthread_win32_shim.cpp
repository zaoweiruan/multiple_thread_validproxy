// pthread_win32_shim.cpp — minimal pthread compat shim for the msvcrt-win32 toolchain.
//
// Prebuilt vcpkg `x64-mingw-static` archives (Boost.JSON, Catch2) were built by
// a posix-threads MinGW and reference pthread_mutex_* / pthread_once. The
// default toolchain uses `--enable-threads=win32`, so there is no libwinpthread
// on the link line for dynamic-CRT test targets (static libwinpthread.a drags in
// UCRT exit wrappers and breaks those links). This shim provides the symbols.
//
// Layout contract (from this toolchain's <pthread.h>):
//   typedef intptr_t pthread_mutex_t;   // an opaque handle stored inline
//   #define PTHREAD_MUTEX_INITIALIZER ((pthread_mutex_t)-1) // GENERIC_INITIALIZER
//   typedef long pthread_once_t;         // 0 == PTHREAD_ONCE_INIT
//
// CRITICAL: the -1 sentinel is NOT a CRITICAL_SECTION*. A statically-initialized
// std::mutex (boost::system::detail::mutex mx_ in error_category_impl.hpp) starts
// life as -1; lock() must lazily allocate+initialize on first use. The previous
// version passed -1 straight to EnterCriticalSection -> ntdll 0xC0000005 at
// shutdown (Win7 VM crash 2026-11-27). Real winpthread does the same lazy init.
//
// Only compiled for the msvcrt-win32 toolchain. Other toolchains link the real
// winpthread and never see these symbols.
// The CRT headers provide an inline _Exit unless __CRT__NO_INLINE is defined.
// Under -O2+ that inline form is an external definition (conflicts with the
// one below); under -O0 it is static, so gtest's reference would be unresolved.
// Suppress the inline form in this TU and provide the single extern "C" symbol.
#define __CRT__NO_INLINE
#include <windows.h>
#include <process.h>   // _exit (msvcrt-backed _Exit shim below)

extern "C" {

namespace {

// The toolchain uses intptr_t=-1 as the static initializer sentinel.
const intptr_t kStaticSentinel = static_cast<intptr_t>(-1);

CRITICAL_SECTION* asSection(intptr_t slot) {
    return reinterpret_cast<CRITICAL_SECTION*>(slot);
}

} // namespace

int pthread_mutex_init(void* mutex, const void* attr) {
    (void)attr;
    CRITICAL_SECTION* cs = new CRITICAL_SECTION;
    InitializeCriticalSection(cs);
    *reinterpret_cast<intptr_t*>(mutex) = reinterpret_cast<intptr_t>(cs);
    return 0;
}

int pthread_mutex_destroy(void* mutex) {
    intptr_t slot = *reinterpret_cast<intptr_t*>(mutex);
    // A never-used statically-initialized mutex has no allocation to free.
    if (slot != kStaticSentinel && slot != 0) {
        CRITICAL_SECTION* cs = asSection(slot);
        DeleteCriticalSection(cs);
        delete cs;
    }
    *reinterpret_cast<intptr_t*>(mutex) = 0;
    return 0;
}

int pthread_mutex_lock(void* mutex) {
    // Lazy-init for PTHREAD_MUTEX_INITIALIZER (-1) and for a zeroed slot.
    // InterlockedCompareExchange64 makes the one-time allocation race-safe.
    volatile long long* slot =
        reinterpret_cast<volatile long long*>(mutex);
    long long current = ::InterlockedCompareExchange64(slot, 0, 0);
    if (current == kStaticSentinel || current == 0) {
        CRITICAL_SECTION* cs = new CRITICAL_SECTION;
        InitializeCriticalSection(cs);
        long long previous = ::InterlockedCompareExchange64(
            slot, static_cast<long long>(reinterpret_cast<intptr_t>(cs)), current);
        if (previous != current) {
            // Another thread won the race; discard ours.
            DeleteCriticalSection(cs);
            delete cs;
        }
    }
    EnterCriticalSection(asSection(
        static_cast<intptr_t>(::InterlockedCompareExchange64(slot, 0, 0))));
    return 0;
}

int pthread_mutex_unlock(void* mutex) {
    LeaveCriticalSection(asSection(
        static_cast<intptr_t>(*reinterpret_cast<volatile long long*>(mutex))));
    return 0;
}

int pthread_once(void* once, void (*routine)()) {
    // pthread_once_t == long, PTHREAD_ONCE_INIT == 0.
    volatile long* flag = reinterpret_cast<volatile long*>(once);
    if (::InterlockedCompareExchange(flag, 1L, 0L) == 0L) {
        routine();
    }
    return 0;
}

// gtest 的 death-test 代码调用 `_Exit()`；本工具链的 libmingw32 只通过
// `ucrt_exit_wrappers.o` 提供它，而该对象 import 了 ucrtbase 的
// `__imp__Exit` / `__imp_quick_exit`（MSVCRT 构建里不存在）→ 测试目标链接失败：
//   undefined reference to `__imp__Exit'
// 这里用 msvcrt 的 `_exit()` 提供同名符号，链接器就不会再拉那个 UCRT 包装对象。
// 仅影响显式调用 `_Exit()` 的代码（gtest death test），业务代码不调用。
void _Exit(int code) {
    _exit(code);
}

} // extern "C"
