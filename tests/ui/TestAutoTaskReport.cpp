// tests/ui/TestAutoTaskReport.cpp — 自动任务子任务独立报告 + 父任务汇总悬停
// (2026-12-01 Spec AC-15/AC-16/AC-17/AC-20)
//
// Isolation: this suite uses its OWN sandboxes (test/ui-sandbox-autotask and
// test/ui-sandbox-autotask-fail) because all other UI_* tests share
// test/ui-sandbox/config.json and its ui-test.db. The shared sandbox is only
// used as the CONFIG BASE + seed DB source (prepared by
// scripts/prepare-ui-sandbox.bat); nothing in it is modified.
//
// Reports are written to <exeDir>/log (Logger::getLogDir() is not
// configurable); the cases delete the files they created by parent-id prefix.

#include <catch2/catch_test_macros.hpp>

#include <windows.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "framework/Application.h"
#include "framework/BottomView.h"
#include "framework/ListView.h"
#include "framework/Menu.h"
#include "framework/Text.h"
#include "framework/UIElement.h"
#include "framework/WindowInfo.h"
#include "UIIds.h"

using namespace uitest;

namespace {

constexpr int kRowWaitMs = 60000;     // auto task run + 1 s refresh cadence
constexpr int kPopupWaitMs = 10000;   // report popup appearance
// wxID_HIGHEST == 6000 in wx 3.3; the task panel's context-menu commands are
// wxID_HIGHEST + 1500/1504. Posting WM_COMMAND to the panel HWND exercises the
// same handlers as the native menu without driving a modal popup menu (the
// menu path itself is covered by UI_TASKLEDGER).
constexpr int kCmdClearFinished = 7500;   // ID_TASK_CTX_CLEAR_ALL
constexpr int kCmdTerminateOne = 7504;    // ID_TASK_CTX_TERM_ONE

bool isTerminalStatus(const std::wstring& s) {
    return s == ids::TaskStatusCompleted || s == ids::TaskStatusFailed ||
           s == ids::TaskStatusCancelled;
}

bool readWholeFile(const std::wstring& path, std::string* out) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return false;
    std::string buffer((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
    if (out != nullptr) *out = buffer;
    return true;
}

bool writeWholeFile(const std::wstring& path, const std::string& bytes) {
    std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(bytes.c_str(), static_cast<std::streamsize>(bytes.size()));
    return out.good();
}

void replaceAll(std::string* text, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    std::size_t pos = 0;
    while ((pos = text->find(from, pos)) != std::string::npos) {
        text->replace(pos, from.size(), to);
        pos += to.size();
    }
}

// Replace the string value of `"key": "..."` (first occurrence). The generated
// sandbox configs are flat enough for this; a missing key leaves the text as-is.
// `value` is JSON-escaped (backslashes -> '/') so Windows paths never inject
// invalid escapes such as "\t".
void replaceJsonStringValue(std::string* json, const std::string& key,
                            const std::string& value) {
    std::string safe = value;
    replaceAll(&safe, "\\", "/");
    const std::string needle = "\"" + key + "\"";
    std::size_t pos = json->find(needle);
    if (pos == std::string::npos) return;
    pos = json->find(':', pos + needle.size());
    if (pos == std::string::npos) return;
    pos = json->find('"', pos + 1);
    if (pos == std::string::npos) return;
    const std::size_t end = json->find('"', pos + 1);
    if (end == std::string::npos) return;
    json->replace(pos + 1, end - pos - 1, safe);
}

// Builds <root>/<dirName>/{config.json,ui-test.db} from the shared sandbox.
// stepsJson e.g. R"(["export","dedup"])"; syncSource/syncTarget override the
// base config's sync endpoints; clearSync blanks BOTH (the unconfigured-sync
// path). Empty override strings keep the base value.
std::wstring prepareSandbox(const wchar_t* dirName, const std::string& stepsJson,
                            const std::string& syncSource,
                            const std::string& syncTarget,
                            bool clearSync) {
    const std::wstring dir = Paths::root() + L"\\test\\" + dirName;
    ::CreateDirectoryW(dir.c_str(), nullptr);

    const std::wstring targetDb = dir + L"\\ui-test.db";
    // Overwrite: every run must start from the fresh seed DB (a previous run's
    // mutated rows would change the expected child reports).
    if (!::CopyFileW(Paths::sandboxDb().c_str(), targetDb.c_str(), FALSE)) {
        return std::wstring();
    }
    ::DeleteFileW((dir + L"\\autotask_state.json").c_str());

    std::string json;
    if (!readWholeFile(Paths::sandboxConfig(), &json)) return std::wstring();

    const std::string sandboxDirUtf8 = toUtf8(dir);
    // Base config points at test/ui-sandbox/ui-test.db (database + sync).
    replaceAll(&json, "test/ui-sandbox/ui-test.db",
               "test/" + toUtf8(dirName) + "/ui-test.db");
    if (clearSync) {
        replaceJsonStringValue(&json, "source_db", "");
        replaceJsonStringValue(&json, "target_db", "");
    } else {
        if (!syncSource.empty()) {
            replaceJsonStringValue(&json, "source_db", syncSource);
        }
        if (!syncTarget.empty()) {
            replaceJsonStringValue(&json, "target_db", syncTarget);
        }
    }

    // JSON string values must not contain raw backslashes ("\t" would become a
    // tab and "\v" is an invalid escape). Use forward slashes: both
    // std::filesystem and the app's path handling accept them on Windows.
    std::string stateDirJson = sandboxDirUtf8;
    replaceAll(&stateDirJson, "\\", "/");

    // Append the auto_task block before the root closing brace. The base config
    // has no auto_task key, so there is no duplicate-key ambiguity.
    const std::string autoTask =
        ",\n  \"auto_task\": { \"steps\": " + stepsJson +
        ", \"notify_on_complete\": false, \"state_file\": \"" +
        stateDirJson + "/autotask_state.json\" }\n";
    const std::size_t lastBrace = json.find_last_of('}');
    if (lastBrace == std::string::npos) return std::wstring();
    json.insert(lastBrace, autoTask);

    const std::wstring configPath = dir + L"\\config.json";
    if (!writeWholeFile(configPath, json)) return std::wstring();
    return configPath;
}

// First row whose column 0 contains `needle` (display ids never hardcoded for
// the parent; child rows are matched by their stable display id).
int findRowContaining(HWND list, int column, const std::wstring& needle) {
    const int rows = listRowCount(list);
    for (int r = 0; r < rows; ++r) {
        if (listItemText(list, r, column).find(needle) != std::wstring::npos) return r;
    }
    return -1;
}

HWND findReportPopup(DWORD pid, const std::wstring& title) {
    for (HWND w : topLevelWindows(pid, true)) {
        wchar_t t[256] = {0};
        ::GetWindowTextW(w, t, 256);
        if (title == t) return w;
    }
    return nullptr;
}

bool popupChildShows(HWND popup, const std::string& needle) {
    struct Ctx {
        const std::string& needle;
        bool found;
    } ctx{needle, false};
    ::EnumChildWindows(popup, [](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = reinterpret_cast<Ctx*>(lp);
        const int n = static_cast<int>(::SendMessageW(h, WM_GETTEXTLENGTH, 0, 0));
        if (n <= 0) return TRUE;
        std::wstring t(static_cast<std::size_t>(n) + 1, L'\0');
        ::SendMessageW(h, WM_GETTEXT, n + 1, reinterpret_cast<LPARAM>(&t[0]));
        if (toUtf8(t).find(c->needle) != std::string::npos) {
            c->found = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

void restoreFrame(HWND hMain) {
    ::ShowWindow(hMain, SW_RESTORE);
    // SetForegroundWindow is refused when the caller does not own the
    // foreground; temporarily attach to the foreground thread first.
    const HWND foreground = ::GetForegroundWindow();
    const DWORD foregroundThread =
        foreground != nullptr ? ::GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD thisThread = ::GetCurrentThreadId();
    if (foregroundThread != 0 && foregroundThread != thisThread) {
        ::AttachThreadInput(thisThread, foregroundThread, TRUE);
    }
    ::SetForegroundWindow(hMain);
    ::BringWindowToTop(hMain);
    ::SetWindowPos(hMain, HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    if (foregroundThread != 0 && foregroundThread != thisThread) {
        ::AttachThreadInput(thisThread, foregroundThread, FALSE);
    }
    const DWORD start = ::GetTickCount();
    while (::IsIconic(hMain) &&
           static_cast<int>(::GetTickCount() - start) < 4000) {
        ::ShowWindow(hMain, SW_RESTORE);
        ::SetForegroundWindow(hMain);
        ::Sleep(100);
    }
    ::Sleep(150);
}

void bringFrameToForeground(HWND hMain) {
    if (hMain == nullptr) return;
    const HWND foreground = ::GetForegroundWindow();
    if (foreground != nullptr &&
        ::GetAncestor(foreground, GA_ROOT) == hMain) {
        return;
    }
    const DWORD fgThread =
        foreground != nullptr ? ::GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD thisThread = ::GetCurrentThreadId();
    if (fgThread != 0 && fgThread != thisThread) {
        ::AttachThreadInput(thisThread, fgThread, TRUE);
    }
    ::SetForegroundWindow(hMain);
    ::BringWindowToTop(hMain);
    ::SetWindowPos(hMain, HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    if (fgThread != 0 && fgThread != thisThread) {
        ::AttachThreadInput(thisThread, fgThread, FALSE);
    }
}

bool isRowSelected(HWND hList, int row) {
    const LRESULT state = ::SendMessageW(
        hList, LVM_GETITEMSTATE, static_cast<WPARAM>(row), LVIS_SELECTED);
    return (state & LVIS_SELECTED) != 0;
}

// Click a row to select it (2026-12-02: the popup requires the selected row
// plus a 2 s dwell). Posted (not SendMessage) so a busy UI thread can never
// block the test; selection is polled and the click retried.
void clickRow(HWND hList, int row) {
    POINT pt{};
    if (!pickListRowPoint(hList, row, &pt)) return;
    ::SetCursorPos(pt.x, pt.y);
    ::Sleep(60);
    POINT cl = pt;
    ::ScreenToClient(hList, &cl);
    const LPARAM lp = MAKELPARAM(cl.x, cl.y);
    for (int attempt = 0; attempt < 4; ++attempt) {
        ::PostMessageW(hList, WM_LBUTTONDOWN, MK_LBUTTON, lp);
        ::PostMessageW(hList, WM_LBUTTONUP, 0, lp);
        for (int waited = 0; waited < 20; ++waited) {
            if (isRowSelected(hList, row)) return;
            ::Sleep(50);
        }
    }
}

// Same as hoverRowForPopup, but the row is re-resolved by display id on every
// poll: menu commands can prepend/remove finished rows, so a captured index
// goes stale mid-hover.
HWND hoverDisplayIdForPopup(HWND hMain, HWND hList, const std::wstring& displayId,
                            const std::wstring& title, DWORD pid) {
    ::Sleep(1200);
    const DWORD start = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - start) < kPopupWaitMs) {
        if (::IsIconic(hMain) || !::IsWindowVisible(hMain)) restoreFrame(hMain);
        const int row = findRowContaining(hList, 0, displayId);
        if (row < 0) {
            ::Sleep(200);
            continue;
        }
        if (!isRowSelected(hList, row)) clickRow(hList, row);
        bringFrameToForeground(hMain);
        POINT pt{};
        if (pickListRowPoint(hList, row, &pt)) {
            ::SetCursorPos(pt.x, pt.y);
            ::Sleep(60);
            POINT cl = pt;
            ::ScreenToClient(hList, &cl);
            ::PostMessageW(hList, WM_MOUSEMOVE, 0, MAKELPARAM(cl.x, cl.y));
        }
        if (findReportPopup(pid, title) != nullptr) return findReportPopup(pid, title);
        ::Sleep(200);
    }
    return nullptr;
}

// Hover a row and wait for the report popup with the expected title.
HWND hoverRowForPopup(HWND hMain, HWND hList, int row, const std::wstring& title,
                      DWORD pid) {
    // Let the 1 s refresh settle the finished row (and its child rows) first:
    // a hover that lands while RowCurrent -> RowFinished is transitioning can
    // be closed by the refresh's kind-change rule (E20) before the poll sees it.
    ::Sleep(1200);
    // 2026-12-02: the popup requires the row to be SELECTED and hovered for
    // 2 s, so every positive hover selects the row first.
    clickRow(hList, row);
    const DWORD start = ::GetTickCount();
    HWND popup = nullptr;
    while (static_cast<int>(::GetTickCount() - start) < kPopupWaitMs) {
        if (::IsIconic(hMain) || !::IsWindowVisible(hMain)) {
            restoreFrame(hMain);
        }
        if (!isRowSelected(hList, row)) {
            // A refresh/restore or the startup tray-minimise can drop the
            // selection; re-select so the dwell can arm again.
            clickRow(hList, row);
        }
        bringFrameToForeground(hMain);
        POINT pt{};
        if (pickListRowPoint(hList, row, &pt)) {
            ::SetCursorPos(pt.x, pt.y);
            ::Sleep(60);
            POINT cl = pt;
            ::ScreenToClient(hList, &cl);
            ::PostMessageW(hList, WM_MOUSEMOVE, 0, MAKELPARAM(cl.x, cl.y));
        }
        popup = findReportPopup(pid, title);
        if (popup != nullptr) return popup;
        ::Sleep(200);
    }
    return nullptr;
}

int findTerminalAutoTaskRow(HWND list) {
    const int rows = listRowCount(list);
    for (int r = 0; r < rows; ++r) {
        if (!isTerminalStatus(listItemText(list, r, 4))) continue;
        if (listItemText(list, r, 1).find(L"AUTO_TASK") != std::wstring::npos) return r;
    }
    return -1;
}

int countTerminalAutoTaskRows(HWND list) {
    int count = 0;
    const int rows = listRowCount(list);
    for (int r = 0; r < rows; ++r) {
        if (isTerminalStatus(listItemText(list, r, 4)) &&
            listItemText(list, r, 1).find(L"AUTO_TASK") != std::wstring::npos) {
            ++count;
        }
    }
    return count;
}

std::vector<int> findRowsContaining(HWND list, int column, const std::wstring& needle) {
    std::vector<int> rows;
    const int count = listRowCount(list);
    for (int r = 0; r < count; ++r) {
        if (listItemText(list, r, column).find(needle) != std::wstring::npos) rows.push_back(r);
    }
    return rows;
}

std::vector<int> terminalAutoTaskRows(HWND list) {
    std::vector<int> rows;
    const int count = listRowCount(list);
    for (int r = 0; r < count; ++r) {
        if (isTerminalStatus(listItemText(list, r, 4)) &&
            listItemText(list, r, 1).find(L"AUTO_TASK") != std::wstring::npos) {
            rows.push_back(r);
        }
    }
    return rows;
}

HWND panelOfList(HWND list) {
    return reinterpret_cast<HWND>(::GetWindowLongPtr(list, GWLP_HWNDPARENT));
}

void deleteReportsForParent(const std::string& parentId) {
    const std::wstring exe = Paths::exePath();
    const std::size_t slash = exe.find_last_of(L'\\');
    const std::wstring logDir =
        (slash == std::wstring::npos ? exe : exe.substr(0, slash)) + L"\\log";
    const std::string pattern = toUtf8(logDir) + "\\report_" + parentId + "*.txt";
    WIN32_FIND_DATAA fd{};
    const HANDLE h = ::FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        ::DeleteFileA((toUtf8(logDir) + "\\" + std::string(fd.cFileName)).c_str());
    } while (::FindNextFileA(h, &fd));
    ::FindClose(h);
}

} // namespace

TEST_CASE("Auto task keeps step rows and composes their reports", "[autotaskreport]") {
    const std::wstring cfg = prepareSandbox(L"ui-sandbox-autotask",
                                            R"(["export","dedup"])",
                                            std::string(), std::string(), true);
    REQUIRE_FALSE(cfg.empty());

    AppProcess app;
    REQUIRE(app.start(Paths::exePath(), cfg));
    REQUIRE(app.waitForMainWindow(15000));
    HWND hMain = app.mainWindow();
    REQUIRE(hMain != nullptr);
    restoreFrame(hMain);

    const UiElement win = UiElement::fromHwnd(hMain);
    clickBottomOption(win, app.pid(), ids::BottomViewTaskOptionName);

    HWND hList = nullptr;
    for (int t = 0; t * 200 < 15000 && !hList; ++t) {
        hList = findChildByClass(hMain, ids::ListViewClassName);
        if (!hList) ::Sleep(200);
    }
    REQUIRE(hList != nullptr);

    std::wstring how;
    REQUIRE(clickMenu(hMain, ids::MenuTaskCaption, ids::MenuAutoTaskRunItem, &how));

    int parentRow = -1;
    const DWORD start = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - start) < kRowWaitMs) {
        parentRow = findTerminalAutoTaskRow(hList);
        if (parentRow >= 0) break;
        ::Sleep(250);
    }
    INFO("auto task menu path: " << toUtf8(how));
    REQUIRE(parentRow >= 0);

    const std::string parentId = toUtf8(listItemText(hList, parentRow, 0));
    REQUIRE_FALSE(parentId.empty());

    // AC-15: both step rows stay under the finished parent (indented "└").
    const int childRow = findRowContaining(hList, 0, L"auto-1-export");
    const int secondRow = findRowContaining(hList, 0, L"auto-2-dedup");
    INFO("parent=" << parentId);
    REQUIRE(childRow >= 0);
    REQUIRE(secondRow >= 0);
    REQUIRE(listItemText(hList, childRow, 0).find(L"\u2514") != std::wstring::npos);

    restoreFrame(hMain);

    // AC-17: the parent popup composes the parent block + one section per step.
    const std::wstring parentTitle = toWide(std::string(u8"任务报告 ") + parentId);
    HWND popup = hoverRowForPopup(hMain, hList, parentRow, parentTitle, app.pid());
    REQUIRE(popup != nullptr);
    REQUIRE(popupChildShows(popup, "---- auto task summary (step counts) ----"));
    REQUIRE(popupChildShows(popup, "subtask 1/2"));
    REQUIRE(popupChildShows(popup, "subtask 2/2"));
    REQUIRE(popupChildShows(popup, "taskId: auto-1-export"));
    REQUIRE(popupChildShows(popup, "taskId: auto-2-dedup"));
    REQUIRE_FALSE(popupChildShows(popup, "(no report)"));

    // AC-16: hovering a step row shows THAT step's report (its own key).
    restoreFrame(hMain);
    const std::wstring childTitle = toWide(std::string(u8"任务报告 ") + "auto-1-export");
    HWND childPopup = hoverRowForPopup(hMain, hList, childRow, childTitle, app.pid());
    REQUIRE(childPopup != nullptr);
    REQUIRE(popupChildShows(childPopup, "taskId: auto-1-export"));
    REQUIRE(popupChildShows(childPopup, "parentTaskId: " + parentId));

    deleteReportsForParent(parentId);
}

TEST_CASE("First failed step still lists every step in the parent popup",
          "[autotaskreport]") {
    // sync points at a DB that does not exist -> stepSync returns false -> the
    // run stops after step 1 and export never executes (Spec AC-20 / E1).
    const std::wstring cfg = prepareSandbox(
        L"ui-sandbox-autotask-fail", R"(["sync","export"])",
        toUtf8(Paths::root()) + "/test/ui-sandbox-autotask-fail/no-such-dir/source.db",
        std::string(), false);
    REQUIRE_FALSE(cfg.empty());

    AppProcess app;
    REQUIRE(app.start(Paths::exePath(), cfg));
    REQUIRE(app.waitForMainWindow(15000));
    HWND hMain = app.mainWindow();
    REQUIRE(hMain != nullptr);
    restoreFrame(hMain);

    const UiElement win = UiElement::fromHwnd(hMain);
    clickBottomOption(win, app.pid(), ids::BottomViewTaskOptionName);

    HWND hList = nullptr;
    for (int t = 0; t * 200 < 15000 && !hList; ++t) {
        hList = findChildByClass(hMain, ids::ListViewClassName);
        if (!hList) ::Sleep(200);
    }
    REQUIRE(hList != nullptr);

    std::wstring how;
    REQUIRE(clickMenu(hMain, ids::MenuTaskCaption, ids::MenuAutoTaskRunItem, &how));

    int parentRow = -1;
    const DWORD start = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - start) < kRowWaitMs) {
        parentRow = findTerminalAutoTaskRow(hList);
        if (parentRow >= 0) break;
        ::Sleep(250);
    }
    REQUIRE(parentRow >= 0);
    const std::string parentId = toUtf8(listItemText(hList, parentRow, 0));
    REQUIRE_FALSE(parentId.empty());
    // FAILED rows carry a trailing "!" (panel status text).
    REQUIRE(listItemText(hList, parentRow, 4).find(ids::TaskStatusFailed) !=
            std::wstring::npos);

