#include "task/TaskReportKey.h"

#include <cstdio>

namespace task {

std::string stepReportKey(const std::string& parentTaskId, std::size_t stepIndex) {
    if (parentTaskId.empty()) return std::string();
    const std::size_t ordinal = stepIndex == 0 ? 1 : stepIndex;
    char digits[32];
    std::snprintf(digits, sizeof(digits), "%03zu", ordinal);
    return parentTaskId + "-step-" + digits;
}

} // namespace task
