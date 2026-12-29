// tests/ui/TestProxyDragDrop.cpp — 代理列表多选拖拽移动至其它订阅
// (Spec 2026-12-28-Spec-ProxyListDragDrop-v1.1, AC-1/AC-2/AC-8/AC-9/AC-11)
//
// Isolation: own sandbox test/ui-sandbox-proxydragdrop seeded from
// Paths::sandboxDb() (the shared sandbox is never mutated).
//
// Automated coverage: a real mouse drag (SendInput) from the proxy DataView to
// a subscription DataView row exercises the full OLE IDropTarget -> OnData ->
// MoveProxiesToSubEvent -> MainFrame::onMoveProxiesToSub -> SQLite write ->
// UI refresh path. Assertions cover DB Subid persistence, status-bar notices
// (DraggingProxies / MoveSuccess / MoveNone), proxy-list row removal and the
// subscription proxy-count refresh (All / source / target) read through the
// DataView MSAA row descriptions. OLE hover feedback (row highlight, hint
// texts, auto-scroll, external-text refusal, busy no-highlight/dialog) is a
// manual acceptance item in docs/plans/project-plans-tracker.md because the
// OLE IDropTarget visual gesture is not stable under cross-process UIA.

#include <catch2/catch_test_macros.hpp>

#include <windows.h>
#include <oleacc.h>
#include <sqlite3.h>

#include <algorithm>
#include <fstream>
#include <string>
#include <vector>

#include "framework/Application.h"
#include "framework/Text.h"
#include "framework/WindowInfo.h"
#include "UIIds.h"

using namespace uitest;

