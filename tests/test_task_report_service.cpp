// tests/test_task_report_service.cpp — task::TaskReportService 报告格式化(含统计节+updateMethods)+落盘+内存索引
// (task-report-format Task 2; brief: 报告格式 v2 —— 墙钟时间/durationMinutes/去日志摘录/updateMethods 字段)
#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "task/TaskReportService.h"
#include "task/TaskType.h"
#include "test_utils.h"

namespace {

bool FileExists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

// A steady-clock stamp `seconds` in the past, rendered as the decimal tick
// count the queue stores in TaskHandle.createdAt/startedAt/completedAt. Used to
// build deterministic pairs whose wall-clock and durationMinutes are valid.
std::string stampSecondsAgo(long long seconds) {
    const long long ticksPerSecond =
        static_cast<long long>(std::chrono::steady_clock::period::den) /
        static_cast<long long>(std::chrono::steady_clock::period::num);
    const long long nowTicks =
        static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count());
    return std::to_string(nowTicks - seconds * ticksPerSecond);
}

// True when `v` (the field value, already trimmed to the wall-clock string)
// looks like a local "yyyy-mm-dd hh:mm:ss" (19 chars with the fixed
// separators). The exact instant is non-deterministic (formatReport captures
// now() internally); only the FORMAT is asserted here (spec D1: 测试只断言
// 格式合法/省略，不断言精确时刻).
bool LooksLikeWallClock(const std::string& v) {
    if (v.size() != 19u) return false;
    if (v[4] != '-' || v[7] != '-' || v[10] != ' ' || v[13] != ':' || v[16] != ':') return false;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16) continue;
        if (v[i] < '0' || v[i] > '9') return false;
    }
    return true;
}

// Returns the full line that STARTS with `prefix` (empty when none). Used to
// assert the horizontal field layout (two or more fields sharing one line).
std::string findLineStartingWith(const std::string& report, const std::string& prefix) {
    std::size_t pos = 0;
    while (pos <= report.size()) {
        std::size_t end = report.find('\n', pos);
        if (end == std::string::npos) end = report.size();
        if (report.compare(pos, prefix.size(), prefix) == 0) {
            return report.substr(pos, end - pos);
        }
        if (end == report.size()) break;
        pos = end + 1;
    }
    return "";
}

// Fixture providing a service bound to a fresh temp directory per test
// (TEST_F per project brief). dir_ is declared before svc_ so the directory
// exists before the service captures it.
class TaskReportServiceTest : public ::testing::Test {
protected:
    TempDir dir_;
    task::TaskReportService svc_{dir_.path()};
};

TEST_F(TaskReportServiceTest, FormatReportContainsMetadataStatsAndNoLogExcerpt) {
    task::TaskHandle h; h.taskId = "t1"; h.type = task::TaskType::TEST_ALL;
    h.status = task::TaskStatus::COMPLETED;
    h.startedAt = stampSecondsAgo(3600);
    h.completedAt = stampSecondsAgo(1800);
    task::TaskStats st{20, 17, 2, 1};
    std::string r = svc_.formatReport(h, st, "");
    EXPECT_NE(r.find("taskId: t1"), std::string::npos);
    EXPECT_NE(r.find("TEST_ALL"), std::string::npos);
    EXPECT_NE(r.find("total: 20"), std::string::npos);
    EXPECT_NE(r.find("success: 17"), std::string::npos);
    // durationMinutes: (3600-1800)s = 30 whole minutes.
    EXPECT_NE(r.find("durationMinutes: 30"), std::string::npos);
    // startedAt is rendered as a wall-clock date (valid format, not raw ticks).
    const std::size_t startPos = r.find("startedAt: ");
    ASSERT_NE(startPos, std::string::npos);
    const std::string startedValue = r.substr(startPos + std::string("startedAt: ").size(), 19);
    EXPECT_TRUE(LooksLikeWallClock(startedValue)) << "startedAt value: '" << startedValue << "'";
    // The log-excerpt section is gone (report format v2).
    EXPECT_EQ(r.find("---- log excerpt ----"), std::string::npos);
}