    restoreFrame(hMain);
    const std::wstring parentTitle = toWide(std::string(u8"任务报告 ") + parentId);
    HWND popup = hoverRowForPopup(hMain, hList, parentRow, parentTitle, app.pid());
    REQUIRE(popup != nullptr);
    REQUIRE(popupChildShows(popup, "subtask 2/2 [PENDING]: auto-2-export"));
    REQUIRE(popupChildShows(popup, "(no report)"));

    deleteReportsForParent(parentId);
}

TEST_CASE("A second run keeps each run's step report separate", "[autotaskreport]") {
    // AC-18 (hover path): two runs produce two rows with the SAME display id
    // (auto-1-export) but different report keys. Hovering the OLDER row must
    // show the older run's parentTaskId. The context-menu path shares
    // ctxReportKey_ with the hover path (menu automation itself is covered by
    // UI_TASKLEDGER's native-menu driver).
    const std::wstring cfg = prepareSandbox(L"ui-sandbox-autotask",
                                            R"(["export","dedup"])",
                                            std::string(), std::string(), true);
    REQUIRE_FALSE(cfg.empty());

    AppProcess app;
    REQUIRE(app.start(Paths::exePath(), cfg));
    REQUIRE(app.waitForMainWindow(15000));
    HWND hMain = app.mainWindow();
    REQUIRE(hMain != nullptr);
    restoreFrame(hMain);

    const UiElement win = UiElement::fromHwnd(hMain);
    clickBottomOption(win, app.pid(), ids::BottomViewTaskOptionName);

    HWND hList = nullptr;
    for (int t = 0; t * 200 < 15000 && !hList; ++t) {
        hList = findChildByClass(hMain, ids::ListViewClassName);
        if (!hList) ::Sleep(200);
    }
    REQUIRE(hList != nullptr);

    std::wstring how;
    REQUIRE(clickMenu(hMain, ids::MenuTaskCaption, ids::MenuAutoTaskRunItem, &how));

    // Run #1
    const DWORD run1Start = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - run1Start) < kRowWaitMs &&
           terminalAutoTaskRows(hList).empty()) {
        ::Sleep(250);
    }
    const std::vector<int> afterRun1 = terminalAutoTaskRows(hList);
    REQUIRE(afterRun1.size() == 1u);
    const std::string parent1 = toUtf8(listItemText(hList, afterRun1[0], 0));
    REQUIRE_FALSE(parent1.empty());

    // Run #2
    REQUIRE(clickMenu(hMain, ids::MenuTaskCaption, ids::MenuAutoTaskRunItem, &how));
    const DWORD run2Start = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - run2Start) < kRowWaitMs &&
           terminalAutoTaskRows(hList).size() < 2u) {
        ::Sleep(250);
    }
    const std::vector<int> afterRun2 = terminalAutoTaskRows(hList);
    REQUIRE(afterRun2.size() >= 2u);

    // History is newest-first: the last child row is the OLDER run's step.
    const std::vector<int> childRows = findRowsContaining(hList, 0, L"auto-1-export");
    REQUIRE(childRows.size() >= 2u);
    const int olderChildRow = childRows.back();

    restoreFrame(hMain);
    const std::wstring title = toWide(std::string(u8"任务报告 ") + "auto-1-export");
    HWND popup = hoverRowForPopup(hMain, hList, olderChildRow, title, app.pid());
    REQUIRE(popup != nullptr);
    REQUIRE(popupChildShows(popup, "parentTaskId: " + parent1));

    deleteReportsForParent(parent1);
}