namespace {

constexpr int kUiWaitMs = 30000;

// ---------------------------------------------------------------------------
// Sandbox setup (own copy of the shared seed DB + deterministic rows)
// ---------------------------------------------------------------------------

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

std::wstring dragSandboxDir() {
    return Paths::root() + L"\\test\\ui-sandbox-proxydragdrop";
}

std::wstring dragSandboxDb() {
    return dragSandboxDir() + L"\\ui-test.db";
}

// Seeds two subscriptions (DragSource id 1001, DragTarget id 1002) and two
// proxies (drag_proxy_1/2). proxyOneSubId selects which subscription owns
// drag_proxy_1 (default 1001 = DragSource); drag_proxy_2 always starts in 1001.
bool seedDragDatabase(const std::wstring& dbPath, const std::string& proxyOneSubId) {
    sqlite3* db = nullptr;
    const std::string utf8Path = toUtf8(dbPath);
    if (sqlite3_open_v2(utf8Path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (db != nullptr) sqlite3_close(db);
        return false;
    }
    const std::string sql =
        "DELETE FROM ProfileExItem;"
        "DELETE FROM ProfileItem;"
        "DELETE FROM SubItem;"
        "INSERT INTO SubItem (Id, Remarks, Url, Enabled, Sort, UpdateTime, AutoUpdateInterval) "
        "VALUES ('1001','DragSource','',1,1,0,720);"
        "INSERT INTO SubItem (Id, Remarks, Url, Enabled, Sort, UpdateTime, AutoUpdateInterval) "
        "VALUES ('1002','DragTarget','',1,2,0,720);"
        "INSERT INTO ProfileItem (IndexId, ConfigType, ConfigVersion, Address, Port, Remarks, Subid, IsSub) "
        "VALUES ('drag_proxy_1',0,0,'10.0.0.1',1080,'DragProxy1','" + proxyOneSubId + "',0);"
        "INSERT INTO ProfileItem (IndexId, ConfigType, ConfigVersion, Address, Port, Remarks, Subid, IsSub) "
        "VALUES ('drag_proxy_2',0,0,'10.0.0.2',1080,'DragProxy2','1001',0);";
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err);
    if (err != nullptr) sqlite3_free(err);
    sqlite3_close(db);
    return rc == SQLITE_OK;
}

std::wstring prepareDragSandbox(const std::string& proxyOneSubId) {
    const std::wstring dir = dragSandboxDir();
    ::CreateDirectoryW(dir.c_str(), nullptr);

    const std::wstring targetDb = dragSandboxDb();
    if (!::CopyFileW(Paths::sandboxDb().c_str(), targetDb.c_str(), FALSE)) {
        return std::wstring();
    }
    if (!seedDragDatabase(targetDb, proxyOneSubId)) {
        return std::wstring();
    }

    std::string json;
    if (!readWholeFile(Paths::sandboxConfig(), &json)) return std::wstring();
    replaceAll(&json, "test/ui-sandbox/ui-test.db",
               "test/ui-sandbox-proxydragdrop/ui-test.db");
    const std::wstring configPath = dir + L"\\config.json";
    if (!writeWholeFile(configPath, json)) return std::wstring();
    return configPath;
}

bool queryProxySubId(const std::wstring& dbPath, const std::string& indexId,
                     std::string* subIdOut) {
    sqlite3* db = nullptr;
    const std::string utf8Path = toUtf8(dbPath);
    if (sqlite3_open_v2(utf8Path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db != nullptr) sqlite3_close(db);
        return false;
    }
    sqlite3_busy_timeout(db, 1000);
    sqlite3_stmt* stmt = nullptr;
    bool ok = false;
    if (sqlite3_prepare_v2(db, "SELECT Subid FROM ProfileItem WHERE IndexId = ?;", -1,
                           &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, indexId.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const unsigned char* text = sqlite3_column_text(stmt, 0);
            if (text != nullptr) {
                *subIdOut = reinterpret_cast<const char*>(text);
                ok = true;
            }
        }
    }
    if (stmt != nullptr) sqlite3_finalize(stmt);
    sqlite3_close(db);
    return ok;
}

bool waitForProxySubId(const std::wstring& dbPath, const std::string& indexId,
                       const std::string& expected, int timeoutMs) {
    const DWORD start = ::GetTickCount();
    for (;;) {
        std::string current;
        if (queryProxySubId(dbPath, indexId, &current) && current == expected) {
            return true;
        }
        if (static_cast<int>(::GetTickCount() - start) >= timeoutMs) return false;
        ::Sleep(100);
    }
}

// ---------------------------------------------------------------------------
// Win32 window helpers
// ---------------------------------------------------------------------------

struct ChildWindowQuery {
    std::wstring className;
    std::vector<HWND> found;
};

std::vector<HWND> childWindowsByClass(HWND parent, const std::wstring& className) {
    ChildWindowQuery query;
    query.className = className;
    ::EnumChildWindows(parent, [](HWND hwnd, LPARAM lp) -> BOOL {
        ChildWindowQuery* q = reinterpret_cast<ChildWindowQuery*>(lp);
        wchar_t cls[256] = {0};
        if (::GetClassNameW(hwnd, cls, 256) == 0) return TRUE;
        if (q->className == cls) {
            q->found.push_back(hwnd);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&query));
    return query.found;
}

std::vector<HWND> dataViewMainWindows(HWND hMain) {
    std::vector<HWND> exact = childWindowsByClass(hMain, ids::DataViewInnerClass);
    if (exact.empty()) {
        // Fallback: any child whose class name contains "wxDataView".
        struct LooseQuery {
            std::vector<HWND> found;
        } loose;
        ::EnumChildWindows(hMain, [](HWND hwnd, LPARAM lp) -> BOOL {
            LooseQuery* q = reinterpret_cast<LooseQuery*>(lp);
            wchar_t cls[256] = {0};
            if (::GetClassNameW(hwnd, cls, 256) == 0) return TRUE;
            if (std::wstring(cls).find(L"wxDataView") != std::wstring::npos) {
                q->found.push_back(hwnd);
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&loose));
        exact = loose.found;
    }
    std::sort(exact.begin(), exact.end(), [](HWND a, HWND b) {
        RECT ra = {0, 0, 0, 0};
        RECT rb = {0, 0, 0, 0};
        ::GetWindowRect(a, &ra);
        ::GetWindowRect(b, &rb);
        return ra.top < rb.top;
    });
    return exact;
}

HWND findStatusBar(HWND hMain) {
    const std::vector<HWND> found = childWindowsByClass(hMain, ids::StatusBarClassName);
    return found.empty() ? nullptr : found.front();
}

void bringFrameToForeground(HWND hMain) {
    if (hMain == nullptr) return;
    ::ShowWindow(hMain, SW_RESTORE);
    const HWND foreground = ::GetForegroundWindow();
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
    ::Sleep(150);
}

void ensureForeground(HWND hMain) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        const HWND foreground = ::GetForegroundWindow();
        if (foreground != nullptr &&
            ::GetAncestor(foreground, GA_ROOT) == hMain) {
            return;
        }
        bringFrameToForeground(hMain);
        ::SwitchToThisWindow(hMain, TRUE);
        ::Sleep(150);
    }
}

// ---------------------------------------------------------------------------
// MSAA row/sidebar readers (wxDataViewCtrlAccessible exposes one MSAA child
// per visible row: Name = first textual column, Description = all columns,
// accLocation = full row rect in screen pixels).
// ---------------------------------------------------------------------------

std::wstring bstrToString(BSTR b) {
    if (b == nullptr) return std::wstring();
    std::wstring result(b, ::SysStringLen(b));
    ::SysFreeString(b);
    return result;
}

IAccessible* openClientAccessible(HWND hwnd) {
    if (hwnd == nullptr) return nullptr;
    IAccessible* acc = nullptr;
    const HRESULT hr = ::AccessibleObjectFromWindow(
        hwnd, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
        reinterpret_cast<void**>(&acc));
    if (FAILED(hr)) return nullptr;
    return acc;
}

struct MsaaRow {
    std::wstring name;
    std::wstring description;
    RECT rect = {0, 0, 0, 0};
    bool valid = false;
};

long accChildCount(IAccessible* acc) {
    if (acc == nullptr) return 0;
    long count = 0;
    if (FAILED(acc->get_accChildCount(&count))) return 0;
    return count;
}

MsaaRow readAccChild(IAccessible* acc, long childId) {
    MsaaRow row;
    if (acc == nullptr) return row;
    VARIANT v;
    ::VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = childId;

    BSTR b = nullptr;
    if (SUCCEEDED(acc->get_accName(v, &b)) && b != nullptr) {
        row.name = bstrToString(b);
    }
    b = nullptr;
    if (SUCCEEDED(acc->get_accDescription(v, &b)) && b != nullptr) {
        row.description = bstrToString(b);
    }
    long x = 0, y = 0, w = 0, h = 0;
    if (SUCCEEDED(acc->accLocation(&x, &y, &w, &h, v)) && w > 0 && h > 0) {
        row.rect.left = x;
        row.rect.top = y;
        row.rect.right = x + w;
        row.rect.bottom = y + h;
        row.valid = true;
    }
    return row;
}

bool isAccChildSelected(IAccessible* acc, long childId) {
    if (acc == nullptr) return false;
    VARIANT v;
    ::VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = childId;
    VARIANT state;
    ::VariantInit(&state);
    if (FAILED(acc->get_accState(v, &state))) return false;
    const long flags = (state.vt == VT_I4) ? state.lVal : 0;
    return (flags & STATE_SYSTEM_SELECTED) != 0;
}

IAccessible* openListViewAccessible(HWND mainViewHwnd) {
    const HWND parent = ::GetParent(mainViewHwnd);
    if (parent != nullptr) {
        IAccessible* acc = openClientAccessible(parent);
        if (acc != nullptr) {
            if (accChildCount(acc) > 0) return acc;
            acc->Release();
        }
    }
    return openClientAccessible(mainViewHwnd);
}

// Programmatic multi-selection through the DataView MSAA Select method
// (deterministic replacement for Ctrl+click; still exercises the real
// GetSelections() drag-source path).
bool accSelectRow(HWND mainViewHwnd, long childId, long flags) {
    IAccessible* acc = openListViewAccessible(mainViewHwnd);
    if (acc == nullptr) return false;
    VARIANT v;
    ::VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = childId;
    const HRESULT hr = acc->accSelect(flags, v);
    acc->Release();
    return SUCCEEDED(hr);
}

bool waitForSelectionState(HWND mainViewHwnd, long childId, bool expected,
                           int timeoutMs) {
    const DWORD start = ::GetTickCount();
    for (;;) {
        IAccessible* acc = openListViewAccessible(mainViewHwnd);
        if (acc != nullptr) {
            const bool selected = isAccChildSelected(acc, childId);
            acc->Release();
            if (selected == expected) return true;
        }
        if (static_cast<int>(::GetTickCount() - start) >= timeoutMs) return false;
        ::Sleep(100);
    }
}

MsaaRow waitRowContaining(HWND mainViewHwnd, const std::wstring& needle,
                          int timeoutMs, long* childIdOut) {
    const DWORD start = ::GetTickCount();
    for (;;) {
        IAccessible* acc = openListViewAccessible(mainViewHwnd);
        if (acc != nullptr) {
            const long count = accChildCount(acc);
            for (long i = 1; i <= count; ++i) {
                MsaaRow row = readAccChild(acc, i);
                if (row.valid &&
                    row.description.find(needle) != std::wstring::npos) {
                    acc->Release();
                    if (childIdOut != nullptr) *childIdOut = i;
                    return row;
                }
            }
            acc->Release();
        }
        if (static_cast<int>(::GetTickCount() - start) >= timeoutMs) break;
        ::Sleep(150);
    }
    return MsaaRow();
}

bool waitRowCount(HWND mainViewHwnd, long expectedCount, int timeoutMs) {
    const DWORD start = ::GetTickCount();
    for (;;) {
        IAccessible* acc = openListViewAccessible(mainViewHwnd);
        if (acc != nullptr) {
            const long count = accChildCount(acc);
            acc->Release();
            if (count == expectedCount) return true;
        }
        if (static_cast<int>(::GetTickCount() - start) >= timeoutMs) return false;
        ::Sleep(150);
    }
}

bool waitRowGone(HWND mainViewHwnd, const std::wstring& needle, int timeoutMs) {
    const DWORD start = ::GetTickCount();
    for (;;) {
        bool present = false;
        IAccessible* acc = openListViewAccessible(mainViewHwnd);
        if (acc != nullptr) {
            const long count = accChildCount(acc);
            for (long i = 1; i <= count; ++i) {
                MsaaRow row = readAccChild(acc, i);
                if (row.valid && row.description.find(needle) != std::wstring::npos) {
                    present = true;
                    break;
                }
            }
            acc->Release();
        }
        if (!present) return true;
        if (static_cast<int>(::GetTickCount() - start) >= timeoutMs) return false;
        ::Sleep(150);
    }
}

// Read a "Title: value" field out of a subscription row description.
std::wstring descriptionField(const std::wstring& description,
                              const std::wstring& title) {
    const std::wstring needle = title + L": ";
    const std::size_t pos = description.find(needle);
    if (pos == std::wstring::npos) return std::wstring();
    const std::size_t valueStart = pos + needle.size();
    std::size_t valueEnd = description.find(L',', valueStart);
    if (valueEnd == std::wstring::npos) valueEnd = description.size();
    return description.substr(valueStart, valueEnd - valueStart);
}

bool waitSubRowField(HWND subViewHwnd, long childId, const std::wstring& expected,
                     int timeoutMs, std::wstring* observed) {
    const DWORD start = ::GetTickCount();
    for (;;) {
        IAccessible* acc = openListViewAccessible(subViewHwnd);
        if (acc != nullptr) {
            MsaaRow row = readAccChild(acc, childId);
            acc->Release();
            if (row.valid) {
                const std::wstring value =
                    descriptionField(row.description, ids::SubscriptionTotalColumnTitle);
                if (observed != nullptr) *observed = value;
                if (value == expected) return true;
            }
        }
        if (static_cast<int>(::GetTickCount() - start) >= timeoutMs) return false;
        ::Sleep(150);
    }
}

// Native status bar MSAA exposes each status field as a child whose Name is
// that field's text.
std::wstring readStatusBarText(HWND hStatus) {
    IAccessible* acc = openClientAccessible(hStatus);
    if (acc == nullptr) return std::wstring();
    std::wstring joined;
    const long count = accChildCount(acc);
    for (long i = 1; i <= count; ++i) {
        VARIANT v;
        ::VariantInit(&v);
        v.vt = VT_I4;
        v.lVal = i;
        BSTR b = nullptr;
        if (SUCCEEDED(acc->get_accName(v, &b)) && b != nullptr) {
            const std::wstring part = bstrToString(b);
            if (!part.empty()) {
                if (!joined.empty()) joined += L" | ";
                joined += part;
            }
        }
    }
    acc->Release();
    return joined;
}

std::wstring waitStatusContaining(HWND hStatus, const std::wstring& needle,
                                  int timeoutMs) {
    const DWORD start = ::GetTickCount();
    std::wstring text;
    for (;;) {
        text = readStatusBarText(hStatus);
        if (text.find(needle) != std::wstring::npos) return text;
        if (static_cast<int>(::GetTickCount() - start) >= timeoutMs) return text;
        ::Sleep(100);
    }
}

// ---------------------------------------------------------------------------
// Real mouse/keyboard input helpers (SendInput)
// ---------------------------------------------------------------------------

void sendMouseButton(DWORD flags) {
    INPUT in;
    ::ZeroMemory(&in, sizeof(in));
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flags;
    ::SendInput(1, &in, sizeof(INPUT));
}

void sendKey(WORD vk, bool down) {
    INPUT in;
    ::ZeroMemory(&in, sizeof(in));
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    ::SendInput(1, &in, sizeof(INPUT));
}

void moveMouseTo(int x, int y) {
    const int vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 1 || vh <= 1) return;
    INPUT in;
    ::ZeroMemory(&in, sizeof(in));
    in.type = INPUT_MOUSE;
    in.mi.dx = static_cast<LONG>(
        (static_cast<long long>(x - vx) * 65535LL + (vw - 1) / 2) / (vw - 1));
    in.mi.dy = static_cast<LONG>(
        (static_cast<long long>(y - vy) * 65535LL + (vh - 1) / 2) / (vh - 1));
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    ::SendInput(1, &in, sizeof(INPUT));
}

