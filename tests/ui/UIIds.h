// tests/ui/UIIds.h - pinned UI identifiers for the wxWidgets main window.
//
// All values pinned from the LIVE [dumptree] control-tree dump (Task 6,
// 2026-08-24, sandbox DB ui-test.db). Layout fact: the main frame has NO
// notebook tabs - it is a vertical splitter (top = subscription DataView,
// bottom = proxy-result DataView), a shared bottom view area below (single-
// choice 监控 radio: 任务 / 任务进度 / 日志, one visible page at a time,
// the rest hidden; default 任务 since v1.2.5) and a menu bar
// (文件 / 代理 / 任务 / 设置 / 帮助).
#pragma once

namespace uitest {
namespace ids {

// Main frame window (live dump: type=50032 class="wxWindowNR")
inline const wchar_t* const MainWindowName  = L"validproxy - Proxy Manager";
inline const wchar_t* const MainWindowClass = L"wxWindowNR";

// NOTE: plan assumed notebook tabs; live tree disproved this. The constants
// below are kept only so Task 7 suites can assert their absence / navigate
// via menus instead. Do NOT use them as tab selectors.
inline const wchar_t* const TabProxyList    = L"(no tabs - splitter layout)";
inline const wchar_t* const TabSubscription = L"(no tabs - splitter layout)";
inline const wchar_t* const TabLog          = L"(no tabs - splitter layout)";

// Search box on the proxy list panel (live dump: type=50033 name="searchCtrl"
// wrapping an Edit type=50004)
inline const wchar_t* const SearchCtrlName  = L"searchCtrl";
inline const wchar_t* const SearchCtrlClass = L"wxWindowNR";

// DataView controls share the automation Name "dataviewCtrl"; they are told
// apart by order inside the splitter (first = subscription list, second =
// proxy results). Header columns for disambiguation:
//   subscription list: # / 启用 / 名称 ↕ / 有效 ↕ / 代理数 ↕ / 更新 ↕ / ID ↕
//   proxy result list: Region / Latency ↕ / Health ↕ / Type / Host ↕ ...
inline const wchar_t* const DataViewCtrlName       = L"dataviewCtrl";
inline const wchar_t* const DataViewInnerClass     = L"wxDataView";

// Floating standalone-monitor widget (SetName on the top-level wxFrame).
// The only locator allowed for asserting its presence/absence.
inline const wchar_t* const FloatingWidgetName = L"StandaloneFloatingWidget";
inline const wchar_t* const SubscriptionHeaderName = L"启用";
inline const wchar_t* const ResultHeaderName       = L"Region";

// Log area buttons (live dump: type=50000 class="Button")
inline const wchar_t* const LogClearButtonName = L"清空日志窗口";
inline const wchar_t* const LogStatsButtonName = L"日志统计";
inline const wchar_t* const LogOpenButtonName  = L"打开日志";

// ---------------------------------------------------------------------------
// Bottom view switcher (spec 2026-11-03 v1.2 §5.3, v1.2.5 §13): the bottom
// area is ONE shared window whose visible page is chosen by a wxRadioBox
// captioned 「监控」 (was 「视图」).
// wxMSW renders wxRadioBox as a native group box (static caption 「监控」) with
// one native radio Button child per option, so each option is addressable as a
// UIA element by Name. NOTE: control *ids* (src/ui/UiControlIds.h) are NOT
// shared here — UITests must not include wxWidgets headers; assertions match
// by Name/class only (§5.3).
// ---------------------------------------------------------------------------
inline const wchar_t* const BottomViewRadioName    = L"监控";       // group caption (was 视图, owner 2026-11-05)
// Option order == page index: 0=任务 1=任务进度 2=日志; default 任务.
inline const wchar_t* const BottomViewLogOptionName = L"日志";
inline const wchar_t* const BottomViewTaskOptionName = L"任务";     // NB: also the 任务 menu caption; tests must scope lookups to the bottom area
inline const wchar_t* const BottomViewQueueOptionName = L"任务进度"; // was 测试队列 (owner 2026-11-06)

// TaskMonitorPanel anchors: fixed wxButton labels (UIA Name == label), only
// present while the 任务 page is shown. NB the toolbar's terminate tool is
// named 「终止当前测试」 — different Name, no clash with 「终止当前」.
inline const wchar_t* const TaskCancelCurrentBtnName = L"终止当前";
inline const wchar_t* const TaskCancelAllBtnName     = L"取消全部排队";

// BatchQueuePanel anchors (测试队列 page).
inline const wchar_t* const BatchIdleStatusName = L"无运行中的批量测试";
// The pending-proxy list is a native list view (wxLC_VIRTUAL wxListCtrl).
inline const wchar_t* const ListViewClassName = L"SysListView32";


// Unified monitor panel (StandaloneFloatingWidget Panel mode): pool controls
// moved from the removed StandalonePoolDialog into the floating widget.
// The only locators allowed for asserting the panel's presence / controls.
inline const wchar_t* const MonitorPanelPoolStartBtnName   = L"启动池"; // idle label
inline const wchar_t* const MonitorPanelPoolStopBtnName    = L"停止池"; // running label
inline const wchar_t* const MonitorPanelPoolRefreshBtnName = L"刷新";
// "添加代理" button inside the monitor panel — the entry point that opens the
// AddPoolMemberDialog picker for injecting existing proxies into the pool.
inline const wchar_t* const MonitorPanelPoolAddBtnName     = L"添加代理";
// AddPoolMemberDialog title (the picker opened by 添加代理).
inline const wchar_t* const PoolPickerName                 = L"选择代理";
// Right-click "加入代理池" entry on the proxy list (only shown when the pool
// feature is enabled in config).
inline const wchar_t* const ProxyListAddToPoolMenuName     = L"加入代理池";

// ---------------------------------------------------------------------------
// Menu bar captions (all UI text is Chinese since the i18n pass).
//
// Top-level menus carry a wxWidgets "&" mnemonic prefix, and readNativeMenu()
// preserves it verbatim, so the bar actually reads "&文件" etc. The constants
// below hold the *bare* caption: Menu.h::menuCaptionMatches() skips "&" and
// folds case, so both forms resolve to the same entry.
// ---------------------------------------------------------------------------
inline const wchar_t* const MenuFileCaption     = L"文件";   // bar: "&文件"
inline const wchar_t* const MenuProxyCaption    = L"代理";   // bar: "&代理"
inline const wchar_t* const MenuTaskCaption     = L"任务";   // bar: "&任务"
inline const wchar_t* const MenuSettingsCaption = L"设置";   // bar: "&设置"
inline const wchar_t* const MenuHelpCaption     = L"帮助";   // bar: "&帮助"

// Leaf items. readNativeMenu() splits on the first '\t', so the accelerator
// ("Ctrl+F" etc.) is stored separately in MenuEntry::accelerator.
inline const wchar_t* const MenuImportSubItem    = L"导入订阅链接…";   // 6100 [Ctrl+I]
inline const wchar_t* const MenuImportProxyFileItem = L"从文件导入代理…"; // 6115
inline const wchar_t* const MenuUpdateAllItem    = L"更新全部订阅";     // 6103 [Ctrl+U]
inline const wchar_t* const MenuSyncDbItem       = L"同步数据库…";     // 6101
inline const wchar_t* const MenuExitItem         = L"退出";            // 6102 [Alt+X]

inline const wchar_t* const MenuFindProxyItem    = L"查找首个可用代理"; // 6105 [Ctrl+F]
inline const wchar_t* const MenuFindBestItem     = L"查找最佳代理";     // 6106 [Ctrl+Shift+F]
inline const wchar_t* const MenuDedupItem        = L"移除重复代理";     // 6107
inline const wchar_t* const MenuExportItem       = L"导出分享链接";     // 6108
inline const wchar_t* const MenuGenConfigItem    = L"生成配置…";        // 6109
inline const wchar_t* const MenuStandaloneMonItem = L"独立代理监控…";   // 6114 [Ctrl+M]

inline const wchar_t* const MenuAutoTaskRunItem   = L"执行自动任务";    // 6112 [Ctrl+T]
inline const wchar_t* const MenuAutoTaskResumeItem = L"恢复自动任务";   // 6113
inline const wchar_t* const MenuCancelTaskItem    = L"取消任务";        // 6208

inline const wchar_t* const MenuConfigItem       = L"配置…";           // 6110 [Ctrl+,]
inline const wchar_t* const MenuAboutItem        = L"关于";            // 6111

// ---------------------------------------------------------------------------
// Language menu (Spec 2026-11-18-Spec-BilingualUI-v1.2 §10.2) + cloud sync.
//
// The language menu sits between 设置 and 帮助, so the bar has 6 top-level
// menus in Chinese mode. Its bar caption is bilingual in the CHINESE session
// (a non-Chinese reader must be able to find the entry) and translated in the
// English session; the two radio items are `fixed` in the string table, i.e.
// identical in both sessions. MenuLanguageCaptionEn / MenuCloud*ItemEn are the
// English-session values asserted by test_i18n against the string table (UI
// automation runs in Chinese mode only, D2).
// ---------------------------------------------------------------------------
inline const wchar_t* const MenuLanguageCaption   = L"语言 / Language";
inline const wchar_t* const MenuLanguageCaptionEn = L"Language";
inline const wchar_t* const MenuLanguageZhItem    = L"中文 (Chinese)";
inline const wchar_t* const MenuLanguageEnItem    = L"English (English)";

inline const wchar_t* const MenuCloudPullItem     = L"从云端同步订阅";
inline const wchar_t* const MenuCloudPullItemEn   = L"Sync Subscriptions from Cloud";
inline const wchar_t* const MenuCloudUploadItem   = L"上传配置与订阅到云端";
inline const wchar_t* const MenuCloudUploadItemEn = L"Upload Config and Subscriptions to Cloud";

// ---------------------------------------------------------------------------
// Toolbar button labels (wxAuiToolBar::AddTool label argument).
//
// IMPORTANT: these are NOT UIA locators. wxAuiToolBar draws its tools itself —
// it is a plain wxWindowNR (not a native wToolbarWindow32) and exposes no child
// HWNDs or UIA elements, so a [dumptree] walk of the main frame yields only the
// single toolbar node `type=Custom name="control" class="wxWindowNR"` with an
// empty child list. Per the ui-automation-test Iron Law 1 ("never guess a Name /
// ClassName") no measurable locator can exist for an individual tool, and
// fabricating one would violate the law. The constants below are therefore the
// single source of truth for these label strings, so reviewers and any future
// screenshot/diff tooling read them from one place instead of re-deriving them.
// ---------------------------------------------------------------------------
inline const wchar_t* const ToolBarRegionLabel = L"解析地区"; // ID_TOOL_REGION
inline const wchar_t* const ToolBarTestLabel     = L"批量测试";   // ID_TOOL_TEST
inline const wchar_t* const ToolBarCancelLabel   = L"终止当前测试"; // ID_TOOL_CANCEL
inline const wchar_t* const ToolBarDedupLabel    = L"清洗";      // ID_TOOL_DEDUP
inline const wchar_t* const ToolBarImportLabel   = L"添加订阅";   // ID_TOOL_IMPORT
inline const wchar_t* const ToolBarStandaloneMonLabel = L"悬浮窗"; // ID_TOOL_STANDALONE_MON

// Unchanged toolbar labels, kept here so the whole bar is readable in one place.
inline const wchar_t* const ToolBarUpdateAllLabel = L"更新";    // ID_TOOL_UPDATE_ALL
inline const wchar_t* const ToolBarSyncLabel      = L"同步";    // ID_TOOL_SYNC
inline const wchar_t* const ToolBarAutoTaskLabel  = L"自动任务"; // ID_TOOL_AUTOTASK
inline const wchar_t* const ToolBarConfigLabel    = L"配置";    // ID_TOOL_CONFIG
inline const wchar_t* const ToolBarDetailLabel    = L"详情";    // ID_TOOL_DETAIL_TOGGLE

// The toolbar host node itself, as measured by [dumptree]. Present so any future
// toolbar-level geometry assertion has a pinned locator.
inline const wchar_t* const ToolBarHostName       = L"control";

// ---------------------------------------------------------------------------
// Task-monitor finished ledger + context menu (spec 2026-11-06 §3.3/§6-V8).
// Status texts are ASCII by design (TaskMonitorPanel renders statusToString,
// FAILED carries a trailing "!"). The context-menu command id is pinned from
// src/ui/UiControlIds.h: ID_TASK_CTX_CLEAR_ALL = wxID_HIGHEST + 1500 with
// wxID_HIGHEST == 6000 (wxWidgets include/wx/defs.h:1921) → 7500.
// ---------------------------------------------------------------------------
inline const wchar_t* const TaskLedgerClearMenuItemName = L"清理全部完成记录";
inline const wchar_t* const TaskStatusCompleted = L"COMPLETED";
inline const wchar_t* const TaskStatusFailed    = L"FAILED!";
inline const wchar_t* const TaskStatusCancelled = L"CANCELLED";
inline const UINT TaskCtxClearAllCmdId = 7500;

// ---------------------------------------------------------------------------
// Proxy list multi-select drag-and-drop to another subscription
// (Spec 2026-12-28-Spec-ProxyListDragDrop-v1.1 / AC-1..AC-10).
// Test data seeded into test/ui-sandbox-proxydragdrop/ui-test.db:
//   SubItem: 1001 DragSource, 1002 DragTarget
//   ProfileItem: drag_proxy_1, drag_proxy_2 (in 1001)
// Subscription list columns: # / 启用 / 名称 ↕ / 有效 ↕ / 代理数 ↕ / 更新 ↕ / ID ↕
// ---------------------------------------------------------------------------
inline const wchar_t* const DragTestSourceSubName = L"DragSource";
inline const wchar_t* const DragTestTargetSubName = L"DragTarget";
inline const wchar_t* const DragTestProxyOneId    = L"drag_proxy_1";
inline const wchar_t* const DragTestProxyTwoId    = L"drag_proxy_2";
inline const wchar_t* const SubscriptionTotalColumnTitle = L"代理数 ↕";
inline const wchar_t* const StatusMoveSuccessPrefix = L"已移动";
inline const wchar_t* const StatusMoveNonePrefix    = L"未移动任何代理";
inline const wchar_t* const StatusDraggingPrefix    = L"将移动";
inline const wchar_t* const StatusBarClassName      = L"msctls_statusbar32";

} // namespace ids
} // namespace uitest