TEST_CASE("Click-away closes the popup and clearing history is hover-safe",
          "[autotaskreport]") {
    const std::wstring cfg = prepareSandbox(L"ui-sandbox-autotask",
                                            R"(["export","dedup"])",
                                            std::string(), std::string(), true);
    REQUIRE_FALSE(cfg.empty());

    AppProcess app;
    REQUIRE(app.start(Paths::exePath(), cfg));
    REQUIRE(app.waitForMainWindow(15000));
    HWND hMain = app.mainWindow();
    REQUIRE(hMain != nullptr);
    restoreFrame(hMain);

    const UiElement win = UiElement::fromHwnd(hMain);
    clickBottomOption(win, app.pid(), ids::BottomViewTaskOptionName);

    HWND hList = nullptr;
    for (int t = 0; t * 200 < 15000 && !hList; ++t) {
        hList = findChildByClass(hMain, ids::ListViewClassName);
        if (!hList) ::Sleep(200);
    }
    REQUIRE(hList != nullptr);

    std::wstring how;
    REQUIRE(clickMenu(hMain, ids::MenuTaskCaption, ids::MenuAutoTaskRunItem, &how));
    const DWORD start = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - start) < kRowWaitMs &&
           terminalAutoTaskRows(hList).empty()) {
        ::Sleep(250);
    }
    const std::vector<int> terminals = terminalAutoTaskRows(hList);
    REQUIRE_FALSE(terminals.empty());
    const std::string parentId = toUtf8(listItemText(hList, terminals[0], 0));
    REQUIRE_FALSE(parentId.empty());

    restoreFrame(hMain);
    const std::wstring parentTitle = toWide(std::string(u8"任务报告 ") + parentId);
    HWND popup = hoverRowForPopup(hMain, hList, terminals[0], parentTitle, app.pid());
    REQUIRE(popup != nullptr);

    // 2026-12-08: any command/selection outside the popup dismisses it. Drive a
    // real menu command (DEDUP) while the report is open; the app-level event
    // filter must close the popup immediately, before the command's task runs.
    {
        std::wstring menuHow;
        REQUIRE(clickMenu(hMain, ids::MenuProxyCaption, ids::MenuDedupItem, &menuHow));
        bool closedByMenu = false;
        const DWORD m0 = ::GetTickCount();
        while (static_cast<int>(::GetTickCount() - m0) < 2000) {
            if (::IsWindowVisible(popup) == FALSE &&
                findReportPopup(app.pid(), parentTitle) == nullptr) {
                closedByMenu = true;
                break;
            }
            ::Sleep(50);
        }
        INFO("menu click path: " << toUtf8(menuHow));
        REQUIRE(closedByMenu);
    }
    // Re-open the same parent report for the click-away assertions below. The
    // DEDUP command prepended a new finished row, so resolve the row by display
    // id on every poll instead of reusing the old index.
    popup = hoverDisplayIdForPopup(hMain, hList, toWide(parentId), parentTitle,
                                   app.pid());
    REQUIRE(popup != nullptr);

    // AC-19: click-away (the panel owns the wxEVT_LEFT_DOWN binding; the popup
    // anchors below the row so panel (0,0) is outside its rect).
    const HWND panel = panelOfList(hList);
    REQUIRE(panel != nullptr);
    REQUIRE(::IsWindowVisible(popup) != FALSE);
    ::PostMessageW(panel, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(0, 0));
    bool dismissed = false;
    const DWORD d0 = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - d0) < 2000) {
        if (!::IsWindowVisible(popup)) { dismissed = true; break; }
        ::Sleep(50);
    }
    REQUIRE(dismissed);
    bool stayedHidden = true;
    HWND reopened = nullptr;
    const DWORD stable = ::GetTickCount() + 600;
    while (::GetTickCount() < stable) {
        if (::IsWindowVisible(popup)) { stayedHidden = false; reopened = popup; break; }
        HWND other = findReportPopup(app.pid(), parentTitle);
        if (other != nullptr) { stayedHidden = false; reopened = other; break; }
        ::Sleep(50);
    }
    INFO("reopened hwnd=" << static_cast<void*>(reopened)
         << " same=" << (reopened == popup));
    REQUIRE(stayedHidden);

    // AC-19: clearing the finished ledger must not crash a later hover.
    ::PostMessageW(panel, WM_COMMAND, static_cast<WPARAM>(kCmdClearFinished), 0);
    bool cleared = false;
    const DWORD c0 = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - c0) < 5000) {
        if (listRowCount(hList) <= 1) { cleared = true; break; }
        ::Sleep(100);
    }
    REQUIRE(cleared);

    RECT client{};
    ::GetClientRect(hList, &client);
    ::PostMessageW(hList, WM_MOUSEMOVE, 0,
                   MAKELPARAM(5, static_cast<short>(client.bottom - 5)));
    ::Sleep(300);
    const std::wstring staleTitle = toWide(std::string(u8"任务报告 ") + parentId);
    REQUIRE(findReportPopup(app.pid(), staleTitle) == nullptr);

    deleteReportsForParent(parentId);
}