void clickRowAt(const RECT& rowRect, bool withCtrl) {
    const int x = rowRect.left + 80;
    const int y = (rowRect.top + rowRect.bottom) / 2;
    ::SetCursorPos(x, y);
    ::Sleep(120);
    moveMouseTo(x, y);
    ::Sleep(80);
    if (withCtrl) {
        sendKey(VK_CONTROL, true);
        ::Sleep(60);
    }
    sendMouseButton(MOUSEEVENTF_LEFTDOWN);
    ::Sleep(50);
    sendMouseButton(MOUSEEVENTF_LEFTUP);
    ::Sleep(80);
    if (withCtrl) {
        sendKey(VK_CONTROL, false);
        ::Sleep(60);
    }
    ::Sleep(200);
}

void performRowDrag(const RECT& srcRow, const RECT& dstRow, HWND hStatus,
                    std::wstring* statusDuringDrag) {
    const int sx = srcRow.left + 80;
    const int sy = (srcRow.top + srcRow.bottom) / 2;
    const int dx = dstRow.left + 80;
    const int dy = (dstRow.top + dstRow.bottom) / 2;

    ::SetCursorPos(sx, sy);
    ::Sleep(150);
    moveMouseTo(sx, sy);
    ::Sleep(80);
    sendMouseButton(MOUSEEVENTF_LEFTDOWN);
    ::Sleep(60);

    const int steps = 14;
    for (int i = 1; i <= steps; ++i) {
        const int x = sx + (dx - sx) * i / steps;
        const int y = sy + (dy - sy) * i / steps;
        moveMouseTo(x, y);
        ::Sleep(35);
        if (statusDuringDrag != nullptr && i == 6 && hStatus != nullptr) {
            for (int poll = 0; poll < 20; ++poll) {
                *statusDuringDrag = readStatusBarText(hStatus);
                if (statusDuringDrag->find(ids::StatusDraggingPrefix) !=
                    std::wstring::npos) {
                    break;
                }
                ::Sleep(50);
            }
        }
    }

    // Hover inside the target row with a tiny jiggle so OLE emits DragOver.
    moveMouseTo(dx + 3, dy);
    ::Sleep(150);
    moveMouseTo(dx, dy + 1);
    ::Sleep(200);
    sendMouseButton(MOUSEEVENTF_LEFTUP);
    ::Sleep(100);
}

} // namespace

