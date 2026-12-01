#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <sqlite3.h>

#include "AutoTaskManager.h"
#include "AutoTaskStatePath.h"
#include "Utils.h"
#include "test_utils.h"

TEST(AutoTaskStepNameTest, stepNameToType) {
    EXPECT_EQ(AutoTaskManager::stepNameToType("update"), AutoTaskStepType::UPDATE_ALL);
    EXPECT_EQ(AutoTaskManager::stepNameToType("test"),   AutoTaskStepType::TEST_ALL);
    EXPECT_EQ(AutoTaskManager::stepNameToType("dedup"),  AutoTaskStepType::DEDUP);
    EXPECT_EQ(AutoTaskManager::stepNameToType("sync"),   AutoTaskStepType::SYNC);
    EXPECT_EQ(AutoTaskManager::stepNameToType("export"), AutoTaskStepType::EXPORT);
    EXPECT_EQ(AutoTaskManager::stepNameToType("resolve_region"), AutoTaskStepType::RESOLVE_REGION);
    EXPECT_EQ(AutoTaskManager::stepNameToType("unknown"), AutoTaskStepType::UPDATE_ALL);
}

TEST(AutoTaskStepNameTest, stepTypeToName) {
    EXPECT_EQ(AutoTaskManager::stepTypeToName(AutoTaskStepType::UPDATE_ALL), "update");
    EXPECT_EQ(AutoTaskManager::stepTypeToName(AutoTaskStepType::TEST_ALL),   "test");
    EXPECT_EQ(AutoTaskManager::stepTypeToName(AutoTaskStepType::DEDUP),      "dedup");
    EXPECT_EQ(AutoTaskManager::stepTypeToName(AutoTaskStepType::SYNC),       "sync");
    EXPECT_EQ(AutoTaskManager::stepTypeToName(AutoTaskStepType::EXPORT), "export");
    EXPECT_EQ(AutoTaskManager::stepTypeToName(AutoTaskStepType::RESOLVE_REGION), "resolve_region");
}

TEST(AutoTaskCreateStepListTest, createsCorrectSteps) {
    std::vector<std::string> names = {"update", "test", "dedup"};
    std::vector<AutoTaskStepInfo> steps = AutoTaskManager::createStepList(names);

    ASSERT_EQ(steps.size(), 3);
    EXPECT_EQ(steps[0].name, "update");
    EXPECT_EQ(steps[0].type, AutoTaskStepType::UPDATE_ALL);
    EXPECT_EQ(steps[0].status, StepStatus::PENDING);

    EXPECT_EQ(steps[1].name, "test");
    EXPECT_EQ(steps[1].type, AutoTaskStepType::TEST_ALL);

    EXPECT_EQ(steps[2].name, "dedup");
    EXPECT_EQ(steps[2].type, AutoTaskStepType::DEDUP);
}

TEST(AutoTaskCreateStepListTest, emptyInput) {
    std::vector<AutoTaskStepInfo> steps = AutoTaskManager::createStepList({});
    EXPECT_TRUE(steps.empty());
}

TEST(AutoTaskStatePersistenceTest, roundTripState) {
    TempDir tmp;

    AutoTaskState state;
    state.task_id = "test_task_001";
    state.created_at = "2026-06-15T09:00:00";
    state.current_step_index = 1;
    state.completed = false;
    state.cancelled = false;

    AutoTaskStepInfo s1;
    s1.name = "update";
    s1.status = StepStatus::COMPLETED;
    s1.started_at = "2026-06-15T09:00:00";
    s1.completed_at = "2026-06-15T09:02:00";

    AutoTaskStepInfo s2;
    s2.name = "test";
    s2.status = StepStatus::PENDING;

    state.steps.push_back(s1);
    state.steps.push_back(s2);

    std::string stateFile = tmp.path() + "/autotask_state.json";
    ASSERT_TRUE(AutoTaskManager::saveStateFile(stateFile, state));

    AutoTaskState loaded = AutoTaskManager::loadStateFile(stateFile);

    EXPECT_EQ(loaded.task_id, "test_task_001");
    EXPECT_EQ(loaded.created_at, "2026-06-15T09:00:00");
    EXPECT_EQ(loaded.current_step_index, 1);
    EXPECT_FALSE(loaded.completed);
    EXPECT_FALSE(loaded.cancelled);
    ASSERT_EQ(loaded.steps.size(), 2);

    EXPECT_EQ(loaded.steps[0].name, "update");
    EXPECT_EQ(loaded.steps[0].status, StepStatus::COMPLETED);
    EXPECT_EQ(loaded.steps[0].started_at, "2026-06-15T09:00:00");
    EXPECT_EQ(loaded.steps[0].completed_at, "2026-06-15T09:02:00");

    EXPECT_EQ(loaded.steps[1].name, "test");
    EXPECT_EQ(loaded.steps[1].status, StepStatus::PENDING);
}

