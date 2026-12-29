#ifndef UI_PROXY_LIST_PANEL_H
#define UI_PROXY_LIST_PANEL_H

#include <wx/wx.h>
#include <wx/dataview.h>

#include <string>
#include <vector>
#include <set>
#include <atomic>
#include <unordered_map>

#include "Profileitem.h"
#include "ProfileExItem.h"
#include "AppController.h"
#include "Events.h"
#include "ProxyListModel.h"
#include "Utils.h"

// Forward declarations

// ---------------------------------------------------------------
// ProxyListPanel — right panel showing the proxy list with Delay
// column populated from ProfileExItem.
//
// Virtual model pattern:
//   allProxies_ / exItems_  — source of truth (owned by panel)
//   model_                   — wxDataViewIndexListModel providing
//                               viewport-lazy access via non-owning
//                               pointers to the above vectors.
// ---------------------------------------------------------------
class ProxyListPanel : public wxPanel {
public:
    ProxyListPanel(wxWindow* parent, AppController* controller, sqlite3* db);
    ~ProxyListPanel() override;

    void loadProxies(const std::string& subId = "");
    void loadProxies(std::vector<db::models::Profileitem> proxies,
                     std::vector<db::models::ProfileExItem> exItems,
                     const std::string& subId);
    void loadProxies(std::vector<db::models::Profileitem> proxies,
                     std::vector<db::models::ProfileExItem> exItems,
                     utils::ProxyListMaps maps,
                     const std::string& subId,
                     bool applyFilter = true);
    void refreshResults();
    // Incremental refresh of ONLY the given tested rows (Delay/Message/Failures
    // columns).  Probe-triggered, see OnlineProbeFinishedEvent: no full-table
    // re-read and no map rebuild, so 53k-row reloads stay off the UI thread.
    void refreshResultsFor(const std::vector<std::string>& indexIds);
    // Mark the given indexIds as dirty so the periodic dirty-flush timer
    // re-reads only those rows (incremental cache refresh per Spec).
    void markDirty(const std::vector<std::string>& indexIds);
    // Flush all pending dirty rows now (incremental, serialized).
    void flushDirty();
    void reloadFromDatabase();
    // Instant in-memory subscription switch (no DB access, same filter
    // pattern as filterBySearch).  Falls back to reloadFromDatabase()
    // while the data cache has not been populated yet (startup).
    void applySubscriptionFilter(const std::string& subId);
    void selectProxyByIndexId(const std::string& indexId);
    void filterBySearch(const wxString& query);
    // Incrementally apply a completed drag-and-drop move: retag matching
    // allProxies_ rows, rebuild the visible view (preserving sort), and
    // restore a deterministic selection.  Does not touch lastSearchQuery_.
    void applyProxiesMoved(const std::vector<std::string>& indexIds,
                           const std::string& targetSubId);
    // indexId of the currently selected row, or empty when none/invalid.
    std::string getSelectedIndexId() const;
    bool HasSelection() const;
    void RefreshContextMenu();

private:
    enum class SortDirection { None, Asc, Desc };

    void onBeginDrag(wxDataViewEvent& event);
    // Rebuild proxies_ from allProxies_ using the intersection of
    // currentSubId_ and lastSearchQuery_ (ASCII case-insensitive).
    void rebuildVisibleProxies(bool preserveSort);

    void onContextMenu(wxDataViewEvent& event);
    void onTestProxy(wxCommandEvent& event);
    void onTestOnlineProxies(wxCommandEvent& event);
    void onTestOnlineProxiesEvent(TestOnlineProxiesEvent& event);
    void onRefreshProxyList(wxCommandEvent& event);
    void onExportShareLink(wxCommandEvent& event);
    void onResolveRegion(wxCommandEvent& event);
    void onBatchResolveRegion(wxCommandEvent& event);
    void onStartProxy(wxCommandEvent& event);
    void onAddToPool(wxCommandEvent& event);
    void onProxyTestProgress(ProxyTestProgressEvent& event);
    void onProxyRowsUpdated(ProxyRowsUpdatedEvent& event);
    void onColumnHeaderClick(wxDataViewEvent& event);
    // Resolve a model column index (as returned by wxDataViewEvent::GetColumn)
    // to the actual wxDataViewColumn*, scanning visual positions.  This is
    // required because wxDataViewEvent::GetColumn() yields the *model* column,
    // while wxDataViewCtrl::GetColumn() expects a *visual* position; the two
    // diverge once columns are reordered.
    wxDataViewColumn* resolveColumnByModel(int modelCol) const;
    void onSelectionChanged(wxDataViewEvent& event);
    void onStandaloneProxyEvent(StandaloneProxyEvent& event);
    void onHistoryTimer(wxTimerEvent& event);
    void onDirtyTimer(wxTimerEvent& event);
    void onRunningDurationsLoaded(RunningDurationsLoadedEvent& event);

    void selectFirstProxy();
    void updateProxyList(const std::vector<db::models::Profileitem>& proxies,
                         const std::vector<db::models::ProfileExItem>& exItems,
                         const std::string& subId);
    // Periodic refresh of the history/evaluation columns (Starts/Runtime/Health).
    // Called from onHistoryTimer so the evaluation stays current even when no
    // standalone start/stop event arrives.  Lightweight: kicks off a
    // background DB read (getRunningDurationsAsync) instead of doing any
    // query on the UI thread; the RunningDurationsLoadedEvent handler applies
    // the merged durations and only rows with standalone history are notified.
    void refreshHistoryPeriodic();

    AppController* controller_;
    sqlite3* db_;

    wxDataViewCtrl* listCtrl_;
    ProxyListModel* model_;

    // Periodic timer (3s) that refreshes the evaluation columns
    // (Starts/Runtime/Health) from the latest DB state.  The DB read itself
    // happens on a background thread; this flag prevents a new background
    // read from being spawned while the previous one is still in flight.
    wxTimer* historyTimer_ = nullptr;
    std::atomic<bool> refreshInFlight_{false};

    // Periodic dirty-flush timer (1s): incrementally re-reads only the
    // rows marked dirty by batch-test row updates. Serialized via the flag.
    wxTimer* dirtyTimer_ = nullptr;
    std::atomic<bool> dirtyFlushInFlight_{false};
    std::set<std::string> dirtyIndexIds_;

    std::vector<db::models::Profileitem> proxies_;
    std::vector<db::models::ProfileExItem> exItems_;
    std::vector<db::models::Profileitem> allProxies_;  // Unfiltered list for search
    uint64_t allProxiesGen_ = 0;  // incremented when allProxies_ is replaced
    uint64_t proxiesGen_ = 0;      // generation that proxies_ currently holds
    // True only while proxies_ is the full unfiltered allProxies_ copy. A
    // filtered subset shares the same generation, so the generation alone
    // cannot decide whether "All" needs a copy (2026-12-10 fix).
    bool proxiesFull_{false};
    std::string currentSubId_;  // Track current subscription filter for reload
    // Latest proxy search query; only filterBySearch() updates it.
    wxString lastSearchQuery_;
    // True once a load path has populated allProxies_/exItems_/model maps;
    // gates the in-memory fast path of applySubscriptionFilter().
    bool cacheReady_ = false;

    struct SortState {
        int column = -1;
        SortDirection direction = SortDirection::None;
    };
    SortState sortState_;

    // Double-click detection (MSW wxDataViewMainWindow lacks CS_DBLCLKS)
    wxDataViewItem lastSelItem_;
    wxLongLong lastSelTime_{0};

    wxDECLARE_EVENT_TABLE();
};

#endif // UI_PROXY_LIST_PANEL_H
