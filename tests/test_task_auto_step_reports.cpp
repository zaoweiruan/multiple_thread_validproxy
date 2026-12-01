// tests/test_task_auto_step_reports.cpp — 自动任务子任务报告纯函数
// (2026-12-01 Spec R2/R3/R6: 报告键 / 子行构造 / 步骤映射 / 组合分节)
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "task/AutoStepRow.h"
#include "task/TaskReportKey.h"
#include "task/TaskType.h"

namespace {

class AutoStepReportsTest : public ::testing::Test {
protected:
    // One monitoring row as AppController builds it today.
    task::TaskHandle makeRow(std::size_t stepIndex,
                             const std::string& stepName,
                             task::TaskStatus status,
                             const std::string& parentTaskId,
                             bool withReportKey) {
        task::TaskHandle row;
        row.taskId = "auto-" + std::to_string(stepIndex + 1) + "-" + stepName;
        row.status = status;
        row.parentTaskId = parentTaskId;
        if (withReportKey) {
            row.reportKey = task::stepReportKey(parentTaskId, stepIndex + 1);
        }
        return row;
    }

    static bool contains(const std::string& haystack, const std::string& needle) {
        return haystack.find(needle) != std::string::npos;
    }
};

TEST_F(AutoStepReportsTest, StepReportKeyIsOneBasedAndZeroPadded) {
    EXPECT_EQ(task::stepReportKey("task-1-0", 1), "task-1-0-step-001");
    EXPECT_EQ(task::stepReportKey("task-1-0", 12), "task-1-0-step-012");
    EXPECT_EQ(task::stepReportKey("task-1-0", 999), "task-1-0-step-999");
}

TEST_F(AutoStepReportsTest, StepReportKeyNormalisesZeroAndEmptyParent) {
    EXPECT_EQ(task::stepReportKey("task-1-0", 0), "task-1-0-step-001");
    // Empty parent must not produce the degenerate "-step-001" key (Spec E21).
    EXPECT_TRUE(task::stepReportKey("", 3).empty());
}

TEST_F(AutoStepReportsTest, StepReportKeyIsRunUniqueByParent) {
    EXPECT_NE(task::stepReportKey("task-1-0", 1), task::stepReportKey("task-2-0", 1));
    // No prefix collision: a parent that merely shares a prefix yields a
    // different key (no prefix scanning is used any more, but the keys must
    // still be distinguishable).
    EXPECT_NE(task::stepReportKey("task-1-0", 1), task::stepReportKey("task-1-01", 1));
}

TEST_F(AutoStepReportsTest, MakeAutoStepHandleUsesZeroBasedIndex) {
    const task::TaskHandle row = task::makeAutoStepHandle(
        0, "export", "导出分享链接", task::TaskType::EXPORT_SHARE_LINKS,
        task::TaskStatus::COMPLETED, "100", "200", "task-9-0");
    EXPECT_EQ(row.taskId, "auto-1-export");
    EXPECT_EQ(row.reportKey, "task-9-0-step-001");
    EXPECT_EQ(row.parentTaskId, "task-9-0");
    EXPECT_EQ(row.type, task::TaskType::EXPORT_SHARE_LINKS);
    EXPECT_EQ(row.status, task::TaskStatus::COMPLETED);
    EXPECT_EQ(row.targetId, "导出分享链接");
    EXPECT_EQ(row.createdAt, "100");
    EXPECT_EQ(row.startedAt, "100");
    EXPECT_EQ(row.completedAt, "200");
}

TEST_F(AutoStepReportsTest, MakeAutoStepHandleLeavesCreatedAtEmptyWhenNotStarted) {
    const task::TaskHandle row = task::makeAutoStepHandle(
        2, "sync", "同步数据库", task::TaskType::SYNC_DB,
        task::TaskStatus::PENDING, "", "", "task-9-0");
    EXPECT_EQ(row.taskId, "auto-3-sync");
    EXPECT_EQ(row.reportKey, "task-9-0-step-003");
    EXPECT_TRUE(row.createdAt.empty());
    EXPECT_TRUE(row.startedAt.empty());
    EXPECT_TRUE(row.completedAt.empty());
}

TEST_F(AutoStepReportsTest, MakeAutoStepHandleOmitsKeyWithoutParent) {
    const task::TaskHandle row = task::makeAutoStepHandle(
        0, "export", "导出分享链接", task::TaskType::EXPORT_SHARE_LINKS,
        task::TaskStatus::RUNNING, "100", "", "");
    EXPECT_TRUE(row.reportKey.empty());
}

TEST_F(AutoStepReportsTest, StepMappingsAreConsistent) {
    EXPECT_EQ(task::autoStepTaskType(task::AutoStepKind::UPDATE_ALL), task::TaskType::UPDATE_ALL);
    EXPECT_EQ(task::autoStepTaskType(task::AutoStepKind::TEST_ALL), task::TaskType::TEST_ALL);
    EXPECT_EQ(task::autoStepTaskType(task::AutoStepKind::DEDUP), task::TaskType::DEDUP);
    EXPECT_EQ(task::autoStepTaskType(task::AutoStepKind::SYNC), task::TaskType::SYNC_DB);
    EXPECT_EQ(task::autoStepTaskType(task::AutoStepKind::EXPORT), task::TaskType::EXPORT_SHARE_LINKS);
    EXPECT_EQ(task::autoStepTaskType(task::AutoStepKind::RESOLVE_REGION), task::TaskType::RESOLVE_REGION);

    EXPECT_EQ(task::autoStepTaskStatus(task::AutoStepStatus::PENDING), task::TaskStatus::PENDING);
    EXPECT_EQ(task::autoStepTaskStatus(task::AutoStepStatus::RUNNING), task::TaskStatus::RUNNING);
    EXPECT_EQ(task::autoStepTaskStatus(task::AutoStepStatus::COMPLETED), task::TaskStatus::COMPLETED);
    EXPECT_EQ(task::autoStepTaskStatus(task::AutoStepStatus::FAILED), task::TaskStatus::FAILED);
    EXPECT_EQ(task::autoStepTaskStatus(task::AutoStepStatus::CANCELLED), task::TaskStatus::CANCELLED);
}

TEST_F(AutoStepReportsTest, BuildSectionsKeepsEveryStepEvenWithoutReport) {
    // 4 configured steps; only step 1 published a report (Spec E1 / AC-5).
    std::vector<task::TaskHandle> rows;
    rows.push_back(makeRow(0, "update_all", task::TaskStatus::FAILED, "task-9-0", true));
    rows.push_back(makeRow(1, "test_all", task::TaskStatus::PENDING, "task-9-0", true));
    rows.push_back(makeRow(2, "dedup", task::TaskStatus::PENDING, "task-9-0", true));
    rows.push_back(makeRow(3, "export", task::TaskStatus::PENDING, "task-9-0", true));

    const std::vector<task::ReportSectionRef> sections =
        task::buildAutoTaskReportSections(rows);
    ASSERT_EQ(sections.size(), 4u);
    EXPECT_EQ(sections[0].label, "subtask 1/4 [FAILED]: auto-1-update_all");
    EXPECT_EQ(sections[1].label, "subtask 2/4 [PENDING]: auto-2-test_all");
    EXPECT_EQ(sections[2].label, "subtask 3/4 [PENDING]: auto-3-dedup");
    EXPECT_EQ(sections[3].label, "subtask 4/4 [PENDING]: auto-4-export");
    EXPECT_EQ(sections[0].reportKey, "task-9-0-step-001");
    EXPECT_EQ(sections[3].reportKey, "task-9-0-step-004");
}

TEST_F(AutoStepReportsTest, BuildSectionsSortedByReportKeyAndCountsTwelve) {
    std::vector<task::TaskHandle> rows;
    for (std::size_t i = 0; i < 12; ++i) {
        rows.push_back(makeRow(i, "step", task::TaskStatus::COMPLETED, "task-5-0", true));
    }
    const std::vector<task::ReportSectionRef> sections =
        task::buildAutoTaskReportSections(rows);
    ASSERT_EQ(sections.size(), 12u);
    EXPECT_EQ(sections.front().reportKey, "task-5-0-step-001");
    EXPECT_EQ(sections.back().reportKey, "task-5-0-step-012");
    EXPECT_TRUE(contains(sections.back().label, "12/12"));
}

TEST_F(AutoStepReportsTest, BuildSectionsFallsBackToPositionForUnparsableId) {
    std::vector<task::TaskHandle> rows;
    task::TaskHandle odd;
    odd.taskId = "not-an-auto-row";
    odd.status = task::TaskStatus::CANCELLED;
    odd.parentTaskId = "task-9-0";
    rows.push_back(odd);
    const std::vector<task::ReportSectionRef> sections =
        task::buildAutoTaskReportSections(rows);
    ASSERT_EQ(sections.size(), 1u);
    EXPECT_EQ(sections[0].label, "subtask 1/1 [CANCELLED]: not-an-auto-row");
    // No reportKey on the row → the taskId is used as the lookup key.
    EXPECT_EQ(sections[0].reportKey, "not-an-auto-row");
}

TEST_F(AutoStepReportsTest, BuildSectionsEmptyList) {
    const std::vector<task::ReportSectionRef> sections =
        task::buildAutoTaskReportSections(std::vector<task::TaskHandle>());
    EXPECT_TRUE(sections.empty());
}

} // namespace
