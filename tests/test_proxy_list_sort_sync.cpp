// Regression tests for ProxyListPanel sort-state synchronization with
// wxDataViewCtrl's tree cache (crash dump crash_20261230_141241.dmp).
//
// wxDataViewMainWindow::BuildTree() records the current sort order in every
// wxDataViewTreeNode branch cache.  Changing the column sort state AFTER a
// Reset() (e.g. clearing the sort indicator after Reset) leaves the branch
// cache stale; the next ItemChanged/ValueChanged notification then trips
// wxASSERT(m_branchData->sortOrder == window->GetSortOrder()) inside
// wxDataViewTreeNode::PutChildInSortOrder().
//
// These tests build a real wxDataViewCtrl + ProxyListModel (GUI wxApp) and
// verify the helper resets the model only after the view sort column has been
// updated, across every sort transition used by ProxyListPanel.

#include <gtest/gtest.h>

#include <wx/app.h>
#include <wx/dataview.h>
#include <wx/debug.h>
#include <wx/frame.h>
#include <wx/init.h>

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "Profileitem.h"
#include "ProfileExItem.h"
#include "ProxyListModel.h"
#include "ProxyListSortSync.h"

namespace {

std::vector<std::string> g_wxAssertFailures;

void captureWxAssert(const wxString& file, int line, const wxString& func,
                     const wxString& cond, const wxString& msg) {
    std::ostringstream oss;
    oss << file.ToStdString() << ":" << line << " " << func.ToStdString()
        << " cond=" << cond.ToStdString()
        << " msg=" << msg.ToStdString();
    g_wxAssertFailures.push_back(oss.str());
}

class ProxyListSortSyncTestApp : public wxApp {
public:
    bool OnInit() override { return true; }
};

}  // namespace

wxIMPLEMENT_APP_NO_MAIN(ProxyListSortSyncTestApp);

class ProxyListSortSyncTest : public ::testing::Test {
protected:
    void SetUp() override {
        g_wxAssertFailures.clear();
        previousAssertHandler_ = wxSetAssertHandler(&captureWxAssert);

        frame_ = new wxFrame(nullptr, wxID_ANY, wxEmptyString,
                             wxDefaultPosition, wxSize(420, 220));
        listCtrl_ = new wxDataViewCtrl(frame_, wxID_ANY);
        model_ = new ProxyListModel();
        listCtrl_->AssociateModel(model_);
        model_->DecRef();  // AssociateModel took ownership

        listCtrl_->AppendTextColumn("Host", COL_ADDRESS,
                                    wxDATAVIEW_CELL_INERT, 120);
        listCtrl_->AppendTextColumn("Latency", COL_DELAY,
                                    wxDATAVIEW_CELL_INERT, 90);

        proxies_.resize(4);
        const std::string hosts[4] = {"10.0.0.4", "10.0.0.2", "10.0.0.1", "10.0.0.3"};
        for (std::size_t i = 0; i < proxies_.size(); ++i) {
            proxies_[i].indexid = "P" + std::to_string(i);
            proxies_[i].address = hosts[i];
            proxies_[i].port = "8080";
            proxies_[i].remarks = hosts[i];

            db::models::ProfileExItem ex;
            ex.indexid = proxies_[i].indexid;
            ex.delay = "100";
            ex.start_count = 1;
            ex.total_runtime_ms = 1000;
            exItems_.push_back(ex);
        }

        model_->setData(&proxies_, &exItems_);
        model_->rebuildMaps();
        ui::proxylist_sort::resetListModel(
            listCtrl_, model_, static_cast<unsigned int>(proxies_.size()),
            -1, true);
        model_->detectIdOffset();
        ASSERT_EQ(g_wxAssertFailures.size(), 0u) << g_wxAssertFailures[0];
    }

    void TearDown() override {
        delete frame_;
        frame_ = nullptr;
        listCtrl_ = nullptr;
        model_ = nullptr;
        wxSetAssertHandler(previousAssertHandler_);
    }

    void notifyRowChanged(unsigned int row) {
        model_->notifyTestResultChangedAtRow(static_cast<int>(row));
        model_->ValueChanged(model_->GetItem(row), COL_DELAY);
    }

