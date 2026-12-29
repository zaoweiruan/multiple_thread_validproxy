#include "SubscriptionListModel.h"
#include "Logger.h"

#include <ctime>
#include <functional>

// -------------------------------------------------------------------
SubscriptionListModel::SubscriptionListModel() = default;

// -------------------------------------------------------------------
void SubscriptionListModel::setData(std::vector<db::models::Subitem>* subs,
                                    std::unordered_map<std::string, int>* proxyCounts,
                                    std::unordered_map<std::string, int>* validProxyCounts) {
    subscriptions_ = subs;
    proxyCounts_ = proxyCounts;
    validProxyCounts_ = validProxyCounts;
}

// -------------------------------------------------------------------
void SubscriptionListModel::clear() {
    subscriptions_ = nullptr;
    proxyCounts_ = nullptr;
    validProxyCounts_ = nullptr;
}

// -------------------------------------------------------------------
void SubscriptionListModel::detectIdOffset() {
    idOffset_ = 0;
    if (GetCount() > 0) {
        wxDataViewItem item = GetItem(0);
        if (item.IsOk()) {
            unsigned int id = static_cast<unsigned int>(
                reinterpret_cast<wxUIntPtr>(item.GetID()));
            if (id == 1) {
                idOffset_ = 1;
            }
        }
    }
}

// -------------------------------------------------------------------
unsigned int SubscriptionListModel::GetCount() const {
    return subscriptions_ ? static_cast<unsigned int>(subscriptions_->size()) : 0;
}

// -------------------------------------------------------------------
wxString SubscriptionListModel::GetColumnType(unsigned int col) const {
    // Toggle column requires "bool" type for proper editing
    if (col == SUB_COL_ENABLED) {
        return wxT("bool");
    }
    return wxT("string");
}

// -------------------------------------------------------------------
void SubscriptionListModel::GetValueByRow(wxVariant& variant, unsigned int row, unsigned int col) const {
    if (!subscriptions_ || row >= subscriptions_->size()) {
        variant = wxVariant("");
        return;
    }
    const db::models::Subitem& sub = (*subscriptions_)[row];
    switch (col) {
        case SUB_COL_ROWNUM:
            variant = wxVariant(wxString::Format("%u", row + 1));
            break;
        case SUB_COL_ENABLED:
            variant = wxVariant(sub.enabled == "1");
            break;
        case SUB_COL_NAME:
            variant = wxVariant(wxString::FromUTF8(sub.remarks));
            break;
        case SUB_COL_VALID: {
            int count = 0;
            if (validProxyCounts_) {
                std::unordered_map<std::string, int>::const_iterator it = validProxyCounts_->find(sub.id);
                if (it != validProxyCounts_->end()) count = it->second;
            }
            variant = wxVariant(wxString::Format("%d", count));
            break;
        }
        case SUB_COL_PROXIES: {
            int count = 0;
            if (proxyCounts_) {
                std::unordered_map<std::string, int>::const_iterator it = proxyCounts_->find(sub.id);
                if (it != proxyCounts_->end()) count = it->second;
            }
            variant = wxVariant(wxString::Format("%d", count));
            break;
        }
        case SUB_COL_UPDATE: {
            if (sub.updatetime.empty() || sub.updatetime == "0") {
                variant = wxVariant("Never");
            } else {
                try {
                    long ts = std::stol(sub.updatetime);
                    if (ts <= 0) {
                        variant = wxVariant("Never");
                    } else {
                        time_t t = static_cast<time_t>(ts);
                        struct tm tm_time;
                        localtime_s(&tm_time, &t);
                        char buf[32];
                        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm_time);
                        variant = wxVariant(buf);
                    }
                } catch (...) {
                    variant = wxVariant(sub.updatetime);
                }
            }
            break;
        }
        case SUB_COL_ID:
            variant = wxVariant(sub.id);
            break;
        default:
            variant = wxVariant("");
    }
}

// -------------------------------------------------------------------
bool SubscriptionListModel::SetValueByRow(const wxVariant& variant, unsigned int row, unsigned int col) {
    if (!subscriptions_ || row >= subscriptions_->size())
        return false;
    if (col == SUB_COL_ENABLED) {
        // Handle enabled toggle - update the subscription's enabled field
        (*subscriptions_)[row].enabled = variant.GetBool() ? "1" : "0";
        return true;
    }
    if (col == SUB_COL_NAME) {
        (*subscriptions_)[row].remarks = variant.GetString().ToStdString();
        return true;
    }
    return false;
}

// -------------------------------------------------------------------
// Convert a view row to the internal data index (compensates the 1-based
// ID offset bug in some wxWidgets builds). Mirrors ProxyListModel.
// -------------------------------------------------------------------
unsigned int SubscriptionListModel::getDataIndex(unsigned int viewRow) const {
    wxDataViewItem item = GetItem(viewRow);
    unsigned int id = static_cast<unsigned int>(
        reinterpret_cast<wxUIntPtr>(item.GetID()));
    if (!item.IsOk()) {
        // Invariant violation (1-based idOffset_ regression), not a recoverable
        // call-order anomaly: stays WARN so the regression remains visible.
        Logger::write("[SubscriptionListModel] getDataIndex("
                      + std::to_string(viewRow)
                      + "): GetItem returned INVALID item!",
                      LogLevel::WARN);
        return id;
    }
    // Compensate for 1-based ID bug in some wxWidgets builds
    if (id >= idOffset_) {
        id -= idOffset_;
    }
    return id;
}

