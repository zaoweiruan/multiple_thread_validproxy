#include "task/AutoStepRow.h"

#include <algorithm>
#include <cstddef>
#include <sstream>
#include <string>

#include "task/TaskReportKey.h"

namespace task {
namespace {

// Report header / section label status word. TaskType.h deliberately exports no
// status-to-string helper (TaskReportService keeps its own file-local one), so
// the step-label word is kept here as the single source for section labels.
const char* statusWord(TaskStatus status) {
    switch (status) {
    case TaskStatus::PENDING:   return "PENDING";
    case TaskStatus::QUEUED:    return "QUEUED";
    case TaskStatus::RUNNING:   return "RUNNING";
    case TaskStatus::COMPLETED: return "COMPLETED";
    case TaskStatus::FAILED:    return "FAILED";
    case TaskStatus::CANCELLED: return "CANCELLED";
    case TaskStatus::REJECTED:  return "REJECTED";
    case TaskStatus::SKIPPED:   return "SKIPPED";
    }
    return "UNKNOWN";
}

// 1-based step ordinal parsed from the display id `auto-<k>-<name>`; 0 when the
// id does not follow the pattern (caller falls back to the row position).
std::size_t parseStepOrdinal(const std::string& taskId) {
    const std::string prefix = "auto-";
    if (taskId.compare(0, prefix.size(), prefix) != 0) return 0;
    std::size_t pos = prefix.size();
    std::size_t value = 0;
    bool sawDigit = false;
    while (pos < taskId.size() && taskId[pos] >= '0' && taskId[pos] <= '9') {
        value = value * 10 + static_cast<std::size_t>(taskId[pos] - '0');
        sawDigit = true;
        ++pos;
    }
    if (!sawDigit) return 0;
    if (pos >= taskId.size() || taskId[pos] != '-') return 0;
    return value;
}

} // namespace

TaskType autoStepTaskType(AutoStepKind kind) {
    switch (kind) {
        case AutoStepKind::UPDATE_ALL:     return TaskType::UPDATE_ALL;
        case AutoStepKind::TEST_ALL:       return TaskType::TEST_ALL;
        case AutoStepKind::DEDUP:          return TaskType::DEDUP;
        case AutoStepKind::SYNC:           return TaskType::SYNC_DB;
        case AutoStepKind::EXPORT:         return TaskType::EXPORT_SHARE_LINKS;
        case AutoStepKind::RESOLVE_REGION: return TaskType::RESOLVE_REGION;
    }
    return TaskType::AUTO_TASK;
}

TaskStatus autoStepTaskStatus(AutoStepStatus status) {
    switch (status) {
        case AutoStepStatus::PENDING:   return TaskStatus::PENDING;
        case AutoStepStatus::RUNNING:   return TaskStatus::RUNNING;
        case AutoStepStatus::COMPLETED: return TaskStatus::COMPLETED;
        case AutoStepStatus::FAILED:    return TaskStatus::FAILED;
        case AutoStepStatus::CANCELLED: return TaskStatus::CANCELLED;
    }
    return TaskStatus::PENDING;
}

TaskHandle makeAutoStepHandle(std::size_t stepIndex,
                              const std::string& stepName,
                              const char* displayName,
                              TaskType type,
                              TaskStatus status,
                              const std::string& steadyStartedAt,
                              const std::string& steadyCompletedAt,
                              const std::string& parentTaskId) {
    TaskHandle handle;
    handle.taskId = "auto-" + std::to_string(stepIndex + 1) + "-" + stepName;
    handle.reportKey = stepReportKey(parentTaskId, stepIndex + 1);
    handle.type = type;
    handle.status = status;
    if (displayName != nullptr) handle.targetId = displayName;
    handle.parentTaskId = parentTaskId;
    // createdAt is filled from the same stamp when the step actually started;
    // an unstarted step stays empty and inherits the parent start in
    // TaskQueue::setChildTasks (single owner of that fallback).
    if (!steadyStartedAt.empty()) handle.createdAt = steadyStartedAt;
    handle.startedAt = steadyStartedAt;
    handle.completedAt = steadyCompletedAt;
    return handle;
}

std::vector<ReportSectionRef> buildAutoTaskReportSections(const std::vector<TaskHandle>& childRows) {
    std::vector<ReportSectionRef> sections;
    sections.reserve(childRows.size());
    const std::size_t total = childRows.size();
    for (std::size_t i = 0; i < total; ++i) {
        const TaskHandle& row = childRows[i];
        std::size_t ordinal = parseStepOrdinal(row.taskId);
        if (ordinal == 0) ordinal = i + 1;
        std::ostringstream label;
        label << "subtask " << ordinal << "/" << total
              << " [" << statusWord(row.status) << "]: " << row.taskId;
        ReportSectionRef ref;
        ref.reportKey = row.reportKey.empty() ? row.taskId : row.reportKey;
        ref.label = label.str();
        sections.push_back(ref);
    }
    std::sort(sections.begin(), sections.end(),
              [](const ReportSectionRef& a, const ReportSectionRef& b) {
                  return a.reportKey < b.reportKey;
              });
    return sections;
}

} // namespace task
