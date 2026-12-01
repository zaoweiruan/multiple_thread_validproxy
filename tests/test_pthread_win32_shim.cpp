// tests/test_pthread_win32_shim.cpp — msvcrt-win32 工具链静态 pthread shim 回归。
//
// 独立可执行（无 gtest）：本工具链 gtest 静态库与 libmingw32 的 Exit/quick_exit
// 有既有 CRT 链接冲突，与本回归无关。失败即非零退出码，ctest 以此判定。
//
// 背景：预编译 vcpkg 静态库（Boost.JSON / Catch2）引用 pthread_mutex_*/pthread_once。
// 手写 shim 曾把 PTHREAD_MUTEX_INITIALIZER（本工具链为 intptr_t -1）直接当
// CRITICAL_SECTION* 传入 EnterCriticalSection → Win7 关闭 validproxy 时 ntdll
// 0xC0000005（2026-11-27 虚机崩溃）。这里验证惰性初始化已修复。
#include <cstdint>
#include <cstdio>

extern "C" {
int pthread_mutex_init(void* mutex, const void* attr);
int pthread_mutex_destroy(void* mutex);
int pthread_mutex_lock(void* mutex);
int pthread_mutex_unlock(void* mutex);
int pthread_once(void* once, void (*routine)());
}

namespace {

int g_failures = 0;
void check(bool condition, const char* message) {
    if (!condition) {
        std::printf("FAIL: %s\n", message);
        ++g_failures;
    } else {
        std::printf("PASS: %s\n", message);
    }
}

// D:\mingw64-win32-msvcrt\...\pthread.h:
//   #define GENERIC_INITIALIZER -1
//   #define PTHREAD_MUTEX_INITIALIZER ((pthread_mutex_t)GENERIC_INITIALIZER)
const intptr_t kStaticMutexInitializer = -1;

int g_onceCalls = 0;
void incrementOnceCounter() { ++g_onceCalls; }

} // namespace

int main() {
    {
        intptr_t mutex = kStaticMutexInitializer;
        check(pthread_mutex_lock(&mutex) == 0, "static-init mutex lock");
        check(pthread_mutex_unlock(&mutex) == 0, "static-init mutex unlock");
        check(pthread_mutex_destroy(&mutex) == 0, "static-init mutex destroy");
    }
    {
        intptr_t mutex = kStaticMutexInitializer;
        check(pthread_mutex_destroy(&mutex) == 0, "static-init mutex destroy without lock");
    }
    {
        intptr_t mutex = 0;
        check(pthread_mutex_init(&mutex, nullptr) == 0, "explicit init");
        check(pthread_mutex_lock(&mutex) == 0, "explicit-init lock");
        check(pthread_mutex_unlock(&mutex) == 0, "explicit-init unlock");
        check(pthread_mutex_destroy(&mutex) == 0, "explicit-init destroy");
    }
    {
        long once = 0;  // PTHREAD_ONCE_INIT
        g_onceCalls = 0;
        check(pthread_once(&once, &incrementOnceCounter) == 0, "pthread_once first");
        check(pthread_once(&once, &incrementOnceCounter) == 0, "pthread_once second");
        check(g_onceCalls == 1, "pthread_once ran callback exactly once");
    }
    std::printf("%s (%d failures)\n", g_failures == 0 ? "ALL PASSED" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
