#include <filesystem>
#include "Subitem.h"
#include "net/WebDavCredentials.h"
#include "net/WebDavClient.h"
#include "service/CloudSyncService.h"
#include "service/UploadGate.h"
#include "MainFrame.h"
#include "ConfigDialog.h"
#include "StandaloneFloatingWidget.h"
#include "LogPanel.h"
#include "ProxyDetailPanel.h"
#include "ProxyListPanel.h"
#include "SubscriptionPanel.h"
#include "TrayIcon.h"
#include "UIApp.h"
#include "AppController.h"
#include "Events.h"
#include "Logger.h"
#include "i18n/I18nWx.h"
#include "Profileitem.h"
#include "RefreshCommands.h"
#include "ToolbarIcons.h"
#include "NetworkMonitor.h"
#include "DatabaseSwitchPolicy.h"
#include "TaskMonitorPanel.h"
#include "BatchQueuePanel.h"
#include "UiControlIds.h"
#include "version.h"
#include "config/ConfigPathResolver.h"
#include "config/ActiveConfigPath.h"
#include "platform/SingleInstance.h"

#include <wx/sizer.h>
#include <wx/splitter.h>
#include <wx/aui/auibook.h>
#include <wx/aui/auibar.h>
#include <wx/treectrl.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/artprov.h>
#include <wx/stdpaths.h>
#include <wx/srchctrl.h>
#include <wx/file.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <shellapi.h>
#include <thread>
#include <fstream>
#include <algorithm>
#include <set>

// -------------------------------------------------------------------
//  Menu / Tool identifiers
// -------------------------------------------------------------------
enum {
    ID_MENU_IMPORT_SUB    = wxID_HIGHEST + 100,
    ID_MENU_IMPORT_PROXY_FILE = wxID_HIGHEST + 115,
    ID_MENU_SYNC_DB       = wxID_HIGHEST + 101,
    ID_MENU_CLOUD_PULL   = wxID_HIGHEST + 191,
    ID_MENU_CLOUD_PUSH   = wxID_HIGHEST + 192,
    ID_MENU_LANGUAGE_ZH  = wxID_HIGHEST + 193,
    ID_MENU_LANGUAGE_EN  = wxID_HIGHEST + 194,
    ID_MENU_EXIT          = wxID_HIGHEST + 102,
    ID_MENU_UPDATE_ALL    = wxID_HIGHEST + 103,

    ID_MENU_FIND_PROXY    = wxID_HIGHEST + 105,
    ID_MENU_FIND_BEST     = wxID_HIGHEST + 106,
    ID_MENU_DEDUP         = wxID_HIGHEST + 107,
    ID_MENU_EXPORT        = wxID_HIGHEST + 108,
    ID_MENU_GEN_CONFIG    = wxID_HIGHEST + 109,
    ID_MENU_CONFIG        = wxID_HIGHEST + 110,
    ID_MENU_ABOUT         = wxID_HIGHEST + 111,
    ID_MENU_AUTOTASK_RUN  = wxID_HIGHEST + 112,
    ID_MENU_AUTOTASK_RESUME = wxID_HIGHEST + 113,
    ID_MENU_STANDALONE_MON  = wxID_HIGHEST + 114,
    ID_TOOL_UPDATE_ALL    = wxID_HIGHEST + 200,
    ID_TOOL_TEST          = wxID_HIGHEST + 201,
    // ID_TOOL_FIND (+202) retired 2026-11-11 with the toolbar 「最佳代理」 button
    ID_TOOL_DEDUP         = wxID_HIGHEST + 203,
    ID_TOOL_IMPORT        = wxID_HIGHEST + 204,
    ID_TOOL_CONFIG        = wxID_HIGHEST + 205,
    ID_TOOL_CANCEL        = wxID_HIGHEST + 208,
    ID_TOOL_SYNC          = wxID_HIGHEST + 209,
    ID_TOOL_AUTOTASK      = wxID_HIGHEST + 210,
    ID_TOOL_CLEAR         = wxID_HIGHEST + 207,
    ID_SEARCH_BOX         = wxID_HIGHEST + 206,
    ID_SEARCH_TARGET      = wxID_HIGHEST + 300,
    ID_TOOL_DETAIL_TOGGLE = wxID_HIGHEST + 302,
    ID_TOOL_STANDALONE_MON = wxID_HIGHEST + 211,
    ID_TOOL_REGION        = wxID_HIGHEST + 212,

    // Distinct logical IDs for the network/proxy status timers. Each timer
    // must have its own id and each Bind must be constrained to that id,
    // otherwise (both defaulting to wxID_ANY) the most-recently-bound handler
    // consumes every wxTimerEvent and the other handler never runs.
    ID_NETMON_TIMER   = wxID_HIGHEST + 400,
    ID_PROXYMON_TIMER = wxID_HIGHEST + 401,
};

// -------------------------------------------------------------------
wxBEGIN_EVENT_TABLE(MainFrame, wxFrame)
    EVT_CLOSE(MainFrame::onClose)
    EVT_ICONIZE(MainFrame::onIconize)
    EVT_SIZE(MainFrame::onResize)
    EVT_SHOW(MainFrame::onFirstShow)
    // Menu
    EVT_MENU(ID_MENU_IMPORT_SUB,  MainFrame::onMenuImportSub)
    EVT_MENU(ID_MENU_IMPORT_PROXY_FILE, MainFrame::onMenuImportProxyFile)
    EVT_MENU(ID_MENU_SYNC_DB,     MainFrame::onMenuSyncDb)
EVT_MENU(ID_MENU_CLOUD_PULL, MainFrame::onMenuCloudPullSubs)
EVT_MENU(ID_MENU_CLOUD_PUSH, MainFrame::onMenuCloudPush)
    EVT_MENU(ID_MENU_EXIT,        MainFrame::onMenuExit)
    EVT_MENU(ID_MENU_UPDATE_ALL,  MainFrame::onMenuUpdateAll)
    EVT_MENU(ID_MENU_FIND_PROXY,  MainFrame::onMenuFindProxy)
    EVT_MENU(ID_MENU_FIND_BEST,   MainFrame::onMenuFindBest)
    EVT_MENU(ID_MENU_DEDUP,       MainFrame::onMenuDedup)
    EVT_MENU(ID_MENU_EXPORT,      MainFrame::onMenuExportShareLink)
    EVT_MENU(ID_MENU_GEN_CONFIG,  MainFrame::onMenuGenerateConfig)
    EVT_MENU(ID_MENU_CONFIG,      MainFrame::onMenuConfig)
    EVT_MENU(ID_MENU_LANGUAGE_ZH, MainFrame::onMenuLanguage)
    EVT_MENU(ID_MENU_LANGUAGE_EN, MainFrame::onMenuLanguage)
    EVT_MENU(ID_MENU_AUTOTASK_RUN, MainFrame::onMenuAutoTask)
    EVT_MENU(ID_MENU_AUTOTASK_RESUME, MainFrame::onMenuAutoTaskResume)
    EVT_MENU(ID_MENU_ABOUT,       MainFrame::onMenuAbout)
    EVT_MENU(ID_MENU_STANDALONE_MON, MainFrame::onMenuStandaloneMonitor)
    // Toolbar
    EVT_MENU(ID_TOOL_UPDATE_ALL,  MainFrame::onToolUpdateAll)
    EVT_MENU(ID_TOOL_TEST,        MainFrame::onToolTest)
    EVT_MENU(ID_TOOL_REGION,      MainFrame::onToolRegion)
    EVT_MENU(ID_TOOL_DEDUP,       MainFrame::onToolDedup)
    EVT_MENU(ID_TOOL_IMPORT,      MainFrame::onToolImport)
    EVT_MENU(ID_TOOL_CONFIG,      MainFrame::onToolConfig)
    EVT_MENU(ID_TOOL_CANCEL, MainFrame::onToolCancel)
    EVT_MENU(ID_TOOL_SYNC,       MainFrame::onToolSync)
    EVT_MENU(ID_TOOL_AUTOTASK,   MainFrame::onMenuAutoTask)
    EVT_MENU(ID_TOOL_STANDALONE_MON, MainFrame::onMenuStandaloneMonitor)
    // Search
    EVT_TEXT_ENTER(ID_SEARCH_BOX,  MainFrame::onSearchBoxEnter)
    EVT_TEXT(ID_SEARCH_BOX,        MainFrame::onSearchTextChanged)
    EVT_SEARCH_CANCEL(ID_SEARCH_BOX, MainFrame::onSearchClear)
    EVT_MENU(ID_TOOL_DETAIL_TOGGLE, MainFrame::onToggleDetailPane)
wxEND_EVENT_TABLE()

