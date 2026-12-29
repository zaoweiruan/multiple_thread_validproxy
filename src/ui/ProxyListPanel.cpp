#include "ProxyListPanel.h"
#include "i18n/I18nWx.h"
#include "AppController.h"
#include "Events.h"
#include "Logger.h"
#include "ProxyDragDropPayload.h"
#include "ProxyListSearch.h"
#include "Utils.h"
#include "MainFrame.h"
#include "TestOnlineResultDialog.h"

#include <wx/sizer.h>
#include <wx/dataview.h>
#include <wx/dataobj.h>
#include <wx/dnd.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>

#include <chrono>
#include <unordered_set>

// Double-click timeout for MSW workaround.
// wxDataViewMainWindow registers its window class without CS_DBLCLKS on MSW,
// so wxEVT_DATAVIEW_ITEM_ACTIVATED never fires on double-click.
// We detect double-click via rapid consecutive selection of the same item instead.
#ifdef __WXMSW__
static const long DBLCLICK_TIMEOUT_MS = static_cast<long>(::GetDoubleClickTime());
#else
static const long DBLCLICK_TIMEOUT_MS = 500;
#endif

// Context menu command IDs — must be unique to avoid wxID_ANY collisions
enum {
    ID_CONTEXT_TEST_PROXY     = wxID_HIGHEST + 400,
    ID_CONTEXT_EXPORT_SHARE   = wxID_HIGHEST + 401,
    ID_CONTEXT_START_PROXY    = wxID_HIGHEST + 402,
    ID_CONTEXT_RESOLVE_REGION = wxID_HIGHEST + 403,
    ID_CONTEXT_BATCH_RESOLVE_REGION = wxID_HIGHEST + 404,
    ID_CONTEXT_REFRESH        = wxID_HIGHEST + 405,
    ID_HISTORY_TIMER          = wxID_HIGHEST + 406,
    ID_CONTEXT_ADD_TO_POOL    = wxID_HIGHEST + 407,
    ID_CONTEXT_TEST_ONLINE_PROXIES = wxID_HIGHEST + 408,
    ID_DIRTY_TIMER            = wxID_HIGHEST + 409,
};

// -------------------------------------------------------------------
wxBEGIN_EVENT_TABLE(ProxyListPanel, wxPanel)
    EVT_DATAVIEW_ITEM_CONTEXT_MENU(wxID_ANY, ProxyListPanel::onContextMenu)
    EVT_MENU(ID_CONTEXT_TEST_PROXY, ProxyListPanel::onTestProxy)
    EVT_MENU(ID_CONTEXT_TEST_ONLINE_PROXIES, ProxyListPanel::onTestOnlineProxies)
    EVT_MENU(ID_CONTEXT_EXPORT_SHARE, ProxyListPanel::onExportShareLink)
    EVT_MENU(ID_CONTEXT_START_PROXY, ProxyListPanel::onStartProxy)
    EVT_MENU(ID_CONTEXT_ADD_TO_POOL, ProxyListPanel::onAddToPool)
    EVT_MENU(ID_CONTEXT_RESOLVE_REGION, ProxyListPanel::onResolveRegion)
    EVT_MENU(ID_CONTEXT_BATCH_RESOLVE_REGION, ProxyListPanel::onBatchResolveRegion)
    EVT_MENU(ID_CONTEXT_REFRESH, ProxyListPanel::onRefreshProxyList)
    EVT_DATAVIEW_SELECTION_CHANGED(wxID_ANY, ProxyListPanel::onSelectionChanged)
    EVT_TIMER(ID_HISTORY_TIMER, ProxyListPanel::onHistoryTimer)
wxEND_EVENT_TABLE()

// -------------------------------------------------------------------
ProxyListPanel::ProxyListPanel(wxWindow* parent, AppController* controller,
                                sqlite3* db)
    : wxPanel(parent, wxID_ANY),
      controller_(controller),
      db_(db),
      listCtrl_(nullptr),
      model_(nullptr)
{
    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);

    listCtrl_ = new wxDataViewCtrl(this, wxID_ANY,
                                    wxDefaultPosition, wxDefaultSize,
                                    wxDV_ROW_LINES | wxDV_MULTIPLE);

    model_ = new ProxyListModel();
    listCtrl_->AssociateModel(model_);
    model_->DecRef();  // AssociateModel took ownership

    // Periodic evaluation refresh: every 3 seconds re-read the live
    // running-session durations from the DB (on a background thread) so the
    // displayed evaluation stays in sync with the heartbeat updates without
    // blocking the UI.
    historyTimer_ = new wxTimer(this, ID_HISTORY_TIMER);
    historyTimer_->Start(3000);

    dirtyTimer_ = new wxTimer(this, ID_DIRTY_TIMER);
    dirtyTimer_->Start(1000);
    Bind(wxEVT_TIMER, &ProxyListPanel::onDirtyTimer, this, ID_DIRTY_TIMER);

    // Columns: Region | Latency ↕ | Health ↕ | Type | Host ↕ | Port | Message ↕ |
    // Starts ↕ | Runtime(ms) ↕ | # | IndexId | Failures ↕ | Remarks
    listCtrl_->AppendTextColumn("Region",   COL_REGION,   wxDATAVIEW_CELL_INERT,  90);
    listCtrl_->AppendTextColumn(L"Latency ↕", COL_DELAY,  wxDATAVIEW_CELL_INERT,  80);
    listCtrl_->AppendTextColumn(L"Health ↕", COL_HEALTH, wxDATAVIEW_CELL_INERT, 70);
    listCtrl_->AppendTextColumn("Type",     COL_TYPE,     wxDATAVIEW_CELL_INERT,  80);
    listCtrl_->AppendTextColumn(L"Host ↕",   COL_ADDRESS,  wxDATAVIEW_CELL_INERT, 100);
    listCtrl_->AppendTextColumn("Port",     COL_PORT,     wxDATAVIEW_CELL_INERT,  70);
    listCtrl_->AppendTextColumn(L"Message ↕", COL_MESSAGE,  wxDATAVIEW_CELL_INERT, 160);
    listCtrl_->AppendTextColumn(L"Starts ↕", COL_START_COUNT, wxDATAVIEW_CELL_INERT, 60);
    listCtrl_->AppendTextColumn(L"Runtime ↕", COL_TOTAL_RUNTIME_MS, wxDATAVIEW_CELL_INERT, 90);
    listCtrl_->AppendTextColumn("#",        COL_ROWNUM,   wxDATAVIEW_CELL_INERT,  40);
    listCtrl_->AppendTextColumn("IndexId",  COL_INDEXID,  wxDATAVIEW_CELL_INERT, 120);
    listCtrl_->AppendTextColumn(L"Failures ↕", COL_FAILURES, wxDATAVIEW_CELL_INERT, 80);
    listCtrl_->AppendTextColumn("Remarks",  COL_REMARKS,  wxDATAVIEW_CELL_EDITABLE, 160);

    sizer->Add(listCtrl_, 1, wxEXPAND | wxALL, 2);
    SetSizer(sizer);

    // Bind custom events for completion handling
    Bind(wxEVT_PROXY_TEST_PROGRESS, &ProxyListPanel::onProxyTestProgress, this);
    Bind(wxEVT_STANDALONE_PROXY, &ProxyListPanel::onStandaloneProxyEvent, this);
    Bind(wxEVT_RUNNING_DURATIONS_LOADED, &ProxyListPanel::onRunningDurationsLoaded, this);
    Bind(wxEVT_DATAVIEW_COLUMN_HEADER_CLICK, &ProxyListPanel::onColumnHeaderClick, this);
    Bind(wxEVT_TEST_ONLINE_PROXIES, &ProxyListPanel::onTestOnlineProxiesEvent, this);
    // Batch-test progress: rows were flushed to the DB -> refresh only those rows.
    Bind(wxEVT_PROXY_ROWS_UPDATED, &ProxyListPanel::onProxyRowsUpdated, this);

    // Double-click to start proxy
    listCtrl_->Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED, [this](wxDataViewEvent&) {
        wxCommandEvent dummy;
        onStartProxy(dummy);
    });

    // Drag source: proxies are dragged to a subscription row as the custom
    // index-id payload (see onBeginDrag).
    listCtrl_->EnableDragSource(
        wxDataFormat(wxString::FromUTF8(ui::drag_drop::kProxyDragFormatId)));
    Bind(wxEVT_DATAVIEW_ITEM_BEGIN_DRAG, &ProxyListPanel::onBeginDrag, this);
}

