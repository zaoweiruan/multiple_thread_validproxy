#include "ProxyListSortSync.h"

namespace ui {
namespace proxylist_sort {

wxDataViewColumn* resolveColumnByModel(wxDataViewCtrl* listCtrl, int modelColumn) {
    if (listCtrl == nullptr || modelColumn < 0) {
        return nullptr;
    }
    const unsigned int count = listCtrl->GetColumnCount();
    for (unsigned int i = 0; i < count; ++i) {
        wxDataViewColumn* col = listCtrl->GetColumn(i);
        if (col != nullptr && static_cast<int>(col->GetModelColumn()) == modelColumn) {
            return col;
        }
    }
    return nullptr;
}

void clearViewSortColumn(wxDataViewCtrl* listCtrl) {
    if (listCtrl == nullptr) {
        return;
    }
    wxDataViewColumn* currentSort = listCtrl->GetSortingColumn();
    if (currentSort != nullptr) {
        currentSort->UnsetAsSortKey();
    }
}

bool applyViewSortColumn(wxDataViewCtrl* listCtrl, int modelColumn, bool ascending) {
    if (listCtrl == nullptr) {
        return false;
    }
    if (modelColumn >= 0) {
        wxDataViewColumn* dvCol = resolveColumnByModel(listCtrl, modelColumn);
        if (dvCol != nullptr) {
            dvCol->SetSortOrder(ascending);
            return true;
        }
    }
    clearViewSortColumn(listCtrl);
    return false;
}

bool resetListModel(wxDataViewCtrl* listCtrl,
                    wxDataViewIndexListModel* model,
                    unsigned int rowCount,
                    int modelColumn,
                    bool ascending) {
    const bool sorted = applyViewSortColumn(listCtrl, modelColumn, ascending);
    if (model == nullptr) {
        return false;
    }
    model->Reset(0);
    model->Reset(rowCount);
    if (sorted) {
        model->Resort();
    }
    return sorted;
}

}  // namespace proxylist_sort
}  // namespace ui