// -------------------------------------------------------------------
//  Construction / Destruction
// -------------------------------------------------------------------
MainFrame::MainFrame(const config::AppConfig& cfg, sqlite3* db)
    : wxFrame(nullptr, wxID_ANY, wxString(platform::kGuiMainWindowTitle),
              wxDefaultPosition, wxSize(1200, 800)),
      db_(db),
      config_(cfg)
{
    controller_ = new AppController(db, cfg);
    Logger::write("[MainFrame] Constructor begin", LogLevel::DEBUG);

    // Route AppController's wxQueueEvent notifications (standalone proxy
    // start/stop, dangling adoption) to this frame's event table.
    controller_->setTopWindow(this);

    

    // Set application icon from embedded resource (icon.ico → resource "icon_ico")
    #ifdef __WXMSW__
    wxIcon appIcon("icon_ico", wxBITMAP_TYPE_ICO_RESOURCE);
    #else
    wxIcon appIcon;
    #endif
    if (appIcon.IsOk()) {
        SetIcon(appIcon);
    } else {
        // Fallback to wxArtProvider themed icon
        wxBitmap appBitmap = wxArtProvider::GetBitmap(wxART_FRAME_ICON);
        if (appBitmap.IsOk()) {
            wxIcon fallbackIcon;
            fallbackIcon.CopyFromBitmap(appBitmap);
            SetIcon(fallbackIcon);
        }
    }

    // Prevent too-narrow window that breaks toolbar right-side control layout
    SetMinSize(wxSize(900, 600));

    // ── Find-proxy completion ──────────────────────────────────────
    // Payload: "FOUND:<indexId>:<address>" | "NOTFOUND" | "ERR:..."
    Bind(wxEVT_STATUS_UPDATE, [this](StatusUpdateEvent& evt) {
        wxString payload = evt.getText();
        if (payload.StartsWith("FOUND:")) {
            if (proxyPanel_) {
                wxString rest = payload.Mid(6);           // strip "FOUND:"
                wxString indexId = rest.BeforeFirst(':');  // 1st field
                proxyPanel_->selectProxyByIndexId(indexId.ToStdString());
            }
            wxString msg = wxString("Found: ") + payload.Mid(6);
            wxMessageBox(msg, "Proxy Found", wxOK | wxICON_INFORMATION);
        } else if (payload == "NOTFOUND") {
            wxMessageBox("No working proxy found.",
                         "Result", wxOK | wxICON_INFORMATION);
        } else if (payload.StartsWith("ERR:")) {
            wxMessageBox("Find error: " + payload.Mid(4),
                         "Error", wxOK | wxICON_ERROR);
        } else if (payload.StartsWith("REJECT:")) {
            wxMessageBox(payload.Mid(7), "Operation Busy",
                         wxOK | wxICON_INFORMATION, this);
        } else if (payload.StartsWith("RESOLVE_REGION_START")) {
            setOperationState(OperationType::RESOLVE_REGION);
        } else {
            // Auto-refresh the subscription panel when an update completes,
            // so the user sees updated proxy counts without manual "刷新".
            if (payload.StartsWith("Update completed:") ||
                payload.StartsWith("All subscriptions updated") ||
                payload.StartsWith("Update (all)")) {
                if (subPanel_ && controller_) {
                    controller_->loadSubscriptionsAsync(this);
                }
            }
            // AutoTask completion → restore UI state and refresh panels
            if (payload.StartsWith("AutoTask completed") ||
                payload.StartsWith("AutoTask failed") ||
                payload.StartsWith("AutoTask cancelled") ||
                payload == "AutoTask completed" ||
                payload == "AutoTask failed" ||
                payload == "AutoTask cancelled") {
                setOperationState(OperationType::NONE);
                // Completion-time reads (spec 2026-11-06 §2.6-3): BOTH loads
                // must run HERE, when the task actually finished. They must
                // NOT be hoisted to submit time — with queueing, a task can
                // start minutes after its click, and any snapshot taken at
                // click time would be stale by then.
                if (subPanel_ && controller_) {
                    controller_->loadSubscriptionsAsync(this);
                }
                if (proxyPanel_) {
                    proxyPanel_->refreshResults();
                }
            }
            onStatusUpdate(evt);
        }
    });

    // ── Test completion → refresh Delay column and restore UI state ──
    // Completion path RE-READS the DB (refreshResults → loadProxyResults)
    // instead of writing back clicked row numbers (spec 2026-11-06 §2.6-3):
    // queueing can delay the actual run arbitrarily, so every row must be
    // matched by indexId against the CURRENT list — never a remembered index.
    Bind(wxEVT_PROXY_TEST_PROGRESS, [this](ProxyTestProgressEvent& evt) {
        if (evt.isCompleted()) {
            if (proxyPanel_) {
                proxyPanel_->refreshResults();
            }
            if (subPanel_ && controller_) {
                controller_->loadSubscriptionsAsync(this);
            }
            setOperationState(OperationType::NONE);
            setStatusText(0, "Test completed");
            syncToolbarState();
        } else {
            // Show per-proxy progress in status bar (e.g. region resolution)
            setStatusText(0, wxString::FromUTF8(evt.getMessage()));
        }
    });

    // ── Standalone proxy start/stop → refresh history columns ──
    // AppController posts StandaloneProxyEvent to topWindow_ on standalone
    // proxy start (incl. dangling adoption) and stop; refresh the proxy list
    // so Starts/Runtime/Health columns reflect the updated runtime history.
    Bind(wxEVT_STANDALONE_PROXY, [this](StandaloneProxyEvent& evt) {
        Logger::write("[MainFrame] StandaloneProxyEvent received, started="
                      + std::string(evt.isStarted() ? "true" : "false")
                      + " indexId=" + evt.getIndexId(), LogLevel::REPORT);
        if (proxyPanel_) {
            proxyPanel_->refreshResults();
        }
        evt.Skip();
    });

    // ── Periodic silent probe finished → incremental refresh of only the
    // tested rows (OnlineProbeFinishedEvent carries the tested indexIds).
    Bind(wxEVT_ONLINE_PROBE_FINISHED, &MainFrame::onOnlineProbeFinished, this);

    // ── Locate proxy from standalone monitor dialog double-click ──
    // The dialog posts LocateProxyEvent (carrying the proxy indexId); select
    // and scroll it into view in ProxyListPanel.  The dialog hides itself.
    Bind(wxEVT_LOCATE_PROXY, [this](LocateProxyEvent& evt) {
        // Resolve the proxy's owning subscription first. An empty subId means
        // the proxy has no assigned subscription, which maps to "全部" view.
        std::string subId;
        if (controller_) {
            subId = controller_->getSubIdByProxyIndexId(evt.getIndexId());
        }
        // Switch the ProxyListPanel view to the owning subscription so the
        // target proxy is actually present in the (filtered) list before we
        // try to select it. Without this, selectProxyByIndexId searches only
        // the currently displayed subscription and may not find the row.
        if (proxyPanel_) {
            proxyPanel_->applySubscriptionFilter(subId);
        }
        // Now locate the proxy row in the (correct) view.
        if (proxyPanel_) {
            proxyPanel_->selectProxyByIndexId(evt.getIndexId());
        }
        // Collapse the floating widget to Orb mode so the main window (which is
        // behind the topmost floating widget) becomes visible and the user can
        // see the located subscription/proxy row. Without this the selection
        // happens invisibly behind the topmost floating widget.
        if (floatingWidget_) {
            floatingWidget_->collapseToOrb();
        }
        if (!IsShown()) {
            Show(true);
            Raise();
        }
        if (IsIconized()) {
            Restore();
        }
        Maximize(true);
        Raise();
        SetFocus();
        // Locate the owning subscription row in the Subscription panel too,
        // so the user sees which subscription the failed proxy belongs to.
        if (subPanel_ && !subId.empty()) {
            subPanel_->selectSubBySubId(subId);
        }
    });

    // ── Subscription right-click Test ────────────────────────────
    Bind(wxEVT_SUBSCRIPTION_TEST, &MainFrame::onTestSubscription, this);

    Logger::write("[MainFrame] initMenuBar...", LogLevel::DEBUG);
    initMenuBar();
    Logger::write("[MainFrame] initToolBar...", LogLevel::DEBUG);
    initToolBar();
    Logger::write("[MainFrame] initStatusBar...", LogLevel::DEBUG);
    initStatusBar();
    // Disable the menu/toolbar help-text mechanism (wxFrameBase::DoGiveHelp).
    // Opening a menu with empty help strings would otherwise clear status bar
    // field 0 ("Ready"); on wxMSW, clicking to close the menu does not reliably
    // restore it, leaving the field permanently blank until the app writes again.
    SetStatusBarPane(-1);
    Logger::write("[MainFrame] initAuiManager...", LogLevel::DEBUG);
    initAuiManager();
    Logger::write("[MainFrame] initPanels...", LogLevel::DEBUG);
    initPanels();

    // ── SetMenuBar AFTER AUI layout ────────────────────────────────
    // Direct SetMenuBar at initMenuBar time hangs on wxMSW 3.2.5/MinGW.
    // Calling it here (after AUI panes are registered and Update() called)
    // avoids the hang and ensures AUI computes sizes against the correct
    // client area (menu bar changes client geometry).
    if (menuBar_) {
        SetMenuBar(menuBar_);
        auiManager_->Update();
    }
    // Force a WM_SIZE on the status bar so its part widths are recomputed.
    // With the default equal-width path the parts can be laid out at width 0
    // until a real size event arrives, which leaves SetStatusText invisible.
    if (statusBar_) {
        statusBar_->SendSizeEvent();
    }
     
// Bind subscription selection to filter proxy list
      Bind(wxEVT_SUBSCRIPTION_SELECTED, [this](SubscriptionSelectedEvent& evt) {
          std::string subId = evt.getSubId();
          if (proxyPanel_) {
              // Instant in-memory switch from the panel cache (no DB read);
              // falls back to an async reload while the cache is not ready.
              proxyPanel_->applySubscriptionFilter(subId);
          }
          setStatusText(0, "Loaded subscription: " + wxString::FromUTF8(subId));
      });

// Reload full proxy list (all proxies) after the subscription list refreshes
Bind(wxEVT_SUBSCRIPTION_REFRESH, [this](SubscriptionRefreshEvent&) {
    if (proxyPanel_ && controller_) {
        controller_->loadProxiesAsync("", this);
    }
    if (statusTextProtected_.exchange(false)) {
        rewriteRefreshStatusText();
    } else {
        setStatusText(0, "Refresh: loaded all proxies");
    }
});

// ── Batch-test row updates -> mark dirty (coalesced 1s flush) ─
Bind(wxEVT_PROXY_ROWS_UPDATED, [this](ProxyRowsUpdatedEvent& evt) {
    if (proxyPanel_) {
        proxyPanel_->markDirty(evt.getIndexIds());
    }
    evt.Skip();
});

// ── Async proxy list loaded ───────────────────────────────────
Bind(wxEVT_PROXY_LIST_LOADED, [this](ProxyListLoadedEvent& evt) {
    auto proxies = evt.takeProxies();
    auto exItems = evt.takeExItems();
    auto maps = evt.takeMaps();
    std::string subId = evt.getSubId();
    const bool subsReadyAtLoad = initialSubsLoaded_;
    const std::string filterSub = subsReadyAtLoad ? initialSubId_ : subId;
    if (proxyPanel_ && !proxies.empty()) {
        proxyPanel_->loadProxies(std::move(proxies), std::move(exItems),
                                 std::move(maps), filterSub, subsReadyAtLoad);
        if (!initialProxiesLoaded_) {
            initialProxiesLoaded_ = true;
            if (!subsReadyAtLoad && !initialSubId_.empty()) {
                proxyPanel_->applySubscriptionFilter(initialSubId_);
            }
        }
    } else if (proxyPanel_) {
        Logger::write("[MainFrame] ProxyListLoaded empty - preserving cache", LogLevel::WARN);
    }
    if (statusTextProtected_.exchange(false)) {
        rewriteRefreshStatusText();
    } else {
        const std::string& shownSub =
            initialSubId_.empty() ? subId : initialSubId_;
        setStatusText(0, "Loaded subscription: " + wxString::FromUTF8(shownSub));
    }
});

// ── Async subscription list loaded ────────────────────────────
Bind(wxEVT_SUB_LIST_LOADED, [this](SubListLoadedEvent& evt) {
    if (evt.getRequestSeq() < lastSubListRequestSeq_) {
        // Stale async delivery: a newer subscription load already applied.
        return;
    }
    lastSubListRequestSeq_ = evt.getRequestSeq();
    if (subPanel_) {
        std::vector<db::models::Subitem> subs = evt.takeSubs();

        // Sort priority subscriptions to the top (preserving config order)
        if (!config_.priority_subids.empty()) {
            std::set<std::string> priSet(config_.priority_subids.begin(),
                                          config_.priority_subids.end());
            // Stable partition: priority subs first, then the rest
            std::stable_partition(subs.begin(), subs.end(),
                [&priSet](const db::models::Subitem& s) {
                    return priSet.count(s.id) > 0;
                });
        }

        std::unordered_map<std::string, int> validCounts = evt.takeValidCounts();
        subPanel_->loadSubscriptions(subs, evt.takeProxyCounts(), &validCounts);

        // On initial async load, remember the first subscription. Proxies are
        // already loading in parallel (ctor); apply the filter as soon as both
        // the cache and this id are available.
        if (!initialSubsLoaded_) {
            initialSubsLoaded_ = true;
            if (!subs.empty()) {
                initialSubId_ = subs[0].id;
                if (initialProxiesLoaded_ && proxyPanel_) {
                    proxyPanel_->applySubscriptionFilter(initialSubId_);
                } else {
                    setStatusText(0, "Loading proxies...");
                }
            }
        }
    }
});
      
// ── Proxy drag-and-drop move to another subscription ──────────
Bind(wxEVT_MOVE_PROXIES_TO_SUB, &MainFrame::onMoveProxiesToSub, this);

// Bind proxy selection to update detail panel and button/menu states
       Bind(wxEVT_PROXY_SELECTION, [this](ProxySelectionEvent& evt) {
           if (detailPanel_ && controller_) {
               // Get full proxy data from controller for advanced fields
               std::optional<db::models::Profileitem> proxyOpt = controller_->getProxyByIndexId(evt.getIndexId());
               const db::models::Profileitem* proxy = proxyOpt.has_value() ? &*proxyOpt : nullptr;
               
               detailPanel_->UpdateDetail(
                   evt.getIndexId(), evt.getHost(), evt.getPort(), evt.getDelay(),
                   evt.getMessage(), evt.getFailures(), evt.getRemarks(), proxy);
           }
           // Update toolbar and menu states based on new selection
           UpdateButtonStates();
           UpdateMenuStates();
       });
     
    initTrayIcon();

    // Track detail pane close event for visibility state
    auiManager_->Bind(wxEVT_AUI_PANE_CLOSE, [this](wxAuiManagerEvent& evt) {
        wxAuiPaneInfo* pane = evt.GetPane();
        if (pane && pane->name == "detailPane") {
            detailPaneVisible_ = false;
        }
        evt.Skip();
    });

    loadSettings();

    // Network status panel (created but timer not started until first show)
    // netMonPanel_ is created in startMonitoring() after the frame is visible
    // to avoid layout flicker and ensure status bar field widths are final.

    Logger::write("[MainFrame] Constructor end", LogLevel::DEBUG);
}

// -------------------------------------------------------------------
//  First-show handler: defer heavy/background work until the frame is
//  actually visible and the event loop has drained the initial paint /
//  layout / subscription-proxy data-loading events.  This guarantees
//  that menus, buttons, and panel content are on screen before the
//  dangling-adoption thread and the network-monitor timer start.
// -------------------------------------------------------------------
void MainFrame::onFirstShow(wxShowEvent& evt) {
    evt.Skip();  // allow default show processing

    // Only run once — unwatch so subsequent Show() calls (un-minimize etc.)
    // do not re-trigger adoption or timer creation.
    if (monitoringStarted_) {
        return;
    }
    monitoringStarted_ = true;

    // wxCallAfter posts a callback to the event loop; it runs after the
    // current batch of show/layout/paint/data events has been processed,
    // which is exactly when the UI is visually settled.
    CallAfter([this]() {
        Logger::write("[MainFrame] onFirstShow: starting monitoring", LogLevel::DEBUG);
        startMonitoring();
    });
}

