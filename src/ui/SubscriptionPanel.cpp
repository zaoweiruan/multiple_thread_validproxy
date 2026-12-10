#include "SubscriptionPanel.h"
#include "i18n/I18nWx.h"
#include "AppController.h"
#include "Events.h"
#include "MainFrame.h"

#include <wx/sizer.h>
#include <wx/dataview.h>
#include <wx/dcclient.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/textdlg.h>
#include <wx/checkbox.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <ctime>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include "Utils.h"

// Double-click timeout for MSW workaround.
// wxDataViewMainWindow registers its window class without CS_DBLCLKS on MSW,
// so wxEVT_DATAVIEW_ITEM_ACTIVATED never fires on double-click.
// We detect double-click via rapid consecutive selection of the same item instead.
#ifdef __WXMSW__
static const long DBLCLICK_TIMEOUT_MS = static_cast<long>(::GetDoubleClickTime());
#else
static const long DBLCLICK_TIMEOUT_MS = 500;
#endif

enum {
    ID_SUB_EDIT = wxID_HIGHEST + 400,
    ID_SUB_DELETE,
    ID_SUB_UPDATE,
    ID_SUB_TEST,
    ID_SUB_IMPORT,
    ID_SUB_REFRESH,
    ID_SUB_DELETE_PROXIES,
    // Explicit +410: the implicit next value would be +407, which is already
    // used by ProxyListPanel::ID_CONTEXT_ADD_TO_POOL.
    ID_SUB_IMPORT_PROXY_FILE = wxID_HIGHEST + 410,
};

// 列宽：英文列名（ValidProxies / TotalProxies / UpdatedTime）明显长于中文，
// 固定像素宽会在英文界面把表头截断（Spec 2026-11-18 AC-8）。这里按控件字体实测
// 表头文案宽度，不足 base 时仍用 base 保持中文模式的既有观感。
static int columnWidthFor(wxWindow* window, const wxString& label, int base) {
    wxClientDC dc(window);
    dc.SetFont(window->GetFont());
    int textWidth = 0;
    int textHeight = 0;
    dc.GetTextExtent(label, &textWidth, &textHeight);
    const int padded = textWidth + 24;   // 排序箭头 + 左右内边距
    return padded > base ? padded : base;
}

// -------------------------------------------------------------------
wxBEGIN_EVENT_TABLE(SubscriptionPanel, wxPanel)
    EVT_DATAVIEW_SELECTION_CHANGED(wxID_ANY, SubscriptionPanel::onSelectionChanged)
    EVT_DATAVIEW_ITEM_CONTEXT_MENU(wxID_ANY, SubscriptionPanel::onContextMenu)
    EVT_MENU(ID_SUB_EDIT, SubscriptionPanel::onEditSubscription)
    EVT_MENU(ID_SUB_DELETE, SubscriptionPanel::onDeleteSubscription)
    EVT_MENU(ID_SUB_UPDATE, SubscriptionPanel::onUpdateSubscription)
    EVT_MENU(ID_SUB_TEST, SubscriptionPanel::onTestSubscription)
    EVT_MENU(ID_SUB_DELETE_PROXIES, SubscriptionPanel::onDeleteProxies)
    EVT_MENU(ID_SUB_IMPORT, SubscriptionPanel::onImportSubscription)
    EVT_MENU(ID_SUB_IMPORT_PROXY_FILE, SubscriptionPanel::onImportProxyFile)
    EVT_MENU(ID_SUB_REFRESH, SubscriptionPanel::onRefreshSubscription)
wxEND_EVENT_TABLE()

