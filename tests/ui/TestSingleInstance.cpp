// tests/ui/TestSingleInstance.cpp - GUI global single-instance behavior.
//
// Spec 2026-12-31-Spec-SingleInstanceGui-v1.0:
//   - only one validproxy.exe GUI may run (per test-runner scope in UI tests,
//     Global\Validproxy_Gui_SingleInstance in production);
//   - launching a second instance restores/hides->shows the existing main
//     window and exits with code 0 without creating another window.
//
// The test-runner scope (VALIDPROXY_INSTANCE_SCOPE=uitest-<UITests PID>) is set
// by AppProcess::start, so both children of this test share one mutex while
// staying isolated from a production instance and other CTest UI suites.

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include "framework/Application.h"
#include "framework/Wait.h"
#include "UIIds.h"

namespace {

constexpr int kWindowTimeoutMs = 15000;
constexpr int kExitTimeoutMs = 10000;

}  // namespace

TEST_CASE("Second GUI instance activates the existing window and exits",
          "[singleinstance]") {
    uitest::AppProcess first;
    REQUIRE(first.start(uitest::Paths::exePath(), uitest::Paths::sandboxConfig()));
    REQUIRE(first.waitForMainWindow(kWindowTimeoutMs));
    const HWND firstHwnd = first.mainWindow();
    REQUIRE(firstHwnd != nullptr);
    REQUIRE(first.running());

    // Minimize -> MainFrame::onIconize hides the frame to the tray. The
    // second instance must detect this hidden window and bring it back.
    ::ShowWindow(firstHwnd, SW_MINIMIZE);
    const bool hidden = uitest::waitFor(kWindowTimeoutMs, 100, [&]() -> bool {
        return ::IsWindowVisible(firstHwnd) == FALSE;
    });
    INFO("first window hidden to tray: " << hidden);
    REQUIRE(hidden);
    REQUIRE(first.running());

    uitest::AppProcess second;
    REQUIRE(second.start(uitest::Paths::exePath(), uitest::Paths::sandboxConfig()));
    DWORD secondExitCode = static_cast<DWORD>(-1);
    const bool exited = second.waitForExit(kExitTimeoutMs, &secondExitCode);
    INFO("second instance exited: " << exited << " code=" << secondExitCode);
    REQUIRE(exited);
    CHECK(secondExitCode == 0);

    // First instance must stay alive and its main window must be restored.
    CHECK(first.running());
    REQUIRE(::IsWindow(firstHwnd));
    const bool restored = uitest::waitFor(5000, 100, [&]() -> bool {
        return ::IsWindowVisible(firstHwnd) != FALSE && !::IsIconic(firstHwnd);
    });
    INFO("existing main window restored: " << restored);
    REQUIRE(restored);

    // Exactly the first process owns the titled main window.
    const HWND found = ::FindWindowW(nullptr, uitest::ids::MainWindowName);
    REQUIRE(found != nullptr);
    DWORD foundPid = 0;
    ::GetWindowThreadProcessId(found, &foundPid);
    CHECK(foundPid == first.pid());
}