void MainFrame::startMonitoring() {
    // 1) Adopt any dangling standalone proxy processes left from a previous
    //    GUI session.  Run in a background thread so the main window remains
    //    responsive; the controller's DB handle is SQLITE_OPEN_FULLMUTEX and
    //    all UI notifications go through wxQueueEvent.
    //    UI-test gate (VALIDPROXY_NO_ADOPT=1): sandbox test apps must not
    //    adopt a production standalone xray they see on the system — the
    //    adoption heartbeat writes + the StandaloneProxyEvent-driven
    //    refreshResults() sync DB read stall the main thread and hang the
    //    test app (follows the VALIDPROXY_ASSERT_LOG=1 env precedent).
    char adoptEnv[2] = {0};
    if (GetEnvironmentVariableA("VALIDPROXY_NO_ADOPT", adoptEnv, 2) == 0) {
        std::thread([this]() {
            controller_->adoptDanglingStandaloneProxies();
        }).detach();
    }

    // 2) Network status timer (2s poll) — started only after the frame is
    //    visible so the status bar has its final field widths.
    netMonTimer_ = new wxTimer(this, ID_NETMON_TIMER);
    Bind(wxEVT_TIMER, &MainFrame::onNetMonTimer, this, ID_NETMON_TIMER);
    netMonTimer_->Start(2000);

    // 3) Create network status indicator panel on status bar field 1
    netMonPanel_ = new wxPanel(statusBar_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    netMonPanel_->SetBackgroundStyle(wxBG_STYLE_PAINT);
    netMonPanel_->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxPaintDC dc(netMonPanel_);
        wxSize sz = netMonPanel_->GetClientSize();
        if (sz.x < 4 || sz.y < 4) return;
        wxColour face = wxSystemSettings::GetColour(wxSYS_COLOUR_MENUBAR);
        dc.SetBrush(wxBrush(face));
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRectangle(0, 0, sz.x, sz.y);
        wxColour shadow = wxSystemSettings::GetColour(wxSYS_COLOUR_3DSHADOW);
        wxColour highlight = wxSystemSettings::GetColour(wxSYS_COLOUR_3DHIGHLIGHT);
        dc.SetPen(wxPen(shadow));
        dc.DrawLine(0, 0, sz.x - 1, 0);
        dc.DrawLine(0, 0, 0, sz.y - 1);
        dc.SetPen(wxPen(highlight));
        dc.DrawLine(0, sz.y - 1, sz.x - 1, sz.y - 1);
        dc.DrawLine(sz.x - 1, 0, sz.x - 1, sz.y - 1);
        wxString label = netMonConnected_ ? L"Network OK" : L"Disconnected";
        dc.SetFont(wxFont(8, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL));
        wxSize textExt = dc.GetTextExtent(label);
        int textH = textExt.y;
        int r = (textH - 2) / 2;
        if (r < 2) r = 2;
        int cx = r + 3;
        int cy = sz.y / 2;
        wxColour dotColor = netMonConnected_ ? wxColour(0, 180, 0) : wxColour(200, 0, 0);
        dc.SetBrush(wxBrush(dotColor));
        dc.SetPen(wxPen(dotColor));
        dc.DrawCircle(cx, cy, r);
        dc.SetTextForeground(wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT));
        dc.DrawText(label, cx + r + 4, cy - textH / 2);
    });
    // Hide panel if network monitor is disabled
    if (controller_ && !controller_->getNetworkMonitor()->IsEnabled()) {
        netMonPanel_->Show(false);
    }
    repositionNetMonPanel();

    // 4) Proxy process monitor timer + panel (field 3)
    proxyMonPanel_ = new wxPanel(statusBar_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    proxyMonPanel_->SetBackgroundStyle(wxBG_STYLE_PAINT);
    proxyMonPanel_->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxPaintDC dc(proxyMonPanel_);
        wxSize sz = proxyMonPanel_->GetClientSize();
        Logger::write(std::string("[MainFrame] proxyMonPaint: sz=")
            + std::to_string(sz.x) + "x" + std::to_string(sz.y)
            + ", enabled=" + std::to_string(proxyMonEnabled_ ? 1 : 0)
            + ", aliveCount=" + std::to_string(proxyAliveCount_), LogLevel::DEBUG);
        if (sz.x < 4 || sz.y < 4) return;
        // Background
        wxColour face = wxSystemSettings::GetColour(wxSYS_COLOUR_MENUBAR);
        dc.SetBrush(wxBrush(face));
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.DrawRectangle(0, 0, sz.x, sz.y);
        // Border
        wxColour shadow = wxSystemSettings::GetColour(wxSYS_COLOUR_3DSHADOW);
        wxColour highlight = wxSystemSettings::GetColour(wxSYS_COLOUR_3DHIGHLIGHT);
        dc.SetPen(wxPen(shadow));
        dc.DrawLine(0, 0, sz.x - 1, 0);
        dc.DrawLine(0, 0, 0, sz.y - 1);
        dc.SetPen(wxPen(highlight));
        dc.DrawLine(0, sz.y - 1, sz.x - 1, sz.y - 1);
        dc.DrawLine(sz.x - 1, 0, sz.x - 1, sz.y - 1);
        // Text: alive count
        wxString label = wxString::Format("%d", proxyAliveCount_);
        dc.SetFont(wxFont(8, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL));
        wxSize textExt = dc.GetTextExtent(label);
        int textH = textExt.y;
        int r = (textH - 2) / 2;
        if (r < 2) r = 2;
        int cx = r + 3;
        int cy = sz.y / 2;
        // Dot color
        wxColour dotColor;
        if (!proxyMonEnabled_) {
            dotColor = wxColour(128, 128, 128);  // Grey: not enabled
        } else {
            dotColor = wxColour(0, 180, 0);      // Green: monitoring
        }
        dc.SetBrush(wxBrush(dotColor));
        dc.SetPen(wxPen(dotColor));
        dc.DrawCircle(cx, cy, r);
        dc.SetTextForeground(wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT));
        dc.DrawText(label, cx + r + 4, cy - textH / 2);
    });

    // Start proxy monitor timer if enabled in config.
    // Reposition the panel to its final status-bar field BEFORE flipping
    // proxyMonEnabled_: this way the first Refresh inside startProxyMonitor
    // paints against the correct size/position instead of the panel's initial
    // best-fit (which can be 0x0 and silently early-return from paint).
    repositionProxyMonPanel();
    {
        const config::AppConfig curCfg = controller_ ? controller_->getConfig() : config::AppConfig();
        const bool monEnabled = curCfg.proxy_process_monitor.enabled;
        const bool probeEnabled = curCfg.independent_probe.enabled;
        if (controller_ && (monEnabled || probeEnabled)) {
            startProxyMonitor(curCfg.proxy_process_monitor.checkIntervalMs);
            if (!monEnabled) {
                // 仅探活启用：timer 运行但悬浮窗关闭，状态圆点保持灰色。
                updateProxyMonStatus(false, 0);
            }
        } else {
            updateProxyMonStatus(false, 0);
        }
    }
    // Belt-and-suspenders: force a second Refresh after reposition + status
    // update, in case wxWidgets coalesced the two paint events.
    if (proxyMonPanel_) proxyMonPanel_->Refresh();

    // Startup activation: create + show the floating widget when the proxy
    // process monitor is enabled in config.
    if (config_.proxy_process_monitor.enabled) {
        floatingWidget_ = new StandaloneFloatingWidget(config_, controller_, this);
        floatingWidget_->setActive(true);
        syncFloatingWidgetControls();
    }

    statusBar_->Bind(wxEVT_SIZE, [this](wxSizeEvent& evt) {
        evt.Skip();
        repositionNetMonPanel();
        repositionProxyMonPanel();
    });
}

MainFrame::~MainFrame() {
    // Step 0: Stop the network monitor timer
    if (netMonTimer_) {
        netMonTimer_->Stop();
        delete netMonTimer_;
        netMonTimer_ = nullptr;
    }

    if (proxyMonTimer_) {
        proxyMonTimer_->Stop();
        delete proxyMonTimer_;
        proxyMonTimer_ = nullptr;
    }

    if (bottomViewTimer_) {
        bottomViewTimer_->Stop();
        delete bottomViewTimer_;
        bottomViewTimer_ = nullptr;
    }

    if (floatingWidget_) {
        delete floatingWidget_;
        floatingWidget_ = nullptr;
    }

     // Step 1: AUI must be torn down before any panel/frame member is destroyed
     // (AUI holds references to managed panes — pointers must be valid here)
     if (auiManager_) {
         auiManager_->UnInit();
         delete auiManager_;
         auiManager_ = nullptr;
     }

    // Step 2: Controller — worker thread join + XrayManager release
    if (controller_) {
        // cancelTest() is also called in onClose() but is idempotent
        controller_->cancelTest();
        delete controller_;
        controller_ = nullptr;
    }

    // Step 3: TrayIcon — onClose() only removed the shell icon (safe inside the
    // popup-menu nested loop handler-push context); the object itself must be
    // freed HERE in the destructor, which runs in the OUTER event loop AFTER the
    // tray menu returned and its handler was popped from m_win. Deleting the
    // tray inside the menu's nested loop hangs it; deleting here is safe.
    if (trayIcon_) {
        delete trayIcon_;
        trayIcon_ = nullptr;
    }

    if (configDialog_) {
        delete configDialog_;
        configDialog_ = nullptr;
    }
}

// -------------------------------------------------------------------
//  Helpers
// -------------------------------------------------------------------
void MainFrame::setStatusText(int field, const wxString& text) {
    if (statusBar_) statusBar_->SetStatusText(text, field);
}

void MainFrame::setStatusNotice(const wxString& text) {
    // Arm the one-shot protection (same mechanism as onStatusUpdate): the
    // next loader write into field0 re-prints THIS text instead of its own
    // (MainFrame.cpp:345/350/377 consume sites). statusTextPending_ doubles
    // as the "notice to restore" slot.
    statusTextPending_ = std::string(text.utf8_string());
    statusTextProtected_ = true;
    setStatusText(0, text);
}

void MainFrame::onMoveProxiesToSub(MoveProxiesToSubEvent& event) {
    if (controller_ == nullptr) {
        return;
    }
    syncToolbarState();

    const std::vector<std::string> indexIds = event.takeIndexIds();
    const std::string targetSubId = event.getTargetSubId();
    std::string targetName = controller_->getSubscriptionRemarks(targetSubId);
    if (targetName.empty()) {
        targetName = targetSubId;
    }

    setStatusNotice(i18n::wxf(
        i18n::StrId::ProxyList_Status_MovingProxies,
        { wxString::Format("%d", static_cast<int>(indexIds.size())),
          wxString::FromUTF8(targetName.c_str()) }));

    MoveProxiesOutcome outcome;
    {
        wxBusyCursor busy;
        outcome = controller_->moveProxiesToSubscription(indexIds, targetSubId);
    }

    switch (outcome.status) {
        case MoveProxiesStatus::Busy: {
            wxMessageBox(i18n::wx(i18n::StrId::ProxyList_Move_Busy),
                         i18n::wx(i18n::StrId::ProxyList_Dialog_MoveTitle),
                         wxOK | wxICON_WARNING, this);
            return;
        }
        case MoveProxiesStatus::InvalidTarget: {
            wxMessageBox(i18n::wx(i18n::StrId::ProxyList_Move_InvalidTarget),
                         i18n::wx(i18n::StrId::ProxyList_Dialog_MoveTitle),
                         wxOK | wxICON_WARNING, this);
            Logger::write("[MainFrame] Move proxies: invalid target subId=" + targetSubId,
                          LogLevel::WARN);
            controller_->loadSubscriptionsAsync(this);
            return;
        }
        case MoveProxiesStatus::DbError: {
            wxMessageBox(i18n::wx(i18n::StrId::ProxyList_Move_DbError),
                         i18n::wx(i18n::StrId::ProxyList_Dialog_MoveTitle),
                         wxOK | wxICON_ERROR, this);
            Logger::write("[MainFrame] Move proxies: database error moving "
                              + std::to_string(outcome.requestedCount)
                              + " proxies to subId=" + targetSubId,
                          LogLevel::ERR);
            return;
        }
        case MoveProxiesStatus::Ok:
        default:
            break;
    }

    if (outcome.movedCount == 0) {
        setStatusNotice(i18n::wx(i18n::StrId::ProxyList_Status_MoveNone));
        return;
    }

    // Capture the pre-move selection before applyProxiesMoved() resets the view.
    const std::string selIdBefore =
        proxyPanel_ ? proxyPanel_->getSelectedIndexId() : std::string();
    (void)selIdBefore;
    if (proxyPanel_) {
        proxyPanel_->applyProxiesMoved(indexIds, targetSubId);
    }

    // Refresh the detail panel for whatever the proxy list ended up selecting
    // (the preserved row or the new first row); clear it when nothing is left.
    const std::string postSelId =
        proxyPanel_ ? proxyPanel_->getSelectedIndexId() : std::string();
    if (detailPanel_) {
        if (!postSelId.empty()) {
            std::optional<db::models::Profileitem> proxyOpt =
                controller_->getProxyByIndexId(postSelId);
            const db::models::Profileitem* proxy =
                proxyOpt.has_value() ? &*proxyOpt : nullptr;
            detailPanel_->UpdateDetail(postSelId, "", "", "", "", 0, "", proxy);
        } else {
            detailPanel_->UpdateDetail("", "", "", "", "", 0, "", nullptr);
        }
    }

    controller_->loadSubscriptionsAsync(this);
    setStatusNotice(i18n::wxf(
        i18n::StrId::ProxyList_Status_MoveSuccess,
        { wxString::Format("%d", outcome.movedCount),
          wxString::FromUTF8(targetName.c_str()),
          wxString::Format("%d", outcome.skippedCount) }));
}