// spec 2026-11-06 §2.7 (owner R-2): saveStateFile must swap atomically —
// no .tmp survivor, and overwriting an existing checkpoint keeps it readable.
TEST(AutoTaskStatePersistenceTest, atomicSaveLeavesNoTmpAndOverwrites) {
    TempDir tmp;
    const std::string stateFile = tmp.path() + "/autotask_state.json";
    const std::string tmpPath = stateFile + ".tmp";

    AutoTaskState state;
    state.task_id = "atomic_first";
    ASSERT_TRUE(AutoTaskManager::saveStateFile(stateFile, state));
    EXPECT_FALSE(std::filesystem::exists(tmpPath)) << ".tmp must be renamed away";

    AutoTaskState second;
    second.task_id = "atomic_second";
    second.current_step_index = 3;
    ASSERT_TRUE(AutoTaskManager::saveStateFile(stateFile, second));  // overwrite path
    EXPECT_FALSE(std::filesystem::exists(tmpPath));

    AutoTaskState loaded = AutoTaskManager::loadStateFile(stateFile);
    EXPECT_EQ(loaded.task_id, "atomic_second");
    EXPECT_EQ(loaded.current_step_index, 3);
}

TEST(AutoTaskStatePersistenceTest, loadMissingFile) {
    TempDir tmp;
    std::string badPath = tmp.path() + "/nonexistent.json";

    AutoTaskState loaded = AutoTaskManager::loadStateFile(badPath);
    EXPECT_TRUE(loaded.task_id.empty());
    EXPECT_EQ(loaded.current_step_index, 0);
    EXPECT_TRUE(loaded.steps.empty());
    EXPECT_FALSE(loaded.completed);
    EXPECT_FALSE(loaded.cancelled);
}

TEST(AutoTaskStatePersistenceTest, completedState) {
    TempDir tmp;

    AutoTaskState state;
    state.task_id = "completed_task";
    state.created_at = "2026-06-15T10:00:00";
    state.current_step_index = 3;
    state.completed = true;
    state.cancelled = false;

    AutoTaskStepInfo step;
    step.name = "export";
    step.status = StepStatus::COMPLETED;
    step.started_at = "2026-06-15T10:00:00";
    step.completed_at = "2026-06-15T10:01:00";
    state.steps.push_back(step);

    std::string stateFile = tmp.path() + "/completed_state.json";
    ASSERT_TRUE(AutoTaskManager::saveStateFile(stateFile, state));

    AutoTaskState loaded = AutoTaskManager::loadStateFile(stateFile);
    EXPECT_TRUE(loaded.completed);
    EXPECT_FALSE(loaded.cancelled);
    EXPECT_EQ(loaded.steps.size(), 1);
    EXPECT_EQ(loaded.steps[0].status, StepStatus::COMPLETED);
}

TEST(AutoTaskStatePersistenceTest, cancelledState) {
    TempDir tmp;

    AutoTaskState state;
    state.task_id = "cancelled_task";
    state.created_at = "2026-06-15T11:00:00";
    state.current_step_index = 0;
    state.completed = false;
    state.cancelled = true;

    AutoTaskStepInfo step;
    step.name = "update";
    step.status = StepStatus::CANCELLED;
    state.steps.push_back(step);

    std::string stateFile = tmp.path() + "/cancelled_state.json";
    ASSERT_TRUE(AutoTaskManager::saveStateFile(stateFile, state));

    AutoTaskState loaded = AutoTaskManager::loadStateFile(stateFile);
    EXPECT_FALSE(loaded.completed);
    EXPECT_TRUE(loaded.cancelled);
    EXPECT_EQ(loaded.steps[0].status, StepStatus::CANCELLED);
}