    wxFrame* frame_ = nullptr;
    wxDataViewCtrl* listCtrl_ = nullptr;
    ProxyListModel* model_ = nullptr;
    std::vector<db::models::Profileitem> proxies_;
    std::vector<db::models::ProfileExItem> exItems_;
    wxAssertHandler_t previousAssertHandler_ = nullptr;
};

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);

    int wxArgc = 1;
    char* wxArgvStorage[2] = {argv[0], nullptr};
    char** wxArgv = wxArgvStorage;
    if (!wxEntryStart(wxArgc, wxArgv)) {
        std::fprintf(stderr, "wxEntryStart failed\n");
        return 1;
    }
    if (wxTheApp == nullptr || !wxTheApp->CallOnInit()) {
        std::fprintf(stderr, "wxApp OnInit failed\n");
        wxEntryCleanup();
        return 1;
    }

    const int result = RUN_ALL_TESTS();

    wxTheApp->OnExit();
    wxEntryCleanup();
    return result;
}

// Crash path: sort by Host, then subscription switch / search rebuild clears
// the sort (reset with no sort).  Reset must happen after the column indicator
// is cleared; a later probe ItemChanged/ValueChanged must not assert.
TEST_F(ProxyListSortSyncTest, ClearSortThenItemChangedDoesNotAssert) {
    ui::proxylist_sort::resetListModel(
        listCtrl_, model_, static_cast<unsigned int>(proxies_.size()),
        COL_ADDRESS, true);
    model_->detectIdOffset();
    ASSERT_NE(listCtrl_->GetSortingColumn(), nullptr);
    ASSERT_TRUE(listCtrl_->GetSortingColumn()->IsSortOrderAscending());

    // rebuildVisibleProxies(false) / updateProxyList: clear sort + rebuild.
    ui::proxylist_sort::resetListModel(
        listCtrl_, model_, static_cast<unsigned int>(proxies_.size()),
        -1, true);
    model_->detectIdOffset();
    EXPECT_EQ(listCtrl_->GetSortingColumn(), nullptr);

    notifyRowChanged(0);
    notifyRowChanged(2);
    EXPECT_TRUE(g_wxAssertFailures.empty())
        << (g_wxAssertFailures.empty() ? "" : g_wxAssertFailures[0]);
}

// Sort preserved across search/filter rebuild, direction toggled: column
// state is updated before Reset and the subsequent ItemChanged must not assert.
TEST_F(ProxyListSortSyncTest, PreserveSortAcrossRebuildDoesNotAssert) {
    ui::proxylist_sort::resetListModel(
        listCtrl_, model_, static_cast<unsigned int>(proxies_.size()),
        COL_ADDRESS, true);
    model_->detectIdOffset();

    // Direction toggle + smaller filtered result set (preserveSort path).
    ui::proxylist_sort::resetListModel(
        listCtrl_, model_, 2, COL_ADDRESS, false);
    model_->detectIdOffset();
    ASSERT_NE(listCtrl_->GetSortingColumn(), nullptr);
    ASSERT_FALSE(listCtrl_->GetSortingColumn()->IsSortOrderAscending());

    notifyRowChanged(0);
    EXPECT_TRUE(g_wxAssertFailures.empty())
        << (g_wxAssertFailures.empty() ? "" : g_wxAssertFailures[0]);

    // Switch sort to another column (later header click) and notify again.
    ui::proxylist_sort::resetListModel(
        listCtrl_, model_, static_cast<unsigned int>(proxies_.size()),
        COL_DELAY, true);
    model_->detectIdOffset();
    ASSERT_NE(listCtrl_->GetSortingColumn(), nullptr);
    EXPECT_EQ(listCtrl_->GetSortingColumn()->GetModelColumn(), COL_DELAY);

    notifyRowChanged(1);
    EXPECT_TRUE(g_wxAssertFailures.empty())
        << (g_wxAssertFailures.empty() ? "" : g_wxAssertFailures[0]);
}

// Unresolvable sort column must clear the indicator and rebuild unsorted so
// the view's branch cache cannot diverge from GetSortOrder().
TEST_F(ProxyListSortSyncTest, MissingSortColumnClearsStateBeforeReset) {
    ui::proxylist_sort::resetListModel(
        listCtrl_, model_, static_cast<unsigned int>(proxies_.size()),
        COL_ADDRESS, true);
    model_->detectIdOffset();
    ASSERT_NE(listCtrl_->GetSortingColumn(), nullptr);

    const bool sorted = ui::proxylist_sort::resetListModel(
        listCtrl_, model_, static_cast<unsigned int>(proxies_.size()),
        9999, true);
    model_->detectIdOffset();
    EXPECT_FALSE(sorted);
    EXPECT_EQ(listCtrl_->GetSortingColumn(), nullptr);

    notifyRowChanged(0);
    EXPECT_TRUE(g_wxAssertFailures.empty())
        << (g_wxAssertFailures.empty() ? "" : g_wxAssertFailures[0]);
}