// -------------------------------------------------------------------
int SubscriptionListModel::findRowBySubId(const std::string& subId) const {
    if (!subscriptions_) return -1;

    unsigned int count = GetCount();
    for (unsigned int viewRow = 0; viewRow < count; ++viewRow) {
        unsigned int dataIdx = getDataIndex(viewRow);
        if (dataIdx < subscriptions_->size() &&
            (*subscriptions_)[dataIdx].id == subId) {
            return static_cast<int>(viewRow);
        }
    }
    return -1;
}

// -------------------------------------------------------------------
// Parse the data index from a wxDataViewItem.  Depends on m_ordered == true
// (wxDataViewIndexListModel keeps item IDs 1-based in that state).
int SubscriptionListModel::getDataIndexForItem(const wxDataViewItem& item) const {
    if (!subscriptions_ || !item.IsOk()) {
        return -1;
    }
    const wxUIntPtr rawPtr = wxPtrToUInt(item.GetID());
    if (idOffset_ == 1) {
        if (rawPtr < 1) {
            return -1;
        }
        const std::size_t idx = static_cast<std::size_t>(rawPtr - 1);
        if (idx >= subscriptions_->size()) {
            return -1;
        }
        return static_cast<int>(idx);
    }
    const std::size_t idx = static_cast<std::size_t>(rawPtr);
    if (idx >= subscriptions_->size()) {
        return -1;
    }
    return static_cast<int>(idx);
}

// -------------------------------------------------------------------
std::string SubscriptionListModel::getSubIdForItem(const wxDataViewItem& item) const {
    const int idx = getDataIndexForItem(item);
    if (idx < 0 || !subscriptions_ ||
        static_cast<std::size_t>(idx) >= subscriptions_->size()) {
        return "";
    }
    return (*subscriptions_)[static_cast<std::size_t>(idx)].id;
}

// -------------------------------------------------------------------
int SubscriptionListModel::Compare(const wxDataViewItem& item1,
                                  const wxDataViewItem& item2,
                                  unsigned int col, bool ascending) const {
    if (!subscriptions_ || subscriptions_->size() < 2)
        return 0;

    unsigned int idx1 = static_cast<unsigned int>(
        reinterpret_cast<wxUIntPtr>(item1.GetID()));
    unsigned int idx2 = static_cast<unsigned int>(
        reinterpret_cast<wxUIntPtr>(item2.GetID()));

    if (idx1 >= idOffset_) idx1 -= idOffset_;
    if (idx2 >= idOffset_) idx2 -= idOffset_;

    if (idx1 >= subscriptions_->size() || idx2 >= subscriptions_->size())
        return 0;

    const db::models::Subitem& a = (*subscriptions_)[idx1];
    const db::models::Subitem& b = (*subscriptions_)[idx2];

    int cmp = 0;
    switch (col) {
        case SUB_COL_NAME:
            cmp = a.remarks.compare(b.remarks);
            break;
        case SUB_COL_VALID: {
            int countA = 0, countB = 0;
            if (validProxyCounts_) {
                std::unordered_map<std::string, int>::const_iterator itA = validProxyCounts_->find(a.id);
                std::unordered_map<std::string, int>::const_iterator itB = validProxyCounts_->find(b.id);
                if (itA != validProxyCounts_->end()) countA = itA->second;
                if (itB != validProxyCounts_->end()) countB = itB->second;
            }
            cmp = (countA > countB) - (countA < countB);
            break;
        }
        case SUB_COL_PROXIES: {
            int countA = 0, countB = 0;
            if (proxyCounts_) {
                std::unordered_map<std::string, int>::const_iterator itA = proxyCounts_->find(a.id);
                std::unordered_map<std::string, int>::const_iterator itB = proxyCounts_->find(b.id);
                if (itA != proxyCounts_->end()) countA = itA->second;
                if (itB != proxyCounts_->end()) countB = itB->second;
            }
            cmp = (countA > countB) - (countA < countB);
            break;
        }
        case SUB_COL_UPDATE: {
            std::function<long long(const std::string&)> getTimestamp = [](const std::string& ts) -> long long {
                if (ts.empty() || ts == "0") return -1;
                try { return std::stoll(ts); } catch (...) { return -1; }
            };
            long long tA = getTimestamp(a.updatetime);
            long long tB = getTimestamp(b.updatetime);
            cmp = (tA > tB) - (tA < tB);
            break;
        }
        case SUB_COL_ID: {
            std::function<long long(const std::string&)> toNum = [](const std::string& s) -> long long {
                try { return std::stoll(s); } catch (...) { return -1; }
            };
            long long nA = toNum(a.id);
            long long nB = toNum(b.id);
            cmp = (nA > nB) - (nA < nB);
            break;
        }
        default:
            cmp = static_cast<int>(idx1 - idx2);
    }

    return ascending ? cmp : -cmp;
}