TEST_F(TaskReportServiceTest, FormatReportOmitsUpdateMethodsWhenEmpty) {
    task::TaskHandle h; h.taskId = "t4"; h.status = task::TaskStatus::COMPLETED; h.parentTaskId = "p1";
    task::TaskStats st{0, 0, 0, 0};
    std::string r = svc_.formatReport(h, st, "");
    EXPECT_EQ(r.find("updateMethods:"), std::string::npos);
}

TEST_F(TaskReportServiceTest, FormatReportIncludesUpdateMethodsAfterParentBeforeStats) {
    task::TaskHandle h; h.taskId = "t5"; h.status = task::TaskStatus::COMPLETED; h.parentTaskId = "p1";
    task::TaskStats st{0, 0, 0, 0};
    std::string r = svc_.formatReport(h, st, "accelerator, proxy");
    const std::size_t umPos = r.find("updateMethods: accelerator, proxy");
    EXPECT_NE(umPos, std::string::npos);
    const std::size_t parentPos = r.find("parentTaskId: p1");
    const std::size_t statsPos = r.find("---- statistics ----");
    ASSERT_NE(parentPos, std::string::npos);
    ASSERT_NE(statsPos, std::string::npos);
    EXPECT_GT(umPos, parentPos);
    EXPECT_LT(umPos, statsPos);
}

TEST_F(TaskReportServiceTest, FormatReportUsesHorizontalFieldLayout) {
    task::TaskHandle h; h.taskId = "t6"; h.type = task::TaskType::TEST_SUBSCRIPTION;
    h.status = task::TaskStatus::COMPLETED; h.targetId = "target-1";
    h.createdAt = stampSecondsAgo(3700);
    h.startedAt = stampSecondsAgo(3600);
    h.completedAt = stampSecondsAgo(1800);
    task::TaskStats st{3, 2, 1, 0};
    const std::string r = svc_.formatReport(h, st, "");

    // type + targetId share one line.
    const std::string typeLine = findLineStartingWith(r, "type: ");
    EXPECT_NE(typeLine.find("TEST_SUBSCRIPTION"), std::string::npos) << typeLine;
    EXPECT_NE(typeLine.find("targetId: target-1"), std::string::npos) << typeLine;
    // status + durationMinutes share one line (3600-1800s = 30 min).
    const std::string statusLine = findLineStartingWith(r, "status: ");
    EXPECT_NE(statusLine.find("status: COMPLETED"), std::string::npos) << statusLine;
    EXPECT_NE(statusLine.find("durationMinutes: 30"), std::string::npos) << statusLine;
    // createdAt/startedAt/completedAt share one line.
    const std::string timesLine = findLineStartingWith(r, "createdAt: ");
    EXPECT_NE(timesLine.find("createdAt: "), std::string::npos) << timesLine;
    EXPECT_NE(timesLine.find("startedAt: "), std::string::npos) << timesLine;
    EXPECT_NE(timesLine.find("completedAt: "), std::string::npos) << timesLine;
    // The old per-field lines are gone.
    EXPECT_TRUE(findLineStartingWith(r, "targetId: ").empty());
    EXPECT_TRUE(findLineStartingWith(r, "startedAt: ").empty());
    EXPECT_TRUE(findLineStartingWith(r, "completedAt: ").empty());
    // Statistics collapse onto one pipe-separated line.
    EXPECT_EQ(findLineStartingWith(r, "total: "),
              "total: 3 | success: 2 | failed: 1 | skipped: 0");
}

TEST_F(TaskReportServiceTest, FormatReportAddsUpdateProxyTotals) {
    task::TaskHandle h;
    h.taskId = "t6d";
    h.type = task::TaskType::UPDATE_SUBSCRIPTION;
    h.status = task::TaskStatus::COMPLETED;
    task::TaskStats st;
    st.total = 1;
    st.success = 1;
    st.profilesParsed = 120;
    st.profilesInserted = 30;
    const std::string r = svc_.formatReport(h, st, "", "订阅 A");
    EXPECT_NE(r.find("parsedProxies: 120 | insertedProxies: 30"), std::string::npos)
        << r;
}