void MainFrame::setLogFileLabel(const std::string& filePath) {
    if (filePath.empty()) {
        setStatusText(1, "");
        return;
    }
    std::string basename = filePath;
    size_t pos = basename.find_last_of("/\\");
    if (pos != std::string::npos) {
        basename = basename.substr(pos + 1);
    }
    setStatusText(1, wxString::FromUTF8(basename));
}

void MainFrame::showBalloon(const wxString& title, const wxString& msg) {
    // TODO: integrate with TrayIcon::showBalloon when exposed
    wxMessageBox(msg, title, wxOK | wxICON_INFORMATION, this);
}

std::string MainFrame::getDbPath() const {
    // Return the actual database path from config
    return config_.database_path;
}

void MainFrame::setOperationState(OperationType op) {
    if (!m_toolbar) return;
    wxAuiToolBar* tb = m_toolbar;
    
    if (op == OperationType::NONE) {
        tb->EnableTool(ID_TOOL_CANCEL, false);
    } else {
        tb->EnableTool(ID_TOOL_CANCEL, true);
        switch (op) {
            case OperationType::TEST:
                tb->SetToolShortHelp(ID_TOOL_CANCEL, i18n::wx(i18n::StrId::MainFrame_Toolbar_StopTestTip));
                break;
            case OperationType::UPDATE:
                tb->SetToolShortHelp(ID_TOOL_CANCEL, i18n::wx(i18n::StrId::MainFrame_Toolbar_StopUpdateTip));
                break;
            case OperationType::FIND:
                tb->SetToolShortHelp(ID_TOOL_CANCEL, i18n::wx(i18n::StrId::MainFrame_Toolbar_StopFindTip));
                break;
            case OperationType::SYNC:
                tb->SetToolShortHelp(ID_TOOL_CANCEL, i18n::wx(i18n::StrId::MainFrame_Toolbar_StopSyncTip));
                break;
            case OperationType::AUTOTASK:
                tb->SetToolShortHelp(ID_TOOL_CANCEL, i18n::wx(i18n::StrId::MainFrame_Toolbar_StopAutoTaskTip));
                break;
            case OperationType::RESOLVE_REGION:
                tb->SetToolShortHelp(ID_TOOL_CANCEL, i18n::wx(i18n::StrId::MainFrame_Toolbar_StopRegionTip));
                break;
            default:
                break;
        }
    }
}

void MainFrame::syncToolbarState() {
    if (!m_toolbar || !controller_) return;
    wxAuiToolBar* tb = m_toolbar;
    tb->EnableTool(ID_TOOL_CANCEL, controller_->isRunning());
}

void MainFrame::UpdateButtonStates() {
    // Update toolbar button states based on current selection and operation state.
    // Currently, only the Cancel button is state-dependent (managed by setOperationState).
    // This method serves as an extension point for future selection-dependent buttons.
    if (!m_toolbar) return;
    syncToolbarState();
}

void MainFrame::UpdateMenuStates() {
    // Update main menu item states based on current selection and operation state.
    // Currently, no menu items are selection-dependent.
    // This method serves as an extension point for future selection-dependent menu items.
    if (!menuBar_) return;
    // Future: enable/disable menu items depending on selection state
}

// -------------------------------------------------------------------
//  Initialization steps
// -------------------------------------------------------------------
void MainFrame::initMenuBar() {
    wxMenuBar* bar = new wxMenuBar;

    wxMenu* fileMenu = new wxMenu;
    fileMenu->Append(ID_MENU_IMPORT_SUB,  i18n::wx(i18n::StrId::MainFrame_Menu_ImportSub));
    fileMenu->Append(ID_MENU_IMPORT_PROXY_FILE,
                     i18n::wx(i18n::StrId::MainFrame_Menu_ImportProxyFile));
    fileMenu->Append(ID_MENU_UPDATE_ALL,  i18n::wx(i18n::StrId::MainFrame_Menu_UpdateAll));
    fileMenu->Append(ID_MENU_SYNC_DB,     i18n::wx(i18n::StrId::MainFrame_Menu_SyncDb));
    fileMenu->Append(ID_MENU_CLOUD_PULL, i18n::wx(i18n::StrId::MainFrame_Menu_CloudPull));
    fileMenu->Append(ID_MENU_CLOUD_PUSH, i18n::wx(i18n::StrId::MainFrame_Menu_CloudPush));
    // Upload can overwrite the remote copy, so it is gated: the item is only
    // enabled when VALIDPROXY_UPLOAD_TOKEN matches the value baked in at build
    // time. Evaluated once at startup, and re-checked in the handler.
    fileMenu->Enable(ID_MENU_CLOUD_PUSH, service::isUploadEnabled());
    fileMenu->AppendSeparator();
    fileMenu->Append(ID_MENU_EXIT,        i18n::wx(i18n::StrId::MainFrame_Menu_Exit));
    bar->Append(fileMenu, i18n::wx(i18n::StrId::MainFrame_Menu_File));

    proxyMenu_ = new wxMenu;
    proxyMenu_->Append(ID_MENU_FIND_PROXY, i18n::wx(i18n::StrId::MainFrame_Menu_FindProxy));
    proxyMenu_->Append(ID_MENU_FIND_BEST,  i18n::wx(i18n::StrId::MainFrame_Menu_FindBest));
    proxyMenu_->AppendSeparator();
    proxyMenu_->Append(ID_MENU_DEDUP,      i18n::wx(i18n::StrId::MainFrame_Menu_Dedup));
    proxyMenu_->Append(ID_MENU_EXPORT,     i18n::wx(i18n::StrId::MainFrame_Menu_ExportLinks));
    proxyMenu_->Append(ID_MENU_GEN_CONFIG, i18n::wx(i18n::StrId::MainFrame_Menu_GenConfig));
    proxyMenu_->AppendSeparator();
    proxyMenu_->Append(ID_MENU_STANDALONE_MON, i18n::wx(i18n::StrId::MainFrame_Menu_StandaloneMon), i18n::wx(i18n::StrId::MainFrame_Menu_StandaloneMonTip), wxITEM_CHECK);
    proxyMenu_->Check(ID_MENU_STANDALONE_MON, config_.proxy_process_monitor.enabled);
    bar->Append(proxyMenu_, i18n::wx(i18n::StrId::MainFrame_Menu_Proxy));

    wxMenu* taskMenu = new wxMenu;
    taskMenu->Append(ID_MENU_AUTOTASK_RUN,  i18n::wx(i18n::StrId::MainFrame_Menu_RunAutoTask));
    taskMenu->Append(ID_MENU_AUTOTASK_RESUME, i18n::wx(i18n::StrId::MainFrame_Menu_ResumeAutoTask));
    taskMenu->AppendSeparator();
    taskMenu->Append(ID_TOOL_CANCEL, i18n::wx(i18n::StrId::MainFrame_Menu_CancelTask));
    bar->Append(taskMenu, i18n::wx(i18n::StrId::MainFrame_Menu_Task));

    wxMenu* settingsMenu = new wxMenu;
    settingsMenu->Append(ID_MENU_CONFIG, i18n::wx(i18n::StrId::MainFrame_Menu_Config));
    bar->Append(settingsMenu, i18n::wx(i18n::StrId::MainFrame_Menu_Settings));

    wxMenu* languageMenu = new wxMenu;
    languageMenu->AppendRadioItem(ID_MENU_LANGUAGE_ZH, i18n::wx(i18n::StrId::MainFrame_Menu_LangZh));
    languageMenu->AppendRadioItem(ID_MENU_LANGUAGE_EN, i18n::wx(i18n::StrId::MainFrame_Menu_LangEn));
    {
        i18n::Language current = i18n::Language::ZhCN;
        if (!i18n::parseLanguage(config_.ui.language, current)) {
            current = i18n::Language::ZhCN;
        }
        languageMenu->Check(current == i18n::Language::ZhCN ? ID_MENU_LANGUAGE_ZH : ID_MENU_LANGUAGE_EN, true);
    }
    bar->Append(languageMenu, i18n::wx(i18n::StrId::MainFrame_Menu_Language));

    wxMenu* helpMenu = new wxMenu;
    helpMenu->Append(ID_MENU_ABOUT, i18n::wx(i18n::StrId::MainFrame_Menu_About));
    bar->Append(helpMenu, i18n::wx(i18n::StrId::MainFrame_Menu_Help));

    // Keep menuBar_ for later SetMenuBar call (after AUI init + Update()).
    // Direct SetMenuBar inside initMenuBar causes intermittent hang on wxMSW 3.2.5/MinGW.
    menuBar_ = bar;
}

void MainFrame::initToolBar() {
    // Use wxAuiToolBar for better resize handling
    // wxAuiToolBar automatically handles control layout on window resize
    m_toolbar = new wxAuiToolBar(this, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                                 wxAUI_TB_HORIZONTAL | wxAUI_TB_TEXT);
    m_toolbar->SetToolBitmapSize(wxSize(24, 24));

    // Note: wxAuiToolBar::AddTool uses different signature than wxToolBar
    // format: AddTool(id, label, bitmap, shortHelp)
    m_toolbar->AddTool(ID_TOOL_UPDATE_ALL, i18n::wx(i18n::StrId::MainFrame_Toolbar_UpdateAll), ToolbarIcons::load("tool_update1"), i18n::wx(i18n::StrId::MainFrame_Toolbar_UpdateAll));
    m_toolbar->AddTool(ID_TOOL_TEST, i18n::wx(i18n::StrId::MainFrame_Toolbar_Test), ToolbarIcons::load("tool_test"), i18n::wx(i18n::StrId::MainFrame_Toolbar_TestTip));
    m_toolbar->AddTool(ID_TOOL_DEDUP, i18n::wx(i18n::StrId::MainFrame_Toolbar_Dedup), ToolbarIcons::load("tool_dedup"), i18n::wx(i18n::StrId::MainFrame_Toolbar_DedupTip));
    m_toolbar->AddTool(ID_TOOL_REGION, i18n::wx(i18n::StrId::MainFrame_Toolbar_Region), ToolbarIcons::load("parsingregion"), i18n::wx(i18n::StrId::MainFrame_Toolbar_RegionTip));
    m_toolbar->AddTool(ID_TOOL_AUTOTASK, i18n::wx(i18n::StrId::MainFrame_Toolbar_AutoTask), ToolbarIcons::load("tool_pipeline"), i18n::wx(i18n::StrId::MainFrame_Toolbar_AutoTask));
    m_toolbar->AddTool(ID_TOOL_CANCEL, i18n::wx(i18n::StrId::MainFrame_Toolbar_StopTest), ToolbarIcons::load("tool_cancel"), i18n::wx(i18n::StrId::MainFrame_Toolbar_StopTestTip));
    m_toolbar->EnableTool(ID_TOOL_CANCEL, false);  // disabled until operation starts
    m_toolbar->AddTool(ID_TOOL_SYNC, i18n::wx(i18n::StrId::MainFrame_Toolbar_Sync), ToolbarIcons::load("tool_synchronize"), i18n::wx(i18n::StrId::MainFrame_Toolbar_Sync));
    m_toolbar->AddTool(ID_TOOL_IMPORT, i18n::wx(i18n::StrId::MainFrame_Toolbar_Import), ToolbarIcons::load("tool_import"), i18n::wx(i18n::StrId::MainFrame_Toolbar_ImportTip));
    m_toolbar->AddTool(ID_TOOL_STANDALONE_MON, i18n::wx(i18n::StrId::MainFrame_Toolbar_StandaloneMon), ToolbarIcons::load("tool_monitoring_proxy_process"), i18n::wx(i18n::StrId::MainFrame_Toolbar_StandaloneMonTip), wxITEM_CHECK);
    m_toolbar->ToggleTool(ID_TOOL_STANDALONE_MON, config_.proxy_process_monitor.enabled);
    m_toolbar->AddTool(ID_TOOL_CONFIG, i18n::wx(i18n::StrId::MainFrame_Toolbar_Config), ToolbarIcons::load("tool_config"), i18n::wx(i18n::StrId::MainFrame_Toolbar_Config));

    // ── Search box: left-shifted by 150px from center ──
    m_toolbar->AddSpacer(70);  // small gap after tools, then search (shifted ~150px left)

    // Search target toggle: "代理" (search proxy list) or "订阅" (search subscriptions)
    wxString searchTargets[] = { i18n::wx(i18n::StrId::MainFrame_Search_Proxy), i18n::wx(i18n::StrId::MainFrame_Search_Sub) };
    m_searchTargetChoice = new wxChoice(m_toolbar, ID_SEARCH_TARGET,
                                        wxDefaultPosition, wxSize(60, 25));
    m_searchTargetChoice->Append(i18n::wx(i18n::StrId::MainFrame_Search_Proxy));
    m_searchTargetChoice->Append(i18n::wx(i18n::StrId::MainFrame_Search_Sub));
    m_searchTargetChoice->SetSelection(0);
    m_toolbar->AddControl(m_searchTargetChoice);

    m_searchBox = new wxSearchCtrl(m_toolbar, ID_SEARCH_BOX, wxEmptyString,
                                   wxDefaultPosition, wxSize(200, 25),
                                   wxTE_PROCESS_ENTER);
    m_searchBox->ShowSearchButton(true);
    m_searchBox->ShowCancelButton(true);
    // Pin the UIA Name so the UI test suite can locate the search box
    // (TestSearch.cpp looks up NameProperty == "searchCtrl").
    m_searchBox->SetName("searchCtrl");
    m_toolbar->AddControl(m_searchBox);
    m_toolbar->AddStretchSpacer(1);  // Push toggle detail to right edge

    // Toggle detail panel button (rightmost)
    m_toggleDetailItem = m_toolbar->AddTool(ID_TOOL_DETAIL_TOGGLE, i18n::wx(i18n::StrId::MainFrame_Toolbar_DetailToggle),
                                             ToolbarIcons::load("tool_dockarrow"),
                                             i18n::wx(i18n::StrId::MainFrame_Toolbar_DetailToggleTip));

    m_toolbar->Realize();
}