// ---------------------------------------------------------------------------
// Single-select drag: proxy row -> DragTarget row
// ---------------------------------------------------------------------------
TEST_CASE("Single proxy drag moves to target subscription and refreshes lists",
          "[proxydragdrop]") {
    const std::wstring configPath = prepareDragSandbox("1001");
    REQUIRE_FALSE(configPath.empty());

    AppProcess app;
    REQUIRE(app.start(Paths::exePath(), configPath));
    REQUIRE(app.waitForMainWindow(kUiWaitMs));
    setUiTargetPid(app.pid());
    const HWND hMain = app.mainWindow();
    bringFrameToForeground(hMain);

    const std::vector<HWND> views = dataViewMainWindows(hMain);
    REQUIRE(views.size() >= 2u);
    const HWND subView = views[0];
    const HWND proxyView = views[1];
    const HWND hStatus = findStatusBar(hMain);
    REQUIRE(hStatus != nullptr);

    long targetRowId = 0;
    const MsaaRow targetRow = waitRowContaining(
        subView, ids::DragTestTargetSubName, kUiWaitMs, &targetRowId);
    REQUIRE(targetRow.valid);

    long sourceRowId = 0;
    const MsaaRow sourceRow = waitRowContaining(
        proxyView, ids::DragTestProxyOneId, kUiWaitMs, &sourceRowId);
    REQUIRE(sourceRow.valid);

    // Initial counts: All = 2, DragSource = 2, DragTarget = 0.
    {
        IAccessible* acc = openListViewAccessible(subView);
        REQUIRE(acc != nullptr);
        REQUIRE(accChildCount(acc) == 3);
        const MsaaRow allRow = readAccChild(acc, 1);
        const MsaaRow srcRow = readAccChild(acc, 2);
        const MsaaRow dstRow = readAccChild(acc, 3);
        CHECK(descriptionField(allRow.description,
                               ids::SubscriptionTotalColumnTitle) == L"2");
        CHECK(descriptionField(srcRow.description,
                               ids::SubscriptionTotalColumnTitle) == L"2");
        CHECK(descriptionField(dstRow.description,
                               ids::SubscriptionTotalColumnTitle) == L"0");
        acc->Release();
        (void)allRow;
    }

    ::Sleep(600);
    ensureForeground(hMain);
    performRowDrag(sourceRow.rect, targetRow.rect, nullptr, nullptr);

    REQUIRE(waitForProxySubId(dragSandboxDb(), "drag_proxy_1", "1002", kUiWaitMs));
    const std::wstring status =
        waitStatusContaining(hStatus, ids::StatusMoveSuccessPrefix, kUiWaitMs);
    INFO("status bar: " << toUtf8(status));
    REQUIRE(status.find(ids::StatusMoveSuccessPrefix) != std::wstring::npos);
    REQUIRE(status.find(ids::DragTestTargetSubName) != std::wstring::npos);

    // The proxy list is still filtered to DragSource: the moved row disappears.
    REQUIRE(waitRowGone(proxyView, ids::DragTestProxyOneId, kUiWaitMs));
    REQUIRE(waitRowCount(proxyView, 1, kUiWaitMs));
    const MsaaRow remaining =
        waitRowContaining(proxyView, ids::DragTestProxyTwoId, kUiWaitMs, nullptr);
    REQUIRE(remaining.valid);

    // Async subscription refresh: All stays 2, DragSource 2 -> 1, DragTarget 0 -> 1.
    std::wstring observed;
    REQUIRE(waitSubRowField(subView, 2, L"1", kUiWaitMs, &observed));
    REQUIRE(waitSubRowField(subView, 3, L"1", kUiWaitMs, &observed));
    REQUIRE(waitSubRowField(subView, 1, L"2", kUiWaitMs, &observed));

    REQUIRE(app.running());
}