ProxyListPanel::~ProxyListPanel() {
    if (historyTimer_) {
        historyTimer_->Stop();
        delete historyTimer_;
        historyTimer_ = nullptr;
    }
    if (dirtyTimer_) {
        dirtyTimer_->Stop();
        delete dirtyTimer_;
        dirtyTimer_ = nullptr;
    }
}

// -------------------------------------------------------------------
// UI update helper — sets member data, resets model, selects first row.
// Called by both loadProxies overloads.
// -------------------------------------------------------------------
void ProxyListPanel::updateProxyList(const std::vector<db::models::Profileitem>& proxies,
                                      const std::vector<db::models::ProfileExItem>& exItems,
                                      const std::string& subId) {
    currentSubId_ = subId;
    allProxies_ = proxies;
    ++allProxiesGen_;
    cacheReady_ = true;

    sortState_.column = -1;
    sortState_.direction = SortDirection::None;
    proxies_ = proxies;
    exItems_ = exItems;

    proxiesGen_ = allProxiesGen_;
    proxiesFull_ = true;

    model_->setData(&proxies_, &exItems_);
    model_->Reset(0);
    model_->Reset(static_cast<unsigned int>(proxies_.size()));
    model_->detectIdOffset();

    if (!proxies_.empty()) {
        if (!listCtrl_->GetSelection().IsOk()) {
            selectFirstProxy();
        }
    }
}

// -------------------------------------------------------------------
// Load both proxy list and test results from DB.
// Updates the virtual model's data pointers and resets the view.
// -------------------------------------------------------------------
void ProxyListPanel::loadProxies(const std::string& subId) {
    std::vector<db::models::Profileitem> proxies = controller_->loadProxies(subId);
    std::vector<db::models::ProfileExItem> exItems = controller_->loadProxyResults();
    updateProxyList(proxies, exItems, subId);
}

// -------------------------------------------------------------------
// Accept pre-fetched proxy data directly (no DB read).
// -------------------------------------------------------------------
void ProxyListPanel::loadProxies(std::vector<db::models::Profileitem> proxies,
                                  std::vector<db::models::ProfileExItem> exItems,
                                  const std::string& subId) {
    updateProxyList(proxies, exItems, subId);
}

// -------------------------------------------------------------------
// Accept pre-fetched data and pre-built maps (no DB read, no O(N) map
// rebuild on the UI thread).  The async reader posts the FULL unfiltered
// profile table; it is kept as the panel cache and the visible subset is
// derived through applySubscriptionFilter() — the same in-memory path
// used for instant subscription switching.
// -------------------------------------------------------------------
void ProxyListPanel::loadProxies(std::vector<db::models::Profileitem> proxies,
                                  std::vector<db::models::ProfileExItem> exItems,
                                  utils::ProxyListMaps maps,
                                  const std::string& subId,
                                  bool applyFilter) {
    // Never install an empty cache: an async read can transiently return 0 rows
    // (SQL busy/misuse during batch test or subscription update — both observed
    // in production logs). Installing it would either wipe a good cache or mark
    // a not-ready panel as ready-with-zero-rows, making every later filter show
    // a permanently blank list with no retry path.
    if (proxies.empty()) {
        Logger::write(std::string("[ProxyListPanel] loadProxies(async): empty result - preserving ")
                      + (cacheReady_ ? "cache" : "not-ready state (will retry on next action)"),
                      LogLevel::WARN);
        return;
    }
    currentSubId_ = subId;
    allProxies_ = std::move(proxies);
    exItems_ = std::move(exItems);
    model_->setMaps(std::move(maps));
    cacheReady_ = true;
    ++allProxiesGen_;
    // proxies_ still holds the previous generation's data (or is empty); force
    // the first applySubscriptionFilter() to install the new cache.
    proxiesFull_ = false;
    proxiesGen_ = 0;

    if (!applyFilter) {
        // Startup parallel load: keep the cache but wait for the first
        // subscription id before painting (avoids the 320k "All" copy).
        Logger::write("[StartupPerf] cache installed without filter (awaiting "
                      "first subscription)",
                      LogLevel::INFO);
        return;
    }
    const std::chrono::steady_clock::time_point applyStart =
        std::chrono::steady_clock::now();
    applySubscriptionFilter(subId);
    Logger::write("[StartupPerf] uiApply sub=" + subId +
                      " proxies=" + std::to_string(proxies_.size()) +
                      " ms=" + std::to_string(
                          std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - applyStart).count()),
                  LogLevel::INFO);
}

// -------------------------------------------------------------------
// Refresh only the Delay/Message/Failures columns by reloading exItems_ from DB.
// Proxies list and user selection are preserved.
// Model's lookup maps are rebuilt and the view is notified to redraw.
// -------------------------------------------------------------------
void ProxyListPanel::refreshResults() {
    Logger::write("[ProxyListPanel] refreshResults called", LogLevel::TRACE);

    exItems_ = controller_->loadProxyResults();

    model_->rebuildMaps();

    // Merge live elapsed time of in-progress standalone sessions so the
    // Runtime column shows total_runtime_ms + current session duration and
    // the Health score gains a running-time bonus.
    model_->setRunningDurations(controller_->getRunningDurations());

    // Notify the view that the history columns changed so the DataViewCtrl
    // re-queries the model for Starts/Runtime/Health cells (Refresh() alone
    // only repaints, it does not invalidate cached cell values on MSW).
    model_->notifyHistoryChanged();

    listCtrl_->Refresh();
}