TEST_F(TaskReportServiceTest, FormatReportOmitsProxyTotalsForNonUpdateTasks) {
    task::TaskHandle h;
    h.taskId = "t6e";
    h.type = task::TaskType::DEDUP;
    h.status = task::TaskStatus::COMPLETED;
    const std::string r = svc_.formatReport(h, task::TaskStats{}, "");
    EXPECT_EQ(r.find("parsedProxies:"), std::string::npos);
}

TEST_F(TaskReportServiceTest, FormatReportUsesSubscriptionNameForTarget) {
    task::TaskHandle h;
    h.taskId = "t6a";
    h.type = task::TaskType::TEST_SUBSCRIPTION;
    h.status = task::TaskStatus::COMPLETED;
    h.targetId = "5015965712808616078";
    const std::string r =
        svc_.formatReport(h, task::TaskStats{}, "", "订阅名称 A");

    const std::string typeLine = findLineStartingWith(r, "type: ");
    EXPECT_NE(typeLine.find("target: 订阅名称 A"), std::string::npos) << typeLine;
    EXPECT_EQ(typeLine.find("targetId:"), std::string::npos) << typeLine;
}

TEST_F(TaskReportServiceTest, FormatReportFallsBackToTargetId) {
    task::TaskHandle h;
    h.taskId = "t6c";
    h.type = task::TaskType::TEST_SUBSCRIPTION;
    h.status = task::TaskStatus::COMPLETED;
    h.targetId = "5015965712808616078";
    const std::string r = svc_.formatReport(h, task::TaskStats{}, "", "");
    const std::string typeLine = findLineStartingWith(r, "type: ");
    EXPECT_NE(typeLine.find("targetId: 5015965712808616078"), std::string::npos)
        << typeLine;
    EXPECT_EQ(typeLine.find("target: "), std::string::npos) << typeLine;
}

TEST_F(TaskReportServiceTest, FormatReportAddsSkippedOtherSubscriptionLine) {
    task::TaskHandle h; h.taskId = "t6b"; h.type = task::TaskType::IMPORT_PROXY_FILE;
    h.status = task::TaskStatus::COMPLETED;
    task::TaskStats st;
    st.total = 4;
    st.success = 1;
    st.skipped = 3;
    st.skippedOtherSub = 2;
    const std::string r = svc_.formatReport(h, st, "");
    EXPECT_NE(r.find("skipped (other subscription): 2"), std::string::npos) << r;

    task::TaskStats none;
    none.total = 1;
    none.success = 1;
    const std::string r0 = svc_.formatReport(h, none, "");
    EXPECT_EQ(r0.find("skipped (other subscription):"), std::string::npos);
}

TEST_F(TaskReportServiceTest, FormatReportListsFailedSubscriptions) {
    task::TaskHandle h; h.taskId = "t7"; h.type = task::TaskType::UPDATE_ALL;
    h.status = task::TaskStatus::COMPLETED;
    task::TaskStats st{3, 1, 2, 0};
    st.failures.push_back(task::TaskFailure{"订阅甲", "sub-1"});
    st.failures.push_back(task::TaskFailure{"", "sub-2"});
    const std::string r = svc_.formatReport(h, st, "");

    const std::size_t header = r.find("---- failed subscriptions ----");
    ASSERT_NE(header, std::string::npos);
    // Section comes after the statistics section.
    EXPECT_GT(header, r.find("---- statistics ----"));
    EXPECT_NE(r.find("订阅甲 (sub-1)"), std::string::npos);
    // Empty name falls back to the bare ID.
    EXPECT_NE(r.find("sub-2"), std::string::npos);
    EXPECT_EQ(r.find(" (sub-2)"), std::string::npos);
}

