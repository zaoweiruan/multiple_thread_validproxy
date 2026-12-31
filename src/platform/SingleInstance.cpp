#include "platform/SingleInstance.h"

#include <cstddef>

namespace platform {

namespace {

bool isSafeScopeChar(wchar_t c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
           (c >= L'0' && c <= L'9') || c == L'-' || c == L'_' || c == L'.';
}

}  // namespace

SingleInstanceGuard::SingleInstanceGuard(const std::wstring& mutexName) {
    acquire(mutexName);
}

SingleInstanceGuard::~SingleInstanceGuard() {
    release();
}

SingleInstanceResult SingleInstanceGuard::acquire(const std::wstring& mutexName) {
    release();
    result_ = SingleInstanceResult::Failed;
    errorCode_ = 0;

    if (mutexName.empty()) {
        errorCode_ = ERROR_INVALID_NAME;
        return result_;
    }

    HANDLE handle = ::CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (handle == nullptr) {
        errorCode_ = ::GetLastError();
        if (errorCode_ == ERROR_ACCESS_DENIED) {
            // CreateMutex reports ACCESS_DENIED both when the mutex already
            // exists with a restrictive descriptor (possibly another user or
            // integrity level) and when the namespace itself refuses creation.
            // Probe with OpenMutex so a plain permission failure is not
            // mistaken for a running instance.
            HANDLE existing = ::OpenMutexW(SYNCHRONIZE, FALSE, mutexName.c_str());
            if (existing != nullptr) {
                ::CloseHandle(existing);
                result_ = SingleInstanceResult::AlreadyRunning;
                return result_;
            }
            const DWORD openError = ::GetLastError();
            if (openError == ERROR_ACCESS_DENIED) {
                result_ = SingleInstanceResult::AlreadyRunning;
                return result_;
            }
            // ERROR_FILE_NOT_FOUND / ERROR_PATH_NOT_FOUND: no object exists,
            // so creation itself failed for a reason other than an instance.
            result_ = SingleInstanceResult::Failed;
            return result_;
        }
        result_ = SingleInstanceResult::Failed;
        return result_;
    }

    const DWORD createError = ::GetLastError();
    errorCode_ = createError;
    if (createError == ERROR_ALREADY_EXISTS) {
        ::CloseHandle(handle);
        result_ = SingleInstanceResult::AlreadyRunning;
        return result_;
    }

    mutex_ = handle;
    result_ = SingleInstanceResult::Acquired;
    return result_;
}

void SingleInstanceGuard::release() {
    if (mutex_ != nullptr) {
        ::CloseHandle(mutex_);
        mutex_ = nullptr;
    }
}

std::wstring makeGuiInstanceMutexName(const std::wstring& scope) {
    std::wstring safe;
    safe.reserve(scope.size());
    for (std::size_t i = 0; i < scope.size(); ++i) {
        const wchar_t c = scope[i];
        safe.push_back(isSafeScopeChar(c) ? c : L'_');
    }

    std::wstring name = L"Global\\Validproxy_Gui_SingleInstance";
    if (!safe.empty()) {
        name += L"_";
        name += safe;
    }
    return name;
}

std::wstring guiInstanceMutexScopeFromEnvironment() {
    wchar_t buffer[257] = L"";
    const DWORD len = ::GetEnvironmentVariableW(
        L"VALIDPROXY_INSTANCE_SCOPE", buffer,
        static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])));
    if (len == 0 || len >= sizeof(buffer) / sizeof(buffer[0])) {
        return std::wstring();
    }
    return std::wstring(buffer, len);
}

bool activateExistingGuiMainWindow(unsigned timeoutMs) {
    const ULONGLONG start = ::GetTickCount64();
    for (;;) {
        HWND hwnd = ::FindWindowW(nullptr, kGuiMainWindowTitle);
        if (hwnd != nullptr && ::IsWindow(hwnd)) {
            if (::IsIconic(hwnd)) {
                ::ShowWindow(hwnd, SW_RESTORE);
            } else if (!::IsWindowVisible(hwnd)) {
                ::ShowWindow(hwnd, SW_SHOWNORMAL);
            }
            ::BringWindowToTop(hwnd);
            ::SetForegroundWindow(hwnd);
            return true;
        }

        if (timeoutMs == 0 || (::GetTickCount64() - start) >= timeoutMs) {
            return false;
        }
        ::Sleep(100);
    }
}

}  // namespace platform
