#pragma once

#include <cstddef>
#include <string>

namespace task {

// Report key of one auto-task step: `<parentTaskId>-step-<NNN>`, NNN = 1-based
// step ordinal zero-padded to 3 digits (`task-1-0-step-001`). Run-unique
// because parentTaskId is the queue's taskId of that AUTO_TASK run.
//
// stepIndex is 1-based; 0 is normalised to 1 (defensive, the queue never emits
// index 0). An empty parentTaskId returns an empty string: the degenerate
// `-step-001` key would collide across runs (Spec 2026-12-01 R2/E21).
std::string stepReportKey(const std::string& parentTaskId, std::size_t stepIndex);

} // namespace task