// -------------------------------------------------------------------
SubscriptionPanel::SubscriptionPanel(wxWindow* parent, AppController* controller)
    : wxPanel(parent, wxID_ANY),
      controller_(controller)
{
    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);

    // Data view control
    listCtrl_ = new wxDataViewCtrl(this, wxID_ANY,
                                     wxDefaultPosition, wxDefaultSize,
                                     wxDV_ROW_LINES | wxDV_SINGLE);

    // Model
    model_ = new SubscriptionListModel();
    listCtrl_->AssociateModel(model_);
    model_->DecRef(); // AssociateModel took ownership

    // Columns — Append[Toggle|Text]Column(label, model_column, mode, width, ...)
    // 宽度取「表头文案实测宽度」与设计值的较大者：中文用设计值，英文列名更长时自动放宽。
    const wxString colEnabled = i18n::wx(i18n::StrId::Subscription_Column_Enabled);
    const wxString colName = i18n::wx(i18n::StrId::Subscription_Column_Name);
    const wxString colValid = i18n::wx(i18n::StrId::Subscription_Column_Valid);
    const wxString colTotal = i18n::wx(i18n::StrId::Subscription_Column_Total);
    const wxString colUpdated = i18n::wx(i18n::StrId::Subscription_Column_Updated);
    const wxString colId = i18n::wx(i18n::StrId::Subscription_Column_Id);

    listCtrl_->AppendTextColumn("#", 0, wxDATAVIEW_CELL_INERT, 30);
    listCtrl_->AppendToggleColumn(colEnabled, 1, wxDATAVIEW_CELL_ACTIVATABLE,
                                  columnWidthFor(listCtrl_, colEnabled, 30));
    listCtrl_->AppendTextColumn(colName, 2, wxDATAVIEW_CELL_INERT,
                                columnWidthFor(listCtrl_, colName, 200));  // INERT：禁止编辑
    listCtrl_->AppendTextColumn(colValid, 3, wxDATAVIEW_CELL_INERT,
                                columnWidthFor(listCtrl_, colValid, 60), wxALIGN_RIGHT);
    listCtrl_->AppendTextColumn(colTotal, 4, wxDATAVIEW_CELL_INERT,
                                columnWidthFor(listCtrl_, colTotal, 70), wxALIGN_RIGHT);
    listCtrl_->AppendTextColumn(colUpdated, 5, wxDATAVIEW_CELL_INERT,
                                columnWidthFor(listCtrl_, colUpdated, 130));
    listCtrl_->AppendTextColumn(colId, 6, wxDATAVIEW_CELL_INERT,
                                columnWidthFor(listCtrl_, colId, 60));

    sizer->Add(listCtrl_, 1, wxEXPAND | wxALL, 2);

    // (no button bar — Add and Refresh are now in context menu)

    SetSizer(sizer);

    // Connect toggle event - persist enabled state to database
    listCtrl_->Bind(wxEVT_DATAVIEW_ITEM_VALUE_CHANGED, [this](wxDataViewEvent& event) {
        int row = wxPtrToUInt(event.GetItem().GetID()) - 1;
        if (row == 0) {
            wxVariant restore(true);
            model_->SetValueByRow(restore, 0, SUB_COL_ENABLED);
            listCtrl_->Refresh();
            event.Skip();
            return;
        }
        if (row > 0 && row < static_cast<int>(subs_.size())) {
            if (controller_) {
                wxVariant val;
                event.GetModel()->GetValue(val, event.GetItem(), 1);
                bool enabled = val.GetBool();
                controller_->updateSubscriptionEnabled(subs_[row].id, enabled);
            }
        }
    });

    // Bind column header click for sorting
    listCtrl_->Bind(wxEVT_DATAVIEW_COLUMN_HEADER_CLICK, &SubscriptionPanel::onColumnHeaderClick, this);

    // Double-click to edit subscription
    listCtrl_->Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED, [this](wxDataViewEvent&) {
        wxCommandEvent dummy;
        onEditSubscription(dummy);
    });
}

static const std::string ALL_SUBSCRIPTION_ID = "";