// ============================================================
// Log-level contract (2026-10-20)
// docs/bugfix/2026-10-20-Bugfix-LogLevels-NetworkMonitorRestored-AutoTaskCancelled-v1.0.md
//
// A cancellation is a normal outcome, so run()'s summary line must be REPORT,
// not ERR. cancel() raises cancelRequested_ — a separate atomic that run()
// does NOT reset — so the first isCancelled() check breaks out of runSteps()
// before any DB access, which makes this deterministic with a null db.
// ============================================================
// ============================================================
// Cross-machine state-file portability (2026-11-18)
// docs/bugfix/2026-11-18-Bugfix-AutoTask-StateFilePathPortability-v1.0.md
//
// `bin/config.json` carries `auto_task.state_file` as an absolute path from the
// machine that wrote it. Copying bin/ to another computer used to make every
// step log
//   [ERROR] AutoTask: failed to write state file: E:\...\bin/worker/autotask_state.json
// because that drive/directory does not exist there. The constructor must fall
// back to the portable default next to the executable instead.
// ============================================================
TEST(AutoTaskStatePathPolicyTest, UnusableConfiguredPathFallsBackToExeDir) {
    TempDir tmp;
    // A regular file used as the parent directory: ensureParentDirectory() can
    // never create it, deterministically (no dependency on which drives exist).
    const std::string blocker = tmp.path() + "/blocker.txt";
    {
        std::ofstream out(blocker, std::ios::binary | std::ios::trunc);
        out << "not a directory";
    }

    config::AppConfig cfg;
    cfg.auto_task.state_file = blocker + "/autotask_state.json";

    LogCapture capture;
    AutoTaskManager mgr(nullptr, cfg, tmp.path());

    EXPECT_EQ(mgr.getStateFilePath(), AutoTaskManager::defaultStateFilePath());
    EXPECT_NE(mgr.getStateFilePath().find("/worker/autotask_state.json"), std::string::npos);

    bool foundFallbackWarning = false;
    const std::vector<LogCapture::Entry> entries = capture.entries();
    for (const LogCapture::Entry& e : entries) {
        if (e.message.find("configured state_file is not usable") != std::string::npos) {
            foundFallbackWarning = true;
            EXPECT_EQ(static_cast<int>(e.level), static_cast<int>(LogLevel::WARN));
        }
    }
    EXPECT_TRUE(foundFallbackWarning) << "expected exactly one WARN about the fallback";
}

TEST(AutoTaskStatePathPolicyTest, RelativeConfiguredPathFollowsExeDir) {
    TempDir tmp;
    config::AppConfig cfg;
    cfg.auto_task.state_file = "worker/relative_state.json";

    AutoTaskManager mgr(nullptr, cfg, tmp.path());

    const std::string expected =
        autotask::defaultStateFilePath(utils::getExecutableDir());
    const std::string expectedRelative =
        expected.substr(0, expected.size() - std::string("autotask_state.json").size())
        + "relative_state.json";
    EXPECT_EQ(mgr.getStateFilePath(), expectedRelative);
}

TEST(AutoTaskLogLevelTest, CancelledSummaryIsReportNotError) {
    TempDir tmp;
    config::AppConfig cfg;
    cfg.auto_task.state_file = tmp.path() + "/auto_task_state.json";
    AutoTaskManager mgr(nullptr, cfg, tmp.path());

    LogCapture capture;
    mgr.cancel();
    const bool ok = mgr.run({"update"});

    EXPECT_FALSE(ok);

    bool foundCancelled = false;
    const std::vector<LogCapture::Entry> entries = capture.entries();
    for (const LogCapture::Entry& e : entries) {
        if (e.message.find("AutoTask: cancelled") != std::string::npos) {
            foundCancelled = true;
            EXPECT_EQ(static_cast<int>(e.level), static_cast<int>(LogLevel::REPORT));
        }
    }
    EXPECT_TRUE(foundCancelled) << "expected the AutoTask cancellation summary line to be logged";
}

// ── 2026-12-01 autotask step reports: per-step stats + steady stamps ────────