// -------------------------------------------------------------------
// Incremental refresh: only the tested proxy rows' Delay/Message/Failures
// columns are reloaded and updated (probe-triggered, see
// OnlineProbeFinishedEvent).  No full-table re-read and no map rebuild —
// keeps the 53k-row reload off the UI thread.
// -------------------------------------------------------------------
void ProxyListPanel::refreshResultsFor(const std::vector<std::string>& indexIds) {
    if (indexIds.empty() || !model_ || !controller_) {
        return;
    }
    std::vector<db::models::ProfileExItem> rows =
        controller_->loadProxyResultsFor(indexIds);
    if (rows.empty()) {
        return;
    }

    // Index exItems_ once (O(N)) instead of scanning it once per incoming row
    // (O(B * N), N ~ 4920 -- the O(n^2) hot path behind the "All" subscription
    // click freeze under a batch test: B rows x 3 full-cache scans each).
    std::unordered_map<std::string, std::size_t> exPos;
    exPos.reserve(exItems_.size() * 2);
    for (std::size_t i = 0; i < exItems_.size(); ++i) {
        exPos[exItems_[i].indexid] = i;
    }
    // Index the displayed rows once (O(V)) so notifyTestResultChangedFor doesn't
    // do a linear GetItem scan per row (findRowByIndexId was O(V) per row).
    std::unordered_map<std::string, int> rowPos;
    rowPos.reserve(proxies_.size() * 2);
    for (unsigned vr = 0; vr < model_->GetCount(); ++vr) {
        const db::models::Profileitem* p = model_->getProfileAtRow(vr);
        if (p) rowPos[p->indexid] = static_cast<int>(vr);
    }

    bool anyChanged = false;
    for (std::vector<db::models::ProfileExItem>::const_iterator rit = rows.begin();
         rit != rows.end(); ++rit) {
        auto pit = exPos.find(rit->indexid);
        if (pit == exPos.end()) {
            // 受测行不在当前过滤/列表中（如筛选后隐藏）——查找失败不通知。
            Logger::write("[ProxyListPanel] refreshResultsFor: indexId not in list: "
                          + rit->indexid, LogLevel::DEBUG);
            continue;
        }
        // delay 格式化与 refreshResults()/rebuildMaps() 一致：
        // ProfileExItem.delay 是 DB 原生显示字符串（GetValueByRow 直接渲染）。
        const std::string delay = rit->delay;
        const bool rowChanged = model_->updateResultFor(
            rit->indexid, delay, rit->message, rit->consecutive_failures);
        // 同步源数据（model 只读非拥有指针）
        db::models::ProfileExItem& cached = exItems_[pit->second];
        cached = *rit;
        // 探活失败会重置 start_count / total_runtime_ms / crash_count = 0，
        // 增量刷新必须重算 history maps，否则死代理的 Health/Starts/Runtime
        // 列会一直显示上一轮的值（与全量 refreshResults 的全库重建不一致）。
        // 用已找到的 before 引用避免 syncHistoryForIndexId 重扫 exItems_。
        const bool historyChanged = model_->syncHistoryFor(cached);
        if (rowChanged || historyChanged) {
            anyChanged = true;
            // ItemChanged(item) 通知整行（含 history 列）重绘。
            auto rit2 = rowPos.find(rit->indexid);
            if (rit2 != rowPos.end()) {
                model_->notifyTestResultChangedAtRow(rit2->second);
            }
        }
    }
    if (anyChanged) {
        listCtrl_->Refresh();
    }
}

// -------------------------------------------------------------------
// Reload the full proxy rows (ProfileItem incl. Region column) for the
// current subscription filter from the database.  refreshResults() only
// re-reads ProfileExItem test results, so region values written by the
// background resolver would never appear without this full reload.
// Runs asynchronously (background reader + prebuilt maps) to avoid
// blocking the UI thread on 50k+ row databases.
// -------------------------------------------------------------------
void ProxyListPanel::reloadFromDatabase() {
    if (!controller_) {
        return;
    }
    // wxEVT_PROXY_LIST_LOADED is bound on MainFrame only — posting the result
    // to the panel itself silently dropped every reload (blank list never
    // recovered). Route it to the top-level window that owns the handler.
    wxWindow* target = wxGetTopLevelParent(this);
    controller_->loadProxiesAsync(currentSubId_, target ? target : this);
}

// -------------------------------------------------------------------
// Instant subscription switch: filter the cached full list in memory
// (same pattern as filterBySearch) instead of re-reading the entire
// database on every click.  The model lookup maps are keyed by indexId
// and unaffected by the subid filter, so no rebuildMaps() is needed —
// only the non-owning pointers must be re-pointed at the reassigned
// vectors before resetting the view.
// -------------------------------------------------------------------
void ProxyListPanel::applySubscriptionFilter(const std::string& subId) {
    if (!cacheReady_) {
        // Cache never populated (startup read failed / returned empty) — retry
        // the async reload. Safe during a batch test: the async reader uses its
        // own WAL connection with a busy timeout, so it never races the writer.
        // Skipping while a task ran left the list permanently blank after a
        // refresh (repro: refresh a subscription, then switch subscription).
        reloadFromDatabase();
        return;
    }

    currentSubId_ = subId;
    rebuildVisibleProxies(false);

    if (!proxies_.empty()) {
        if (!listCtrl_->GetSelection().IsOk()) {
            selectFirstProxy();
        }
    }
}

