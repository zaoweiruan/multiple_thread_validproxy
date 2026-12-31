#ifndef PLATFORM_SINGLE_INSTANCE_H
#define PLATFORM_SINGLE_INSTANCE_H

#include <windows.h>
#include <string>

namespace platform {

// Shared with MainFrame so window-title lookup and window creation cannot drift.
inline constexpr wchar_t kGuiMainWindowTitle[] = L"validproxy - Proxy Manager";

enum class SingleInstanceResult {
    Acquired,
    AlreadyRunning,
    Failed
};

// Holds an open handle to a named Windows mutex for the process lifetime.
// The mutex object is automatically destroyed by the kernel when the last
// handle closes (normal exit or crash), so there is no stale lock file.
class SingleInstanceGuard {
public:
    SingleInstanceGuard() = default;
    explicit SingleInstanceGuard(const std::wstring& mutexName);
    ~SingleInstanceGuard();

    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

    // Closing any previously held handle first makes re-acquisition safe.
    SingleInstanceResult acquire(const std::wstring& mutexName);
    void release();

    SingleInstanceResult result() const { return result_; }
    DWORD errorCode() const { return errorCode_; }
    bool held() const { return mutex_ != nullptr; }

private:
    HANDLE mutex_ = nullptr;
    SingleInstanceResult result_ = SingleInstanceResult::Failed;
    DWORD errorCode_ = 0;
};

// Returns Global\Validproxy_Gui_SingleInstance, suffixed with a sanitized
// scope when non-empty. The Global\ namespace enforces one GUI instance across
// sessions/users; tests pass a per-run scope to stay isolated from production.
std::wstring makeGuiInstanceMutexName(const std::wstring& scope);

// Reads VALIDPROXY_INSTANCE_SCOPE (empty in production) and validates its
// length. Empty result selects the default global mutex name.
std::wstring guiInstanceMutexScopeFromEnvironment();

// Waits up to timeoutMs for the GUI main window to exist, then restores it
// (unhides/unminimizes) and brings it to the foreground. Returns false on timeout.
bool activateExistingGuiMainWindow(unsigned timeoutMs);

}  // namespace platform

#endif  // PLATFORM_SINGLE_INSTANCE_H
