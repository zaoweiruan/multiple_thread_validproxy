#pragma once

#include <string>

namespace task {

// One section of a composed task report (parent report + subtask reports).
// `reportKey` is looked up in TaskReportService; `label` is the section header
// text prepared by the caller (e.g. "subtask 2/4 [PENDING]: auto-2-test_all"),
// so the report service never has to know about task-list rows.
struct ReportSectionRef {
    std::string reportKey;
    std::string label;
};

} // namespace task