void ProxyListPanel::rebuildVisibleProxies(bool preserveSort) {
    const bool unfiltered = currentSubId_.empty() && lastSearchQuery_.IsEmpty();

    if (unfiltered && proxiesFull_ && proxiesGen_ == allProxiesGen_) {
        // Already holding the unfiltered cache: skip the deep copy.
    } else if (unfiltered) {
        proxies_ = allProxies_;
        proxiesFull_ = true;
        proxiesGen_ = allProxiesGen_;
    } else {
        proxies_ = proxy_search::filterVisibleProxies(
            allProxies_, currentSubId_,
            lastSearchQuery_.ToStdString(wxConvUTF8));
        proxiesFull_ = false;
        proxiesGen_ = allProxiesGen_;
    }

    const SortState prevSort = sortState_;
    // Update model and reset view. Maps are keyed by indexId and independent
    // of the filtered subset, so a full rebuildMaps() over 320k rows per
    // keystroke is unnecessary.
    model_->setDataWithoutRebuild(&proxies_, &exItems_);
    // Double-Reset workaround: Reset(N) alone may keep stale m_list entries
    // from a previous state in some wxWidgets versions, causing
    // getDataIndex(row) to return indices >= proxies_->size().
    model_->Reset(0);
    model_->Reset(static_cast<unsigned int>(proxies_.size()));
    model_->detectIdOffset();

    if (preserveSort) {
        if (prevSort.direction != SortDirection::None) {
            sortState_ = prevSort;
            wxDataViewColumn* dvCol = resolveColumnByModel(sortState_.column);
            if (dvCol != nullptr) {
                dvCol->SetSortOrder(sortState_.direction == SortDirection::Asc);
            }
            model_->Resort();
        } else {
            sortState_.column = -1;
            sortState_.direction = SortDirection::None;
            wxDataViewColumn* currentSort = listCtrl_->GetSortingColumn();
            if (currentSort != nullptr) {
                currentSort->UnsetAsSortKey();
            }
        }
    } else {
        sortState_.column = -1;
        sortState_.direction = SortDirection::None;
        wxDataViewColumn* currentSort = listCtrl_->GetSortingColumn();
        if (currentSort != nullptr) {
            currentSort->UnsetAsSortKey();
        }
    }
}

// -------------------------------------------------------------------
void ProxyListPanel::onHistoryTimer(wxTimerEvent& event) {
    refreshHistoryPeriodic();
}

// -------------------------------------------------------------------
void ProxyListPanel::onDirtyTimer(wxTimerEvent& event) {
    flushDirty();
    (void)event;
}

// -------------------------------------------------------------------
void ProxyListPanel::markDirty(const std::vector<std::string>& indexIds) {
    for (std::vector<std::string>::const_iterator it = indexIds.begin();
         it != indexIds.end(); ++it) {
        if (!it->empty()) dirtyIndexIds_.insert(*it);
    }
    if (dirtyTimer_ && !dirtyTimer_->IsRunning()) {
        dirtyTimer_->Start(1000);
    }
}

// -------------------------------------------------------------------
void ProxyListPanel::flushDirty() {
    if (dirtyIndexIds_.empty() || !model_ || !controller_) {
        return;
    }
    if (dirtyFlushInFlight_.exchange(true)) {
        return;
    }
    std::vector<std::string> ids(dirtyIndexIds_.begin(), dirtyIndexIds_.end());
    dirtyIndexIds_.clear();
    refreshResultsFor(ids);
    dirtyFlushInFlight_ = false;
}

// -------------------------------------------------------------------
// Periodic evaluation refresh.  Kicks off a background read of live
// running-session durations; the actual DB query runs off the UI thread
// (see AppController::getRunningDurationsAsync).  No full-table re-read
// of exItems and no map rebuild here — only in-flight sessions change on
// a heartbeat cadence, so an incremental merge is sufficient.  The
// refreshInFlight_ guard prevents stacking multiple background reads if
// the timer fires while the previous query is still running.
void ProxyListPanel::refreshHistoryPeriodic() {
    if (!model_ || !controller_) {
        return;
    }
    if (refreshInFlight_.exchange(true)) {
        // Previous background read still in flight — skip this tick.
        return;
    }
    controller_->getRunningDurationsAsync(this);
}

// -------------------------------------------------------------------
// RunningDurationsLoadedEvent handler (UI thread).  Merges the live
// durations of in-progress sessions into the model and re-queries the
// view for the evaluation columns.  Only rows with standalone history
// are notified, so the cost is small even with a large profile database.
// When the snapshot is unchanged (e.g. no in-progress session at all) the
// redraw is skipped entirely — otherwise an idle UI would repaint every
// 3s even though no evaluation data changed.
void ProxyListPanel::onRunningDurationsLoaded(RunningDurationsLoadedEvent& event) {
    if (!model_ || !controller_) {
        refreshInFlight_ = false;
        return;
    }
    if (model_->setRunningDurations(event.takeDurations())) {
        // Only the in-progress (running) rows actually changed, so notify
        // and repaint only those.  Idle proxies keep their historical values
        // and stay completely still during the periodic 3s poll.
        model_->notifyRunningChanged();
        listCtrl_->Refresh();
    }
    refreshInFlight_ = false;
}

// -------------------------------------------------------------------
// Select the row whose indexId matches and scroll it into view.
// Linear scan — acceptable for expected proxy counts.
// -------------------------------------------------------------------
void ProxyListPanel::selectProxyByIndexId(const std::string& indexId) {
    int row = model_->findRowByIndexId(indexId);
    if (row >= 0) {
        wxDataViewItem item = model_->GetItem(static_cast<unsigned int>(row));
        listCtrl_->Select(item);
        listCtrl_->EnsureVisible(item);
    }
}

std::string ProxyListPanel::getSelectedIndexId() const {
    if (model_ == nullptr || listCtrl_ == nullptr) {
        return "";
    }
    wxDataViewItem sel = listCtrl_->GetSelection();
    if (!sel.IsOk()) {
        return "";
    }
    const unsigned int viewRow = model_->GetRow(sel);
    if (viewRow == static_cast<unsigned int>(-1)) {
        return "";
    }
    return model_->getIndexIdAtRow(viewRow);
}

void ProxyListPanel::applyProxiesMoved(const std::vector<std::string>& indexIds,
                                       const std::string& targetSubId) {
    if (indexIds.empty()) {
        return;
    }

    const std::unordered_set<std::string> hitIds(indexIds.begin(), indexIds.end());
    for (db::models::Profileitem& p : allProxies_) {
        if (hitIds.find(p.indexid) != hitIds.end()) {
            p.subid = targetSubId;
        }
    }
    ++allProxiesGen_;
    proxiesFull_ = false;
    proxiesGen_ = 0;

    if (!cacheReady_) {
        return;
    }

    // Capture the selection before Reset() clears the view.
    const std::string prevSelectedIndexId = getSelectedIndexId();

    rebuildVisibleProxies(true);

    if (!prevSelectedIndexId.empty() &&
        model_->findRowByIndexId(prevSelectedIndexId) >= 0) {
        selectProxyByIndexId(prevSelectedIndexId);
    } else if (!proxies_.empty()) {
        selectFirstProxy();
    } else {
        listCtrl_->UnselectAll();
        lastSelItem_ = wxDataViewItem();
        lastSelTime_ = 0;
    }
}

// -------------------------------------------------------------------
// Column header click handler + virtual model sorting
// -------------------------------------------------------------------
wxDataViewColumn* ProxyListPanel::resolveColumnByModel(int modelCol) const {
    if (modelCol < 0) {
        return nullptr;
    }
    const unsigned int count = listCtrl_->GetColumnCount();
    for (unsigned int i = 0; i < count; ++i) {
        wxDataViewColumn* col = listCtrl_->GetColumn(i);
        if (col != nullptr && static_cast<int>(col->GetModelColumn()) == modelCol) {
            return col;
        }
    }
    return nullptr;
}

