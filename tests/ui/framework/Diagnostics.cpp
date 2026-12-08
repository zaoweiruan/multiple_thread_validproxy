// tests/ui/framework/Diagnostics.cpp
#include "framework/Diagnostics.h"
#include "framework/Screenshot.h"
#include "framework/UIAutomation.h"
#include "framework/UIElement.h"
#include "framework/Application.h"
#include <filesystem>
#include <fstream>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <cwchar>
#include <sstream>
#include <vector>

namespace uitest {

// Defined below; declared here for the PE reader (MinGW fstream has no wide
// path overload).
static std::string narrowPath(const std::wstring& w);

namespace {

std::wstring windowTitle(HWND hwnd) {
    wchar_t title[256] = L"";
    if (hwnd != nullptr) ::GetWindowTextW(hwnd, title, 256);
    return title;
}

std::wstring windowClass(HWND hwnd) {
    wchar_t cls[128] = L"";
    if (hwnd != nullptr) ::GetClassNameW(hwnd, cls, 128);
    return cls;
}

std::wstring hexPtr(const void* p) {
    wchar_t buf[32];
    std::swprintf(buf, 32, L"0x%p", p);
    return buf;
}

// Binary identity used by the dump-triage rule (DEV-PROCESS: verify PE
// timestamp/checksum before symbolizing). Missing/short files report ok=0.
struct PeIdentity {
    bool ok = false;
    DWORD timestamp = 0;
    DWORD checksum = 0;
    DWORD imageSize = 0;
    unsigned long long fileSize = 0;
    std::wstring mtime;
};

PeIdentity readPeIdentity(const std::wstring& path) {
    PeIdentity id;
    std::error_code ec;
    const std::filesystem::path p(path);
    id.fileSize = static_cast<unsigned long long>(std::filesystem::file_size(p, ec));
    if (ec) id.fileSize = 0;
    const std::filesystem::file_time_type ft = std::filesystem::last_write_time(p, ec);
    if (!ec) {
        const std::time_t t = std::chrono::system_clock::to_time_t(
            std::chrono::system_clock::now() +
            (ft - std::filesystem::file_time_type::clock::now()));
        std::tm tmv{};
        ::localtime_s(&tmv, &t);
        wchar_t buf[32];
        std::wcsftime(buf, 32, L"%Y-%m-%d %H:%M:%S", &tmv);
        id.mtime = buf;
    }

    std::ifstream in(narrowPath(path), std::ios::binary);
    if (!in) return id;
    IMAGE_DOS_HEADER dos{};
    in.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (!in || dos.e_magic != IMAGE_DOS_SIGNATURE) return id;
    in.seekg(dos.e_lfanew, std::ios::beg);
    DWORD sig = 0;
    in.read(reinterpret_cast<char*>(&sig), sizeof(sig));
    if (!in || sig != IMAGE_NT_SIGNATURE) return id;
    IMAGE_FILE_HEADER fh{};
    in.read(reinterpret_cast<char*>(&fh), sizeof(fh));
    if (!in) return id;
    IMAGE_OPTIONAL_HEADER64 oh{};
    in.read(reinterpret_cast<char*>(&oh), sizeof(oh));
    if (!in) return id;
    id.ok = true;
    id.timestamp = fh.TimeDateStamp;
    id.checksum = oh.CheckSum;
    id.imageSize = oh.SizeOfImage;
    return id;
}

void appendWindowSummary(std::wostringstream& out, HWND hwnd) {
    if (hwnd == nullptr) {
        out << L"  (none)\n";
        return;
    }
    RECT r{};
    ::GetWindowRect(hwnd, &r);
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);
    out << L"  hwnd=" << hexPtr(hwnd) << L" pid=" << pid
        << L" visible=" << (::IsWindowVisible(hwnd) ? 1 : 0)
        << L" iconic=" << (::IsIconic(hwnd) ? 1 : 0)
        << L" rect=(" << r.left << L"," << r.top << L"," << r.right << L","
        << r.bottom << L") class=\"" << windowClass(hwnd) << L"\" title=\""
        << windowTitle(hwnd) << L"\"\n";
}

}  // namespace

void ensureArtifactsDir() {
    std::error_code ec;
    std::filesystem::create_directories(Paths::artifactsDir(), ec);
}

static std::wstring timestampTag() {
    const std::time_t t = std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now());
    wchar_t buf[32];
    struct tm tmv{};
    ::localtime_s(&tmv, &t);
    wcsftime(buf, 32, L"%Y%m%d-%H%M%S", &tmv);
    return std::wstring(buf);
}