void SubscriptionPanel::updateSubscriptionList(const std::vector<db::models::Subitem>& subs,
                                                  const std::unordered_map<std::string, int>& proxyCounts,
                                                  const std::unordered_map<std::string, int>* validProxyCounts) {
    subs_ = subs;
    proxyCounts_ = proxyCounts;
    if (validProxyCounts) {
        validProxyCounts_ = *validProxyCounts;
    }
    // Save unfiltered originals for search reset
    allSubs_ = subs;
    allProxyCounts_ = proxyCounts;
    allValidProxyCounts_ = validProxyCounts_;

    std::vector<db::models::Subitem> displaySubs;
    std::unordered_map<std::string, int> displayProxyCounts;
    std::unordered_map<std::string, int> displayValidCounts;

    db::models::Subitem allItem;
    allItem.id = ALL_SUBSCRIPTION_ID;
    allItem.remarks = i18n::u8(i18n::StrId::Subscription_Filter_All);
    allItem.enabled = "1";
    allItem.url = "";
    allItem.updatetime = "";
    displaySubs.push_back(allItem);

    int totalProxies = 0;
    int totalValid = 0;
    for (const std::pair<const std::string, int>& kv : proxyCounts_) {
        totalProxies += kv.second;
    }
    for (const std::pair<const std::string, int>& kv : validProxyCounts_) {
        totalValid += kv.second;
    }
    displayProxyCounts[ALL_SUBSCRIPTION_ID] = totalProxies;
    displayValidCounts[ALL_SUBSCRIPTION_ID] = totalValid;
    for (const db::models::Subitem& sub : subs_) {
        displaySubs.push_back(sub);
        displayProxyCounts[sub.id] = proxyCounts_.count(sub.id) ? proxyCounts_[sub.id] : 0;
        displayValidCounts[sub.id] = validProxyCounts_.count(sub.id) ? validProxyCounts_[sub.id] : 0;
    }

    subs_ = displaySubs;
    proxyCounts_ = displayProxyCounts;
    validProxyCounts_ = displayValidCounts;
    model_->setData(&subs_, &proxyCounts_, &validProxyCounts_);
    model_->Reset(0);
    model_->Reset(static_cast<unsigned int>(subs_.size()));
    model_->detectIdOffset();
}

void SubscriptionPanel::filterBySearch(const wxString& query) {
    // Determine the filtered set of subscriptions
    std::vector<db::models::Subitem> filtered;
    std::unordered_map<std::string, int> culledProxyCounts;
    std::unordered_map<std::string, int> culledValidCounts;

    if (query.IsEmpty()) {
        // No filter → use all originals
        filtered = allSubs_;
        culledProxyCounts = allProxyCounts_;
        culledValidCounts = allValidProxyCounts_;
    } else {
        std::string q = query.Lower().ToStdString();
        for (const db::models::Subitem& sub : allSubs_) {
            // Search in remarks, id, or url (case-insensitive)
            std::string remarks = sub.remarks;
            std::string id = sub.id;
            std::string url = sub.url;
            for (auto& s : { &remarks, &id, &url }) {
                std::transform(s->begin(), s->end(), s->begin(), ::tolower);
            }
            if (remarks.find(q) != std::string::npos ||
                id.find(q) != std::string::npos ||
                url.find(q) != std::string::npos) {
                filtered.push_back(sub);
                culledProxyCounts[sub.id] = allProxyCounts_.count(sub.id) ? allProxyCounts_.at(sub.id) : 0;
                culledValidCounts[sub.id] = allValidProxyCounts_.count(sub.id) ? allValidProxyCounts_.at(sub.id) : 0;
            }
        }
    }

    // Rebuild display list with "全部" header
    std::vector<db::models::Subitem> displaySubs;
    std::unordered_map<std::string, int> displayProxyCounts;
    std::unordered_map<std::string, int> displayValidCounts;

    db::models::Subitem allItem;
    allItem.id = ALL_SUBSCRIPTION_ID;
    allItem.remarks = i18n::u8(i18n::StrId::Subscription_Filter_All);
    allItem.enabled = "1";
    allItem.url = "";
    allItem.updatetime = "";
    displaySubs.push_back(allItem);

    int totalProxies = 0;
    int totalValid = 0;
    for (const std::pair<const std::string, int>& kv : culledProxyCounts) {
        totalProxies += kv.second;
    }
    for (const std::pair<const std::string, int>& kv : culledValidCounts) {
        totalValid += kv.second;
    }
    displayProxyCounts[ALL_SUBSCRIPTION_ID] = totalProxies;
    displayValidCounts[ALL_SUBSCRIPTION_ID] = totalValid;
    for (const db::models::Subitem& sub : filtered) {
        displaySubs.push_back(sub);
        displayProxyCounts[sub.id] = culledProxyCounts.count(sub.id) ? culledProxyCounts.at(sub.id) : 0;
        displayValidCounts[sub.id] = culledValidCounts.count(sub.id) ? culledValidCounts.at(sub.id) : 0;
    }

    subs_ = displaySubs;
    proxyCounts_ = displayProxyCounts;
    validProxyCounts_ = displayValidCounts;
    model_->setData(&subs_, &proxyCounts_, &validProxyCounts_);
    model_->Reset(0);
    model_->Reset(static_cast<unsigned int>(subs_.size()));
    model_->detectIdOffset();
}

