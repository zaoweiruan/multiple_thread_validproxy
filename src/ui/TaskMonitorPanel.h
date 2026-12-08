#ifndef UI_TASK_MONITOR_PANEL_H
#define UI_TASK_MONITOR_PANEL_H

#include <wx/wx.h>
#include <wx/listctrl.h>

#include <map>
#include <string>
#include <vector>

#include "task/TaskQueue.h"

class AppController;
class wxListEvent;
class wxPopupTransientWindow;

// ---------------------------------------------------------------
// TaskMonitorPanel — shows the running task and the queued-task list
// with manual cancel actions (spec 2026-11-03 v1.2 §3.10).
// The list holds the RUNNING task first (status column shows RUNNING),
// then the queued tasks in dequeue order (owner request 2026-11-04).
//
// Refresh model: NO own timer. MainFrame's single bottomViewTimer_ calls
// refreshNow() once per second while this page is the visible one;
// setActive() only tracks whether refreshing is wanted. All controller
// calls run on the UI thread.
// ---------------------------------------------------------------
class TaskMonitorPanel : public wxPanel, public wxEventFilter {
public:
    TaskMonitorPanel(wxWindow* parent, AppController* controller);
    // The dwell timer is a wxEvtHandler owned by this panel. Without this
    // destructor it is never stopped or deleted, so a WM_TIMER delivered
    // after the panel is freed calls SafelyProcessEvent on a dangling owner
    // (crash 2026-12-07 15:55:24; dump v1.6.3-29-gdd51902).
    ~TaskMonitorPanel() override;

    // Called by MainFrame on page switches; true right before refreshNow().
    // Deactivation must cancel the dwell and close any open report popup:
    // the popup only exists while the 任务 page is the selected bottom view.
    void setActive(bool active);
    bool isActive() const { return active_; }

    // Re-read the controller snapshot and update every control. UI thread only.
    void refreshNow();

private:
    // App-wide event filter (2026-12-08): any user interaction with another
    // control (subscription/proxy list, menu, toolbar, button, search box...)
    // must dismiss the report popup immediately. Events inside the popup are
    // ignored so the report can still be scrolled/selected.
    int FilterEvent(wxEvent& event) override;

    void onCancelCurrent(wxCommandEvent& event);
    void onCancelSelected(wxCommandEvent& event);
    void onCancelAll(wxCommandEvent& event);
    void onItemSelected(wxListEvent& event);
    // Hover report popup (task-report-hover Task 6). wxEVT_MOTION over the
    // list shows the finished row's report popup; wxEVT_LEAVE_WINDOW on the
    // list AND the popup hides it (the transient window has no mouse-leave
    // dismissal of its own for wxPU_CONTAINS_CONTROLS).
    void onListMotion(wxMouseEvent& event);
    // 2026-12-04: the dwell is window-scoped, not row-scoped. Motion over the
    // panel (outside the list) keeps/arms the 2 s timer for the selected row.
    void onPanelMotion(wxMouseEvent& event);
    void onListLeave(wxMouseEvent& event);
    // Popup gate: 任务 page active + panel shown + main window foreground and
    // not covered by another top-level window over the task list. Being
    // covered must suppress the popup even while the pointer still sits over
    // the hidden list coordinates.
    bool reportPopupAllowed() const;
    bool taskPanelIsTopmost() const;
    // task-report-hover Task 6 (bugfix): explicit click-away dismissal for the
    // report popup. The transient popup suppresses wx's native deactivation
    // dismissal (WM_ACTIVATE -> DismissOnDeactivate) per design, so closing is
    // otherwise driven only by the mouse-leave chain; a click elsewhere must
    // still be able to close an open report popup.
    void onPanelMouseDown(wxMouseEvent& event);
    void showReportPopup(const std::string& reportKey,
                         const std::string& displayId,
                         int rowKind,
                         const std::string& contentText,
                         const wxPoint& pos);
    void hideReportPopup();
    // 2026-12-02: the popup needs BOTH a selected row and a 2 s dwell on it.
    // The timer is keyed by report key, so the 1 s list rebuild does not reset
    // it; moving to another row / leaving the list does.
    void onDwellTimer(wxTimerEvent& event);
    void armDwell(long row, const wxPoint& pos);
    void cancelDwell();
    // Click on a task row: remember it as the selection source and arm the
    // dwell immediately (wx's own selection event may arrive later).
    void onRowMouseDown(wxMouseEvent& event);
    bool preparePopupContent(const std::string& rowKey, int rowKind,
                             std::string& content) const;
    // Compose the parent popup content (parent block + one section per step).
    // Returns false when neither the parent nor any step has a report.
    bool composePopupContent(const std::string& rowKey, std::string& content) const;
    // Context menu over the list (spec 2026-11-06 §3.3). Single entry point:
    // wxEVT_CONTEXT_MENU covers row AND blank space; ITEM_RIGHT_CLICK would
    // fire a second time for row clicks on wxMSW.
    void onListContextMenu(wxContextMenuEvent& event);
    void onContextCommand(wxCommandEvent& event);
    void updateButtonStates(const task::TaskQueueSnapshot& snap);
    // Selected pending row's taskId (from the per-row client data), "" if none.
    std::string selectedTaskId() const;
    // RowKind values for rowKinds_ / the context menu.
    enum RowKind { RowCurrent = 0, RowChild = 1, RowPending = 2, RowFinished = 3 };