TEST_F(TaskReportServiceTest, FormatReportOmitsFailedSectionWhenNoFailures) {
    task::TaskHandle h; h.taskId = "t8"; h.status = task::TaskStatus::COMPLETED;
    const std::string r = svc_.formatReport(h, task::TaskStats{}, "");
    EXPECT_EQ(r.find("---- failed subscriptions ----"), std::string::npos);
}

TEST_F(TaskReportServiceTest, FormatReportListsFailedProxiesWithId) {
    task::TaskHandle h; h.taskId = "t9"; h.type = task::TaskType::IMPORT_PROXY_FILE;
    h.status = task::TaskStatus::COMPLETED;
    task::TaskStats st{1, 0, 0, 1};
    const std::string proxyId = "11111111-1111-1111-1111-111111111111";
    task::TaskFailure failure;
    failure.name = "1.2.3.4:443";
    failure.id = proxyId;
    failure.line = 74;
    failure.reason = "vmess JSON 语法错误";
    st.failures.push_back(failure);
    const std::string r = svc_.formatReport(h, st, "");
    const std::size_t header = r.find("---- failed proxies ----");
    ASSERT_NE(header, std::string::npos);
    EXPECT_NE(r.find("line 74: 1.2.3.4:443 id: " + proxyId +
                     " — vmess JSON 语法错误"),
              std::string::npos);
    EXPECT_EQ(r.find("---- failed subscriptions ----"), std::string::npos);
}

TEST_F(TaskReportServiceTest, PublishWritesFileAndIndexes) {
    task::TaskHandle h; h.taskId = "t2"; h.status = task::TaskStatus::FAILED; h.error = "boom";
    task::TaskStats st{5, 3, 2, 0};
    std::string p = svc_.publish(h, st, "");
    EXPECT_FALSE(p.empty());
    EXPECT_TRUE(FileExists(p));
    task::TaskReportInfo info;
    EXPECT_TRUE(svc_.find("t2", info));
    EXPECT_NE(info.content.find("boom"), std::string::npos);
    EXPECT_NE(info.content.find("failed: 2"), std::string::npos);
}

TEST_F(TaskReportServiceTest, EmptyStatsStillPublishes) {
    task::TaskHandle h; h.taskId = "t3"; h.status = task::TaskStatus::COMPLETED;
    std::string p = svc_.publish(h, {}, "");
    EXPECT_FALSE(p.empty());
    task::TaskReportInfo info;
    EXPECT_TRUE(svc_.find("t3", info));
}

TEST_F(TaskReportServiceTest, MissingTaskIdFindReturnsFalseWithoutInserting) {
    task::TaskReportInfo info;
    EXPECT_FALSE(svc_.find("nope", info));   // 缺键：false，不插空条目
    EXPECT_FALSE(svc_.find("nope", info));   // 再次：仍 false（索引未被污染）
}

TEST_F(TaskReportServiceTest, PublishOverwritesSameTaskId) {
    task::TaskHandle h; h.taskId = "dup"; h.status = task::TaskStatus::COMPLETED;
    std::string p1 = svc_.publish(h, {}, "");
    EXPECT_FALSE(p1.empty());
    h.status = task::TaskStatus::FAILED; h.error = "second";
    std::string p2 = svc_.publish(h, {}, "");
    EXPECT_EQ(p1, p2);                        // 同一路径覆盖，不产生重复文件
    task::TaskReportInfo info;
    EXPECT_TRUE(svc_.find("dup", info));
    EXPECT_NE(info.content.find("second"), std::string::npos);
}

TEST_F(TaskReportServiceTest, PublishWriteFailureReturnsEmptyAndNoIndex) {
    const std::string badDir = (std::filesystem::temp_directory_path() / "vp_no_such_dir_zz").string();
    std::error_code ec;
    std::filesystem::remove_all(badDir, ec);  // 保证不存在（可移植：非固定 Z: 盘）
    task::TaskReportService svcBad(badDir);
    task::TaskHandle h; h.taskId = "f1"; h.status = task::TaskStatus::COMPLETED;
    std::string p = svcBad.publish(h, {}, "");
    EXPECT_TRUE(p.empty());
    task::TaskReportInfo info;
    EXPECT_FALSE(svcBad.find("f1", info));   // 写失败不更新索引
}