void SubscriptionPanel::loadSubscriptions() {
    // Never run the two full-table count queries on the UI thread. Reload via
    // the async reader; MainFrame's wxEVT_SUB_LIST_LOADED handler applies the
    // result (including valid counts) back to this panel (2026-12-09).
    if (!controller_) return;
    wxWindow* topLevel = wxGetTopLevelParent(this);
    controller_->loadSubscriptionsAsync(topLevel != nullptr ? topLevel : this);
}

void SubscriptionPanel::loadSubscriptions(const std::vector<db::models::Subitem>& subs,
                                           const std::unordered_map<std::string, int>& proxyCounts,
                                           const std::unordered_map<std::string, int>* validProxyCounts) {
    // Load valid proxy counts in the async path (quick GROUP BY JOIN query)
    if (validProxyCounts) {
        validProxyCounts_ = *validProxyCounts;
    } else {
        // Async path always supplies counts; never query on the UI thread.
        validProxyCounts_.clear();
    }
    updateSubscriptionList(subs, proxyCounts, &validProxyCounts_);
 }

 std::string SubscriptionPanel::formatUpdateTime(const std::string& updatetime) {
     if (updatetime.empty()) {
         return "Never";
     }
     try {
         long timestamp = std::stol(updatetime);
         if (timestamp <= 0) {
             return "Never";
         }
         time_t t = static_cast<time_t>(timestamp);
         struct tm tm_time;
         localtime_s(&tm_time, &t);
         char buf[32];
         strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm_time);
         return std::string(buf);
     } catch (...) {
         return updatetime;  // Return as-is if parsing fails
     }
 }

std::string SubscriptionPanel::getSelectedSubId() const {
    wxDataViewItem sel = listCtrl_->GetSelection();
    if (!sel.IsOk()) return "";
    int row = wxPtrToUInt(sel.GetID()) - 1;
    if (row >= 0 && row < (int)subs_.size()) {
        return subs_[row].id;
    }
    return "";
}

// -------------------------------------------------------------------
// Select and scroll into view the subscription row with the given id.
// Used to locate a proxy's owning subscription from the test-result dialog.
// -------------------------------------------------------------------
void SubscriptionPanel::selectSubBySubId(const std::string& subId) {
    if (!model_ || !listCtrl_ || subId.empty()) return;

    int viewRow = model_->findRowBySubId(subId);
    if (viewRow < 0) return;

    wxDataViewItem item = model_->GetItem(static_cast<unsigned int>(viewRow));
    if (!item.IsOk()) return;

    listCtrl_->EnsureVisible(item);
    listCtrl_->Select(item);
    listCtrl_->EnsureVisible(item);
}