// MinGW libstdc++ fstream only accepts narrow (UTF-8) paths on Windows.
static std::string narrowPath(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(),
                                        static_cast<int>(w.size()),
                                        nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                          &s[0], n, nullptr, nullptr);
    return s;
}
// Same conversion for content: wofstream silently fails on non-ASCII wide
// text under the default locale, so artifacts are written as UTF-8 bytes.
static std::string narrow(const std::wstring& w) {
    return narrowPath(w);   // identical CP_UTF8 conversion
}

std::wstring saveArtifacts(HWND hwnd, const std::wstring& tag) {
    ensureArtifactsDir();
    const std::wstring base = Paths::artifactsDir() + L"\\" + tag + L"_" + timestampTag();

    saveWindowPng(hwnd, base + L".png");

    // Bind the exact window by handle - never walk unrelated desktop trees.
    IUIAutomationElement* el = nullptr;
    IUIAutomation* ua = Uia::instance().com();
    if (ua && SUCCEEDED(ua->ElementFromHandle(hwnd, &el)) && el) {
        UiElement win(el);
        // Write as UTF-8 through a NARROW stream: libstdc++'s wofstream
        // silently fails (badbit) on non-ASCII wide chars under the default
        // locale, producing empty files.
        std::ofstream out(narrowPath(base + L".txt"), std::ios::binary);
        if (out) {
            const std::string utf8 = narrow(win.dumpTree(12));
            out.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
        }
    }

    // Environment fingerprint (DEV-PROCESS "UI 失败分诊与根因隔离"): the first
    // question is always "is this a product bug or the headless desktop?".
    // Capture the state that answers it without rerunning the test.
    {
        const DWORD pid = uiTargetPid();
        std::wstring exePath;
        if (pid != 0) {
            HANDLE proc = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (proc != nullptr) {
                wchar_t buf[MAX_PATH] = L"";
                DWORD n = MAX_PATH;
                if (::QueryFullProcessImageNameW(proc, 0, buf, &n)) exePath = buf;
                ::CloseHandle(proc);
            }
        }
        if (exePath.empty()) exePath = Paths::exePath();

        std::wostringstream env;
        env << L"time=" << timestampTag() << L"\n";
        env << L"target_pid=" << pid << L"\n";
        env << L"exe=" << exePath << L"\n";
        const PeIdentity pe = readPeIdentity(exePath);
        env << L"exe_size=" << pe.fileSize << L"\n";
        env << L"exe_mtime=" << pe.mtime << L"\n";
        if (pe.ok) {
            wchar_t ts[32], cs[32], is[32];
            std::swprintf(ts, 32, L"0x%08lX", pe.timestamp);
            std::swprintf(cs, 32, L"0x%08lX", pe.checksum);
            std::swprintf(is, 32, L"0x%08lX", pe.imageSize);
            env << L"pe_timestamp=" << ts << L"\n";
            env << L"pe_checksum=" << cs << L"\n";
            env << L"pe_imagesize=" << is << L"\n";
        } else {
            env << L"pe=unreadable\n";
        }
        env << L"env_VALIDPROXY_UI_TEST="
            << (std::getenv("VALIDPROXY_UI_TEST") != nullptr ? 1 : 0) << L"\n";

        env << L"foreground:\n";
        appendWindowSummary(env, ::GetForegroundWindow());
        env << L"active:\n";
        appendWindowSummary(env, ::GetActiveWindow());

        POINT cp{};
        const bool haveCursor = ::GetCursorPos(&cp) != FALSE;
        env << L"cursor=";
        if (haveCursor) {
            env << cp.x << L"," << cp.y;
        } else {
            env << L"unavailable";
        }
        env << L"\n";
        env << L"window_from_point:\n";
        appendWindowSummary(env, haveCursor ? ::WindowFromPoint(cp) : nullptr);

        env << L"target_windows:\n";
        if (pid == 0) {
            env << L"  (pid unknown; AppFixture not used)\n";
        } else {
            struct Ctx {
                DWORD pid;
                std::vector<HWND> windows;
            } ctx{pid, {}};
            ::EnumWindows([](HWND w, LPARAM lp) -> BOOL {
                Ctx* c = reinterpret_cast<Ctx*>(lp);
                DWORD wpid = 0;
                ::GetWindowThreadProcessId(w, &wpid);
                if (wpid == c->pid) c->windows.push_back(w);
                return TRUE;
            }, reinterpret_cast<LPARAM>(&ctx));
            if (ctx.windows.empty()) env << L"  (none)\n";
            for (HWND w : ctx.windows) appendWindowSummary(env, w);
        }

        const std::string text = narrow(env.str());
        std::ofstream out(narrowPath(base + L".env.txt"), std::ios::binary);
        if (out) out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    return base;
}

}