// ── 2026-12-01 autotask step reports ────────────────────────────────────────

TEST_F(TaskReportServiceTest, PublishUsesReportKeyForFileAndIndex) {
    task::TaskHandle h;
    h.taskId = "auto-1-export";
    h.reportKey = "task-9-0-step-001";
    h.type = task::TaskType::EXPORT_SHARE_LINKS;
    h.status = task::TaskStatus::COMPLETED;
    h.parentTaskId = "task-9-0";

    const std::string path = svc_.publish(h, {}, "");
    ASSERT_FALSE(path.empty());
    EXPECT_NE(path.find("report_task-9-0-step-001.txt"), std::string::npos);
    EXPECT_TRUE(FileExists(path));

    task::TaskReportInfo byDisplayId;
    EXPECT_FALSE(svc_.find("auto-1-export", byDisplayId));   // 显示 id 不再是报告键

    task::TaskReportInfo byKey;
    ASSERT_TRUE(svc_.find("task-9-0-step-001", byKey));
    EXPECT_EQ(byKey.taskId, "auto-1-export");                // 短显示 id 仍保留
    EXPECT_NE(byKey.content.find("taskId: auto-1-export"), std::string::npos);
    EXPECT_NE(byKey.content.find("reportKey: task-9-0-step-001"), std::string::npos);
    EXPECT_NE(byKey.content.find("parentTaskId: task-9-0"), std::string::npos);
}

TEST_F(TaskReportServiceTest, PublishWithoutReportKeyKeepsLegacyContract) {
    task::TaskHandle h;
    h.taskId = "legacy";
    h.status = task::TaskStatus::COMPLETED;
    const std::string path = svc_.publish(h, {}, "");
    ASSERT_FALSE(path.empty());
    EXPECT_NE(path.find("report_legacy.txt"), std::string::npos);
    task::TaskReportInfo info;
    ASSERT_TRUE(svc_.find("legacy", info));
    EXPECT_EQ(info.content.find("reportKey:"), std::string::npos);  // v3 逐字一致
}

TEST_F(TaskReportServiceTest, FormatReportOmitsReportKeyLineWhenEqualOrEmpty) {
    task::TaskHandle same;
    same.taskId = "x";
    same.reportKey = "x";
    same.status = task::TaskStatus::COMPLETED;
    EXPECT_EQ(svc_.formatReport(same, {}, "").find("reportKey:"), std::string::npos);

    task::TaskHandle child;
    child.taskId = "auto-1-export";
    child.reportKey = "task-9-0-step-001";
    child.status = task::TaskStatus::COMPLETED;
    const std::string text = svc_.formatReport(child, {}, "");
    const std::size_t taskIdPos = text.find("taskId: auto-1-export");
    const std::size_t keyPos = text.find("reportKey: task-9-0-step-001");
    ASSERT_NE(taskIdPos, std::string::npos);
    ASSERT_NE(keyPos, std::string::npos);
    EXPECT_LT(taskIdPos, keyPos);   // reportKey 紧跟 display id
}