void SubscriptionPanel::onSelectionChanged(wxDataViewEvent& event) {
    (void)event;
    wxDataViewItem sel = listCtrl_->GetSelection();
    if (!sel.IsOk()) {
        lastSelItem_ = wxDataViewItem();
        return;
    }
    int row = wxPtrToUInt(sel.GetID()) - 1;
    if (row < 0 || row >= (int)subs_.size()) return;
    std::string subId = subs_[row].id;

    // Double-click detection: same item selected twice within timeout.
    // Workaround for MSW wxDataViewMainWindow lacking CS_DBLCLKS class style.
    wxLongLong now = wxGetLocalTimeMillis();
    if (lastSelItem_.IsOk() && sel.IsOk() &&
        lastSelItem_.GetID() == sel.GetID() &&
        now - lastSelTime_ < DBLCLICK_TIMEOUT_MS) {
        wxCommandEvent dummy;
        onEditSubscription(dummy);
        // Reset to prevent triple-click from triggering action again
        lastSelItem_ = wxDataViewItem();
        lastSelTime_ = 0;
    } else {
        lastSelItem_ = sel;
        lastSelTime_ = now;
    }

    wxWindow* topLevel = wxGetTopLevelParent(this);
    if (topLevel) {
        SubscriptionSelectedEvent evt(subId);
        wxPostEvent(topLevel, evt);
    }
}

void SubscriptionPanel::onContextMenu(wxDataViewEvent&) {
    std::string subId = getSelectedSubId();
    wxMenu menu;
    menu.Append(ID_SUB_UPDATE, i18n::wx(i18n::StrId::Subscription_Menu_Update));
    menu.Append(ID_SUB_TEST, i18n::wx(i18n::StrId::Subscription_Menu_Test));
    menu.AppendSeparator();
    menu.Append(ID_SUB_EDIT, i18n::wx(i18n::StrId::Subscription_Menu_Edit));
    menu.Append(ID_SUB_DELETE, i18n::wx(i18n::StrId::Subscription_Menu_Delete));
    menu.Append(ID_SUB_DELETE_PROXIES, i18n::wx(i18n::StrId::Subscription_Menu_DeleteProxies));
    menu.AppendSeparator();
    menu.Append(ID_SUB_REFRESH, i18n::wx(i18n::StrId::Subscription_Menu_Refresh));
    menu.Append(ID_SUB_IMPORT, i18n::wx(i18n::StrId::Subscription_Menu_Add));
    menu.Append(ID_SUB_IMPORT_PROXY_FILE,
                i18n::wx(i18n::StrId::Subscription_Menu_ImportProxyFile));

    // Disable context-dependent items if nothing selected
    if (subId.empty()) {
        menu.Enable(ID_SUB_UPDATE, false);
        menu.Enable(ID_SUB_TEST, false);
        menu.Enable(ID_SUB_EDIT, false);
        menu.Enable(ID_SUB_DELETE, false);
        menu.Enable(ID_SUB_DELETE_PROXIES, false);
        menu.Enable(ID_SUB_IMPORT_PROXY_FILE, false);
    }

    PopupMenu(&menu);
}

void SubscriptionPanel::onRefreshSubscription(wxCommandEvent&) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }
    // G9 ungated (spec 2026-11-06 §2.5): loadSubscriptions is a READ-ONLY
    // reload — a running/queued task never blocks it (old gate refused it).
    loadSubscriptions();
    // Notify MainFrame so it reloads the full proxy list (all proxies)
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel) {
            SubscriptionRefreshEvent evt;
            wxPostEvent(topLevel, evt);
        }
    }
}