void MainFrame::initStatusBar() {
    statusBar_ = CreateStatusBar(5);
    // field0=status msg, field1=log file, field2=network status,
    // field3=proxy monitor status, field4=database path.
    int widths[] = { 200, 200, 100, 110, -1 };
    statusBar_->SetStatusWidths(5, widths);
    statusBar_->SetStatusText("Ready", 0);
    statusBar_->SetStatusText("", 1);
    statusBar_->SetStatusText("", 2);
    statusBar_->SetStatusText("", 3);
    statusBar_->SetStatusText(wxString::FromUTF8(getDbPath()), 4);
}

void MainFrame::initAuiManager() {
     auiManager_ = new wxAuiManager;
     auiManager_->SetManagedWindow(this);
 }

void MainFrame::initPanels() {
    // ── Add toolbar to AUI manager for proper resize handling ──
    // Must be done after initAuiManager() sets the managed window
    if (m_toolbar) {
        auiManager_->AddPane(m_toolbar, wxAuiPaneInfo().Name("toolbar").ToolbarPane().Top().Row(0).Resizable(true));
    }

// ── Center panel first (parent for splitter) ──
    wxPanel* centerPanel = new wxPanel(this);
    wxBoxSizer* centerSizer = new wxBoxSizer(wxVERTICAL);

    // ── Create splitter FIRST, then panels — splitter MUST be parent of windows it manages ──
    // Top row: subscription | proxy list (resizable via wxSplitterWindow)
    splitter_ = new wxSplitterWindow(centerPanel, wxID_ANY,
                                       wxDefaultPosition, wxDefaultSize,
                                       wxSP_3DSASH);
    splitter_->SetMinimumPaneSize(250);

    // Create panels with splitter as parent (required for SplitVertically)
    subPanel_ = new SubscriptionPanel(splitter_, controller_);
    proxyPanel_ = new ProxyListPanel(splitter_, controller_, db_);
    splitter_->SplitVertically(subPanel_, proxyPanel_, 360);

    detailPanel_ = new ProxyDetailPanel(this);  // AUI-managed, parent stays as MainFrame

    // ── Bottom shared view (spec 2026-11-03 v1.2 §3.8, v1.2.5 §13) ──
    // ONE window area hosting taskMonitorPanel_ / batchQueuePanel_ / logPanel_;
    // the 监控 radio picks the visible page, the other two stay hidden (a
    // hidden window contributes nothing to wxBoxSizer CalcMin/DoLayout, so
    // hidden pages never inflate the area). Default page: 任务 (owner
    // 2026-11-05) — tests anchor on log controls must switch pages first.
    bottomPanel_ = new wxPanel(centerPanel, ID_BOTTOM_VIEW_PANEL, wxDefaultPosition,
                               wxDefaultSize, wxBORDER_SUNKEN);
    bottomPanel_->SetMinSize(wxSize(620, 260));   // was on logPanel_ (MainFrame.cpp:908 old)
    wxBoxSizer* bottomSizer = new wxBoxSizer(wxVERTICAL);

    // Option order == page index (owner request 2026-11-05; 队列页更名
    // 「任务进度」 2026-11-06): 0=任务 1=任务进度 2=日志, default 任务. The
    // caption is 「监控」 (was 视图).
    bottomViewRadio_ = new wxRadioBox(
        bottomPanel_, ID_BOTTOM_VIEW_RADIO, i18n::wx(i18n::StrId::MainFrame_BottomView_Group),
        wxDefaultPosition, wxDefaultSize,
        { i18n::wx(i18n::StrId::MainFrame_BottomView_Tasks), i18n::wx(i18n::StrId::MainFrame_BottomView_Progress),
          i18n::wx(i18n::StrId::MainFrame_BottomView_Log) },
        3,                       // 1 row x 3 cols (majorDimension, wxRA_SPECIFY_COLS)
        wxRA_SPECIFY_COLS);
    bottomViewRadio_->SetSelection(0);
    bottomSizer->Add(bottomViewRadio_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 2);

    // Queue-count badge (spec §2.4): its own thin row under the radio, hidden
    // at depth 0. SetString on the radio itself would rebuild the whole
    // wxRadioBox on MSW (UIA element churn every 1s poll).
    queueBadge_ = new wxStaticText(bottomPanel_, wxID_ANY, wxString());
    queueBadge_->Hide();
    bottomSizer->Add(queueBadge_, 0, wxLEFT | wxBOTTOM, 6);

    logPanel_ = new LogPanel(bottomPanel_);
    logPanel_->setInitialLogLevel(Logger::stringToLevel(config_.log_console_level));
    taskMonitorPanel_ = new TaskMonitorPanel(bottomPanel_, controller_);
    batchQueuePanel_ = new BatchQueuePanel(bottomPanel_, controller_);

    bottomSizer->Add(logPanel_, 1, wxEXPAND);
    bottomSizer->Add(taskMonitorPanel_, 1, wxEXPAND);
    bottomSizer->Add(batchQueuePanel_, 1, wxEXPAND);
    bottomPanel_->SetSizer(bottomSizer);

    bottomViewRadio_->Bind(wxEVT_RADIOBOX, &MainFrame::onBottomViewSelected,
                           this, ID_BOTTOM_VIEW_RADIO);
    switchBottomView(0);   // default page: 任务 (owner 2026-11-05)

    setLogFileLabel(Logger::getFilePath());

    centerSizer->Add(splitter_, 1, wxEXPAND);

    // Bottom row: shared view area (radio + one visible page)
    centerSizer->Add(bottomPanel_, 0, wxEXPAND | wxTOP, 2);

    centerPanel->SetSizer(centerSizer);

    // Single refresh timer for whichever bottom page is visible (1s). ID-bound
    // like netMonTimer_ — an unbound wxTimer would collide with the other
    // timers' handlers (pitfall recorded at MainFrame.cpp:75).
    bottomViewTimer_ = new wxTimer(this, ID_BOTTOM_VIEW_TIMER);
    Bind(wxEVT_TIMER, &MainFrame::onBottomViewTimer, this, ID_BOTTOM_VIEW_TIMER);
    bottomViewTimer_->Start(1000);

    // ── AUI Pane Management ──
    // Center: main content area (sub/proxy/log panels)
    auiManager_->AddPane(centerPanel, wxAuiPaneInfo()
        .Name("centerPane")
        .CenterPane()
        .PaneBorder(false)
    );

    // Right: proxy detail panel (hidden by default)
    auiManager_->AddPane(detailPanel_, wxAuiPaneInfo()
        .Name("detailPane")
        .Caption("Proxy Details")
        .Right()
        .Layer(0).Position(0)
        .BestSize(320, -1)
        .MinSize(250, 400)
        .CloseButton(true)
        .PinButton(true)
        .Resizable(true)
        .Floatable(true)
        .Hide()
    );

    // Bracket auiManager_->Update(): it is the single historical GUI-startup
    // hang point, so this enter/return pair is kept (TRACE) for bisection.
    Logger::write("[MainFrame] AUI panes registered, calling Update()", LogLevel::TRACE);
    auiManager_->Update();
    Logger::write("[MainFrame] auiManager_->Update() returned", LogLevel::TRACE);

    // ── Async initial data load (non-blocking UI) ──────────────────
    // The synchronous loadSubscriptions()/loadProxies() calls blocked the
    // UI thread for >5 seconds with 50k+ proxies.  Replace with async
    // loads that return via wxQueueEvent; the SubListLoadedEvent handler
    // auto-selects the first subscription and triggers proxy loading.
    setStatusText(0, "Loading data...");
    controller_->loadSubscriptionsAsync(this);
    // Load the proxy cache in parallel: the loader reads the full unfiltered
    // table (subId is only used when applying the filter), so there is no
    // reason to wait for the subscription event first (2026-12-09).
    controller_->loadProxiesAsync("", this);
}

void MainFrame::initTrayIcon() {
    trayIcon_ = new TrayIcon(this);
}

void MainFrame::loadSettings() {
    // Load window position / size from config if available
    // (placeholder — actual settings managed by ConfigDialog)
}

void MainFrame::repositionNetMonPanel() {
    if (!statusBar_ || !netMonPanel_) return;
    wxRect fieldRect;
    // Network status panel lives in field 2; field 1 is reserved for the
    // log file name label.
    statusBar_->GetFieldRect(2, fieldRect);
    netMonPanel_->SetSize(fieldRect);
    netMonPanel_->Refresh();
}

void MainFrame::repositionProxyMonPanel() {
    if (!statusBar_ || !proxyMonPanel_) return;
    wxRect fieldRect;
    statusBar_->GetFieldRect(3, fieldRect);
    Logger::write(std::string("[MainFrame] repositionProxyMonPanel: fieldRect=(")
        + std::to_string(fieldRect.x) + "," + std::to_string(fieldRect.y)
        + "," + std::to_string(fieldRect.width) + "," + std::to_string(fieldRect.height) + ")", LogLevel::DEBUG);
    proxyMonPanel_->SetSize(fieldRect);
    proxyMonPanel_->Refresh();
}

// -------------------------------------------------------------------
//  Network monitor timer — updates status bar field 1
// -------------------------------------------------------------------
void MainFrame::onNetMonTimer(wxTimerEvent&) {
    if (!controller_ || !netMonPanel_) return;
    NetworkMonitor* netMon = controller_->getNetworkMonitor();
    if (!netMon || !netMon->IsEnabled()) return;
    bool connected = netMon->IsConnected();
    if (connected != netMonConnected_) {
        netMonConnected_ = connected;
        netMonPanel_->Refresh();
    }
}

void MainFrame::onProxyMonTimer(wxTimerEvent&) {
    if (!controller_) return;
    // Scan and adopt dangling standalone proxies in background.
    // UI-test gate (VALIDPROXY_NO_ADOPT=1): skip adoption in sandbox test
    // apps — see the comment in startMonitoring() for the hang rationale.
    char adoptEnv[2] = {0};
    if (GetEnvironmentVariableA("VALIDPROXY_NO_ADOPT", adoptEnv, 2) == 0) {
        std::thread([this]() {
            controller_->adoptDanglingStandaloneProxies();
        }).detach();
    }
    // Update alive count in status bar
    int aliveCount = controller_->getRunningStandaloneCount();
    updateProxyMonStatus(true, aliveCount);

    // Periodic silent probe of watched standalone proxies: reuses the online
    // test machinery (ProxyTester local-port end-to-end + updateTestResult +
    // WARN log on failure). isRunning_ inside AppController prevents overlap
    // with a manual trigger or another test. Never closes the process.
    // 方案 B：silent 探活独立于悬浮窗开关，由 independent_probe.enabled 门控。
    if (controller_->isIndependentProbeEnabled()) {
        controller_->testOnlineProxiesAsync(this, true);
    }
}