// ---------------------------------------------------------------------------
// Multi-select drag: Ctrl-click both rows, drag one -> both move + count notice
// ---------------------------------------------------------------------------
TEST_CASE("Multi-select drag shows count notice and moves every selected proxy",
          "[proxydragdrop]") {
    const std::wstring configPath = prepareDragSandbox("1001");
    REQUIRE_FALSE(configPath.empty());

    AppProcess app;
    REQUIRE(app.start(Paths::exePath(), configPath));
    REQUIRE(app.waitForMainWindow(kUiWaitMs));
    setUiTargetPid(app.pid());
    const HWND hMain = app.mainWindow();
    bringFrameToForeground(hMain);

    const std::vector<HWND> views = dataViewMainWindows(hMain);
    REQUIRE(views.size() >= 2u);
    const HWND subView = views[0];
    const HWND proxyView = views[1];
    const HWND hStatus = findStatusBar(hMain);
    REQUIRE(hStatus != nullptr);

    long row1Id = 0;
    long row2Id = 0;
    const MsaaRow row1 = waitRowContaining(
        proxyView, ids::DragTestProxyOneId, kUiWaitMs, &row1Id);
    REQUIRE(row1.valid);
    const MsaaRow row2 = waitRowContaining(
        proxyView, ids::DragTestProxyTwoId, kUiWaitMs, &row2Id);
    REQUIRE(row2.valid);

    long targetRowId = 0;
    const MsaaRow targetRow = waitRowContaining(
        subView, ids::DragTestTargetSubName, kUiWaitMs, &targetRowId);
    REQUIRE(targetRow.valid);

    // Let the startup selection settle (the double-click emulation treats a
    // second selection of the same item within GetDoubleClickTime() as an
    // activation), then select row 1 and Ctrl-click row 2.
    ::Sleep(800);
    ensureForeground(hMain);
    accSelectRow(proxyView, row1Id, SELFLAG_TAKESELECTION | SELFLAG_TAKEFOCUS);
    bool bothSelected = waitForSelectionState(proxyView, row1Id, true, 1500);
    if (bothSelected) {
        accSelectRow(proxyView, row2Id, SELFLAG_ADDSELECTION);
        bothSelected = waitForSelectionState(proxyView, row2Id, true, 1500) &&
                       waitForSelectionState(proxyView, row1Id, true, 1500);
    }
    if (!bothSelected) {
        // Fallback: real Ctrl-click on the second row.
        if (!waitForSelectionState(proxyView, row1Id, true, 500)) {
            clickRowAt(row1.rect, false);
        }
        bothSelected = waitForSelectionState(proxyView, row1Id, true, 3000);
        for (int attempt = 0; attempt < 3 && !bothSelected; ++attempt) {
            clickRowAt(row2.rect, true);
            bothSelected = waitForSelectionState(proxyView, row2Id, true, 1500) &&
                           waitForSelectionState(proxyView, row1Id, true, 1500);
        }
    }
    REQUIRE(bothSelected);

    std::wstring statusDuringDrag;
    ensureForeground(hMain);
    performRowDrag(row1.rect, targetRow.rect, hStatus, &statusDuringDrag);
    INFO("status during drag: " << toUtf8(statusDuringDrag));
    REQUIRE(statusDuringDrag.find(ids::StatusDraggingPrefix) != std::wstring::npos);
    REQUIRE(statusDuringDrag.find(L"2") != std::wstring::npos);

    REQUIRE(waitForProxySubId(dragSandboxDb(), "drag_proxy_1", "1002", kUiWaitMs));
    REQUIRE(waitForProxySubId(dragSandboxDb(), "drag_proxy_2", "1002", kUiWaitMs));

    const std::wstring status =
        waitStatusContaining(hStatus, ids::StatusMoveSuccessPrefix, kUiWaitMs);
    INFO("status after drop: " << toUtf8(status));
    REQUIRE(status.find(ids::StatusMoveSuccessPrefix) != std::wstring::npos);
    REQUIRE(status.find(L"2") != std::wstring::npos);
    REQUIRE(status.find(ids::DragTestTargetSubName) != std::wstring::npos);

    // The DragSource view is now empty; both proxies moved.
    REQUIRE(waitRowCount(proxyView, 0, kUiWaitMs));

    // Counts: All = 2, DragSource = 0, DragTarget = 2.
    std::wstring observed;
    REQUIRE(waitSubRowField(subView, 2, L"0", kUiWaitMs, &observed));
    REQUIRE(waitSubRowField(subView, 3, L"2", kUiWaitMs, &observed));
    REQUIRE(waitSubRowField(subView, 1, L"2", kUiWaitMs, &observed));

    REQUIRE(app.running());
}