void SubscriptionPanel::onEditSubscription(wxCommandEvent&) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }
    // G10 (spec 2026-11-06 §2.2-C): NOT ungated — the edit dialog's OK path
    // runs updateSubitem / updateSubscrip (synchronous DB write: DELETE-then-
    // INSERT by SubID, see SubitemUpdaterV2.cpp:1224-1252). Concurrent with a
    // queue worker it can revive deleted rows / race their writes, so the
    // gate is TIGHTENED to isBusy(): queued tasks count too (a queued update
    // runs shortly after the edit would commit).
    if (controller_ && controller_->isBusy()) {
        wxMessageBox(i18n::wx(i18n::StrId::Subscription_Message_QueueBusySave),
                     i18n::wx(i18n::StrId::Subscription_Dialog_TaskInProgress), wxOK | wxICON_WARNING);
        return;
    }
    std::string subId = getSelectedSubId();
    if (subId.empty()) return;
    for (const db::models::Subitem& sub : subs_) {
        if (sub.id == subId) {
            showEditDialog(sub);
            break;
        }
    }
}

void SubscriptionPanel::onDeleteSubscription(wxCommandEvent&) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }
    // G11 (spec 2026-11-06 §2.3): synchronous DB write OUTSIDE the queue;
    // tightened to isBusy() — a QUEUED test/update would race the delete the
    // moment it starts (its worker re-inserts rows the delete just removed).
    if (controller_ && controller_->isBusy()) {
        wxMessageBox(i18n::wx(i18n::StrId::Subscription_Message_QueueBusyDelete),
                     i18n::wx(i18n::StrId::Subscription_Dialog_TaskInProgress), wxOK | wxICON_WARNING);
        return;
    }
    std::string subId = getSelectedSubId();
    if (subId.empty()) return;
    std::string remarks;
    for (const db::models::Subitem& sub : subs_) {
        if (sub.id == subId) { remarks = sub.remarks; break; }
    }
    if (confirmDelete(subId, remarks)) {
        if (controller_) {
            controller_->deleteSubscription(subId);
        }
        loadSubscriptions();
        RefreshContextMenu();
    }
}

void SubscriptionPanel::onUpdateSubscription(wxCommandEvent&) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }
    std::string subId = getSelectedSubId();
    if (!subId.empty()) {
        // Pass top-level frame as event sink (parent is now centerPanel, not MainFrame)
        controller_->updateSubscriptionAsync(subId, wxGetTopLevelParent(this));
    }
}

void SubscriptionPanel::onTestSubscription(wxCommandEvent&) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }
    std::string subId = getSelectedSubId();
    if (!subId.empty()) {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel) {
            wxQueueEvent(topLevel, new SubscriptionTestEvent(subId));
        }
    }
}