// ── Bottom shared view (spec 2026-11-03 v1.2 §3.8) ──────────────────
void MainFrame::onBottomViewSelected(wxCommandEvent& event) {
    switchBottomView(event.GetSelection());
}

void MainFrame::onBottomViewTimer(wxTimerEvent&) {
    // Only the visible page refreshes; hidden pages call no controller API.
    // Page indices (owner request 2026-11-05): 0=任务 1=任务进度 2=日志.
    if (bottomViewIndex_ == 0 && taskMonitorPanel_) taskMonitorPanel_->refreshNow();
    if (bottomViewIndex_ == 1 && batchQueuePanel_)  batchQueuePanel_->refreshNow();
    updateQueueBadge();
}

// Queue-count badge (spec 2026-11-06 §2.4): "排队: N" beside the 监控 radio.
// Only touches the control when N actually changed (a 1s SetLabel churn
// repaints the bottom panel for no reason). Finished rows never count; the
// badge tracks QUEUED depth only.
void MainFrame::updateQueueBadge() {
    if (!queueBadge_ || !controller_) return;
    const long depth = static_cast<long>(controller_->getTaskQueueSnapshot().queueDepth);
    if (depth == badgeQueueDepth_) return;
    badgeQueueDepth_ = depth;
    if (depth <= 0) {
        queueBadge_->SetLabel(wxString());
        queueBadge_->Hide();
    } else {
        queueBadge_->SetLabel(i18n::wxf(i18n::StrId::MainFrame_Status_QueueBadge, { wxString::Format("%ld", depth) }));
        queueBadge_->Show();
    }
    bottomPanel_->Layout();
}

void MainFrame::switchBottomView(int index) {
    if (index < 0 || index > 2) return;
    bottomViewIndex_ = index;
    // Index order matches the 监控 radio options: 0=任务 1=任务进度 2=日志.
    wxWindow* pages[3] = { static_cast<wxWindow*>(taskMonitorPanel_),
                           static_cast<wxWindow*>(batchQueuePanel_),
                           logPanel_ };
    for (int i = 0; i < 3; ++i) {
        if (!pages[i]) continue;
        pages[i]->Show(i == index);   // hidden pages drop out of CalcMin/DoLayout
    }
    if (taskMonitorPanel_) taskMonitorPanel_->setActive(index == 0);
    if (batchQueuePanel_)  batchQueuePanel_->setActive(index == 1);
    if (bottomViewRadio_ && bottomViewRadio_->GetSelection() != index) {
        bottomViewRadio_->SetSelection(index);   // keep radio in sync on programmatic switches
    }
    if (index == 0 && taskMonitorPanel_) taskMonitorPanel_->refreshNow();
    if (index == 1 && batchQueuePanel_)  batchQueuePanel_->refreshNow();
    bottomPanel_->Layout();
    wxYield();
    bottomPanel_->Update();
    bottomPanel_->Refresh();
}

void MainFrame::updateProxyMonStatus(bool enabled, int aliveCount) {
    if (!proxyMonPanel_) return;
    proxyMonEnabled_ = enabled;
    proxyAliveCount_ = aliveCount;
    proxyMonPanel_->Refresh();
}

void MainFrame::startProxyMonitor(int intervalMs) {
    if (proxyMonTimer_) {
        proxyMonTimer_->Stop();
        delete proxyMonTimer_;
    }
    proxyMonTimer_ = new wxTimer(this, ID_PROXYMON_TIMER);
    Bind(wxEVT_TIMER, &MainFrame::onProxyMonTimer, this, ID_PROXYMON_TIMER);
    proxyMonTimer_->Start(intervalMs);
    Logger::write(std::string("[MainFrame] startProxyMonitor: intervalMs=")
        + std::to_string(intervalMs), LogLevel::DEBUG);
    updateProxyMonStatus(true, 0);
}

void MainFrame::stopProxyMonitor() {
    if (proxyMonTimer_) {
        proxyMonTimer_->Stop();
        delete proxyMonTimer_;
        proxyMonTimer_ = nullptr;
    }
    updateProxyMonStatus(false, 0);
}

// -------------------------------------------------------------------
//  Event handlers — menus
// -------------------------------------------------------------------
void MainFrame::onClose(wxCloseEvent& event) {
    // Signal cancellation and let destructor handle cleanup
    if (controller_) {
        controller_->cancelTest();
    }

    // ── TrayIcon must be removed from shell BEFORE frame is destroyed -----
    // If the tray icon remains registered after the frame is destroyed,
    // the shell can send notifications to the now-freed hidden window,
    // and wxWidgets' message loop pumps those forever → process hangs.
    // NOTE: only RemoveIcon() here — deleting the TrayIcon object inside the
    // popup-menu nested message loop context hangs the loop; the object is
    // freed later in ~MainFrame (outer event loop), after the menu returned
    // and its handler was popped from the tray's hidden window.
    if (trayIcon_) {
        Logger::write("[MainFrame][onClose] RemoveTrayIcon before frame destroy", LogLevel::DEBUG);
        trayIcon_->RemoveIcon();
    }

    event.Skip();  // Allow frame destruction to proceed
}

void MainFrame::onIconize(wxIconizeEvent& event) {
    if (event.IsIconized() && trayIcon_) {
        // 最小化时隐藏到托盘（不进任务栏）；恢复由托盘左键双击完成
        // (TrayIcon::onLeftDClick → Show+Maximize 切换语义)。
        Hide();
        // 不调用 event.Skip()：吃掉最小化事件，避免任务栏出现最小化窗口
        return;
    }
    event.Skip();
}

void MainFrame::onMenuImportSub(wxCommandEvent&) {
    if (controller_ && controller_->isBusy()) {
        wxMessageBox(i18n::wx(i18n::StrId::Subscription_Message_QueueBusySave),
                     i18n::wx(i18n::StrId::Subscription_Dialog_TaskInProgress),
                     wxOK | wxICON_WARNING);
        return;
    }
    wxTextEntryDialog dlg(this, "Enter subscription URL:", "Import Subscription", "");

    if (dlg.ShowModal() == wxID_OK) {
        wxString url = dlg.GetValue();
        if (!url.empty()) {
            controller_->importSubscription(url.ToStdString(), this);
        }
    }
}

void MainFrame::onMenuImportProxyFile(wxCommandEvent&) {
    if (!controller_) return;
    const std::string subId = subPanel_ ? subPanel_->getSelectedSubId() : std::string();
    if (subId.empty()) {
        wxMessageBox(i18n::wx(i18n::StrId::ImportProxy_Message_NoSubscription),
                     i18n::wx(i18n::StrId::ImportProxy_Dialog_Title),
                     wxOK | wxICON_INFORMATION);
        return;
    }

    static wxString lastImportDir;
    wxFileDialog dlg(this, i18n::wx(i18n::StrId::ImportProxy_Dialog_Title),
                     lastImportDir, "",
                     i18n::wx(i18n::StrId::ImportProxy_FileDialog_Wildcard),
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() != wxID_OK) return;
    const wxString path = dlg.GetPath();
    if (path.empty()) return;
    lastImportDir = wxFileName(path).GetPath();
    controller_->importProxiesFromFileAsync(
        std::filesystem::path(path.ToStdWstring()), subId, this);
}

void MainFrame::onMenuSyncDb(wxCommandEvent&) {
    wxTextEntryDialog dlg(this, "Source DB:", "Sync Database", "");
    if (dlg.ShowModal() != wxID_OK) return;
    std::string src = dlg.GetValue().ToStdString();

    wxTextEntryDialog dlg2(this, "Target DB:", "Sync Database", "");
    if (dlg2.ShowModal() != wxID_OK) return;
    std::string dst = dlg2.GetValue().ToStdString();

    // TODO: prompt for confirmation
    // controller_->syncDatabasesAsync(src, dst, this);
}

namespace {

// Runs the requested cloud operation off the UI thread and reports back through
// the frame's status bar. Network IO must never run on the wx main thread.
void runCloudOperationAsync(MainFrame* frame, sqlite3* db, const std::string& localConfigPath,
                            const std::string& remoteDir, bool push) {
    std::thread([frame, db, localConfigPath, remoteDir, push]() {
        net::WebDavCredentials credentials;
        std::string credError;
        if (!net::WebDavCredentialsStore::load(credentials, credError)) {
            frame->CallAfter([frame, credError, push]() {
                frame->SetStatusText(wxString::FromUTF8(credError.c_str()));
                if (push) {
                    wxMessageBox(wxString::FromUTF8(credError.c_str()),
                                 i18n::wx(i18n::StrId::MainFrame_Dialog_CloudSyncTitle),
                                 wxOK | wxICON_WARNING, frame);
                }
            });
            return;
        }

        net::WebDavClient client(credentials, "https://dav.jianguoyun.com/dav/");
        db::models::SubitemDAO subDao(db);
        service::CloudSyncService sync(client, remoteDir, localConfigPath, subDao);

        service::CloudSyncResult primary;
        std::string message;
        if (push) {
            const service::CloudSyncResult cfgResult = sync.pushConfig();
            primary = sync.pushSubscriptions();
            message = primary.detail + (cfgResult.ok ? "" : (i18n::u8(i18n::StrId::MainFrame_Status_ConfigFailedSuffix) + cfgResult.error));
            primary.ok = primary.ok && cfgResult.ok;
        } else {
            primary = sync.pullSubscriptions();
            message = primary.ok ? primary.detail : primary.error;
        }

        const bool ok = primary.ok;
        frame->CallAfter([frame, message, ok, push]() {
            static_cast<wxFrame*>(frame)->SetStatusText(wxString::FromUTF8(message.c_str()));
            // Downloading (pull) is silent: status bar + log only. Upload keeps
            // its explicit result dialog (it is already user-confirmed).
            if (push) {
                wxMessageBox(wxString::FromUTF8(message.c_str()),
                             i18n::wx(i18n::StrId::MainFrame_Dialog_CloudSyncTitle),
                             wxOK | (ok ? wxICON_INFORMATION : wxICON_ERROR), frame);
            }
        });
    }).detach();
}

} // namespace

void MainFrame::onMenuCloudPullSubs(wxCommandEvent&) {
    const std::string localConfigPath =
            (std::filesystem::path(utils::getExecutableDir()) / "config.json").string();
    runCloudOperationAsync(this, db_, localConfigPath, "validproxy", /*push=*/false);
}

void MainFrame::onMenuCloudPush(wxCommandEvent&) {
    // Defense in depth: the menu item is greyed out at startup, but the gate is
    // re-evaluated here so a stale enable state can never trigger an upload.
    if (!service::isUploadEnabled()) {
        wxMessageBox(i18n::wx(i18n::StrId::MainFrame_Dialog_UploadDisabled),
                     i18n::wx(i18n::StrId::MainFrame_Dialog_UploadTitle), wxOK | wxICON_WARNING, this);
        return;
    }
    const wxString confirm = i18n::wx(i18n::StrId::MainFrame_Dialog_UploadConfirm);
    if (wxMessageBox(confirm, i18n::wx(i18n::StrId::MainFrame_Dialog_UploadTitle), wxYES_NO | wxICON_QUESTION, this) != wxYES) {
        return;
    }
    const std::string localConfigPath =
            (std::filesystem::path(utils::getExecutableDir()) / "config.json").string();
    runCloudOperationAsync(this, db_, localConfigPath, "validproxy", /*push=*/true);
}


void MainFrame::onMenuExit(wxCommandEvent&) {
    Close();
}

void MainFrame::onMenuUpdateAll(wxCommandEvent&) {
    syncToolbarState();
    setOperationState(OperationType::UPDATE);
    controller_->updateAllSubscriptionsAsync(this);
}

void MainFrame::onMenuFindProxy(wxCommandEvent&) {
    setOperationState(OperationType::FIND);
    setStatusText(0, L"Finding first working proxy…");
    controller_->findFirstProxyAsync(this);
}

void MainFrame::onMenuFindBest(wxCommandEvent&) {
    setOperationState(OperationType::FIND);
    setStatusText(0, L"Finding best proxy…");
    controller_->findBestProxyAsync(this);
}

void MainFrame::onMenuDedup(wxCommandEvent&) {
    // Queued now (spec §2.5-G14): DEDUP used to run on a bare detached thread
    // OUTSIDE TaskQueue, racing the batch/update workers over profileitem/
    // subitem. The queue serialises it; DEDUP_OK/DEDUP_FAIL status events
    // drive onStatusUpdate (OK = non-modal status-bar text, FAIL = modal).
    setStatusNotice(i18n::wx(i18n::StrId::MainFrame_Status_QueuedDedup));
    controller_->deduplicateAsync(this);
}