void ProxyListPanel::onColumnHeaderClick(wxDataViewEvent& event) {
    int col = event.GetColumn();

    Logger::write("[ProxyListPanel] Column header click: column=" + std::to_string(col), LogLevel::DEBUG);

    // Cycle direction: None -> Asc -> Desc -> None
    if (sortState_.column == col) {
        // Same column: cycle direction
        switch (sortState_.direction) {
            case SortDirection::Asc:
                sortState_.direction = SortDirection::Desc;
                break;
            case SortDirection::Desc:
                sortState_.direction = SortDirection::None;
                sortState_.column = -1;
                break;
            default:
                sortState_.direction = SortDirection::Asc;
                break;
        }
    } else {
        sortState_.column = col;
        sortState_.direction = SortDirection::Asc;
    }

    if (sortState_.direction != SortDirection::None) {
        // Set the sort indicator on the column and trigger re-sort.
        // The model's Compare() is called by the view during sorting.
        wxDataViewColumn* dvCol = resolveColumnByModel(col);
        if (dvCol) {
            dvCol->SetSortOrder(sortState_.direction == SortDirection::Asc);
        }
        model_->Resort();
    } else {
        // Clear sort — remove indicator and restore identity order
        wxDataViewColumn* currentSort = listCtrl_->GetSortingColumn();
        if (currentSort) {
            currentSort->UnsetAsSortKey();
        }
        model_->Reset(0);
        model_->Reset(static_cast<unsigned int>(proxies_.size()));
        model_->detectIdOffset();
    }

    Logger::write("[ProxyListPanel] Column header click done: col=" + std::to_string(sortState_.column)
                  + ", dir=" + std::to_string(static_cast<int>(sortState_.direction)), LogLevel::DEBUG);
}

// -------------------------------------------------------------------
void ProxyListPanel::onContextMenu(wxDataViewEvent& event) {
    wxDataViewItem item = event.GetItem();
    if (!item.IsOk()) {
        event.Skip();
        return;
    }

    // Determine the right-clicked proxy (works for both single and multi-select).
    wxDataViewItem selItem = event.GetItem();
    if (!selItem.IsOk()) {
        selItem = listCtrl_->GetSelection();
    }

    wxMenu menu;
    menu.Append(ID_CONTEXT_TEST_PROXY, i18n::wx(i18n::StrId::ProxyList_Context_TestSelected));
    menu.Append(ID_CONTEXT_EXPORT_SHARE, i18n::wx(i18n::StrId::ProxyList_Context_ExportShare));
    menu.AppendSeparator();
    menu.Append(ID_CONTEXT_RESOLVE_REGION, i18n::wx(i18n::StrId::ProxyList_Context_ResolveRegion));
    menu.Append(ID_CONTEXT_BATCH_RESOLVE_REGION, i18n::wx(i18n::StrId::ProxyList_Context_BatchResolveRegion));
    menu.AppendSeparator();
    menu.Append(ID_CONTEXT_REFRESH, i18n::wx(i18n::StrId::ProxyList_Context_Refresh));
    menu.AppendSeparator();
    // Move "测试在线代理" to immediately before "开启独立代理".
    menu.Append(ID_CONTEXT_TEST_ONLINE_PROXIES, i18n::wx(i18n::StrId::ProxyList_Context_TestOnline));
    // Standalone (single-process) proxy start — always launches an independent
    // xray process regardless of whether the proxy pool is running. Pool
    // injection is a separate menu item (ID_CONTEXT_ADD_TO_POOL).
    menu.Append(ID_CONTEXT_START_PROXY, i18n::wx(i18n::StrId::ProxyList_Context_StartStandalone));
    // Dedicated pool entry point: add the selected proxy to the pool.
    // The pool is auto-started if needed, so this entry point is always usable.
    menu.Append(ID_CONTEXT_ADD_TO_POOL, i18n::wx(i18n::StrId::ProxyList_Context_AddToPool));
    PopupMenu(&menu);
    event.Skip();
}

// -------------------------------------------------------------------
void ProxyListPanel::onTestProxy(wxCommandEvent& event) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }
    // Multi-select: test ALL currently selected proxies. Testing is now queued
    // by TaskQueue; do not block on isRunning().
    wxDataViewItemArray selItems;
    listCtrl_->GetSelections(selItems);
    if (selItems.IsEmpty()) {
        // Fall back to the single right-clicked item if no multi-selection.
        wxDataViewItem single = listCtrl_->GetSelection();
        if (single.IsOk()) selItems.Add(single);
    }
    if (selItems.IsEmpty()) return;

    wxWindow* topLevel = wxGetTopLevelParent(this);

    // Collect all selected indexIds.
    std::vector<std::string> indexIds;
    for (const wxDataViewItem& item : selItems) {
        if (!item.IsOk()) continue;
        unsigned int viewRow = model_->GetRow(item);
        if (viewRow == static_cast<unsigned int>(-1)) continue;
        std::string indexId = model_->getIndexIdAtRow(viewRow);
        if (indexId.empty()) continue;
        indexIds.push_back(indexId);
    }
    if (indexIds.empty()) return;

    // Send initial "Testing..." events for Delay column refresh.
    if (topLevel && topLevel != this) {
        for (std::size_t i = 0; i < indexIds.size(); ++i) {
            wxQueueEvent(topLevel, new ProxyTestProgressEvent(0, 1, indexIds[i], "", "", u8"Testing…", false));
        }
    }

    // Phase A: single pooled test instead of N count=1 pools.
    controller_->testSelectedProxiesAsync(indexIds, this);
    (void)event; // id dispatched in menu
}

// -------------------------------------------------------------------
void ProxyListPanel::onTestOnlineProxies(wxCommandEvent& WXUNUSED(event)) {
    if (!controller_) return;

    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }

    // Online-proxy test runs on its own thread (probeThread_) via
    // testOnlineProxiesAsync and does not use the shared Xray instance pool or
    // the TaskQueue worker, so it may run concurrently with a batch test.
    // Concurrent probes are mutually excluded inside testOnlineProxiesAsync
    // (onlineProbeRunning_); do NOT block here on isRunning().
    controller_->testOnlineProxiesAsync(this);
}

