#pragma once

#include "Logger.h"
#include "task/ReportSection.h"
#include "task/TaskType.h"

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace task {

// In-memory index entry for one published task report. `content` is the full
// UTF-8 report text; `filePath` is the absolute `logDir/report_<taskId>.txt`.
struct TaskReportInfo {
    std::string taskId;
    std::string filePath;
    std::string content;
};

// Formats a task report (metadata header + statistics section, report format
// v2), writes it to `logDir/report_<taskId>.txt` and keeps an in-memory index
// so the monitoring UI can read a finished task's report instantly without
// re-reading the file (task-report-hover Task 2; format v2 = task-report-format
// Task 2).
//
// Format v2: time fields are rendered as local wall-clock `yyyy-mm-dd
// hh:mm:ss` (via task::wallClockDateTime; invalid/empty stamps omit the line),
// `durationMinutes` is derived via task::durationMinutesBetween(startedAt,
// completedAt) (-1 omits the line), there is NO `---- log excerpt ----`
// section, and `updateMethods` is emitted only when non-empty (positioned after
// parentTaskId, before `---- statistics ----`).
//
// Format v3 (2026-11-26): horizontal layout — `type` + `targetId` share a line,
// `status` + `durationMinutes` share a line, and all present timestamps share
// one line; the statistics section is a single pipe-separated line
// (`total: N | success: N | failed: N | skipped: N`). When
// `stats.failures` is non-empty, a `---- failed subscriptions ----` section
// follows the statistics with one `name (id)` entry per failed item (bare id
// when the name is empty).
//
// Thread safety: a single std::mutex guards the index. `find`/`compose` copy
// the content to `out` while holding the lock, so no pointer escapes it; they
// never insert an empty entry for a missing key. `publish` formats and writes
// the file OUTSIDE the lock and only takes it to insert the index entry, so a
// worker-thread publish cannot stall the 1 s UI refresh on disk I/O.
class TaskReportService {
public:
    explicit TaskReportService(std::string logDir);

    // Build the report text without touching disk or shared state.
    // targetName: resolved subscription remark (empty = fall back to targetId).
    std::string formatReport(const task::TaskHandle& handle,
                             const task::TaskStats& stats,
                             const std::string& updateMethods,
                             const std::string& targetName = std::string()) const;

    // Format + write `logDir/report_<key>.txt` (overwrite), where `key` is
    // handle.reportKey when non-empty and handle.taskId otherwise (2026-12-01
    // autotask step reports). Each step of an AUTO_TASK run gets a run-unique
    // key, so two runs never overwrite each other's subtask reports; tasks
    // without a reportKey keep their existing file names.
    // Returns the file path on success and updates the index; returns an empty
    // string on write failure WITHOUT updating the index and logs WARN.
    std::string publish(const task::TaskHandle& handle,
                        const task::TaskStats& stats,
                        const std::string& updateMethods,
                        const std::string& targetName = std::string());

    // Copy the report for `key` into `out` under the lock. Returns false
    // (and leaves `out` untouched) when the key is absent — no empty entry is
    // inserted.
    bool find(const std::string& key, task::TaskReportInfo& out) const;

    // Compose a parent report (if present) plus one section per ref:
    //   [<parentLabel>\n]<parent body>
    //   \n---- <label> ----\n(<body> | "(no report)\n")
    // Sections keep the caller's order (the task list already provides step
    // order); a section whose key has no report is still emitted with
    // "(no report)" so steps that never ran stay visible (Spec R6).
    // Exactly one blank line separates blocks; no leading blank line.
    // `parentLabel` empty = omit the label (non-AUTO_TASK popups must stay
    // byte-identical to format v3). Returns false and leaves `out` untouched
    // when neither the parent key nor any section key has a report.
    bool compose(const std::string& parentKey,
                 const std::string& parentLabel,
                 const std::vector<task::ReportSectionRef>& sections,
                 task::TaskReportInfo& out) const;

private:
    // Caller must hold mutex_ (non-recursive mutex: public methods must not
    // call each other, see TaskQueue.h for the same convention).
    bool findLocked(const std::string& key, task::TaskReportInfo& out) const;
    bool composeLocked(const std::string& parentKey,
                       const std::string& parentLabel,
                       const std::vector<task::ReportSectionRef>& sections,
                       task::TaskReportInfo& out) const;

    std::string logDir_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, task::TaskReportInfo> index_;
};

} // namespace task