void MainFrame::onMenuExportShareLink(wxCommandEvent&) {
    std::tuple<bool, int, std::string> exportResult = controller_->exportShareLinks();
    bool ok = std::get<0>(exportResult);
    int count = std::get<1>(exportResult);
    if (ok && count > 0) {
        setStatusText(0, i18n::wxf(i18n::StrId::MainFrame_Status_ExportedLinks, { wxString::Format("%d", count), wxString::FromUTF8(std::get<2>(exportResult).c_str()) }));
    } else if (ok) {
        setStatusText(0, i18n::wx(i18n::StrId::MainFrame_Status_NoValidProxy));
    } else {
        setStatusText(0, i18n::wx(i18n::StrId::MainFrame_Status_ExportFailed));
    }
}

void MainFrame::onMenuGenerateConfig(wxCommandEvent&) {
    wxTextEntryDialog dlg(this, "Enter profile IndexId:", "Generate Config", "");
    if (dlg.ShowModal() != wxID_OK) return;
    wxString idx = dlg.GetValue();

    bool ok = controller_->generateConfig(idx.ToStdString());
    wxMessageBox(ok ? "Outbound config generated." : "Index not found.",
                 "Generate Config", wxOK | (ok ? wxICON_INFORMATION : wxICON_WARNING));
}

void MainFrame::onMenuStandaloneMonitor(wxCommandEvent&) {
    if (!config_.proxy_process_monitor.enabled) {
        wxMessageBox(i18n::wx(i18n::StrId::MainFrame_Dialog_MonitorDisabled), i18n::wx(i18n::StrId::MainFrame_Dialog_NoticeTitle),
                     wxOK | wxICON_INFORMATION);
        return;
    }
    if (!floatingWidget_) {
        floatingWidget_ = new StandaloneFloatingWidget(config_, controller_, this);
    }
    floatingWidget_->toggleActive();
    syncFloatingWidgetControls();
}

void MainFrame::syncFloatingWidgetControls() {
    const bool on = floatingWidget_ && floatingWidget_->isActive();
    if (m_toolbar) {
        m_toolbar->ToggleTool(ID_TOOL_STANDALONE_MON, on);
    }
    if (proxyMenu_) {
        proxyMenu_->Check(ID_MENU_STANDALONE_MON, on);
    }
}

void MainFrame::onMenuLanguage(wxCommandEvent& event) {
    i18n::Language target = (event.GetId() == ID_MENU_LANGUAGE_ZH)
                                ? i18n::Language::ZhCN
                                : i18n::Language::EnUS;

    i18n::Language current = i18n::Language::ZhCN;
    if (!i18n::parseLanguage(config_.ui.language, current)) {
        current = i18n::Language::ZhCN;
    }

    if (target == current) {
        const int keepId = (current == i18n::Language::ZhCN) ? ID_MENU_LANGUAGE_ZH : ID_MENU_LANGUAGE_EN;
        menuBar_->Check(keepId, true);
        return;
    }

    const bool saved = controller_->setUiLanguage(target);
    if (saved) {
        config_ = controller_->getConfig();
    } else {
        config_ = controller_->getConfig();
    }

    i18n::Language effective = i18n::Language::ZhCN;
    if (!i18n::parseLanguage(config_.ui.language, effective)) {
        effective = i18n::Language::ZhCN;
    }
    menuBar_->Check(ID_MENU_LANGUAGE_ZH, effective == i18n::Language::ZhCN);
    menuBar_->Check(ID_MENU_LANGUAGE_EN, effective == i18n::Language::EnUS);

    const wxString title = i18n::wx(i18n::StrId::MainFrame_Message_LanguageTitle);
    if (saved) {
        wxMessageBox(i18n::wx(i18n::StrId::MainFrame_Message_RestartToApply),
                     title, wxOK | wxICON_INFORMATION, this);
        Logger::write(i18n::u8f(i18n::StrId::MainFrame_Status_LanguagePendingRestart,
                                { i18n::languageCode(target) }),
                      LogLevel::INFO);
        if (statusBar_) {
            statusBar_->SetStatusText(
                i18n::wxf(i18n::StrId::MainFrame_Status_LanguagePendingRestart,
                          { wxString(i18n::languageCode(target)) }),
                0);
        }
    } else {
        wxMessageBox(i18n::wx(i18n::StrId::MainFrame_Message_LanguageSaveFailed),
                     title, wxOK | wxICON_WARNING, this);
    }
}

void MainFrame::onMenuConfig(wxCommandEvent&) {
    if (configDialog_) {
        delete configDialog_;
        configDialog_ = nullptr;
    }
    // 使用进程级生效配置路径（-c/--config），避免与 saveConfig 写不同文件。
    std::string configPath = config::activeConfigPath();
    configDialog_ = new ConfigDialog(this, controller_->getConfig(), db_, configPath);
    if (configDialog_->ShowModal() == wxID_OK) {
        config::AppConfig cfg = configDialog_->getConfig();
        // Saving config while a USER-INITIATED async operation is running
        // would race the worker thread's config_ reads — keep the guard for
        // those. The periodic silent probe is a background task that does NOT
        // hold isRunning_: it snapshots the config fields it needs under
        // configMutex_, so ordinary config saves are allowed while ONLY the
        // probe runs (isRunning()==false). Under the probe+user-op concurrent
        // state (probe started first, user op then allowed) both flags are
        // true — the old !isOnlineProbeRunning() clause would have bypassed
        // the save guard there, so we now check isRunning() alone.
        if (controller_->isRunning()) {
            wxMessageBox(i18n::wx(i18n::StrId::MainFrame_Dialog_BusySaveConfig), i18n::wx(i18n::StrId::MainFrame_Dialog_BusyTitle), wxOK | wxICON_WARNING);
            return;
        }
        bool dbPathChanged = !cfg.database_path.empty() && cfg.database_path != config_.database_path;
        // Switching the live database replaces the sqlite3* handle that the
        // periodic silent probe also uses. The probe is a BACKGROUND task that
        // CAN be stopped, so it must be quiesced instead of blocking the
        // switch: with a probe interval as short as the probe duration
        // (production: check_interval_ms = 5000) the "probe is running" flag
        // is almost permanently true, and refusing the switch made switching
        // the database practically impossible.
        // A USER-INITIATED operation, however, may be mutating the old
        // handle and cannot be cancelled from here: that case is refused.
        db_switch_policy::Decision dbSwitchDecision =
            db_switch_policy::Decision::Allow;
        if (dbPathChanged) {
            // Three-state probe-aware decision stays (QuiesceProbe must keep
            // quiescing the silent probe before the handle swap — see the
            // quiesceOnlineProbe() call below). ON TOP of that, a QUEUED task
            // now also refuses the switch (spec 2026-11-06 §2.6-3): the next
            // queued task would reopen and run against the NEW database via
            // ensureDatabaseInitialized(), silently migrating work that was
            // enqueued against the old one.
            dbSwitchDecision = db_switch_policy::decide(
                controller_->isRunning(), controller_->isOnlineProbeRunning());
            if (dbSwitchDecision ==
                db_switch_policy::Decision::RefuseUserOperation) {
                wxMessageBox(i18n::wx(i18n::StrId::MainFrame_Dialog_BusySwitchDb), i18n::wx(i18n::StrId::MainFrame_Dialog_BusyTitle), wxOK | wxICON_WARNING);
                return;
            }
            // Queue check independent of the decision: queued tasks exist
            // precisely while isRunning()==false (they only set busy_ when the
            // worker picks them up), so BOTH Allow and QuiesceProbe can still
            // carry a backlog.
            if (controller_->getTaskQueueSnapshot().queueDepth > 0) {
                wxMessageBox(i18n::wx(i18n::StrId::MainFrame_Dialog_BusyQueueSwitchDb),
                             i18n::wx(i18n::StrId::MainFrame_Dialog_TaskRunningTitle), wxOK | wxICON_WARNING);
                return;
            }
        }
        std::string oldDbPath = config_.database_path;
        // Capture old network monitor settings BEFORE saveConfig updates config_
        bool oldNetMonEnabled = controller_->getNetworkMonitor()->IsEnabled();
        int oldNetMonInterval = config_.network_monitor.checkIntervalMs;
        int oldNetMonTimeout = config_.network_monitor.checkTimeoutMs;
        // Capture old proxy-process-monitor + checkUrls values BEFORE config_
        // is overwritten by cfg (bugfix 2026-09-17: reading them after
        // config_ = cfg made the comparisons always-false, so hot-apply of the
        // proxy monitor switch / interval and netmon checkUrls never ran —
        // the status-bar dot stayed green after disabling the monitor).
        bool oldProxyMonEnabled = config_.proxy_process_monitor.enabled;
        int oldProxyMonInterval = config_.proxy_process_monitor.checkIntervalMs;
        bool oldProbeEnabled = config_.independent_probe.enabled;
        std::vector<std::string> oldNetMonCheckUrls = config_.network_monitor.checkUrls;
        bool saveOk = controller_->saveConfig(cfg);
        if (!saveOk) {
            wxMessageBox("Failed to save configuration to file.\n"
                         "Your changes may not persist after restart.",
                         "Save Error", wxOK | wxICON_WARNING);
        }
        // Sync MainFrame::config_ with AppController::config_ so downstream
        // entry points (e.g. onMenuStandaloneMonitor) do not read a stale
        // proxy_process_monitor.enabled value and pop a false "not enabled"
        // warning after the user just saved the new value via the dialog.
        config_ = cfg;

        // Detect network monitor changes
        bool netMonSettingsChanged = (cfg.network_monitor.enabled != oldNetMonEnabled) ||
                                     (cfg.network_monitor.checkUrls != oldNetMonCheckUrls) ||
                                     (cfg.network_monitor.checkIntervalMs != oldNetMonInterval) ||
                                     (cfg.network_monitor.checkTimeoutMs != oldNetMonTimeout);

        if (netMonSettingsChanged) {
            controller_->restartNetworkMonitor();
            if (netMonPanel_) {
                netMonPanel_->Show(cfg.network_monitor.enabled);
                repositionNetMonPanel();
            }
        }

        // Detect proxy process monitor / independent probe changes.
        // Timer stays alive when EITHER switch is on (it drives the widget
        // refresh, dangling adoption AND the silent probe cadence).
        bool proxyMonEnabledChanged = (cfg.proxy_process_monitor.enabled != oldProxyMonEnabled);
        bool proxyMonIntervalChanged = (cfg.proxy_process_monitor.checkIntervalMs != oldProxyMonInterval);
        bool probeEnabledChanged = (cfg.independent_probe.enabled != oldProbeEnabled);
        bool needProxyMonTimer = cfg.proxy_process_monitor.enabled || cfg.independent_probe.enabled;
        if (proxyMonEnabledChanged || proxyMonIntervalChanged || probeEnabledChanged) {
            if (needProxyMonTimer) {
                startProxyMonitor(cfg.proxy_process_monitor.checkIntervalMs);
                if (!cfg.proxy_process_monitor.enabled) {
                    updateProxyMonStatus(false, 0);   // 保持灰点（仅探活模式）
                }
            } else {
                stopProxyMonitor();
            }
        }

        // Hot-apply the new config to the floating widget (interval restart,
        // hide when monitoring is disabled) and re-sync the toggle controls.
        if (floatingWidget_) {
            floatingWidget_->applySettings(cfg);
        }
        syncFloatingWidgetControls();

        // Apply log level changes
        Logger::setFileLevel(Logger::stringToLevel(cfg.log_file_level));
        Logger::setConsoleLevel(Logger::stringToLevel(cfg.log_console_level));

        // Keep the log panel's visible level filter in sync with the new console level
        if (logPanel_) {
            logPanel_->setInitialLogLevel(Logger::stringToLevel(cfg.log_console_level));
        }

        // If database path changed, switch to the new database at runtime
        if (cfg.database_path != oldDbPath && !cfg.database_path.empty()) {
            // The periodic silent probe keeps the current sqlite3* handle for
            // the whole round, so it MUST be stopped before the handle is
            // swapped (otherwise the switch would be a use-after-free).
            // The UI thread is blocked here, so the monitor timer cannot
            // start a new probe round in between.
            bool probeQuiesced = true;
            if (dbSwitchDecision == db_switch_policy::Decision::QuiesceProbe) {
                probeQuiesced = controller_->quiesceOnlineProbe();
            }
            sqlite3* newDb = nullptr;
            if (probeQuiesced) {
                newDb = controller_->switchDatabase(cfg.database_path);
            }

            if (!probeQuiesced) {
                // The probe thread could not be stopped: keep the current
                // database and restore the saved path.
                cfg.database_path = oldDbPath;
                controller_->saveConfig(cfg);
                wxMessageBox("The periodic probe could not be stopped, so the "
                             "database was not switched.\n"
                             "The previous database path has been restored.",
                             "Database Error", wxOK | wxICON_ERROR);
            } else if (newDb) {
                db_ = newDb;

                // Notify UIApp so main.cpp can close the correct handle on exit
                if (UIApp* uiApp = wxDynamicCast(wxApp::GetInstance(), UIApp)) {
                    uiApp->setDb(newDb);
                }

                // Update config path
                config_.database_path = cfg.database_path;
                if (statusBar_) {
                    statusBar_->SetStatusText(wxString::FromUTF8(cfg.database_path), 4);
                }

                // Refresh all panels with the new database
                if (subPanel_ && controller_) {
                    controller_->loadSubscriptionsAsync(this);
                }
                // Reload proxy list (empty subId = show all / first sub)
                if (subPanel_ && !subPanel_->getSubscriptions().empty()) {
                    std::string firstSubId = subPanel_->getSubscriptions()[0].id;
                    if (proxyPanel_ && controller_) {
                        controller_->loadProxiesAsync(firstSubId, this);
                    }
                } else {
                    if (proxyPanel_ && controller_) {
                        controller_->loadProxiesAsync("", this);
                    }
                }

                setStatusText(0, L"Switched to database: " + wxString::FromUTF8(cfg.database_path));
            } else {
                // Failed to open new database — restore old path in config
                cfg.database_path = oldDbPath;
                bool restoreOk = controller_->saveConfig(cfg);
                if (!restoreOk) {
                    wxMessageBox("Failed to restore previous database path in config file.\n"
                                 "You may need to manually edit config.json.",
                                 "Save Error", wxOK | wxICON_WARNING);
                }
                wxMessageBox("Failed to open the selected database file.\n"
                             "The previous database path has been restored.",
                             "Database Error", wxOK | wxICON_ERROR);
            }
        }
    }
    delete configDialog_;
    configDialog_ = nullptr;
}