// -------------------------------------------------------------------
void ProxyListPanel::onTestOnlineProxiesEvent(TestOnlineProxiesEvent& event) {
    // Refresh proxy list to reflect the latest test results from the history table.
    refreshResults();

    std::vector<std::string> failedIndexIds = event.takeFailedIndexIds();
    const int total = event.getTotal();
    const int success = event.getSuccess();
    const int failed = event.getFailed();

    wxString msg;
    if (total <= 0) {
        msg = i18n::wx(i18n::StrId::ProxyList_Message_NoStandalone);
        wxMessageBox(msg, i18n::wx(i18n::StrId::ProxyList_Context_TestOnline), wxOK | wxICON_INFORMATION);
        return;
    }

    msg = i18n::wxf(i18n::StrId::ProxyList_Message_OnlineTestDone,
                              { wxString::Format("%d", total),
                                wxString::Format("%d", success),
                                wxString::Format("%d", failed) });
    if (failed > 0) {
        // Show every failed proxy in a scrollable dialog. A single click on a
        // failed row locates it in the Subscription + Proxy List panels.
        TestOnlineResultDialog dlg(this, failedIndexIds, total, success, failed);
        dlg.ShowModal();
    } else {
        wxMessageBox(msg, i18n::wx(i18n::StrId::ProxyList_Context_TestOnline), wxOK | wxICON_INFORMATION);
    }
}

// -------------------------------------------------------------------
void ProxyListPanel::onRefreshProxyList(wxCommandEvent& event) {
    // Async reload preserving the current subscription filter.  The old
    // synchronous loadProxies() read the shared DB connection on the UI
    // thread; during batch test that hit "SQL busy/misuse", returned 0 rows,
    // and updateProxyList() installed the empty result as a ready cache —
    // a permanently blank list.
    reloadFromDatabase();
    (void)event;
}

// -------------------------------------------------------------------
void ProxyListPanel::onExportShareLink(wxCommandEvent& event) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }
    // Prevent export during active operations
    if (controller_ && controller_->isRunning()) {
        wxMessageBox(i18n::wx(i18n::StrId::ProxyList_Message_OperationInProgress), i18n::wx(i18n::StrId::ProxyList_Dialog_OperationInProgressTitle), wxOK | wxICON_WARNING);
        return;
    }

    std::tuple<bool, int, std::string> exportResult = controller_->exportShareLinks();
    bool ok = std::get<0>(exportResult);
    int count = std::get<1>(exportResult);
    wxString msg;
    if (ok && count > 0) {
        msg = i18n::wxf(i18n::StrId::ProxyList_Message_Exported,
                                  { wxString::Format("%d", count),
                                    wxString::FromUTF8(std::get<2>(exportResult).c_str()) });
    } else if (ok) {
        msg = i18n::wx(i18n::StrId::ProxyList_Message_NoValid);
    } else {
        msg = i18n::wx(i18n::StrId::ProxyList_Message_ExportFailed);
    }
    wxMessageBox(msg, i18n::wx(i18n::StrId::ProxyList_Context_ExportShare), wxOK | (ok ? wxICON_INFORMATION : wxICON_WARNING));
    (void)event;
}

// -------------------------------------------------------------------
void ProxyListPanel::onResolveRegion(wxCommandEvent& event) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }

    wxDataViewItem item = listCtrl_->GetSelection();
    if (!item.IsOk()) return;

    unsigned int viewRow = model_->GetRow(item);
    if (viewRow == static_cast<unsigned int>(-1)) return;

    std::string indexId = model_->getIndexIdAtRow(viewRow);
    if (indexId.empty()) return;

    // G7 ungated (spec 2026-11-06 §2.2-A): resolveSingleProxyRegionAsync IS a
    // TaskQueue submit (RESOLVE_SINGLE_REGION) — the single worker serialises
    // it, so a modal refusal was pure loss of the user's click. Enqueue +
    // status-bar notice instead.
    const std::size_t ahead = controller_->getTaskQueueSnapshot().queueDepth;
    wxWindow* topLevel = wxGetTopLevelParent(this);
    if (topLevel) {
        static_cast<MainFrame*>(topLevel)->setStatusNotice(
            ahead > 0
                ? i18n::wxf(i18n::StrId::ProxyList_Status_QueuedResolveSingle,
                                { wxString::Format("%zu", ahead) })
                : i18n::wx(i18n::StrId::ProxyList_Status_ResolveSingleStarted));
    }
    // Use batch resolver async method (online via api.ipinfo.io/lite)
    controller_->resolveSingleProxyRegionAsync(indexId, this);
    (void)event;
}

// -------------------------------------------------------------------
void ProxyListPanel::onBatchResolveRegion(wxCommandEvent& event) {
    if (!controller_) return;

    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }

    // G8 ungated (spec 2026-11-06 §2.2-A): RESOLVE_REGION goes through
    // taskQueue_.submit — queueing IS the mutual exclusion, no modal refusal.
    const std::size_t ahead = controller_->getTaskQueueSnapshot().queueDepth;
    wxWindow* topLevel = wxGetTopLevelParent(this);
    if (topLevel) {
        static_cast<MainFrame*>(topLevel)->setStatusNotice(
            ahead > 0
                ? i18n::wxf(i18n::StrId::ProxyList_Status_QueuedResolveBatch,
                                { wxString::Format("%zu", ahead) })
                : i18n::wx(i18n::StrId::ProxyList_Status_ResolveBatchStarted));
    }
    controller_->resolveRegionsBatchAsync(this, currentSubId_);
    (void)event;
}