namespace {

task::TaskHandle makeReportHandle(const std::string& displayId,
                                  const std::string& reportKey,
                                  task::TaskStatus status) {
    task::TaskHandle h;
    h.taskId = displayId;
    h.reportKey = reportKey;
    h.status = status;
    return h;
}

int countOccurrences(const std::string& haystack, const std::string& needle) {
    int count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

} // namespace

TEST_F(TaskReportServiceTest, ComposeParentThenSectionsWithOneBlankLine) {
    svc_.publish(makeReportHandle("task-9-0", "", task::TaskStatus::COMPLETED), {}, "");
    svc_.publish(makeReportHandle("auto-1-export", "task-9-0-step-001",
                                  task::TaskStatus::COMPLETED), {}, "");
    svc_.publish(makeReportHandle("auto-2-sync", "task-9-0-step-002",
                                  task::TaskStatus::COMPLETED), {}, "");

    std::vector<task::ReportSectionRef> sections;
    sections.push_back(task::ReportSectionRef{
        "task-9-0-step-001", "subtask 1/2 [COMPLETED]: auto-1-export"});
    sections.push_back(task::ReportSectionRef{
        "task-9-0-step-002", "subtask 2/2 [COMPLETED]: auto-2-sync"});

    task::TaskReportInfo out;
    ASSERT_TRUE(svc_.compose("task-9-0", "---- auto task summary (step counts) ----",
                             sections, out));
    EXPECT_EQ(out.content.compare(0, 4, "----"), 0);   // 首行即父块标签
    EXPECT_NE(out.content.find("---- auto task summary (step counts) ----\ntaskId: task-9-0"),
              std::string::npos);
    EXPECT_NE(out.content.find("---- subtask 1/2 [COMPLETED]: auto-1-export ----"),
              std::string::npos);
    EXPECT_NE(out.content.find("taskId: auto-1-export"), std::string::npos);
    EXPECT_NE(out.content.find("---- subtask 2/2 [COMPLETED]: auto-2-sync ----"),
              std::string::npos);
    // 节间恰好一个空行：出现 "\n\n---- subtask 2" 且没有三个连续换行。
    EXPECT_NE(out.content.find("\n\n---- subtask 2/2"), std::string::npos);
    EXPECT_EQ(out.content.find("\n\n\n----"), std::string::npos);
    EXPECT_EQ(countOccurrences(out.content, "(no report)"), 0);
}

TEST_F(TaskReportServiceTest, ComposeStillListsSectionsWithoutReport) {
    svc_.publish(makeReportHandle("auto-1-update_all", "task-9-0-step-001",
                                  task::TaskStatus::FAILED), {}, "");
    std::vector<task::ReportSectionRef> sections;
    sections.push_back(task::ReportSectionRef{
        "task-9-0-step-001", "subtask 1/4 [FAILED]: auto-1-update_all"});
    sections.push_back(task::ReportSectionRef{
        "task-9-0-step-002", "subtask 2/4 [PENDING]: auto-2-test_all"});
    sections.push_back(task::ReportSectionRef{
        "task-9-0-step-003", "subtask 3/4 [PENDING]: auto-3-dedup"});
    sections.push_back(task::ReportSectionRef{
        "task-9-0-step-004", "subtask 4/4 [PENDING]: auto-4-export"});

    task::TaskReportInfo out;
    ASSERT_TRUE(svc_.compose("task-9-0-missing", "", sections, out));
    for (int i = 1; i <= 4; ++i) {
        EXPECT_NE(out.content.find("---- subtask " + std::to_string(i) + "/4 ["),
                  std::string::npos);
    }
    EXPECT_EQ(countOccurrences(out.content, "(no report)"), 3);
    EXPECT_EQ(out.content.compare(0, 4, "----"), 0);   // 无父报告时首行不空行
}

TEST_F(TaskReportServiceTest, ComposeWithParentKeyOnlyReturnsParentBody) {
    svc_.publish(makeReportHandle("child", "child-key", task::TaskStatus::COMPLETED), {}, "");
    task::TaskReportInfo childInfo;
    ASSERT_TRUE(svc_.find("child-key", childInfo));

    task::TaskReportInfo out;
    ASSERT_TRUE(svc_.compose("child-key", "", std::vector<task::ReportSectionRef>(), out));
    EXPECT_EQ(out.content, childInfo.content);   // parentLabel 为空且无节 → 恰为正文
    EXPECT_EQ(out.taskId, "child-key");
}

TEST_F(TaskReportServiceTest, ComposeNothingFoundLeavesOutUntouched) {
    task::TaskReportInfo out;
    out.content = "sentinel";
    out.taskId = "sentinel-id";
    const std::vector<task::ReportSectionRef> sections;
    EXPECT_FALSE(svc_.compose("does-not-exist", "", sections, out));
    EXPECT_EQ(out.content, "sentinel");
    EXPECT_EQ(out.taskId, "sentinel-id");
}

} // namespace
