#ifndef UI_PROXY_LIST_SORT_SYNC_H
#define UI_PROXY_LIST_SORT_SYNC_H

#include <wx/dataview.h>

namespace ui {
namespace proxylist_sort {

// Resolve a model column index to the wxDataViewColumn displaying it.
// wxDataViewEvent::GetColumn() reports the *model* column while
// wxDataViewCtrl::GetColumn() takes a *visual* position; the two diverge once
// columns are reordered, so callers must resolve through this helper.
wxDataViewColumn* resolveColumnByModel(wxDataViewCtrl* listCtrl, int modelColumn);

// Remove the sort indicator/state from the view's active sort column (if any).
void clearViewSortColumn(wxDataViewCtrl* listCtrl);

// Apply a sort state to the view's column indicator.  modelColumn < 0 means
// "no sort" (clears the indicator).  Returns true when the view is now sorted
// by the requested column; returns false (and clears any existing indicator)
// when the column cannot be resolved.
bool applyViewSortColumn(wxDataViewCtrl* listCtrl, int modelColumn, bool ascending);

// Reset |model| to |rowCount| rows.  The view's sort column/indicator is
// applied BEFORE Reset() so wxDataViewMainWindow::BuildTree() records the
// matching sort order in every wxDataViewTreeNode branch cache.  Updating the
// column after Reset() (e.g. UnsetAsSortKey() without rebuilding the tree)
// leaves those caches stale and the next ItemChanged/ValueChanged hits the
// wxASSERT in wxDataViewTreeNode::PutChildInSortOrder().
// Returns true when the reset model is sorted by (modelColumn, ascending);
// in that case Resort() is invoked after Reset().
bool resetListModel(wxDataViewCtrl* listCtrl,
                    wxDataViewIndexListModel* model,
                    unsigned int rowCount,
                    int modelColumn,
                    bool ascending);

}  // namespace proxylist_sort
}  // namespace ui

#endif  // UI_PROXY_LIST_SORT_SYNC_H