    AppController* controller_;
    bool active_{false};

    wxStaticText* currentInfo_{nullptr};
    wxListCtrl* pendingList_{nullptr};
    wxButton* cancelCurrentBtn_{nullptr};
    wxButton* cancelSelectedBtn_{nullptr};
    wxButton* cancelAllBtn_{nullptr};
    long selectedRow_{-1};
    // Row index → taskId (kept parallel with the list after every refresh;
    // never dereference TaskHandle pointers across refreshes).
    std::vector<std::string> pendingIds_;
    // Parallel to pendingIds_: true for auto-task child (step) rows, which
    // are monitor-only — the cancel-selected action never targets them.
    std::vector<bool> rowIsChild_;
    // Parallel to pendingIds_: the report key of each row (reportKey, or the
    // taskId when the row has none). ALL hover/menu/revalidation comparisons
    // use this vector, never pendingIds_ — a step's display id repeats across
    // runs while its report key does not (2026-12-01 spec §7).
    std::vector<std::string> rowReportKeys_;
    // Parallel to pendingIds_: RowKind per row (spec §3.2). Drives the
    // context-menu items and the 取消选中 enablement (Finished rows are
    // terminal — they get 移除, not 取消).
    std::vector<int> rowKinds_;
    // History children grouped by parent taskId, rebuilt once per refresh
    // (running parent: snapshot.children; finished parents: historyChildren).
    std::map<std::string, std::vector<task::TaskHandle>> childRowsByParent_;
    // Report key → task type for parent rows (AUTO_TASK gets the
    // "auto task summary (step counts)" label; other tasks stay v3-identical).
    std::map<std::string, task::TaskType> rowTypes_;
    // Context-menu target captured at popup time (the menu command arrives
    // after the list may have been re-selected elsewhere).
    std::string ctxTaskId_;
    std::string ctxReportKey_;
    int ctxRowKind_{-1};

    // Hovered finished row + the report popup showing its report. hoveredRow_
    // is the row index that last showed the popup (restored after each 1s
    // rebuild by scanning pendingIds_); popupTaskId_ is the report currently
    // shown ("" when none). Both are UI-thread only.
    wxPopupTransientWindow* reportPopup_{nullptr};
    wxTextCtrl* reportPopupText_{nullptr};
    long hoveredRow_{-1};
    std::string popupTaskId_;       // report key currently shown
    std::string popupDisplayId_;    // row display id used for the popup title
    int popupRowKind_{-1};          // RowKind when the popup was opened
    // task-report-hover Task 6 (bugfix): taskId whose report popup the user
    // dismissed by clicking outside it. While the pointer stays on that same
    // row, hover must NOT re-show the popup (hiding the popup generates a
    // spurious WM_MOUSEMOVE over the row, which would otherwise re-open it
    // immediately). Cleared as soon as the pointer moves to another row or
    // leaves the list, restoring normal hover behaviour.
    std::string suppressHoverId_;

    // 2026-12-02: selection identity as a report key. Reading the selected row
    // index during refreshNow races a concurrent click (the rebuild wipes a
    // selection applied after the capture); the member is updated by the
    // selection events instead and re-resolved after every rebuild.
    std::string selectedKey_;
    // True while refreshNow() rebuilds the list: the DeleteAllItems/SetItemState
    // churn must not be mistaken for a user selection change (it would cancel
    // and restart the 2 s dwell every second).
    bool rebuilding_{false};
    // 2026-12-02: the list is only rebuilt when a row-visible field changed.
    // A full DeleteAllItems every second reset scrolling and made the 2 s
    // dwell nearly impossible on the bottom rows.
    std::string lastListSignature_;
    bool listBuilt_{false};

    // 2026-12-02 dwell gating (selected row + 2 s hover).
    wxTimer* dwellTimer_{nullptr};
    std::string dwellKey_;      // report key whose dwell is running ("" = idle)
    long dwellRow_{-1};
    wxPoint dwellPos_{0, 0};    // list client point used to anchor the popup
    long lastHitRow_{-1};       // last row under the cursor (any hoverable row)
    // Re-entrancy guard for FilterEvent -> hideReportPopup() -> Dismiss().
    bool filterDismissing_{false};

    wxDECLARE_EVENT_TABLE();
};

#endif // UI_TASK_MONITOR_PANEL_H