TEST(AutoTaskStepStatsTest, CreatedStepsStartEmpty) {
    const std::vector<AutoTaskStepInfo> steps =
        AutoTaskManager::createStepList({"update", "export"});
    ASSERT_EQ(steps.size(), 2u);
    for (const AutoTaskStepInfo& step : steps) {
        EXPECT_TRUE(step.steady_started_at.empty());
        EXPECT_TRUE(step.steady_completed_at.empty());
        EXPECT_TRUE(step.updateMethods.empty());
        EXPECT_EQ(step.stats.total, 0);
        EXPECT_EQ(step.stats.success, 0);
        EXPECT_EQ(step.stats.failed, 0);
        EXPECT_EQ(step.stats.skipped, 0);
        EXPECT_TRUE(step.stats.failures.empty());
    }
}

namespace {

// A manager bound to a private copy of the empty test DB; capture the LAST
// step-list snapshot (the observer fires on every writeState()).
struct AutoTaskRunFixture : public ::testing::Test {
protected:
    void SetUp() override {
        std::filesystem::copy_file(TEST_DB_EMPTY_PATH, dbPath_,
                                   std::filesystem::copy_options::overwrite_existing);
        ASSERT_EQ(sqlite3_open(dbPath_.c_str(), &db_), SQLITE_OK);
    }
    void TearDown() override {
        if (db_ != nullptr) sqlite3_close(db_);
    }

    TempDir tmp_;
    std::string dbPath_ = tmp_.path() + "/autotask-steps.db";
    sqlite3* db_ = nullptr;
};

config::AppConfig makeAutoTaskConfig(const std::string& stateDir) {
    config::AppConfig cfg;
    cfg.auto_task.notify_on_complete = false;
    cfg.auto_task.state_file = stateDir + "/autotask_state.json";
    cfg.sync.source_db.clear();
    cfg.sync.target_db.clear();
    return cfg;
}

} // namespace

TEST_F(AutoTaskRunFixture, ExportRunFillsSteadyStampsAndZeroItemStats) {
    config::AppConfig cfg = makeAutoTaskConfig(tmp_.path());
    AutoTaskManager mgr(db_, cfg, tmp_.path());
    std::vector<AutoTaskStepInfo> last;
    mgr.setStepObserver([&last](const std::vector<AutoTaskStepInfo>& steps) { last = steps; });

    task::TaskStats parentStats;
    ASSERT_TRUE(mgr.run({"export"}, &parentStats));

    ASSERT_EQ(last.size(), 1u);
    EXPECT_EQ(last[0].status, StepStatus::COMPLETED);
    ASSERT_FALSE(last[0].steady_started_at.empty());
    ASSERT_FALSE(last[0].steady_completed_at.empty());
    const long long started = std::stoll(last[0].steady_started_at);
    const long long completed = std::stoll(last[0].steady_completed_at);
    EXPECT_GE(completed, started);
    // Empty DB: nothing to export — total 0 (≠ "not configured").
    EXPECT_EQ(last[0].stats.total, 0);
    EXPECT_EQ(last[0].stats.success, 0);
    // Parent report stats stay step-count based: one completed step.
    EXPECT_EQ(parentStats.total, 1);
    EXPECT_EQ(parentStats.success, 1);
}

TEST_F(AutoTaskRunFixture, SyncWithoutConfigurationReportsOneSkippedOperation) {
    config::AppConfig cfg = makeAutoTaskConfig(tmp_.path());
    AutoTaskManager mgr(db_, cfg, tmp_.path());
    std::vector<AutoTaskStepInfo> last;
    mgr.setStepObserver([&last](const std::vector<AutoTaskStepInfo>& steps) { last = steps; });

    ASSERT_TRUE(mgr.run({"sync"}));
    ASSERT_EQ(last.size(), 1u);
    EXPECT_EQ(last[0].status, StepStatus::COMPLETED);
    EXPECT_EQ(last[0].stats.total, 1);
    EXPECT_EQ(last[0].stats.success, 0);
    EXPECT_EQ(last[0].stats.failed, 0);
    EXPECT_EQ(last[0].stats.skipped, 1);
    EXPECT_FALSE(last[0].steady_completed_at.empty());
}