// -------------------------------------------------------------------
void ProxyListPanel::onStartProxy(wxCommandEvent& event) {
    wxDataViewItem item = listCtrl_->GetSelection();
    if (!item.IsOk()) return;

    unsigned int viewRow = model_->GetRow(item);
    if (viewRow == static_cast<unsigned int>(-1)) return;

    std::string indexId = model_->getIndexIdAtRow(viewRow);
    if (indexId.empty()) return;

    if (!controller_) return;

    // Reject a duplicate start before any port check: if a standalone proxy
    // using the same derived config file is already running, there is no point
    // in resolving ports for it (it would be refused right after anyway).
    if (controller_->isStandaloneProxyRunning(indexId)) {
        Logger::write("[UI] Standalone proxy for " + indexId
                      + " is already running, skipped duplicate start", LogLevel::WARN);
        wxMessageDialog dlg(this, i18n::wx(i18n::StrId::ProxyList_Message_AlreadyRunning),
                            i18n::wx(i18n::StrId::ProxyList_Dialog_AlreadyRunningTitle), wxOK | wxICON_INFORMATION);
        dlg.CentreOnScreen();
        dlg.ShowModal();
        return;
    }

    // Reject proxies whose last test result is invalid (delay <= 0 or
    // untested).  The user must run a connectivity test first so the proxy
    // has a meaningful latency before being promoted to standalone mode.
    {
        std::string reason = model_->getProxyValidityReason(indexId);
        if (!reason.empty()) {
            Logger::write("[UI] Refusing standalone start for " + indexId
                          + ": reason=" + reason, LogLevel::WARN);
            wxString userMsg = reason == "untested"
                ? i18n::wx(i18n::StrId::ProxyList_Message_Untested)
                : i18n::wx(i18n::StrId::ProxyList_Message_TestFailed);
            wxMessageDialog dlg(this, userMsg, i18n::wx(i18n::StrId::ProxyList_Dialog_NeedTestTitle), wxOK | wxICON_WARNING);
            dlg.CentreOnScreen();
            dlg.ShowModal();
            return;
        }
    }

    // Check if the configured SOCKS port is available
    config::AppConfig cfg = controller_->getConfig();
    int desiredPort = cfg.proxy.socks_base_port;
    Logger::write("[UI] onStartProxy: checking desiredPort=" + std::to_string(desiredPort)
                  + " isPortAvailable=" + (utils::isPortAvailable(desiredPort) ? "true" : "false"),
                  LogLevel::INFO);
    int actualPort = desiredPort;

    if (!utils::isPortAvailable(desiredPort)) {
        utils::logPortOccupants(desiredPort);
        // Port occupied — find the next free port
        int freePort = utils::findAvailablePort(desiredPort + 1);
        if (freePort < 0) {
            wxMessageDialog dlg(this,
                i18n::wxf(i18n::StrId::ProxyList_Message_NoFreePort,
                          { wxString::Format("%d", desiredPort) }),
                i18n::wx(i18n::StrId::ProxyList_Dialog_PortCheckTitle), wxOK | wxICON_WARNING);
            dlg.CentreOnScreen();
            dlg.ShowModal();
            Logger::write("[UI] No free port found for standalone proxy (base port " + std::to_string(desiredPort)
                          + " occupied)", LogLevel::ERR);
            return;
        }
        // Ask user whether to use the alternate port
        wxString msg = i18n::wxf(i18n::StrId::ProxyList_Message_PortOccupied,
                               { wxString::Format("%d", desiredPort),
                                 wxString::Format("%d", freePort) });
        wxMessageDialog portDlg(this, msg, i18n::wx(i18n::StrId::ProxyList_Dialog_PortOccupiedTitle), wxYES_NO | wxICON_QUESTION | wxNO_DEFAULT);
        portDlg.CentreOnScreen();
        if (portDlg.ShowModal() != wxID_YES) {
            Logger::write("[UI] User declined alternate port " + std::to_string(freePort)
                          + " for standalone proxy", LogLevel::INFO);
            return;
        }
        actualPort = freePort;
        Logger::write("[UI] Port " + std::to_string(desiredPort) + " occupied, using alternate port "
                      + std::to_string(freePort) + " for standalone proxy", LogLevel::INFO);
    }

    // Start the standalone proxy with the resolved port
    bool ok = controller_->startStandaloneProxy(indexId, actualPort);
    if (ok) {
        Logger::write("[UI] Standalone proxy started: " + indexId
                      + " on SOCKS5 127.0.0.1:" + std::to_string(actualPort),
                      LogLevel::TRACE);
    } else {
        Logger::write("[UI] Failed to start standalone proxy: " + indexId, LogLevel::ERR);
    }
    (void)event;
}

// -------------------------------------------------------------------
void ProxyListPanel::onStandaloneProxyEvent(StandaloneProxyEvent& event) {
    if (event.isStarted()) {
        Logger::write("[UI] Standalone proxy started: " + event.getIndexId()
                      + " on port " + std::to_string(event.getSocksPort()), LogLevel::TRACE);
        // Refresh history/health columns so runtimes and health reflect the
        // new in-progress session (insertStart already updated the DB).
        refreshResults();
    } else {
        Logger::write("[UI] Standalone proxy stopped: " + event.getIndexId(), LogLevel::DEBUG);
        refreshResults();
    }
    event.Skip();
}

// -------------------------------------------------------------------
void ProxyListPanel::onProxyTestProgress(ProxyTestProgressEvent& event) {
    // Refresh delay column on test completion
    if (event.isCompleted()) {
        refreshResults();
    }
    event.Skip();
}

// -------------------------------------------------------------------
void ProxyListPanel::onProxyRowsUpdated(ProxyRowsUpdatedEvent& event) {
    // Coalesced path (Spec Sec 3.6): only mark dirty (O(k) std::set insert);
    // the 1-second dirty timer performs the actual refresh once per second,
    // merging all events within the window into a single flush.  Calling
    // refreshResultsFor synchronously here (as the previous version did)
    // turned every batch flush into an O(B x 53k) UI-thread scan and blocked
    // the message loop while a test was running (the "All" subscription click
    // freeze reported at 15:22).  Events may still arrive directly at the
    // panel (probe path): markDirty is idempotent, no double processing.
    markDirty(event.getIndexIds());
    event.Skip();
}

// -------------------------------------------------------------------
void ProxyListPanel::onSelectionChanged(wxDataViewEvent& event) {
    wxDataViewItem item = listCtrl_->GetSelection();
    if (!item.IsOk()) {
        lastSelItem_ = wxDataViewItem();
        return;
    }

    unsigned int viewRow = model_->GetRow(item);
    if (viewRow == static_cast<unsigned int>(-1)) return;

    const db::models::Profileitem* proxy = model_->getProfileAtRow(viewRow);
    if (!proxy) return;

    const std::string& indexId = proxy->indexid;

    // Double-click detection: same item selected twice within timeout.
    // Workaround for MSW wxDataViewMainWindow lacking CS_DBLCLKS class style.
    wxLongLong now = wxGetLocalTimeMillis();
    if (lastSelItem_.IsOk() && item.IsOk() &&
        lastSelItem_.GetID() == item.GetID() &&
        now - lastSelTime_ < DBLCLICK_TIMEOUT_MS) {
        wxCommandEvent dummy;
        onStartProxy(dummy);
        // Reset to prevent triple-click from triggering action again
        lastSelItem_ = wxDataViewItem();
        lastSelTime_ = 0;
    } else {
        lastSelItem_ = item;
        lastSelTime_ = now;
    }

    std::string delay   = model_->getDelay(indexId);
    std::string message = model_->getMessage(indexId);
    int failures        = model_->getFailures(indexId);

    // Notify parent via event
    wxWindow* topLevel = wxGetTopLevelParent(this);
    if (topLevel && topLevel != this) {
        ProxySelectionEvent selEvt(indexId, proxy->address, proxy->port,
                                   delay, message, failures, proxy->remarks);
        wxQueueEvent(topLevel, selEvt.Clone());
    }
    (void)event;
}