TEST_CASE("Report popup needs a selected row and a 2 s dwell", "[autotaskreport]") {
    // 2026-12-02 behaviour change: hovering alone no longer opens the popup;
    // the row must be selected AND the pointer must stay on it for 2 s.
    const std::wstring cfg = prepareSandbox(L"ui-sandbox-autotask",
                                            R"(["export","dedup"])",
                                            std::string(), std::string(), true);
    REQUIRE_FALSE(cfg.empty());

    AppProcess app;
    REQUIRE(app.start(Paths::exePath(), cfg));
    REQUIRE(app.waitForMainWindow(15000));
    HWND hMain = app.mainWindow();
    REQUIRE(hMain != nullptr);
    restoreFrame(hMain);

    const UiElement win = UiElement::fromHwnd(hMain);
    clickBottomOption(win, app.pid(), ids::BottomViewTaskOptionName);

    HWND hList = nullptr;
    for (int t = 0; t * 200 < 15000 && !hList; ++t) {
        hList = findChildByClass(hMain, ids::ListViewClassName);
        if (!hList) ::Sleep(200);
    }
    REQUIRE(hList != nullptr);

    std::wstring how;
    REQUIRE(clickMenu(hMain, ids::MenuTaskCaption, ids::MenuAutoTaskRunItem, &how));
    const DWORD start = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - start) < kRowWaitMs &&
           terminalAutoTaskRows(hList).empty()) {
        ::Sleep(250);
    }
    const std::vector<int> terminals = terminalAutoTaskRows(hList);
    REQUIRE_FALSE(terminals.empty());
    const int row = terminals[0];
    const std::string parentId = toUtf8(listItemText(hList, row, 0));
    REQUIRE_FALSE(parentId.empty());
    const std::wstring title = toWide(std::string(u8"任务报告 ") + parentId);

    POINT pt{};
    REQUIRE(pickListRowPoint(hList, row, &pt));
    const auto hoverOnce = [&pt, hList]() {
        ::SetCursorPos(pt.x, pt.y);
        ::Sleep(60);
        POINT cl = pt;
        ::ScreenToClient(hList, &cl);
        ::PostMessageW(hList, WM_MOUSEMOVE, 0, MAKELPARAM(cl.x, cl.y));
    };

    // (1) Not selected: 3.5 s of hover must NOT open the popup.
    hoverOnce();
    const DWORD unselectedStart = ::GetTickCount();
    bool poppedWithoutSelection = false;
    while (static_cast<int>(::GetTickCount() - unselectedStart) < 3500) {
        if (findReportPopup(app.pid(), title) != nullptr) {
            poppedWithoutSelection = true;
            break;
        }
        hoverOnce();
        ::Sleep(200);
    }
    REQUIRE_FALSE(poppedWithoutSelection);

    // (2) Select the row; before 2 s the popup must still be closed.
    clickRow(hList, row);
    REQUIRE(isRowSelected(hList, row));
    ::Sleep(700);
    hoverOnce();
    REQUIRE(findReportPopup(app.pid(), title) == nullptr);

    // (3) Keep hovering: after the 2 s dwell the popup appears.
    bool shown = false;
    const DWORD dwellStart = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - dwellStart) < 6000) {
        // The fresh sandbox can minimise to the tray ~1 s after launch; a
        // hidden frame means the cursor is not over the list and no hover
        // events reach the panel. Restore it like the other hover helper.
        if (::IsIconic(hMain) || !::IsWindowVisible(hMain)) {
            restoreFrame(hMain);
        }
        if (!isRowSelected(hList, row)) {
            // A refresh/restore or the startup tray-minimise can drop the
            // selection; re-select so the dwell gate can arm again.
            clickRow(hList, row);
        }
        bringFrameToForeground(hMain);
        hoverOnce();
        if (findReportPopup(app.pid(), title) != nullptr) {
            shown = true;
            break;
        }
        ::Sleep(200);
    }
    std::string windowsDump;
    const bool selectedNow = isRowSelected(hList, row);
    const int rowsNow = listRowCount(hList);
    if (!shown) {
        const std::vector<HWND> wins = topLevelWindows(app.pid(), false);
        for (HWND w : wins) {
            wchar_t t[256] = {0};
            ::GetWindowTextW(w, t, 256);
            windowsDump += toUtf8(t);
            windowsDump += "|";
        }
    }
    INFO("selected=" << selectedNow << " rows=" << rowsNow
         << " windows=" << windowsDump);
    REQUIRE(shown);

    // 2026-12-04: the popup is only valid while the 任务 page is selected.
    // Switching to 日志 must close it and must not let a pending dwell re-open
    // it while the page is hidden.
    clickBottomOption(win, app.pid(), ids::BottomViewLogOptionName);
    ::Sleep(1200);
    REQUIRE(findReportPopup(app.pid(), title) == nullptr);
    ::Sleep(2500);
    REQUIRE(findReportPopup(app.pid(), title) == nullptr);

    // Switching back re-arms nothing: the 2 s dwell must start over.
    clickBottomOption(win, app.pid(), ids::BottomViewTaskOptionName);
    ::Sleep(700);
    REQUIRE(findReportPopup(app.pid(), title) == nullptr);

    // A fresh 2 s dwell on the still-selected row shows it again.
    bool shownAgain = false;
    const DWORD againStart = ::GetTickCount();
    while (static_cast<int>(::GetTickCount() - againStart) < 6000) {
        if (::IsIconic(hMain) || !::IsWindowVisible(hMain)) restoreFrame(hMain);
        if (!isRowSelected(hList, row)) clickRow(hList, row);
        hoverOnce();
        if (findReportPopup(app.pid(), title) != nullptr) {
            shownAgain = true;
            break;
        }
        ::Sleep(200);
    }
    REQUIRE(shownAgain);

    // Any selection change closes the popup immediately.
    const int otherRow = (row == 0) ? 1 : 0;
    if (otherRow < listRowCount(hList)) {
        clickRow(hList, otherRow);
        ::Sleep(400);
        REQUIRE(findReportPopup(app.pid(), title) == nullptr);
    }

    deleteReportsForParent(parentId);
}