// ---------------------------------------------------------------------------
// MoveNone: drag a proxy already owned by the target subscription
// ---------------------------------------------------------------------------
TEST_CASE("Dragging a proxy already in the target reports nothing moved",
          "[proxydragdrop]") {
    // drag_proxy_1 starts in DragTarget (1002); drag_proxy_2 stays in DragSource.
    const std::wstring configPath = prepareDragSandbox("1002");
    REQUIRE_FALSE(configPath.empty());

    AppProcess app;
    REQUIRE(app.start(Paths::exePath(), configPath));
    REQUIRE(app.waitForMainWindow(kUiWaitMs));
    setUiTargetPid(app.pid());
    const HWND hMain = app.mainWindow();
    bringFrameToForeground(hMain);

    const std::vector<HWND> views = dataViewMainWindows(hMain);
    REQUIRE(views.size() >= 2u);
    const HWND subView = views[0];
    const HWND proxyView = views[1];
    const HWND hStatus = findStatusBar(hMain);
    REQUIRE(hStatus != nullptr);

    long targetRowId = 0;
    const MsaaRow targetRow = waitRowContaining(
        subView, ids::DragTestTargetSubName, kUiWaitMs, &targetRowId);
    REQUIRE(targetRow.valid);

    // Initial subscription is DragSource -> only drag_proxy_2 is visible.
    REQUIRE(waitRowCount(proxyView, 1, kUiWaitMs));
    const MsaaRow otherRow = waitRowContaining(
        proxyView, ids::DragTestProxyTwoId, kUiWaitMs, nullptr);
    REQUIRE(otherRow.valid);

    ::Sleep(600);
    ensureForeground(hMain);
    // Select DragTarget in the subscription list: proxy list switches to it.
    clickRowAt(targetRow.rect, false);
    ::Sleep(300);
    REQUIRE(waitRowContaining(proxyView, ids::DragTestProxyOneId, kUiWaitMs, nullptr).valid);
    REQUIRE(waitRowCount(proxyView, 1, kUiWaitMs));
    long targetProxyRowId = 0;
    const MsaaRow targetProxyRow = waitRowContaining(
        proxyView, ids::DragTestProxyOneId, kUiWaitMs, &targetProxyRowId);
    REQUIRE(targetProxyRow.valid);

    ensureForeground(hMain);
    performRowDrag(targetProxyRow.rect, targetRow.rect, nullptr, nullptr);

    const std::wstring status =
        waitStatusContaining(hStatus, ids::StatusMoveNonePrefix, kUiWaitMs);
    INFO("status bar: " << toUtf8(status));
    REQUIRE(status.find(ids::StatusMoveNonePrefix) != std::wstring::npos);

    // Persisted ownership is unchanged and both proxies remain in place.
    std::string subId;
    REQUIRE(queryProxySubId(dragSandboxDb(), "drag_proxy_1", &subId));
    REQUIRE(subId == "1002");

    std::wstring observed;
    REQUIRE(waitSubRowField(subView, 2, L"1", kUiWaitMs, &observed));  // DragSource
    REQUIRE(waitSubRowField(subView, 3, L"1", kUiWaitMs, &observed));  // DragTarget
    REQUIRE(waitSubRowField(subView, 1, L"2", kUiWaitMs, &observed));  // All

    REQUIRE(app.running());
}
