// tests/test_exit_tls_order.cpp — 进程退出阶段 thread_local 析构顺序回归。
//
// 独立可执行（无 gtest）：本回归观察的是 main() 返回之后的退出序列，gtest
// 进程内断言无法覆盖；由 CTest 按输出判定。
//
// 形态与 wxWidgets 3.3.3 静态库一致：
//   * g_resource            —— 静态对象，析构时把自己标记为「已销毁」
//   * Holder                —— thread_local，析构时访问 g_resource
//   * 静态析构先于 thread_local 析构 => 访问已销毁对象（真实程序里是
//     EnterCriticalSection 已删除的 wxCriticalSection -> ntdll 0xC0000005）
//
// 用法：
//   test_exit_tls_order            启用 platform::suppressMainThreadTlsDtorsAtProcessExit()
//   test_exit_tls_order --control  不启用（应输出 VIOLATION，用于证明缺陷可复现）
//
// CTest 只登记默认（修复后）模式：输出不得包含 VIOLATION。
#include "platform/ExitTlsGuard.h"

#include <cstdio>
#include <cstring>

#include <windows.h>

namespace {

void writeRaw(const char* text) {
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out == INVALID_HANDLE_VALUE || out == nullptr) {
        return;
    }
    DWORD written = 0;
    WriteFile(out, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
}

struct Resource {
    // volatile：防止优化器把「析构置位」与「thread_local 析构读取」之间的
    // 跨函数可见性当成死存储消掉（本用例只观察退出顺序，不追求性能）。
    volatile bool alive = true;
    ~Resource() {
        writeRaw("STATIC_DTOR resource\n");
        alive = false;
    }
};

// 静态初始化 → 析构在 main() 返回后执行。
Resource g_resource;

struct Holder {
    ~Holder() {
        // 能走到这里，说明 thread_local 析构发生在静态析构之后。
        if (g_resource.alive) {
            writeRaw("HOLDER_DTOR_AFTER_STATIC_DTOR resource_alive=1\n");
        } else {
            writeRaw("VIOLATION HOLDER_DTOR_AFTER_STATIC_DTOR resource_alive=0\n");
        }
    }
};

void touchThreadLocalHolder() {
    thread_local Holder holder;
    (void)holder;
}

} // namespace

int main(int argc, char* argv[]) {
    const bool control = (argc > 1 && std::strcmp(argv[1], "--control") == 0);

    touchThreadLocalHolder();

    if (!control) {
        platform::suppressMainThreadTlsDtorsAtProcessExit();
    }

    std::printf("setup done (%s)\n", control ? "control" : "guarded");
    return 0;
}