void MainFrame::onMenuAutoTask(wxCommandEvent&) {
    // Queued now (spec 2026-11-06 §2.5-G3): the single-worker TaskQueue is the
    // mutex — no modal "operation in progress" refusal. No setOperationState:
    // the cancel tool reflects what is RUNNING (syncToolbarState via the 1s
    // timer), not what the last click enqueued.
    const std::size_t ahead = controller_->getTaskQueueSnapshot().queueDepth;
    setStatusNotice(ahead > 0
        ? i18n::wxf(i18n::StrId::MainFrame_Status_QueuedAutoTask, { wxString::Format("%zu", ahead) })
        : i18n::wx(i18n::StrId::MainFrame_Status_AutoTaskStarted));
    controller_->runAutoTaskAsync(this);
}

void MainFrame::onMenuAutoTaskResume(wxCommandEvent&) {
    // Same queued semantics as onMenuAutoTask (spec §2.5-G4).
    const std::size_t ahead = controller_->getTaskQueueSnapshot().queueDepth;
    setStatusNotice(ahead > 0
        ? i18n::wxf(i18n::StrId::MainFrame_Status_QueuedResumeAutoTask, { wxString::Format("%zu", ahead) })
        : i18n::wx(i18n::StrId::MainFrame_Status_ResumeAutoTaskStarted));
    controller_->resumeAutoTaskAsync(this);
}

void MainFrame::onMenuAbout(wxCommandEvent&) {
    const wxString info = i18n::wxf(
        i18n::StrId::MainFrame_Dialog_AboutText,
        { wxString::FromUTF8(APP_NAME),
          wxString::FromUTF8(APP_VERSION),
          wxString::FromUTF8(APP_VERSION_FULL),
          wxString::FromUTF8(APP_GIT_TAG),
          wxString::FromUTF8(APP_GIT_COMMIT),
          wxString::FromUTF8(APP_BUILD_TYPE),
          wxString::FromUTF8(APP_BUILD_TIME),
          wxString::FromUTF8(__VERSION__),
          wxString::FromUTF8(APP_CRT_ABI) });

    wxMessageBox(info,
                 i18n::wx(i18n::StrId::MainFrame_Dialog_AboutTitle),
                 wxOK | wxICON_INFORMATION,
                 this);
}

// -------------------------------------------------------------------
//  Event handlers — toolbar
// -------------------------------------------------------------------
void MainFrame::onToolUpdateAll(wxCommandEvent& event) {
    onMenuUpdateAll(event);
}

void MainFrame::onTestSubscription(SubscriptionTestEvent& evt) {
    syncToolbarState();
    setOperationState(OperationType::TEST);
    controller_->testSubscriptionAsync(evt.getSubId(), this);
    setStatusText(0, L"Testing subscription…");
}

void MainFrame::onToolTest(wxCommandEvent& event) {
    // Queued now (spec 2026-11-06 §2.5-G5): the single-worker TaskQueue
    // serialises TEST_ALL behind whatever runs — no modal refusal. The
    // cancel tool is enabled by the 1s syncToolbarState poll only while the
    // batch ACTUALLY runs (enqueuing alone must not light it up).
    if (!controller_) { (void)event; return; }
    const std::size_t ahead = controller_->getTaskQueueSnapshot().queueDepth;
    setStatusNotice(ahead > 0
        ? i18n::wxf(i18n::StrId::MainFrame_Status_QueuedTestAll, { wxString::Format("%zu", ahead) })
        : wxString(L"Testing all proxies…"));
    controller_->testAllProxiesAsync(this);
    (void)event;
}

void MainFrame::onToolCancel(wxCommandEvent&) {
    if (controller_) {
        controller_->cancelTest();
    }
    setOperationState(OperationType::NONE);
    setStatusText(0, i18n::wx(i18n::StrId::MainFrame_Status_Cancelled));
}

void MainFrame::onToolRegion(wxCommandEvent& event) {
    if (!controller_) { (void)event; return; }
    // G8 ungated (spec 2026-11-06 §2.2-A): queueing IS the mutual exclusion,
    // no modal refusal. Same path as the right-click 「批量解析地区」 entry
    // (ProxyListPanel::onBatchResolveRegion), full scope: subId = "".
    const std::size_t ahead = controller_->getTaskQueueSnapshot().queueDepth;
    setStatusNotice(ahead > 0
        ? i18n::wxf(i18n::StrId::MainFrame_Status_QueuedResolveRegion, { wxString::Format("%zu", ahead) })
        : i18n::wx(i18n::StrId::MainFrame_Status_ResolveRegionStarted));
    controller_->resolveRegionsBatchAsync(this, "");
    (void)event;
}

void MainFrame::onToolDedup(wxCommandEvent& event) {
    onMenuDedup(event);
}

void MainFrame::onToolImport(wxCommandEvent& event) {
    onMenuImportSub(event);
}

void MainFrame::onToolConfig(wxCommandEvent& event) {
    onMenuConfig(event);
}

void MainFrame::onToolSync(wxCommandEvent&) {
    setOperationState(OperationType::SYNC);
    setStatusText(0, i18n::wx(i18n::StrId::MainFrame_Status_Syncing));
    if (controller_) {
        controller_->syncDatabasesAsync(this);
    }
}

// -------------------------------------------------------------------
//  Event handler — frame resize
// -------------------------------------------------------------------
void MainFrame::onResize(wxSizeEvent& event) {
    // Let the default handler process the resize first
    event.Skip();

    // Force AUI manager to update layout on resize
    // wxAuiToolBar automatically re-layouts controls when managed by AUI
    auiManager_->Update();
}

void MainFrame::onSearchBoxEnter(wxCommandEvent& event) {
    wxString query = m_searchBox->GetValue();
    setStatusText(0, "Search: " + query);
    if (m_searchTargetChoice->GetSelection() == 0) {
        if (proxyPanel_) {
            proxyPanel_->filterBySearch(query);
        }
    } else {
        if (subPanel_) {
            subPanel_->filterBySearch(query);
        }
    }
    (void)event;
}

void MainFrame::onSearchTextChanged(wxCommandEvent& event) {
    if (m_searchTargetChoice->GetSelection() == 0) {
        if (proxyPanel_) {
            proxyPanel_->filterBySearch(m_searchBox->GetValue());
        }
    } else {
        if (subPanel_) {
            subPanel_->filterBySearch(m_searchBox->GetValue());
        }
    }
    (void)event;
}

void MainFrame::onSearchClear(wxCommandEvent& event) {
    m_searchBox->SetValue("");
    // Clear both panels regardless of toggle
    if (proxyPanel_) {
        proxyPanel_->filterBySearch("");
    }
    if (subPanel_) {
        subPanel_->filterBySearch("");
    }
    (void)event;
}

void MainFrame::onToggleDetailPane(wxCommandEvent&) {
    wxAuiPaneInfo& pane = auiManager_->GetPane("detailPane");
    if (pane.IsOk()) {
        bool newVisible = !pane.IsShown();
        pane.Show(newVisible);
        detailPaneVisible_ = newVisible;
        if (newVisible) {
            pane.BestSize(320, -1);
        }
        auiManager_->Update();
    }
}

// -------------------------------------------------------------------
//  StatusUpdateEvent handler — routes refresh commands to panels,
//  status bar, and log window.  DEDUP_OK completion is non-modal
//  (status-bar text + ledger COMPLETED row + REPORT log); only
//  DEDUP_FAIL keeps its modal (spec v1.2 增补 2026-11-11).
// -------------------------------------------------------------------
void MainFrame::onStatusUpdate(StatusUpdateEvent& event) {
    const std::string text = event.getText();

    // ── Step 1: status-bar human-readable text ─────────────
    const std::string status = ui::refresh_cmd::statusTextFor(text);
    if (!status.empty()) {
        statusTextPending_ = status;
        statusTextProtected_ = true;
        setStatusText(0, wxString::FromUTF8(status));
    }

    // ── Step 2: panel reload ───────────────────────────────
    if (text == std::string(ui::refresh_cmd::kDedupOk)) {
        if (subPanel_ && controller_) {
            controller_->loadSubscriptionsAsync(this);
        }
        if (proxyPanel_ && subPanel_) {
            const std::string currentSubId = subPanel_->getSelectedSubId();
            if (!currentSubId.empty()) {
                controller_->loadProxiesAsync(currentSubId, this);
            }
        }
        // Completion feedback is the status-bar text written in Step 1;
        // no modal — the task ledger keeps the COMPLETED row (V9).
        return;
    }
    if (text == std::string(ui::refresh_cmd::kDedupFail)) {
        wxMessageBox("Dedup failed.", "Dedup",
                     wxOK | wxICON_WARNING);
        setStatusText(0, "Dedup failed.");
        return;
    }
    if (text == std::string(ui::refresh_cmd::kRegionResolveDone) ||
        text == std::string(ui::refresh_cmd::kRowsChanged)) {
        if (proxyPanel_) {
            proxyPanel_->reloadFromDatabase();
        }
        // ProfileItem changes (Region / SubId) may also shift the
        // "有效" count in the subscription panel (e.g. region
        // resolution after a test run); refresh subscription counts
        // as well.
        if (subPanel_ && controller_) {
            controller_->loadSubscriptionsAsync(this);
        }
        return;
    }
    if (text == std::string(ui::refresh_cmd::kResultsChanged)) {
        if (proxyPanel_) {
            proxyPanel_->refreshResults();
        }
        // ProfileExItem.Delay changes directly affect the "有效"
        // count in the subscription panel.
        if (subPanel_ && controller_) {
            controller_->loadSubscriptionsAsync(this);
        }
        return;
    }

    // ── Unknown: distinguish protocol drift from normal text ─
    if (text.rfind("DATA_", 0) == 0) {
        Logger::write("Unknown refresh command: " + text, LogLevel::WARN);
        return;
    }
    // Explicit status message (e.g. the import summary): take over the
    // refresh-protection slot so an async list reload writes THIS text back
    // instead of replacing it with "Loaded subscription"/"数据已更新".
    statusTextPending_ = text;
    statusTextProtected_ = true;
    setStatusText(0, wxString::FromUTF8(text));
}

// -------------------------------------------------------------------
//  Rewrite the refresh-command status text after the async panel
//  load completes, preventing "Loaded subscription: ..." from
//  overwriting the Chinese command message.
// -------------------------------------------------------------------
void MainFrame::rewriteRefreshStatusText() {
    const std::string status = statusTextPending_;
    if (!status.empty()) {
        setStatusText(0, wxString::FromUTF8(status));
        statusTextPending_.clear();
    }
}

// -------------------------------------------------------------------
//  OnlineProbeFinishedEvent handler — periodic silent probe completed.
//  It updated only the tested rows (ProfileExItem), so refresh exactly
//  those rows incrementally — no full 53k-row reload.
// -------------------------------------------------------------------
void MainFrame::onOnlineProbeFinished(OnlineProbeFinishedEvent& event) {
    if (proxyPanel_) {
        proxyPanel_->refreshResultsFor(event.getIndexIds());
    }
}