void ProxyListPanel::onBeginDrag(wxDataViewEvent& event) {
    if (model_ == nullptr || !event.GetItem().IsOk()) {
        event.Veto();
        return;
    }
    const wxDataViewItem draggedItem = event.GetItem();

    wxDataViewItemArray selItems;
    listCtrl_->GetSelections(selItems);

    bool draggedIsSelected = false;
    for (std::size_t i = 0; i < selItems.GetCount(); ++i) {
        if (selItems[i].IsOk() && selItems[i].GetID() == draggedItem.GetID()) {
            draggedIsSelected = true;
            break;
        }
    }

    std::vector<std::string> indexIds;
    if (draggedIsSelected) {
        for (std::size_t i = 0; i < selItems.GetCount(); ++i) {
            const wxDataViewItem& item = selItems[i];
            if (!item.IsOk()) {
                continue;
            }
            const unsigned int viewRow = model_->GetRow(item);
            if (viewRow == static_cast<unsigned int>(-1)) {
                continue;
            }
            const std::string indexId = model_->getIndexIdAtRow(viewRow);
            if (!indexId.empty()) {
                indexIds.push_back(indexId);
            }
        }
    } else {
        const unsigned int viewRow = model_->GetRow(draggedItem);
        if (viewRow != static_cast<unsigned int>(-1)) {
            const std::string indexId = model_->getIndexIdAtRow(viewRow);
            if (!indexId.empty()) {
                indexIds.push_back(indexId);
            }
        }
    }

    const std::string payload = ui::drag_drop::encodeIndexIds(indexIds);
    if (payload.empty()) {
        event.Veto();
        return;
    }

    const std::vector<std::string> normalized = ui::drag_drop::normalizeIndexIds(indexIds);
    if (normalized.size() > 1) {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel != nullptr && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->setStatusNotice(
                i18n::wxf(i18n::StrId::ProxyList_Status_DraggingProxies,
                          { wxString::Format("%d", static_cast<int>(normalized.size())) }));
        }
    }

    // Reset the double-click emulation state so the drag start does not count
    // as the first click of a double-click sequence.
    lastSelItem_ = wxDataViewItem();
    lastSelTime_ = 0;

    wxCustomDataObject* dataObj = new wxCustomDataObject(
        wxDataFormat(wxString::FromUTF8(ui::drag_drop::kProxyDragFormatId)));
    dataObj->SetData(payload.size(), payload.data());
    // Ownership of dataObj transfers to the data view (deleted after drag).
    event.SetDataObject(dataObj);
    event.SetDragFlags(wxDrag_DefaultMove);
}

// -------------------------------------------------------------------
// Filter proxies by search query (case-insensitive match on address,
// remark, indexId), intersected with the current subscription filter.
// -------------------------------------------------------------------
void ProxyListPanel::filterBySearch(const wxString& query) {
    lastSearchQuery_ = query;
    rebuildVisibleProxies(true);
}

// -------------------------------------------------------------------
bool ProxyListPanel::HasSelection() const {
    return listCtrl_->GetSelection().IsOk();
}

// -------------------------------------------------------------------
// RefreshContextMenu — re-evaluate context menu state.
// Currently a no-op because the context menu is created on-demand
// in onContextMenu(). Retained as an extension point for when
// persistent menu state is added.
// -------------------------------------------------------------------
void ProxyListPanel::RefreshContextMenu() {
    // Context menu is created dynamically; no persistent state to refresh.
}

// -------------------------------------------------------------------
// Helper: select the first proxy in the list and fire a selection event
// -------------------------------------------------------------------
void ProxyListPanel::selectFirstProxy() {
    if (proxies_.empty()) return;

    wxDataViewItem firstItem = model_->GetItem(0);
    listCtrl_->Select(firstItem);

    const db::models::Profileitem* proxy = model_->getProfileAtRow(0);
    if (!proxy) return;

    const std::string& indexId = proxy->indexid;
    std::string delay   = model_->getDelay(indexId);
    std::string message = model_->getMessage(indexId);
    int failures        = model_->getFailures(indexId);

    wxWindow* topLevel = wxGetTopLevelParent(this);
    if (topLevel && topLevel != this) {
        ProxySelectionEvent selEvt(indexId, proxy->address, proxy->port,
                                   delay, message, failures, proxy->remarks);
        wxQueueEvent(topLevel, selEvt.Clone());
    }
}

// -------------------------------------------------------------------
// onAddToPool — context-menu "加入代理池". Adds the selected proxy to the
// standalone proxy pool. If the pool is not running, it is auto-started first
// so the entry point is always usable from the proxy list. This is the
// dedicated "add proxy to pool" action surfaced from the right-click menu.
// -------------------------------------------------------------------
void ProxyListPanel::onAddToPool(wxCommandEvent& event) {
    wxDataViewItem item = listCtrl_->GetSelection();
    if (!item.IsOk()) {
        wxMessageDialog dlg(this, i18n::wx(i18n::StrId::ProxyList_Message_SelectProxyFirst), i18n::wx(i18n::StrId::ProxyList_Dialog_PoolTitle), wxOK | wxICON_INFORMATION);
        dlg.CentreOnScreen();
        dlg.ShowModal();
        return;
    }
    unsigned int viewRow = model_->GetRow(item);
    if (viewRow == static_cast<unsigned int>(-1)) return;
    std::string indexId = model_->getIndexIdAtRow(viewRow);
    if (indexId.empty()) return;
    if (!controller_) return;

    // Check if the pool feature is enabled in configuration
    if (!controller_->isProxyPoolEnabled()) {
        wxMessageDialog dlg(this, i18n::wx(i18n::StrId::ProxyList_Message_PoolDisabled),
                            i18n::wx(i18n::StrId::ProxyList_Dialog_PoolTitle), wxOK | wxICON_WARNING);
        dlg.CentreOnScreen();
        dlg.ShowModal();
        return;
    }

    // Auto-start the pool if it is not already running, so this entry point can
    // be used even when the pool has never been started.
    if (!controller_->isProxyPoolRunning()) {
        if (!controller_->startProxyPool()) {
            wxMessageDialog dlg(this, i18n::wx(i18n::StrId::ProxyList_Message_PoolStartFailed),
                                i18n::wx(i18n::StrId::ProxyList_Dialog_PoolTitle), wxOK | wxICON_WARNING);
            dlg.CentreOnScreen();
            dlg.ShowModal();
            return;
        }
    }
    bool ok = controller_->injectProxyToPool(indexId);
    if (ok) {
        Logger::write("[UI] Added proxy to pool via context menu: " + indexId, LogLevel::REPORT);
        wxMessageDialog dlg(this, i18n::wxf(i18n::StrId::ProxyList_Message_AddedToPool,
                            { wxString(indexId.c_str(), wxConvUTF8) }),
                            i18n::wx(i18n::StrId::ProxyList_Dialog_PoolTitle), wxOK | wxICON_INFORMATION);
        dlg.CentreOnScreen();
        dlg.ShowModal();
    } else {
        Logger::write("[UI] Pool inject failed (context menu): " + indexId, LogLevel::WARN);
    }
    (void)event;
}