void SubscriptionPanel::onDeleteProxies(wxCommandEvent&) {
    // Sync toolbar Cancel button state from controller before re-entry check
    {
        wxWindow* topLevel = wxGetTopLevelParent(this);
        if (topLevel && topLevel != this) {
            static_cast<MainFrame*>(topLevel)->syncToolbarState();
        }
    }
    // G12 (spec 2026-11-06 §2.3): same synchronous-write race as G11 → isBusy().
    if (controller_ && controller_->isBusy()) {
        wxMessageBox(i18n::wx(i18n::StrId::Subscription_Message_QueueBusyDelete),
                     i18n::wx(i18n::StrId::Subscription_Dialog_TaskInProgress), wxOK | wxICON_WARNING);
        return;
    }
    std::string subId = getSelectedSubId();
    if (subId.empty()) return;
    std::string remarks;
    for (const db::models::Subitem& sub : subs_) {
        if (sub.id == subId) { remarks = sub.remarks; break; }
    }
    wxString msg = i18n::wxf(i18n::StrId::Subscription_Message_ConfirmDeleteProxies, { remarks });
    wxMessageDialog dlg(this, msg, i18n::wx(i18n::StrId::Subscription_Dialog_ConfirmDelete), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
    dlg.CentreOnScreen();
    if (dlg.ShowModal() == wxID_YES) {
        if (controller_) {
            controller_->deleteProxiesBySubId(subId);
        }
        loadSubscriptions();
        RefreshContextMenu();
    }
}

// -------------------------------------------------------------------
void SubscriptionPanel::RefreshContextMenu() {
    // Context menu is created dynamically; no persistent state to refresh.
    // This method exists as an extension point for future persistent
    // menu state or as a hook for MainFrame to re-evaluate after deletes.
}

void SubscriptionPanel::onImportSubscription(wxCommandEvent&) {
    if (controller_ && controller_->isBusy()) {
        wxMessageBox(i18n::wx(i18n::StrId::Subscription_Message_QueueBusySave),
                     i18n::wx(i18n::StrId::Subscription_Dialog_TaskInProgress),
                     wxOK | wxICON_WARNING);
        return;
    }
    wxTextEntryDialog dlg(this, "Enter subscription URL:", "Import Subscription", "");
    dlg.CentreOnScreen();
    if (dlg.ShowModal() == wxID_OK) {
        wxString url = dlg.GetValue();
        if (!url.empty()) {
            controller_->importSubscription(url.ToStdString(), wxGetTopLevelParent(this));
            loadSubscriptions();
        }
    }
}

void SubscriptionPanel::onImportProxyFile(wxCommandEvent&) {
    const std::string subId = getSelectedSubId();
    if (subId.empty()) {
        wxMessageBox(i18n::wx(i18n::StrId::ImportProxy_Message_NoSubscription),
                     i18n::wx(i18n::StrId::ImportProxy_Dialog_Title),
                     wxOK | wxICON_INFORMATION);
        return;
    }
    static wxString lastImportDir;
    wxFileDialog dlg(wxGetTopLevelParent(this),
                     i18n::wx(i18n::StrId::ImportProxy_Dialog_Title),
                     lastImportDir, "",
                     i18n::wx(i18n::StrId::ImportProxy_FileDialog_Wildcard),
                     wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() != wxID_OK) return;
    const wxString path = dlg.GetPath();
    if (path.empty()) return;
    lastImportDir = wxFileName(path).GetPath();
    controller_->importProxiesFromFileAsync(
        std::filesystem::path(path.ToStdWstring()), subId,
        wxGetTopLevelParent(this));
}

// -------------------------------------------------------------------
// Column header click handler for Name/Proxies/Update sorting
// -------------------------------------------------------------------
wxDataViewColumn* SubscriptionPanel::resolveColumnByModel(int modelCol) const {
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

void SubscriptionPanel::onColumnHeaderClick(wxDataViewEvent& event) {
    int col = event.GetColumn();
    Logger::write("[SubscriptionPanel] Column header click: column=" + std::to_string(col), LogLevel::DEBUG);

    // Only Name (SUB_COL_NAME=2), Valid (SUB_COL_VALID=3), Proxies (SUB_COL_PROXIES=4), Update (SUB_COL_UPDATE=5), and ID (SUB_COL_ID=6) are sortable
    if (col == SUB_COL_NAME || col == SUB_COL_VALID || col == SUB_COL_PROXIES || col == SUB_COL_UPDATE || col == SUB_COL_ID) {
        // Cycle direction: None -> Asc -> Desc -> None
        if (sortState_.column == col) {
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
            wxDataViewColumn* dvCol = resolveColumnByModel(col);
            if (dvCol) {
                dvCol->SetSortOrder(sortState_.direction == SortDirection::Asc);
            }
            listCtrl_->GetModel()->Resort();
        } else {
            // Clear sort — remove indicator and restore identity order
            wxDataViewColumn* currentSort = listCtrl_->GetSortingColumn();
            if (currentSort) {
                currentSort->UnsetAsSortKey();
            }
            model_->Reset(0);
            model_->Reset(static_cast<unsigned int>(subs_.size()));
            model_->detectIdOffset();  // Required to restore correct ID mapping after Reset
        }
    }
    event.Skip();
}

void SubscriptionPanel::showEditDialog(const db::models::Subitem& sub) {
    wxDialog dlg(this, wxID_ANY, "Edit Subscription", wxDefaultPosition, wxSize(1000, 270));
    wxBoxSizer* topSizer = new wxBoxSizer(wxVERTICAL);
    wxFlexGridSizer* grid = new wxFlexGridSizer(2, 8, 4);
    grid->AddGrowableCol(1);

    wxTextCtrl* nameCtrl;
    wxTextCtrl* urlCtrl;
    wxTextCtrl* intervalCtrl;
    wxCheckBox* enabledCtrl;

    grid->Add(new wxStaticText(&dlg, wxID_ANY, "ID:"));
    grid->Add(new wxStaticText(&dlg, wxID_ANY, sub.id));

    grid->Add(new wxStaticText(&dlg, wxID_ANY, "Name:"));
    nameCtrl = new wxTextCtrl(&dlg, wxID_ANY, sub.remarks);
    grid->Add(nameCtrl, 1, wxEXPAND);

    grid->Add(new wxStaticText(&dlg, wxID_ANY, "URL:"));
    urlCtrl = new wxTextCtrl(&dlg, wxID_ANY, sub.url);
    grid->Add(urlCtrl, 1, wxEXPAND);

    grid->Add(new wxStaticText(&dlg, wxID_ANY, "Enabled:"));
    enabledCtrl = new wxCheckBox(&dlg, wxID_ANY, "");
    enabledCtrl->SetValue(sub.enabled == "1");
    grid->Add(enabledCtrl);

    // Current interval value (may be empty)
    int curMinutes = 0;
    if (!sub.autoupdateinterval.empty()) {
        curMinutes = std::stoi(sub.autoupdateinterval);
    }
    grid->Add(new wxStaticText(&dlg, wxID_ANY, "Update Interval (min):"));
    intervalCtrl = new wxTextCtrl(&dlg, wxID_ANY,
                                  curMinutes > 0 ? wxString::Format("%d", curMinutes) : "");
    grid->Add(intervalCtrl, 1, wxEXPAND);

    topSizer->Add(grid, 1, wxEXPAND | wxALL, 6);
    wxSizer* btnSizer = dlg.CreateSeparatedButtonSizer(wxOK | wxCANCEL);
    if (btnSizer) topSizer->Add(btnSizer, 0, wxEXPAND | wxALL, 6);

    dlg.SetSizer(topSizer);
    dlg.Layout();
    dlg.SetMinSize(wxSize(900, 250));
    dlg.CentreOnScreen();

    bool urlValid = true;
    dlg.Bind(wxEVT_BUTTON, [&](wxCommandEvent& evt) {
        if (evt.GetId() == wxID_OK) {
            wxString newUrl = urlCtrl->GetValue().Trim();
            if (!newUrl.empty() && !utils::isValidUrlFormat(newUrl.ToStdString())) {
                wxMessageBox(i18n::wx(i18n::StrId::Subscription_Message_InvalidUrl),
                             i18n::wx(i18n::StrId::Subscription_Dialog_UrlFormatError), wxOK | wxICON_WARNING);
                urlValid = false;
                return;
            }
        }
        evt.Skip();
    });

    if (dlg.ShowModal() == wxID_OK && urlValid) {
        wxString newUrl = urlCtrl->GetValue().Trim();
        db::models::Subitem updated = sub;
        updated.remarks = nameCtrl->GetValue().ToStdString();
        updated.url = newUrl.ToStdString();
        updated.enabled = enabledCtrl->GetValue() ? "1" : "0";
        updated.useragent = sub.useragent;
        updated.autoupdateinterval = intervalCtrl->GetValue().ToStdString();

        controller_->updateSubitem(updated);
        loadSubscriptions();
    }
}

bool SubscriptionPanel::confirmDelete(const std::string& id, const std::string& remarks) {
    wxString msg = wxString::Format("Delete subscription \"%s\" (ID: %s)?\nThis action cannot be undone.",
                                     remarks, id);
    wxMessageDialog dlg(this, msg, "Confirm Delete",
                         wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
    dlg.CentreOnScreen();
    return dlg.ShowModal() == wxID_YES;
}
